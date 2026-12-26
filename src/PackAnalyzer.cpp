#include "PackAnalyzer.hpp"
#include "AudioEngine.hpp"

#include <Geode/loader/Log.hpp>
#include <Geode/loader/Mod.hpp>
#include <fmod.hpp>
#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace geode;
using namespace geode::prelude;

namespace rce {

namespace {

constexpr unsigned int kMaxAnalyzeSeconds = 5;

struct SampleMetrics {
    bool valid = false;
    float peak = 0.0f;
    float rms = 0.0f;
    float zcrHz = 0.0f;
};

size_t bytesPerSampleForFormat(FMOD_SOUND_FORMAT fmt) {
    switch (fmt) {
        case FMOD_SOUND_FORMAT_PCM8:     return 1;
        case FMOD_SOUND_FORMAT_PCM16:    return 2;
        case FMOD_SOUND_FORMAT_PCM24:    return 3;
        case FMOD_SOUND_FORMAT_PCM32:    return 4;
        case FMOD_SOUND_FORMAT_PCMFLOAT: return 4;
        default:                         return 0;
    }
}

float decodeSampleNormalized(uint8_t const* ptr, FMOD_SOUND_FORMAT fmt) {
    switch (fmt) {
        case FMOD_SOUND_FORMAT_PCM8: {
            // FMOD PCM8 is unsigned 0..255 centered at 128.
            return (static_cast<float>(ptr[0]) - 128.0f) / 128.0f;
        }
        case FMOD_SOUND_FORMAT_PCM16: {
            int16_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return static_cast<float>(v) / 32768.0f;
        }
        case FMOD_SOUND_FORMAT_PCM24: {
            int32_t v = (static_cast<int32_t>(ptr[0])) |
                        (static_cast<int32_t>(ptr[1]) << 8) |
                        (static_cast<int32_t>(static_cast<int8_t>(ptr[2])) << 16);
            return static_cast<float>(v) / 8388608.0f;
        }
        case FMOD_SOUND_FORMAT_PCM32: {
            int32_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            return static_cast<float>(static_cast<double>(v) / 2147483648.0);
        }
        case FMOD_SOUND_FORMAT_PCMFLOAT: {
            float v = 0.0f;
            std::memcpy(&v, ptr, sizeof(v));
            if (!std::isfinite(v)) return 0.0f;
            return std::clamp(v, -4.0f, 4.0f);
        }
        default:
            return 0.0f;
    }
}

SampleMetrics analyzeSoundPcm(LoadedSample const& sample) {
    SampleMetrics out;
    if (!sample.sound) {
        return out;
    }

    FMOD_SOUND_TYPE soundType = FMOD_SOUND_TYPE_UNKNOWN;
    FMOD_SOUND_FORMAT fmt = FMOD_SOUND_FORMAT_NONE;
    int channels = 0;
    int bits = 0;
    if (sample.sound->getFormat(&soundType, &fmt, &channels, &bits) != FMOD_OK || channels <= 0) {
        return out;
    }

    size_t bps = bytesPerSampleForFormat(fmt);
    if (bps == 0) {
        return out;
    }

    unsigned int totalBytes = 0;
    if (sample.sound->getLength(&totalBytes, FMOD_TIMEUNIT_PCMBYTES) != FMOD_OK || totalBytes == 0) {
        return out;
    }

    float sampleRate = sample.defaultFreq > 1000.0f ? sample.defaultFreq : 48000.0f;
    size_t frameSize = bps * static_cast<size_t>(channels);
    if (frameSize == 0) {
        return out;
    }

    unsigned int maxBytes = static_cast<unsigned int>(
        std::min<uint64_t>(
            totalBytes,
            static_cast<uint64_t>(sampleRate) * frameSize * kMaxAnalyzeSeconds
        )
    );
    maxBytes = (maxBytes / static_cast<unsigned int>(frameSize)) * static_cast<unsigned int>(frameSize);
    if (maxBytes == 0) {
        return out;
    }

    void* ptr1 = nullptr;
    void* ptr2 = nullptr;
    unsigned int len1 = 0;
    unsigned int len2 = 0;
    if (sample.sound->lock(0, maxBytes, &ptr1, &ptr2, &len1, &len2) != FMOD_OK) {
        return out;
    }

    double sumSq = 0.0;
    float peak = 0.0f;
    size_t frameCount = 0;
    size_t zeroCrossings = 0;
    bool hasPrev = false;
    float prevMono = 0.0f;

    auto processChunk = [&](void* ptr, unsigned int byteLen) {
        if (!ptr || byteLen < frameSize) return;
        auto const* base = static_cast<uint8_t const*>(ptr);
        size_t numFrames = static_cast<size_t>(byteLen) / frameSize;
        for (size_t f = 0; f < numFrames; ++f) {
            uint8_t const* framePtr = base + f * frameSize;
            float monoSum = 0.0f;
            for (int ch = 0; ch < channels; ++ch) {
                float s = decodeSampleNormalized(framePtr + static_cast<size_t>(ch) * bps, fmt);
                float absS = std::fabs(s);
                if (absS > peak) peak = absS;
                monoSum += s;
            }
            float mono = monoSum / static_cast<float>(channels);
            sumSq += static_cast<double>(mono) * static_cast<double>(mono);
            if (hasPrev) {
                if ((prevMono >= 0.0f && mono < 0.0f) || (prevMono < 0.0f && mono >= 0.0f)) {
                    ++zeroCrossings;
                }
            }
            prevMono = mono;
            hasPrev = true;
            ++frameCount;
        }
    };

    processChunk(ptr1, len1);
    processChunk(ptr2, len2);

    sample.sound->unlock(ptr1, ptr2, len1, len2);

    if (frameCount == 0) {
        return out;
    }

    double durationSec = static_cast<double>(frameCount) / static_cast<double>(sampleRate);
    out.valid = true;
    out.peak = peak;
    out.rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(frameCount)));
    out.zcrHz = durationSec > 0.0001
        ? static_cast<float>(0.5 * static_cast<double>(zeroCrossings) / durationSec)
        : 0.0f;
    return out;
}

