#pragma once

#include "modules/litch_max_engine.hpp"
#include "virtual_litch_session.hpp"

namespace test_support {

// Journey clocks deliberately stand still inside synchronous engine polling.
// Bound only continuous Hint search work so these physical/state journeys can
// finish without advancing their clock behind the fixture's back. All moves,
// legal rules, candidate publication and CPU searches remain production code.
// These tests do not establish the 90-second duration or board responsiveness;
// separate deadline/async tests own that evidence.
class BoundedHintEngine final : public modules::IEngine {
public:
    explicit BoundedHintEngine(uint8_t classicDepth = 5U) : m_classicDepth(classicDepth) {}
    modules::LitchMaxEngine::PieceSide GetPieceSideAtSquare(uint8_t square) const {
        return m_engine.GetPieceSideAtSquare(square);
    }
    void Reset() override { m_engine.Reset(); }
    bool SetFen(const char* fen) override { return m_engine.SetFen(fen); }
    bool GetFen(char* fen, size_t size) const override { return m_engine.GetFen(fen, size); }
    bool ApplyUciMove(const char* move) override { return m_engine.ApplyUciMove(move); }
    modules::SideToMove GetSideToMove() const override { return m_engine.GetSideToMove(); }
    bool IsInCheck(modules::SideToMove side) const override { return m_engine.IsInCheck(side); }
    bool IsInCheckmate(modules::SideToMove side) const override { return m_engine.IsInCheckmate(side); }
    bool IsInStalemate(modules::SideToMove side) const override { return m_engine.IsInStalemate(side); }
    bool GetLegalDestinationsMask(uint8_t from, uint64_t& mask) override {
        return m_engine.GetLegalDestinationsMask(from, mask);
    }
    uint32_t LocalSearchStarts() const { return m_localSearchStarts; }
    // Explicit bridge scheduler seam: retain a real admitted search before its
    // synchronous Poll so a competing provider can finish deterministically.
    // Ordinary journeys leave this disabled; it supplies no timing evidence.
    void SetPollGate(bool enabled) { m_pollGate = enabled; }
    void SetCancelHook(void (*hook)(void*), void* context) {
        m_cancelHook = hook; m_cancelHookContext = context;
    }
    bool StartThink(const modules::ThinkConfig& config) override {
        ++m_localSearchStarts;
        auto bounded = Bounded(config, 1800000U);
        // Five plies for the existing journeys; the legality oracle examines
        // the first complete scored root through the same presentation path.
        if (bounded.continuousAnalysis && (bounded.maxDepth == 0U || bounded.maxDepth > m_classicDepth)) {
            bounded.maxDepth = m_classicDepth;
        }
        return m_engine.StartThink(bounded);
    }
    bool StartDuckThink(const char* fen, uint8_t duck, const modules::ThinkConfig& config) override {
        ++m_localSearchStarts;
        return m_engine.StartDuckThink(fen, duck, Bounded(config, 4096U));
    }
    void CancelThink() override {
        if (m_cancelHook != nullptr) m_cancelHook(m_cancelHookContext);
        m_engine.CancelThink();
        if (m_pollGate) {
            // The gated search never entered Poll concurrently. Drain the real
            // cancellation before physical moves can use its game lane.
            uint8_t progress = 0U;
            modules::UciMove move;
            (void)m_engine.PollThinkProgress(progress, move);
        }
    }
    modules::ThinkState PollThinkProgress(uint8_t& progress, modules::UciMove& move) override {
        if (m_pollGate) { progress = 0U; move.Clear(); return modules::ThinkState::Thinking; }
        return m_engine.PollThinkProgress(progress, move);
    }
    bool GetLastThinkStats(modules::ThinkStats& stats) const override { return m_engine.GetLastThinkStats(stats); }
    bool GetLastClassicThinkResult(modules::ClassicThinkResult& result) const override {
        return m_engine.GetLastClassicThinkResult(result);
    }
    bool GetLastDuckThinkResult(modules::DuckThinkResult& result) const override {
        return m_engine.GetLastDuckThinkResult(result);
    }
private:
    static modules::ThinkConfig Bounded(modules::ThinkConfig config, const uint32_t nodeLimit) {
        // A frozen journey clock cannot establish the real calculation minimum.
        // These fixtures cover physical/state behavior after a scored result.
        config.minimumCalculationMs = 0U;
        if (config.continuousAnalysis &&
            (config.maxNodes == 0U || config.maxNodes > nodeLimit)) {
            config.maxNodes = nodeLimit;
        }
        return config;
    }
    modules::LitchMaxEngine m_engine;
    uint8_t m_classicDepth;
    uint32_t m_localSearchStarts = 0U;
    bool m_pollGate = false;
    void (*m_cancelHook)(void*) = nullptr;
    void* m_cancelHookContext = nullptr;
};

// Own the injected engine longer than the production session without wrapping
// or duplicating the session API. Fixtures use the public session reference.
struct BoundedHintSession {
    explicit BoundedHintSession(const virtual_litch_config& config, const char* path = nullptr,
                                uint8_t classicDepth = 5U)
        : engine(classicDepth), session(config, engine, path) {}
    BoundedHintEngine engine;
    runtime::VirtualLitchSession session;
};

} // namespace test_support
