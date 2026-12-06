#pragma once

#include "English/BuiltinLexicon.h"
#include "English/RankingData.h"

#include <cstddef>
#include <string>
#include <vector>

namespace tekito {

struct CorrectionCandidate {
    std::size_t distance;
    bool repeatedKey;
    bool transposition;
    bool missingCharacter;
    bool extraCharacter;
    bool qwertyNeighbor{false};
    LexiconEntry entry;
    std::wstring rawText;
    RankingSignals signals{};
    bool sourceBackedCorrection{false};
    bool weakExactRecovery{false};
    bool validWordConflict{false};
    // -log10 P(typed | candidate), in the unit of frequency
    // (TypoModel::ErrorCost).
    double errorCost{0.0};
};

class CandidateRanker final {
public:
    void RankCorrections(std::vector<CorrectionCandidate>& candidates,
                         std::size_t inputSize) const;
};

}  // namespace tekito