float roundToStep(float value, float step) {
    if (step <= 0.0f) return value;
    return std::round(value / step) * step;
}

} // namespace

std::string PackAnalysisReport::toAlertText() const {
    return fmt::format(
        "Files analyzed: {} clicks, {} releases\n"
        "Invalid / skipped: {} load errors, {} unreadable\n\n"
        "Measured: Peak {:.2f} | RMS {:.3f} | ZCR {:.0f} Hz\n"
        "Profile: {} / {} / {}\n\n"
        "Applied settings:\n"
        "- Base Volume: {:.2f}x (Limiter: {})\n"
        "- Pitch Var: +/-{:.1f}% | Volume Var: {:.0f}%\n"
        "- Lowpass: {:.0f} Hz | Highpass: {:.0f} Hz\n"
        "- Mic Realism: {:.0f}%",
        clicksAnalyzed,
        releasesAnalyzed,
        failedOnLoad,
        skippedDuringAnalysis,
        globalPeak,
        meanRms,
        meanZcrHz,
        loudnessLabel,
        brightnessLabel,
        sizeLabel,
        appliedBaseVolume,
        appliedLimiterEnabled ? "ON" : "OFF",
        appliedPitchVariancePct,
        appliedVolumeVariancePct,
        appliedLowpassHz,
        appliedHighpassHz,
        appliedMicRealismPct
    );
}

