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

    float appliedBaseVolume = 1.0f;
    float appliedPitchVariancePct = 5.0f;
    float appliedVolumeVariancePct = 16.0f;
    float appliedLowpassHz = 14200.0f;
    float appliedHighpassHz = 95.0f;
    float appliedMicRealismPct = 45.0f;
    bool appliedLimiterEnabled = true;

    std::string loudnessLabel;
    std::string brightnessLabel;
    std::string sizeLabel;

    std::string toAlertText() const;
};

class PackAnalyzer {
public:
    // Reads PCM directly from loaded FMOD::Sound handles (non-destructive:
    // never modifies source files), computes peak/RMS/ZCR brightness,
    // updates mod settings, and applies the tuned DSP chain immediately.
    static PackAnalysisReport analyzeAndApply();
};

} // namespace rce
