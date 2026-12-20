use chess_core::{parse_uci, Position};
use chess_engine::{Engine, IterationInfo, SearchHooks, SearchLimits, SearchTables, TtEntry};
use std::io::{self, BufRead};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{mpsc, Arc};
use std::time::Instant;

struct Hooks {
    started: Instant,
    stop: Arc<AtomicBool>,
}
impl SearchHooks for Hooks {
    fn now_ms(&self) -> u64 {
        self.started.elapsed().as_millis() as u64
    }
    fn check_interval(&self) -> u64 { 128 }
    fn should_stop(&self) -> bool { self.stop.load(Ordering::Relaxed) }
    fn on_iteration(&mut self, info: &IterationInfo) {
        println!("info depth {} nodes {} score cp {} time {}", info.depth, info.nodes, info.score, info.elapsed_ms);
    }
}

fn parse_position(words: &[&str]) -> Option<(Position, Vec<u64>)> {
    let moves_at = words.iter().position(|&w| w == "moves").unwrap_or(words.len());
    let mut pos = match *words.first()? {
        "startpos" => Position::start(),
        "fen" => Position::from_fen(&words[1..moves_at].join(" ")).ok()?,
        _ => return None,
    };
    let mut history = Vec::new();
    for text in words.iter().skip(moves_at + 1) {
        let mv = parse_uci(&pos, text)?;
        history.push(pos.hash());
        pos = pos.make_move(mv);
    }
    Some((pos, history))
}

fn parse_go(args: &[&str], pos: &Position) -> SearchLimits {
    let value = |key: &str| args.iter().position(|&a| a == key)
        .and_then(|i| args.get(i + 1)).and_then(|v| v.parse::<u64>().ok());
    if let Some(nodes) = value("nodes") {
        let mut limits = SearchLimits::depth(90);
        limits.max_nodes = Some(nodes);
        return limits;
    }
    if let Some(depth) = value("depth") { return SearchLimits::depth(depth.min(90) as u8); }
    if let Some(ms) = value("movetime") { return SearchLimits::move_time(ms); }
    let (time, inc) = match pos.side_to_move() {
        chess_core::Color::White => (value("wtime"), value("winc")),
        chess_core::Color::Black => (value("btime"), value("binc")),
    };
    match time {
        Some(t) => SearchLimits::move_time((t / 30 + inc.unwrap_or(0) / 2).max(10)),
        None => SearchLimits::depth(90),
    }
}

fn main() {
    let entries: usize = std::env::args().nth(1).unwrap_or("1365".into()).parse().expect("TT entries");
    assert!(entries == 1365 || entries == 426 || entries == 320);
    let stop = Arc::new(AtomicBool::new(false));
    let (tx, rx) = mpsc::channel::<String>();
    let input_stop = stop.clone();
    std::thread::spawn(move || {
        for line in io::stdin().lock().lines().map_while(Result::ok) {
            let command = line.split_whitespace().next().unwrap_or("");
            if command == "go" { input_stop.store(false, Ordering::Relaxed); }
            if command == "stop" || command == "quit" { input_stop.store(true, Ordering::Relaxed); }
            if command != "stop" && tx.send(line).is_err() { break; }
        }
        // EOF or an input error must also cancel an active search before the
        // command channel closes. Otherwise recv() cannot observe disconnection.
        input_stop.store(true, Ordering::Relaxed);
    });
    let mut tables = Box::new(SearchTables::new());
    let mut tt = vec![TtEntry::EMPTY; entries];
    let mut engine = Engine::new(&mut tables, &mut tt);
    let mut position = Position::start();
    let mut history = Vec::new();
    while let Ok(line) = rx.recv() {
        let mut words = line.split_whitespace();
        match words.next() {
            Some("uci") => {
                println!("id name Pinned upstream ESP32 Chess native");
                println!("id author Jan Blaha");
                println!("uciok");
            }
            Some("isready") => println!("readyok"),
            Some("ucinewgame") => engine.new_game(),
            Some("position") => {
                if let Some((pos, hist)) = parse_position(&words.collect::<Vec<_>>()) {
                    position = pos;
                    history = hist;
                }
            }
            Some("go") => {
                let limits = parse_go(&words.collect::<Vec<_>>(), &position);
                let mut hooks = Hooks { started: Instant::now(), stop: stop.clone() };
                let result = engine.search(&position, &history, &limits, &mut hooks);
                println!("info depth {} nodes {} score cp {} time {}", result.depth, result.nodes, result.score, result.elapsed_ms);
                println!("bestmove {}", result.best_move);
            }
            Some("quit") => break,
            _ => {}
        }
    }
}