PackAnalysisReport PackAnalyzer::analyzeAndApply() {
    auto& engine = AudioEngine::get();
    if (!engine.isInitialized()) {
        engine.init();
    }

    auto const& pm = engine.packManager();
    auto const& stats = pm.lastStats();

    PackAnalysisReport report;
    report.failedOnLoad = stats.clicksFailed + stats.releasesFailed;

    double rmsSum = 0.0;
    double zcrSum = 0.0;
    size_t validTotal = 0;

    auto scanVector = [&](std::vector<LoadedSample> const& vec, size_t& outCount) {
        for (auto const& s : vec) {
            SampleMetrics m = analyzeSoundPcm(s);
            if (!m.valid) {
                ++report.skippedDuringAnalysis;
                continue;
            }
            ++outCount;
            ++validTotal;
            if (m.peak > report.globalPeak) {
                report.globalPeak = m.peak;
            }
            rmsSum += m.rms;
            zcrSum += m.zcrHz;
        }
    };

    scanVector(pm.clicks(), report.clicksAnalyzed);
    scanVector(pm.releases(), report.releasesAnalyzed);

    if (validTotal == 0) {
        report.loudnessLabel = "No audio";
        report.brightnessLabel = "No audio";
        report.sizeLabel = "Empty";
        return report;
    }

    report.meanRms = static_cast<float>(rmsSum / static_cast<double>(validTotal));
    report.meanZcrHz = static_cast<float>(zcrSum / static_cast<double>(validTotal));

    // 1. Loudness (Peak & RMS) -> baseVolume and limiter protection.
    if (report.globalPeak < 0.45f) {
        float targetGain = 0.78f / std::max(report.globalPeak, 0.25f);
        report.appliedBaseVolume = roundToStep(std::clamp(targetGain, 1.30f, 1.80f), 0.02f);
        report.appliedLimiterEnabled = true;
        report.loudnessLabel = "Quiet";
    } else if (report.globalPeak > 0.90f) {
        float t = std::clamp((report.globalPeak - 0.90f) / 0.10f, 0.0f, 1.0f);
        report.appliedBaseVolume = roundToStep(1.00f - 0.15f * t, 0.02f);
        report.appliedLimiterEnabled = true;
        report.loudnessLabel = "Loud";
    } else {
        float targetGain = 0.78f / std::max(report.globalPeak, 0.45f);
        report.appliedBaseVolume = roundToStep(std::clamp(targetGain, 0.95f, 1.15f), 0.02f);
        report.appliedLimiterEnabled = true;
        report.loudnessLabel = "Balanced";
    }

    // 2. Pack size -> anti-fatigue humanization variance.
    size_t clickCount = pm.clicks().size();
    if (clickCount < 15) {
        report.appliedPitchVariancePct = 7.0f;
        report.appliedVolumeVariancePct = 22.0f;
        report.sizeLabel = "Small (<15)";
    } else if (clickCount < 50) {
        report.appliedPitchVariancePct = 5.0f;
        report.appliedVolumeVariancePct = 17.0f;
        report.sizeLabel = "Medium";
    } else {
        report.appliedPitchVariancePct = 3.5f;
        report.appliedVolumeVariancePct = 14.0f;
        report.sizeLabel = "Large (50+)";
    }

    // 3. Brightness (Zero-Crossing Rate proxy) -> open, non-muddy filter tuning.
    if (report.meanZcrHz > 3200.0f) {
        float harshT = std::clamp((report.meanZcrHz - 3200.0f) / 2800.0f, 0.0f, 1.0f);
        report.appliedLowpassHz = roundToStep(11500.0f - 700.0f * harshT, 100.0f);
        report.appliedLowpassHz = std::max(10500.0f, report.appliedLowpassHz);
        report.appliedHighpassHz = 95.0f;
        report.appliedMicRealismPct = roundToStep(55.0f + 10.0f * harshT, 1.0f);
        report.brightnessLabel = "Bright/Sharp";
    } else if (report.meanZcrHz < 1400.0f) {
        float darkT = std::clamp((1400.0f - report.meanZcrHz) / 900.0f, 0.0f, 1.0f);
        report.appliedLowpassHz = roundToStep(15500.0f + 2200.0f * darkT, 100.0f);
        report.appliedHighpassHz = roundToStep(130.0f + 15.0f * darkT, 5.0f);
        report.appliedMicRealismPct = roundToStep(35.0f - 5.0f * darkT, 1.0f);
        report.brightnessLabel = "Dark/Soft";
    } else {
        report.appliedLowpassHz = 14200.0f;
        report.appliedHighpassHz = 95.0f;
        report.appliedMicRealismPct = 45.0f;
        report.brightnessLabel = "Natural";
    }

    if (auto* mod = Mod::get()) {
        mod->setSettingValue<double>("base-volume", static_cast<double>(report.appliedBaseVolume));
        mod->setSettingValue<bool>("limiter-enabled", report.appliedLimiterEnabled);
        mod->setSettingValue<double>("pitch-variance", static_cast<double>(report.appliedPitchVariancePct));
        mod->setSettingValue<double>("volume-variance", static_cast<double>(report.appliedVolumeVariancePct));
        mod->setSettingValue<double>("lowpass-hz", static_cast<double>(report.appliedLowpassHz));
        mod->setSettingValue<double>("highpass-hz", static_cast<double>(report.appliedHighpassHz));
        mod->setSettingValue<double>("mic-realism", static_cast<double>(report.appliedMicRealismPct));
    }

    engine.syncParamsFromSettings();

    log::info(
        "Auto-Tune Pack complete: {} clicks, {} releases, peak={:.3f}, rms={:.4f}, zcr={:.0f}Hz -> vol={:.2f}x, lp={:.0f}Hz, hp={:.0f}Hz",
        report.clicksAnalyzed,
        report.releasesAnalyzed,
        report.globalPeak,
        report.meanRms,
        report.meanZcrHz,
        report.appliedBaseVolume,
        report.appliedLowpassHz,
        report.appliedHighpassHz
    );

    return report;
}

} // namespace rce
