#include "bench_rust.h"
#include "classic_chess_fen.hpp"
#include "litch_max/classic_chess_search.hpp"
#include "modules/classic_search_config.hpp"
#include <algorithm>
#include <climits>
#include <csignal>
#include <cstring>
#include <ctime>
#include <iostream>
#include <sstream>
#include <string>
static volatile sig_atomic_t stopping = 0;
static uint64_t deadline = 0;
static void interrupt(int) { stopping = 1; }
static bool ShouldStop(void *) {
  return stopping ||
         (deadline &&
          clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000 >= deadline);
}
extern "C" uint32_t bench_should_stop() {
  return ShouldStop(nullptr) ? 1U : 0U;
}
extern "C" uint64_t bench_now_us() {
  return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000;
}
extern "C" void bench_cooperate() {}
int main() {
  namespace cc = litch_max::classic_chess;
  std::signal(SIGUSR1, interrupt);
  cc::SearchWorkspace ws;
  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream in(line);
    std::string arm, work, limit_s, tt_s, fen;
    if (!std::getline(in, arm, '\t') || !std::getline(in, work, '\t') ||
        !std::getline(in, limit_s, '\t') || !std::getline(in, tt_s, '\t') ||
        !std::getline(in, fen))
      return 2;
    auto limit = unsigned(std::stoul(limit_s)), tt = unsigned(std::stoul(tt_s));
    if (work != "nodes" && work != "ms")
      return 5;
    stopping = 0;
    deadline = 0;
    std::cout << "READY" << std::endl;
    if (arm == "rust") {
      BenchRustResult r{};
      auto ok = bench_rust_prepare(fen.c_str(), "", tt) &&
                bench_rust_search(work == "nodes" ? limit : 0,
                                  work == "ms" ? limit : 0, 12, &r);
      std::cout << ok << '\t' << r.move << '\t' << r.nodes << '\t' << r.depth
                << '\t' << r.score << '\t' << -1 << std::endl;
    } else {
      mcumax_struct parsed;
      mcumax_position root;
      if (!cc::internal::TryParseFen(fen.c_str(), parsed) ||
          !mcumax_position_import(&root, &parsed))
        return 3;
      std::istringstream fs(fen);
      std::string field;
      for (int i = 0; i < 4; i++)
        fs >> field;
      unsigned half = 0;
      fs >> half;
      if (work == "ms")
        deadline = bench_now_us() + 1000ULL * limit;
      cc::SearchConfig cfg;
      litch_max::ThinkCandidate seed{};
      const bool haveSeed =
          arm == "product" &&
          ws.FindImmediateCandidate(root, seed,
                                    modules::ClassicEvaluationConfig(half));
      if (arm == "product") {
        auto request = modules::MakeThinkConfigForVsCpuLevel(11, 0U);
        request.reversibleHalfmoves = half;
        cfg = modules::ResolveClassicSearchConfig(request);
      } else if (arm == "raw") {
        cfg.evaluationBackend = cc::EvaluationBackend::Nnue;
        cfg.algorithm = cc::SearchAlgorithm::Esp32RustChess;
        cfg.majorPieceConversion = true;
        cfg.reversibleHalfmoves = half;
        cfg.maxDepth = 12;
        cfg.maxNodes = UINT32_MAX;
      } else
        return 4;
      if (work == "nodes")
        cfg.maxNodes = limit;
      cfg.shouldStop = ShouldStop;
      auto r = ws.Run(root, cfg);
      deadline = 0;
      char move[6]{};
      if (r.available) {
        move[0] = 'a' + (r.move.from & 7);
        move[1] = '8' - (r.move.from >> 4);
        move[2] = 'a' + (r.move.to & 7);
        move[3] = '8' - (r.move.to >> 4);
        switch (r.move.promotion) {
        case MCUMAX_QUEEN:
          move[4] = 'q';
          break;
        case MCUMAX_ROOK:
          move[4] = 'r';
          break;
        case MCUMAX_BISHOP:
          move[4] = 'b';
          break;
        case MCUMAX_KNIGHT:
          move[4] = 'n';
          break;
        }
      }
      if (!r.available && haveSeed && seed.IsAvailable()) {
        move[0] = 'a' + seed.fromSquare % 8;
        move[1] = '8' - seed.fromSquare / 8;
        move[2] = 'a' + seed.toSquare % 8;
        move[3] = '8' - seed.toSquare / 8;
        move[4] = seed.promotion;
        r.score = seed.score;
      }
      std::cout << int(r.available || (haveSeed && seed.IsAvailable())) << '\t'
                << move << '\t' << r.nodes << '\t' << unsigned(r.completedDepth)
                << '\t' << r.score << '\t'
                << ((!r.available && haveSeed && seed.IsAvailable())
                        ? -2
                        : int(r.stackLimitedNodes))
                << std::endl;
    }
  }
}
