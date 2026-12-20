#![no_std]

use chess_core::{PieceChanges, Position, parse_uci};
use chess_engine::{Engine, SearchHooks, SearchLimits, SearchTables, TtEntry, nnue::{Accumulator, AccumulatorStack}};
use core::{cell::UnsafeCell, ffi::{CStr, c_char}, hint::black_box, mem::size_of};

unsafe extern "C" {
    fn bench_now_us() -> u64;
    fn bench_cooperate();
    fn abort() -> !;
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe { abort() }
}

// Every ABI call runs synchronously on the same dedicated worker. Its caller
// may issue the next command only after the preceding sample returns.
struct WorkerOwned<T>(UnsafeCell<T>);
unsafe impl<T> Sync for WorkerOwned<T> {}

const MAX_TT_ENTRIES: usize = 16 * 1024 / size_of::<TtEntry>();

struct State {
    root: Option<Position>,
    changes: Option<PieceChanges>,
    acc: Accumulator,
    search_acc: AccumulatorStack,
    tables: SearchTables,
    tt: [TtEntry; MAX_TT_ENTRIES],
    entries: usize,
    simd: bool,
}

static STATE: WorkerOwned<State> = WorkerOwned(UnsafeCell::new(State {
    root: None,
    changes: None,
    acc: Accumulator::new(),
    search_acc: AccumulatorStack::new(),
    tables: SearchTables::new(),
    tt: [TtEntry::EMPTY; MAX_TT_ENTRIES],
    entries: 0,
    simd: false,
}));

#[repr(C)]
pub struct BenchRustResult {
    pub nodes: u32,
    pub depth: u32,
    pub score: i32,
    pub best: [u8; 8],
}

#[unsafe(no_mangle)]
pub extern "C" fn bench_rust_tables_bytes() -> u32 {
    size_of::<SearchTables>() as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn bench_rust_tt_entry_bytes() -> u32 {
    size_of::<TtEntry>() as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn bench_rust_scalar() -> u32 {
    // The original crate enables SIMD once per boot. Scalar pairs run first.
    u32::from(!unsafe { (*STATE.0.get()).simd })
}

#[unsafe(no_mangle)]
pub extern "C" fn bench_rust_simd_check() -> u32 {
    // CP3 is acquired by the normal S3/FreeRTOS worker before this call.
    // The original arithmetic self-test checks its results and sets READY.
    #[cfg(target_arch = "xtensa")]
    {
        let ok = nnue_core::pie::self_test();
        unsafe { (*STATE.0.get()).simd = ok };
        u32::from(ok)
    }
    #[cfg(not(target_arch = "xtensa"))]
    { 0 }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn bench_rust_prepare(fen: *const c_char, quiet: *const c_char, entries: u32) -> u32 {
    let state = unsafe { &mut *STATE.0.get() };
    state.root = None;
    state.changes = None;
    if fen.is_null() || entries == 0 || entries as usize > MAX_TT_ENTRIES { return 0; }
    let Ok(fen) = unsafe { CStr::from_ptr(fen) }.to_str() else { return 0; };
    let Ok(root) = Position::from_fen(fen) else { return 0; };
    if !quiet.is_null() {
        let Ok(text) = unsafe { CStr::from_ptr(quiet) }.to_str() else { return 0; };
        if !text.is_empty() {
            let Some(mv) = parse_uci(&root, text) else { return 0; };
            if mv.is_capture() || mv.is_promotion() { return 0; }
            let changes = root.piece_changes(mv);
            if changes.removed().count() != 1 || changes.added().count() != 1 { return 0; }
            state.changes = Some(changes);
        }
    }
    state.acc.refresh(&root);
    state.search_acc.refresh(&root);
    state.root = Some(root);
    state.entries = entries as usize;
    Engine::new(&mut state.tables, &mut state.tt[..state.entries]).new_game();
    1
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn bench_rust_kernel(mode: u32, reps: u32, out: *mut u32) -> u32 {
    let state = unsafe { &mut *STATE.0.get() };
    let Some(root) = state.root.as_ref() else { return 0; };
    if reps == 0 || out.is_null() || mode > 3 { return 0; }
    let mut digest = 2166136261_u32;
    for _ in 0..reps {
        let acc = black_box(&mut state.acc);
        let score = match mode {
            0 => {
                acc.refresh(black_box(root));
                acc.evaluate(root.side_to_move())
            }
            1 => acc.evaluate(black_box(root.side_to_move())),
            3 => state.search_acc.evaluate(root.side_to_move()),
            _ => {
                let Some(delta) = state.changes.as_ref() else { return 0; };
                acc.apply(black_box(delta));
                let score = acc.evaluate(root.side_to_move().opponent());
                acc.undo(delta);
                score
            }
        };
        digest = (digest ^ black_box(score as u32)).wrapping_mul(16777619);
    }
    unsafe { *out = digest };
    1
}

struct Clock;
impl SearchHooks for Clock {
    fn now_ms(&self) -> u64 { unsafe { bench_now_us() / 1000 } }
    fn check_interval(&self) -> u64 { 64 }
    fn should_stop(&self) -> bool {
        unsafe { bench_cooperate() };
        false
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn bench_rust_search(nodes: u32, ms: u32, depth: u32, out: *mut BenchRustResult) -> u32 {
    let state = unsafe { &mut *STATE.0.get() };
    let Some(root) = state.root.as_ref() else { return 0; };
    if out.is_null() || depth > 90 || (nodes == 0 && ms == 0 && depth == 0) { return 0; }
    let limits = SearchLimits {
        max_nodes: (nodes != 0).then_some(nodes as u64),
        hard_time_ms: (ms != 0).then_some(ms as u64),
        ..SearchLimits::depth(if depth == 0 { 90 } else { depth as u8 })
    };
    let result = Engine::new(&mut state.tables, &mut state.tt[..state.entries]).search(root, &[], &limits, &mut Clock);
    let mv = result.best_move;
    if mv.is_null() || result.nodes > u32::MAX as u64 { return 0; }
    let mut best = [0u8; 8];
    best[..2].copy_from_slice(&mv.from().name());
    best[2..4].copy_from_slice(&mv.to().name());
    if let Some(kind) = mv.promotion_kind() { best[4] = kind.letter().to_ascii_lowercase() as u8; }
    unsafe { *out = BenchRustResult { nodes: result.nodes as u32, depth: u32::from(result.depth), score: result.score, best } };
    1
}

// Direct scalar compiler control. The caller supplies 128 disjoint lanes in
// the ordinary NNUE range and alternates the added and removed rows.
#[unsafe(no_mangle)]
#[inline(never)]
pub unsafe extern "C" fn bench_rust_row_dot(lanes: *mut [i16; 128], remove: *const [i8; 128], add: *const [i8; 128], weight: *const [i8; 128]) -> i32 {
    let (lanes, remove, add, weight) = unsafe { (&mut *lanes, &*remove, &*add, &*weight) };
    let mut sum = 0;
    for i in 0..128 {
        let value = i32::from(lanes[i]) - i32::from(remove[i]) + i32::from(add[i]);
        lanes[i] = value as i16;
        let t = value.clamp(0, 127);
        sum += t * t * i32::from(weight[i]);
    }
    sum
}
