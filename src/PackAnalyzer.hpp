#pragma once

#include <cstddef>
#include <string>

namespace rce {

struct PackAnalysisReport {
    size_t clicksAnalyzed = 0;
    size_t releasesAnalyzed = 0;
    size_t failedOnLoad = 0;
    size_t skippedDuringAnalysis = 0;

    float globalPeak = 0.0f;
    float meanRms = 0.0f;
    float meanZcrHz = 0.0f;

    float appliedBaseVolume = 1.10f;
    float appliedHumanizationPct = 65.0f;
    float appliedLowpassHz = 5400.0f;
    float appliedHighpassHz = 90.0f;
    float appliedRoomMixPct = 14.0f;
    bool appliedGlueEnabled = true;

    std::string loudnessLabel;
    std::string brightnessLabel;
    std::string sizeLabel;

    std::string toAlertText() const;
};

class PackAnalyzer {
public:
    static PackAnalysisReport analyzeAndApply();
};

} // namespace rce
