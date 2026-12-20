#include "bench.hpp"
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <cstring>

#include "classic_chess_fen.hpp"
#include "classic_chess_nnue.hpp"
#include "litch_max/chess_notation.hpp"
#include "litch_max/classic_chess_acceleration.hpp"
#include "modules/classic_search_config.hpp"
#include "modules/engine_benchmark.hpp"

namespace bench {
namespace {
namespace cc = litch_max::classic_chess;
constexpr uint32_t HASH_OFFSET = 2166136261U;
constexpr uint32_t HASH_PRIME = 16777619U;
constexpr unsigned CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr const char* ARM_NAMES[] = {
    "rust-scalar", "rust-pie", "cpp-raw-scalar", "cpp-raw-pie", "cpp-product-scalar", "cpp-product-pie"
};
constexpr const char* WORK_NAMES[] = {"refresh", "forward", "update", "nodes", "ms", "depth", "row", "search-forward"};
const char* const QUIET[] = {"a2a3", "a1a2", "a1b1", "a8b8", "h1g1", "a7a5"};
// Pinned original Rust host NNUE (root side and then opposite side after the quiet move).
constexpr int SCORE[][2] = {{0,46}, {-163,262}, {-261,284}, {-913,916}, {160,-147}, {-269,362}};
struct Fixture { const char *name, *fen, *quiet; uint16_t halfclock; };
constexpr Fixture EXTRA[] = {
    {"diag11_quiet_threat", "1rb1k2r/pppp1pQp/8/2qNpN2/1nBbP3/8/PPP2PPP/R1B2RK1 b k - 0 12", "", 0},
    {"diag11_kiwipete", "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", "", 0},
    {"diag11_en_passant", "8/8/1R3R2/1N2k3/2BPp3/8/1K6/8 b - d3 0 1", "", 0},
    {"diag11_underpromotion", "8/k1P5/2K5/8/8/8/8/8 w - - 0 1", "", 0},
    {"diag11_clock99", "4k3/8/4K3/4P3/8/8/8/8 b - - 99 1", "", 99},
    {"diag11_qgd", "r2q1rk1/pbpnbpp1/1p2pn1p/3p4/2PP3B/2NBPN2/PP3PPP/R2Q1RK1 w - - 4 10", "", 4},
};
Fixture GetCase(unsigned id) {
    if (id <= 6) {
        const auto* c = modules::GetEngineBenchmarkCase(id);
        return {c->name, c->fen, QUIET[id - 1U], c->reversibleHalfmoves};
    }
    return EXTRA[id - 7U];
}

cc::SearchWorkspace workspace;
cc::internal::NnueAccumulator accumulator;
mcumax_position root;
mcumax_position_move quietMove;
uint8_t movingPiece, childPiece;
bool rustPie;
int64_t deadlineUs;
bool IsRust(Arm a) { return a == Arm::RustScalar || a == Arm::RustPie; }
bool IsPie(Arm a) { return a == Arm::RustPie || a == Arm::CppRawPie || a == Arm::CppProductPie; }
bool IsProduct(Arm a) { return a == Arm::CppProductScalar || a == Arm::CppProductPie; }
uint32_t Hash(uint32_t h, int32_t value) { return (h ^ static_cast<uint32_t>(value)) * HASH_PRIME; }
uint8_t BoardSquare(uint8_t s) { return (s & 7U) + 16U * (s >> 3); }
uint8_t Promotion(char c) {
    switch (c) {
        case 'q': return MCUMAX_QUEEN;
        case 'r': return MCUMAX_ROOK;
        case 'b': return MCUMAX_BISHOP;
        case 'n': return MCUMAX_KNIGHT;
        default: return 0;
    }
}
char Suffix(uint8_t type) {
    switch (type) {
        case MCUMAX_QUEEN: return 'q';
        case MCUMAX_ROOK: return 'r';
        case MCUMAX_BISHOP: return 'b';
        case MCUMAX_KNIGHT: return 'n';
        default: return '\0';
    }
}
bool Make(const char* uci, mcumax_position& child, mcumax_position_move& move) {
    litch_max::ParsedUciMove m;
    if (!litch_max::TryParseUciMove(uci, m)) return false;
    move = {BoardSquare(m.fromSquare), BoardSquare(m.toSquare), Promotion(m.promotionSuffixLower)};
    mcumax_position_undo undo;
    return mcumax_position_make(&child, move, &undo);
}
bool Import(const Fixture& fixture, bool kernel) {
    mcumax_struct parsed;
    if (!cc::internal::TryParseFen(fixture.fen, parsed) || !mcumax_position_import(&root, &parsed)) return false;
    if (!kernel) return true;
    mcumax_position child = root;
    if (!Make(fixture.quiet, child, quietMove) || root.board[quietMove.to] || quietMove.promotion) return false;
    movingPiece = root.board[quietMove.from];
    childPiece = child.board[quietMove.to];
    accumulator.Reset(root);
    return movingPiece && (movingPiece & 31U) == (childPiece & 31U);
}
uint32_t CppKernel(Work op, uint32_t repeats) {
    uint32_t digest = HASH_OFFSET;
    for (uint32_t n = 0; n < repeats; ++n) {
        asm volatile("" ::: "memory");
        if (op == Work::Refresh) accumulator.Reset(root);
        if (op == Work::Update) accumulator.Replace(movingPiece, quietMove.from, childPiece, quietMove.to);
        const auto side = op == Work::Update ? root.side ^ 24U : root.side;
        digest = Hash(digest, accumulator.Evaluate(side));
        if (op == Work::Update) accumulator.Replace(childPiece, quietMove.to, movingPiece, quietMove.from);
    }
    return digest;
}
bool Stop(void*) {
    return deadlineUs && esp_timer_get_time() >= deadlineUs;
}
void Cooperate(void*, uint32_t nodes) {
    if ((nodes & 63U) == 0U) bench_cooperate();
}
bool CppSearch(const Job& job, uint16_t halfclock, BenchResult& out, uint32_t& stackLimited) {
    cc::SearchConfig cfg;
    if (IsProduct(job.arm)) {
        auto boardRequest = modules::MakeThinkConfigForVsCpuLevel(11, 0U);
        boardRequest.reversibleHalfmoves = halfclock;
        cfg = modules::ResolveClassicSearchConfig(boardRequest);
    } else {
        cfg.evaluationBackend = cc::EvaluationBackend::Nnue;
        cfg.algorithm = cc::SearchAlgorithm::Esp32RustChess;
        cfg.majorPieceConversion = true; // Pinned original lone-king evaluator.
        cfg.reversibleHalfmoves = halfclock;
        cfg.maxDepth = 12; // Port's physical nominal max.
        cfg.maxNodes = UINT32_MAX;
    }
    if (job.work == Work::Nodes) cfg.maxNodes = job.limit;
    if (job.work == Work::Depth) cfg.maxDepth = job.limit;
    cfg.shouldStop = Stop;
    cfg.cooperate = Cooperate;
    deadlineUs = job.work == Work::Millis ? esp_timer_get_time() + 1000LL * job.limit : 0;
    const auto result = workspace.Run(root, cfg);
    deadlineUs = 0;
    stackLimited = result.stackLimitedNodes;
    out.depth = result.completedDepth;
    out.nodes = result.nodes;
    out.score = result.score;
    if (result.terminal && !result.available) {
        std::strcpy(out.move, "0000");
        return true;
    }
    if (!result.available || (result.move.from & 0x88U) || (result.move.to & 0x88U)) return false;
    const char move[] = {static_cast<char>('a' + (result.move.from & 7U)),
                         static_cast<char>('8' - (result.move.from >> 4U)),
                         static_cast<char>('a' + (result.move.to & 7U)),
                         static_cast<char>('8' - (result.move.to >> 4U)), Suffix(result.move.promotion), '\0'};
    std::strcpy(out.move, move);
    return true;
}

struct alignas(16) Row {
    int16_t lanes[128];
    int8_t minus[128], plus[128], weight[128];
};
Row rowA, rowB;
void Reset(Row& r) {
    uint32_t n = 0x243f6a88U;
    auto next = [&]() { n ^= n << 13; n ^= n >> 17; n ^= n << 5; return n; };
    for (unsigned i = 0; i < 128; ++i) {
        r.lanes[i] = static_cast<int16_t>(static_cast<int>(next() % 514U) - 193);
        r.minus[i] = static_cast<int8_t>(static_cast<int>(next() & 255U) - 128);
        r.plus[i] = static_cast<int8_t>(static_cast<int>(next() & 255U) - 128);
        r.weight[i] = static_cast<int8_t>(static_cast<int>(next() & 255U) - 128);
    }
}
uint32_t RowRun(bool rust, unsigned reps, Row& row) {
    uint32_t digest = HASH_OFFSET;
    const auto func = rust ? bench_rust_row_dot : bench_cpp_row_dot;
    for (unsigned i = 0; i < reps; ++i) {
        const bool reverse = (i & 1U) != 0;
        digest = Hash(digest,func(row.lanes,reverse ? row.plus : row.minus,
                                 reverse ? row.minus : row.plus,row.weight));
        if ((i & 1023U) == 1023U) bench_cooperate();
    }
    return digest;
}
bool RowControl() {
    Reset(rowA);
    rowB = rowA;
    for (unsigned i = 0; i < 2; ++i) {
        const auto c = bench_cpp_row_dot(rowA.lanes, i ? rowA.plus : rowA.minus, i ? rowA.minus : rowA.plus, rowA.weight);
        const auto r = bench_rust_row_dot(rowB.lanes, i ? rowB.plus : rowB.minus, i ? rowB.minus : rowB.plus, rowB.weight);
        if (c != r || std::memcmp(rowA.lanes, rowB.lanes, sizeof(rowA.lanes)) != 0) return false;
    }
    return true;
}
} // namespace
const char* Name(Arm a) { return ARM_NAMES[static_cast<unsigned>(a)]; }
const char* Name(Work w) { return WORK_NAMES[static_cast<unsigned>(w)]; }
uint32_t CppWorkspaceBytes() { return sizeof(workspace); }
bool RustPieEnabled() { return rustPie; }
bool EnableRustPie() {
    cc::NnuePieTaskScope scope;
    if (cc::NnuePieStatus(WORKER_CORE) != cc::PieStatus::Ready) return false;
    if (!rustPie) rustPie = bench_rust_simd_check() == 1U;
    return rustPie;
}
bool Run(const Job& job) {
    if (job.caseId < 1U || job.caseId > 12U || xPortGetCoreID() != WORKER_CORE ||
        getCpuFrequencyMhz() != 240U || !job.limit || !bench_rust_tables_bytes()) return false;
    const bool kernel = job.work == Work::Refresh || job.work == Work::Forward || job.work == Work::Update || job.work == Work::SearchForward;
    const bool search = !kernel && job.work != Work::Row;
    const bool rust = IsRust(job.arm);
    if ((!rust && job.tt != TT_SLOTS) || (job.work != Work::Row &&
        ((job.arm == Arm::RustPie && !rustPie) || (job.arm == Arm::RustScalar && (rustPie || bench_rust_scalar() != 1U))))) return false;
    cc::NnuePieTaskScope vectorScope(IsPie(job.arm) && job.work != Work::Row);
    if (IsPie(job.arm) && job.work != Work::Row && cc::NnuePieStatus(WORKER_CORE) != cc::PieStatus::Ready) return false;
    const auto fixture = GetCase(job.caseId);
    if ((kernel && job.caseId > 6U) || !Import(fixture, kernel)) return false;
    if (rust && job.work != Work::Row &&
        bench_rust_prepare(fixture.fen, kernel ? fixture.quiet : "", job.tt) != 1U) return false;
    uint32_t expected = HASH_OFFSET;
    if (kernel) {
        const auto cp = SCORE[job.caseId-1U][job.work == Work::Update];
        for (uint32_t n = 0; n < job.limit; ++n) expected = Hash(expected, cp);
    } else if (job.work == Work::Row) {
        if (!RowControl()) return false;
        Reset(rowA);
        Reset(rowB);
    }
    const unsigned freeStart = heap_caps_get_free_size(CAPS);
    uint32_t checksum = 0, guard = 0;
    BenchResult result{};
    bool ok = true;
    StartClock();
    if (job.work == Work::Row) {
        checksum = RowRun(rust, job.limit, rowA);
    } else if (kernel) {
        if (rust) ok = bench_rust_kernel(job.work == Work::SearchForward ? 3U : static_cast<unsigned>(job.work),job.limit,&checksum) == 1U;
        else checksum = CppKernel(job.work, job.limit);
    } else if (rust) {
        ok = bench_rust_search(job.work == Work::Nodes ? job.limit : 0U,
            job.work == Work::Millis ? job.limit : 0U, job.work == Work::Depth ? job.limit : 12U, &result) == 1U;
    } else {
        ok = CppSearch(job, fixture.halfclock, result, guard);
    }
    const auto metrics = EndClock();
    if (kernel) ok = ok && checksum == expected;
    if (job.work == Work::Row) {
        const uint32_t matched = RowRun(!rust,job.limit,rowB);
        ok = ok && matched == checksum && std::memcmp(rowA.lanes,rowB.lanes,sizeof(rowA.lanes)) == 0;
    }
    if (search && ok) {
        result.move[sizeof(result.move)-1U] = '\0';
        auto child = root;
        mcumax_position_move move;
        ok = !std::strcmp(result.move,"0000") ? !mcumax_position_any_legal(&child) : Make(result.move,child,move);
        if (job.work == Work::Nodes) ok = ok && result.nodes <= job.limit;
    }
    Serial.printf("BENCH result ok=%u arm=%s case=%u name=%s work=%s limit=%u tt=%u clock=%u elapsed_us=%llu cycles=%llu checksum=%08x nodes=%u depth=%u score=%d move=%s guard=%d stack_sample=%u task_hwm=%u heap_before=%u heap_after=%u core=%u mhz=%u\n",
        unsigned(ok),Name(job.arm),job.caseId,fixture.name,Name(job.work),job.limit,job.tt,fixture.halfclock,
        static_cast<unsigned long long>(metrics.us),static_cast<unsigned long long>(metrics.cycles),
        checksum,result.nodes,result.depth,result.score,result.move[0] ? result.move : "-",rust ? -1 : int(guard),
        metrics.sampledStack,unsigned(uxTaskGetStackHighWaterMark(nullptr)),freeStart,
        unsigned(heap_caps_get_free_size(CAPS)),unsigned(xPortGetCoreID()),unsigned(getCpuFrequencyMhz()));
    return ok;
}
} // namespace bench
