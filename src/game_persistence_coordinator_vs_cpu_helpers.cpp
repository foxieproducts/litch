#include "modules/game_persistence_coordinator_vs_cpu_internal.hpp"

#include "modules/chess_strings.hpp"
#include "modules/vs_cpu_difficulty.hpp"

namespace modules::game_persistence_vs_cpu_internal {

bool IsParsedMoveLegalInCurrentPosition(IEngine& engine,
                                        const uint8_t fromSquare,
                                        const uint8_t toSquare) {
    uint64_t destMask64 = 0;
    const bool ok = engine.GetLegalDestinationsMask(fromSquare, destMask64);
    return ok && (((destMask64 >> toSquare) & 1ULL) != 0ULL);
}

bool TryChooseClassicCpuMove(IEngine& engine, const UciMove& searched, litch_max::ParsedUciMove& outParsed,
                             UciMove& outUci, const bool playNoviceChoice) {
    UciMove analyzed = searched;
    outParsed = litch_max::ParsedUciMove{};
    outUci.Clear();
    litch_max::ParsedUciMove parsed;
    if (!litch_max::TryParseUciMove(analyzed.CStr(), parsed) ||
        !IsParsedMoveLegalInCurrentPosition(engine, parsed.fromSquare, parsed.toSquare)) {
        ThinkCandidate seed;
        if (!engine.GetImmediateThinkCandidate(seed) || !seed.IsAvailable() ||
            !litch_max::TryFormatUciMove(seed.fromSquare, seed.toSquare, seed.promotion, analyzed) ||
            !litch_max::TryParseUciMove(analyzed.CStr(), parsed) ||
            !IsParsedMoveLegalInCurrentPosition(engine, parsed.fromSquare, parsed.toSquare)) return false;
    } else if (CLASSIC_QUICK_LEVELS && playNoviceChoice) {
        ClassicThinkResult result;
        if (engine.GetLastClassicThinkResult(result) && result.candidateCount != 0U) {
            const auto& first = result.candidates[0];
            const auto& choice = result.noviceChoice;
            UciMove selected;
            if (first.fromSquare == parsed.fromSquare && first.toSquare == parsed.toSquare &&
                first.promotion == (parsed.hasPromotion ? parsed.promotionSuffixLower : '\0') &&
                litch_max::TryFormatUciMove(choice.fromSquare, choice.toSquare, choice.promotion, selected) &&
                IsParsedMoveLegalInCurrentPosition(engine, choice.fromSquare, choice.toSquare) &&
                litch_max::TryParseUciMove(selected.CStr(), parsed)) analyzed = selected;
        }
    }
    outParsed = parsed;
    outUci = analyzed;
    return true;
}

} // namespace modules::game_persistence_vs_cpu_internal
