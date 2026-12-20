#include "benchmark_worker.hpp"
#include <litch_max/chess_notation.hpp>
#include <iostream>

namespace {
const char* RootName(modules::ThinkRootKind root) {
    using modules::ThinkRootKind;
    switch (root) {
        case ThinkRootKind::Seed: return "Seed";
        case ThinkRootKind::ClassicPreliminary: return "ClassicPreliminary";
        case ThinkRootKind::ClassicFull: return "ClassicFull";
        default: return "unavailable";
    }
}

modules::UciMove Format(const modules::ThinkCandidate& p) {
    modules::UciMove move;
    if (p.IsAvailable()) litch_max::TryFormatUciMove(p.fromSquare, p.toSquare, p.promotion, move);
    return move;
}
}

int main() {
    using namespace modules;
    try {
        std::cout << "{\"cpu_policy\":\"" << CLASSIC_CPU_POLICY_ID << "\",\"search_policy\":\""
                  << CLASSIC_SEARCH_POLICY_ID << "\",\"evaluation_backend\":\"" << CLASSIC_EVALUATOR_NAME << "\"}\n";
        benchmark::Worker worker;
        unsigned id, level;
        uint32_t cap;
        while (std::cin >> id) {
            benchmark::Require(bool(std::cin >> level >> cap), "a case requires its level and node count");
            const auto observation = worker.Run(id, level, cap);
            const auto& d = observation.diagnostics;
            const auto& p = d.latestPublication;
            const auto* root = GetEngineBenchmarkCase(id);
            std::cout << "{\"case\":" << id << ",\"level\":" << level << ",\"cap\":" << cap
                      << ",\"name\":\"" << root->name << "\",\"fen\":\"" << root->fen << "\",\"clock\":" << root->reversibleHalfmoves
                      << ",\"final_compute_move\":\"" << observation.move.CStr()
                      << "\",\"latest_move\":\"" << Format(p).CStr()
                      << "\",\"completed_move\":\"" << Format(d.lastCompletedRoot).CStr()
                      << "\",\"score_valid\":" << (p.scoreValid ? "true" : "false")
                      << ",\"score\":" << p.score << ",\"depth\":" << unsigned(p.completedDepth)
                      << ",\"completed_depth\":" << unsigned(d.lastCompletedRoot.completedDepth)
                      << ",\"full_depth\":" << unsigned(d.fullDepth) << ",\"preliminary_depth\":" << unsigned(d.preliminaryDepth)
                      << ",\"final_nodes\":" << d.finalNodes << ",\"stack_limited_nodes\":" << d.finalStackLimitedNodes
                      << ",\"completed_root_nodes\":" << d.lastCompletedRoot.completedNodes
                      << ",\"root\":\"" << RootName(p.rootKind) << "\",\"perspective\":\""
                      << (p.scorePerspective == SideToMove::White ? "w" : "b")
                      << "\",\"host_ms\":" << d.finalAtMs - d.requestAtMs << "}\n";
        }
        benchmark::Require(std::cin.eof(), "invalid case/level/node input");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
