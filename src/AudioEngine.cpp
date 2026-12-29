#include "AudioEngine.hpp"

#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/loader/Log.hpp>
#include <Geode/loader/Mod.hpp>
#include <fmod.hpp>
#include <fmod_dsp_effects.h>
#include <fmod_errors.h>

#include <algorithm>
#include <cmath>

using namespace geode;
using namespace geode::prelude;

namespace rce {

namespace {

constexpr float kDeskBodyCenterHz = 225.0f;
constexpr float kDeskBodyBandwidthOct = 1.20f;   // Q ~ 1.15
constexpr float kAntiFatigueCenterHz = 3150.0f;
constexpr float kAntiFatigueBandwidthOct = 0.95f; // Q ~ 1.49

std::mt19937 makeAudioRng() {
    std::random_device rd;
    auto now = static_cast<uint64_t>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count()
    );
    std::seed_seq seq{
        rd(),
        rd(),
        static_cast<uint32_t>(now & 0xFFFFFFFFULL),
        static_cast<uint32_t>((now >> 32) & 0xFFFFFFFFULL)
    };
    return std::mt19937(seq);
}

int64_t steadyNowNs() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()
    ).count();
}

float lerpF(float a, float b, float t) noexcept {
    return a + (b - a) * std::clamp(t, 0.0f, 1.0f);
}

float dbToLinear(float db) noexcept {
    return std::pow(10.0f, db / 20.0f);
}

void logFmodIfError(char const* what, FMOD_RESULT res) {
    if (res != FMOD_OK) {
        log::warn("FMOD {} failed: {} ({})", what, FMOD_ErrorString(res), static_cast<int>(res));
    }
}

void releaseDsp(FMOD::DSP*& dsp) {
    if (dsp) {
        dsp->release();
        dsp = nullptr;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// CpsTracker (lock-free, zero heap allocation)
// ---------------------------------------------------------------------------

void CpsTracker::reset() noexcept {
    m_timestamps.fill(0);
    m_head = 0;
    m_count = 0;
}

float CpsTracker::recordAndGetCps(int64_t nowNs) noexcept {
    m_timestamps[m_head] = nowNs;
    m_head = (m_head + 1) % kCapacity;
    if (m_count < kCapacity) {
        ++m_count;
    }
    return currentCps(nowNs);
}

float CpsTracker::currentCps(int64_t nowNs) const noexcept {
    int64_t cutoff = nowNs - kWindowNs;
    size_t hits = 0;
    for (size_t i = 0; i < m_count; ++i) {
        if (m_timestamps[i] >= cutoff) {
            ++hits;
        }
    }
    return static_cast<float>(hits);
}

// ---------------------------------------------------------------------------
// Presets & Background Depth Macro
// ---------------------------------------------------------------------------

char const* AudioEngine::presetToString(RealismPreset preset) noexcept {
    switch (preset) {
        case RealismPreset::NaturalDesk:   return "Natural Desk (Background)";
        case RealismPreset::FarBackground: return "Far Background (Muffled Video)";
        case RealismPreset::CloseStudio:   return "Close Studio Mic";
        case RealismPreset::QuietNight:    return "Quiet Laptop / Night Room";
        case RealismPreset::Custom:        return "Custom";
    }
    return "Natural Desk (Background)";
}

RealismPreset AudioEngine::presetFromString(std::string_view name) noexcept {
    if (name == "Far Background (Muffled Video)") return RealismPreset::FarBackground;
    if (name == "Close Studio Mic")               return RealismPreset::CloseStudio;
    if (name == "Quiet Laptop / Night Room")      return RealismPreset::QuietNight;
    if (name == "Custom")                         return RealismPreset::Custom;
    return RealismPreset::NaturalDesk;
}

AcousticParams AudioEngine::makePresetDefaults(RealismPreset preset) noexcept {
    AcousticParams p;
    p.preset = preset;
    p.enabled = true;
    p.releasesEnabled = true;
    p.glueEnabled = true;
    p.cpsScalingEnabled = true;
    p.holdAwareRelease = true;
    p.dualPanSeparation = true;
    p.microTimingMs = 0.0f;
    p.debugAcousticLog = false;

    switch (preset) {
        case RealismPreset::NaturalDesk:
            p.masterVolume = 1.10f;
            p.backgroundDepth = 0.38f;
            p.lowpassHz = 5400.0f;
            p.highpassHz = 90.0f;
            p.deskBodyDb = 1.6f;
            p.midScoopDb = -2.4f;
            p.micWarmth = 0.25f;
            p.roomReverbMix = 0.14f;
            p.reverbDecaySec = 0.28f;
            p.glueAmount = 0.55f;
            p.stereoMicOffset = 0.04f;
            p.humanization = 0.65f;
            p.cpsScalingStrength = 0.65f;
            p.releaseVolumeRatio = 0.42f;
            p.tuckWithMusic = true;
            break;

        case RealismPreset::FarBackground:
            p.masterVolume = 0.95f;
            p.backgroundDepth = 0.78f;
            p.lowpassHz = 3900.0f;
            p.highpassHz = 100.0f;
            p.deskBodyDb = 1.2f;
            p.midScoopDb = -3.2f;
            p.micWarmth = 0.35f;
            p.roomReverbMix = 0.20f;
            p.reverbDecaySec = 0.38f;
            p.glueAmount = 0.72f;
            p.stereoMicOffset = 0.06f;
            p.humanization = 0.70f;
            p.cpsScalingStrength = 0.75f;
            p.releaseVolumeRatio = 0.62f;
            p.tuckWithMusic = true;
            break;

        case RealismPreset::CloseStudio:
            p.masterVolume = 1.15f;
            p.backgroundDepth = 0.10f;
            p.lowpassHz = 11000.0f;
            p.highpassHz = 78.0f;
            p.deskBodyDb = 1.0f;
            p.midScoopDb = -1.5f;
            p.micWarmth = 0.15f;
            p.roomReverbMix = 0.06f;
            p.reverbDecaySec = 0.19f;
            p.glueAmount = 0.35f;
            p.stereoMicOffset = 0.00f;
            p.humanization = 0.55f;
            p.cpsScalingStrength = 0.50f;
            p.releaseVolumeRatio = 0.85f;
            p.tuckWithMusic = false;
            break;

        case RealismPreset::QuietNight:
            p.masterVolume = 0.85f;
            p.backgroundDepth = 0.55f;
            p.lowpassHz = 4600.0f;
            p.highpassHz = 105.0f;
            p.deskBodyDb = 0.8f;
            p.midScoopDb = -3.5f;
            p.micWarmth = 0.20f;
            p.roomReverbMix = 0.12f;
            p.reverbDecaySec = 0.24f;
            p.glueAmount = 0.50f;
            p.stereoMicOffset = -0.03f;
            p.humanization = 0.60f;
            p.cpsScalingStrength = 0.70f;
            p.releaseVolumeRatio = 0.50f;
            p.tuckWithMusic = true;
            break;

        case RealismPreset::Custom:
            break;
    }
    return p;
}

void AudioEngine::applyPresetToModSettings(RealismPreset preset) {
    auto* mod = Mod::get();
    if (!mod) return;

    mod->setSettingValue<std::string>("realism-preset", presetToString(preset));
    if (preset == RealismPreset::Custom) {
        return;
    }

    AcousticParams p = makePresetDefaults(preset);
    mod->setSettingValue<double>("base-volume", static_cast<double>(p.masterVolume));
    mod->setSettingValue<double>("background-depth", static_cast<double>(p.backgroundDepth * 100.0f));
    mod->setSettingValue<double>("lowpass-hz", static_cast<double>(p.lowpassHz));
    mod->setSettingValue<double>("highpass-hz", static_cast<double>(p.highpassHz));
    mod->setSettingValue<double>("desk-body-db", static_cast<double>(p.deskBodyDb));
    mod->setSettingValue<double>("mid-scoop-db", static_cast<double>(p.midScoopDb));
    mod->setSettingValue<double>("mic-warmth", static_cast<double>(p.micWarmth * 100.0f));
    mod->setSettingValue<double>("room-reverb-mix", static_cast<double>(p.roomReverbMix * 100.0f));
    mod->setSettingValue<double>("reverb-decay-s", static_cast<double>(p.reverbDecaySec));
    mod->setSettingValue<bool>("glue-enabled", p.glueEnabled);
    mod->setSettingValue<double>("glue-amount", static_cast<double>(p.glueAmount * 100.0f));
    mod->setSettingValue<double>("stereo-mic-offset", static_cast<double>(p.stereoMicOffset));
    mod->setSettingValue<double>("humanization", static_cast<double>(p.humanization * 100.0f));
    mod->setSettingValue<bool>("cps-scaling-enabled", p.cpsScalingEnabled);
    mod->setSettingValue<double>("cps-scaling-strength", static_cast<double>(p.cpsScalingStrength * 100.0f));
    mod->setSettingValue<double>("release-volume-ratio", static_cast<double>(p.releaseVolumeRatio));
    mod->setSettingValue<bool>("hold-aware-release", p.holdAwareRelease);
    mod->setSettingValue<bool>("tuck-with-music", p.tuckWithMusic);
}

AudioEngine::EffectiveDsp AudioEngine::computeEffectiveDsp(AcousticParams const& p) noexcept {
    EffectiveDsp e;
    float const d = std::clamp(p.backgroundDepth, 0.0f, 1.0f);

    // Stage 1: Sub-rumble HPF + subtle wooden-desk body resonance.
    e.highpassHz = std::clamp(p.highpassHz, 20.0f, 220.0f);
    e.deskBodyDb = std::clamp(p.deskBodyDb, 0.0f, 4.0f);

    // Stage 2: Anti-fatigue spectral carving (2.5-4.0 kHz dip).
    e.midScoopDb = std::clamp(p.midScoopDb, -6.0f, 0.0f);

    // Stage 3: Behind-the-audio air absorption & off-axis roll-off.
    // At d=0%, exact manual lowpassHz is respected; increasing d pulls highs
    // smoothly downward toward 2.6 kHz so clicks fall behind the music.
    float farTargetLpf = std::min(p.lowpassHz, 2600.0f);
    e.lowpassHz = std::clamp(lerpF(p.lowpassHz, farTargetLpf, d * 0.72f), 1800.0f, 22000.0f);

    // Stage 4: Subtle mic preamp/ADC soft saturation (capped safely at 0.12).
    e.distortionLevel = std::clamp(p.micWarmth * 0.12f, 0.0f, 0.12f);

    // Stage 5: Small bedroom/desk acoustics.
    float effWetMix = std::clamp(p.roomReverbMix + 0.14f * d, 0.0f, 1.0f);
    // Perceptual mapping: 0% bypassed, 6% ~ -29 dB, 14% ~ -24 dB, 20% ~ -21 dB, 100% = -10 dB.
    e.reverbWetDb = lerpF(-38.0f, -10.0f, std::pow(effWetMix, 0.65f));
    e.reverbDecayMs = std::clamp((p.reverbDecaySec + 0.08f * d) * 1000.0f, 150.0f, 650.0f);
    e.reverbEarlyDelayMs = lerpF(6.0f, 18.0f, d);
    e.reverbHighCutHz = lerpF(3500.0f, 2200.0f, d);

    // Distance attenuation: pushes the click layer smoothly further back.
    float distDb = -5.5f * d;
    e.distanceGainLinear = dbToLinear(distDb);

    // Stage 7: Glue Compressor (clicks + releases + room fusion) & safety limiter.
    float effGlue = std::clamp(p.glueAmount + 0.25f * d, 0.0f, 1.0f);
    e.glueThresholdDb = lerpF(-10.0f, -22.0f, effGlue);
    e.glueRatio = lerpF(1.8f, 3.6f, effGlue);
    e.glueAttackMs = lerpF(16.0f, 8.0f, effGlue);
    e.glueReleaseMs = lerpF(130.0f, 70.0f, effGlue);
    e.glueMakeupDb = lerpF(0.0f, 2.4f, effGlue);
    e.limiterCeilingDb = -0.8f;

    return e;
}

// ---------------------------------------------------------------------------
// AudioEngine lifecycle
// ---------------------------------------------------------------------------

AudioEngine& AudioEngine::get() {
    static AudioEngine instance;
    return instance;
}

AudioEngine::AudioEngine()
    : m_rng(makeAudioRng()) {}

AudioEngine::~AudioEngine() {
    shutdown();
}

bool AudioEngine::init() {
    std::lock_guard<std::mutex> lock(m_mutex);

    auto* fmodEngine = FMODAudioEngine::sharedEngine();
    if (!fmodEngine || !fmodEngine->m_system) {
        log::warn("FMODAudioEngine system not ready yet; deferring init");
        return false;
    }

    if (m_initialized && m_system == fmodEngine->m_system) {
        return true;
    }

    if (m_initialized) {
        stopTrackedVoices();
        releaseDspChain();
        m_packManager.clear();
        if (m_clickBus) {
            m_clickBus->release();
            m_clickBus = nullptr;
        }
        m_initialized = false;
    }

    m_system = fmodEngine->m_system;
    FMOD_RESULT res = m_system->createChannelGroup("RealisticClickBus", &m_clickBus);
    if (res != FMOD_OK || !m_clickBus) {
        logFmodIfError("createChannelGroup(RealisticClickBus)", res);
        m_system = nullptr;
        return false;
    }

    // Route ONLY click & release voices into RealisticClickBus.
    // Never attach DSPs to or mutate GD's master/music/SFX channels.
    FMOD::ChannelGroup* masterGroup = nullptr;
    if (m_system->getMasterChannelGroup(&masterGroup) == FMOD_OK && masterGroup) {
        logFmodIfError("master->addGroup(RealisticClickBus)", masterGroup->addGroup(m_clickBus, true, nullptr));
    }

    initDspChain();
    m_initialized = true;

    m_packManager.ensureDirectories();
    m_packManager.reload(m_system);

    return true;
}

void AudioEngine::shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    stopTrackedVoices();
    if (m_clickBus) {
        m_clickBus->stop();
    }
    m_packManager.clear();
    releaseDspChain();
    if (m_clickBus) {
        m_clickBus->release();
        m_clickBus = nullptr;
    }
    m_system = nullptr;
    m_initialized = false;
}

bool AudioEngine::initDspChain() {
    if (!m_system || !m_clickBus) {
        return false;
    }

    // FMOD signal flow enters at TAIL and exits at HEAD.
    // Adding each DSP at FMOD_CHANNELCONTROL_DSP_HEAD in order builds:
    //   Voices -> [1a HPF] -> [1b DeskEQ] -> [2 MidScoop] -> [3 LPF]
    //          -> [4 Warmth] -> [5 RoomReverb] -> [7a GlueComp] -> [7b Limiter] -> Out
    auto attachDsp = [this](FMOD_DSP_TYPE type, char const* label, FMOD::DSP*& outDsp) {
        FMOD::DSP* dsp = nullptr;
        FMOD_RESULT r = m_system->createDSPByType(type, &dsp);
        if (r != FMOD_OK || !dsp) {
            logFmodIfError(label, r);
            return;
        }
        r = m_clickBus->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, dsp);
        if (r != FMOD_OK) {
            logFmodIfError("RealisticClickBus->addDSP", r);
            dsp->release();
            return;
        }
        outDsp = dsp;
    };

    attachDsp(FMOD_DSP_TYPE_HIGHPASS,   "create Highpass DSP",    m_highpassDsp);
    attachDsp(FMOD_DSP_TYPE_PARAMEQ,    "create Desk Body EQ DSP", m_deskEqDsp);
    attachDsp(FMOD_DSP_TYPE_PARAMEQ,    "create Mid Scoop EQ DSP", m_scoopEqDsp);
    attachDsp(FMOD_DSP_TYPE_LOWPASS,    "create Lowpass DSP",      m_lowpassDsp);
    attachDsp(FMOD_DSP_TYPE_DISTORTION, "create Mic Warmth DSP",   m_warmthDsp);
    attachDsp(FMOD_DSP_TYPE_SFXREVERB,  "create Bedroom Reverb",   m_reverbDsp);
    attachDsp(FMOD_DSP_TYPE_COMPRESSOR, "create Glue Compressor",  m_glueCompDsp);
    attachDsp(FMOD_DSP_TYPE_LIMITER,    "create Safety Limiter",   m_limiterDsp);

    return true;
}

void AudioEngine::releaseDspChain() {
    auto detachAndRelease = [this](FMOD::DSP*& dsp) {
        if (!dsp) return;
        if (m_clickBus) {
            m_clickBus->removeDSP(dsp);
        }
        releaseDsp(dsp);
    };

    detachAndRelease(m_limiterDsp);
    detachAndRelease(m_glueCompDsp);
    detachAndRelease(m_reverbDsp);
    detachAndRelease(m_warmthDsp);
    detachAndRelease(m_lowpassDsp);
    detachAndRelease(m_scoopEqDsp);
    detachAndRelease(m_deskEqDsp);
    detachAndRelease(m_highpassDsp);
}

void AudioEngine::stopTrackedVoices() {
    for (auto*& ch : m_voices) {
        if (ch) {
            bool playing = false;
            if (ch->isPlaying(&playing) == FMOD_OK && playing) {
                ch->stop();
            }
            ch = nullptr;
        }
    }
    m_voiceCursor = 0;
}

void AudioEngine::trackVoice(FMOD::Channel* channel) {
    if (!channel) return;
    FMOD::Channel*& slot = m_voices[m_voiceCursor];
    if (slot) {
        bool playing = false;
        if (slot->isPlaying(&playing) == FMOD_OK && playing) {
            // Smooth voice stealing when 24+ clicks overlap simultaneously.
            slot->setVolume(0.0f);
            slot->stop();
        }
    }
    slot = channel;
    m_voiceCursor = (m_voiceCursor + 1) % kMaxVoices;
}

void AudioEngine::syncParamsFromSettings() {
    auto* mod = Mod::get();
    if (!mod) return;

    std::string presetName = mod->getSettingValue<std::string>("realism-preset");
    RealismPreset preset = presetFromString(presetName);

    AcousticParams p;
    if (preset == RealismPreset::Custom) {
        p.preset = RealismPreset::Custom;
        p.masterVolume = std::clamp(static_cast<float>(mod->getSettingValue<double>("base-volume")), 0.0f, 2.0f);
        p.backgroundDepth = std::clamp(static_cast<float>(mod->getSettingValue<double>("background-depth")) * 0.01f, 0.0f, 1.0f);
        p.lowpassHz = std::clamp(static_cast<float>(mod->getSettingValue<double>("lowpass-hz")), 1800.0f, 22000.0f);
        p.highpassHz = std::clamp(static_cast<float>(mod->getSettingValue<double>("highpass-hz")), 20.0f, 220.0f);
        p.deskBodyDb = std::clamp(static_cast<float>(mod->getSettingValue<double>("desk-body-db")), 0.0f, 4.0f);
        p.midScoopDb = std::clamp(static_cast<float>(mod->getSettingValue<double>("mid-scoop-db")), -6.0f, 0.0f);
        p.micWarmth = std::clamp(static_cast<float>(mod->getSettingValue<double>("mic-warmth")) * 0.01f, 0.0f, 1.0f);
        p.roomReverbMix = std::clamp(static_cast<float>(mod->getSettingValue<double>("room-reverb-mix")) * 0.01f, 0.0f, 1.0f);
        p.reverbDecaySec = std::clamp(static_cast<float>(mod->getSettingValue<double>("reverb-decay-s")), 0.15f, 0.60f);
        p.glueEnabled = mod->getSettingValue<bool>("glue-enabled");
        p.glueAmount = std::clamp(static_cast<float>(mod->getSettingValue<double>("glue-amount")) * 0.01f, 0.0f, 1.0f);
        p.stereoMicOffset = std::clamp(static_cast<float>(mod->getSettingValue<double>("stereo-mic-offset")), -1.0f, 1.0f);
        p.humanization = std::clamp(static_cast<float>(mod->getSettingValue<double>("humanization")) * 0.01f, 0.0f, 1.0f);
        p.cpsScalingEnabled = mod->getSettingValue<bool>("cps-scaling-enabled");
        p.cpsScalingStrength = std::clamp(static_cast<float>(mod->getSettingValue<double>("cps-scaling-strength")) * 0.01f, 0.0f, 1.0f);
        p.releaseVolumeRatio = std::clamp(static_cast<float>(mod->getSettingValue<double>("release-volume-ratio")), 0.0f, 1.5f);
        p.holdAwareRelease = mod->getSettingValue<bool>("hold-aware-release");
        p.tuckWithMusic = mod->getSettingValue<bool>("tuck-with-music");
    } else {
        p = makePresetDefaults(preset);
    }

    // Always read live global overrides.
    p.enabled = mod->getSettingValue<bool>("enabled");
    p.releasesEnabled = mod->getSettingValue<bool>("releases-enabled");
    p.dualPanSeparation = mod->getSettingValue<bool>("dual-pan-separation");
    p.microTimingMs = std::clamp(static_cast<float>(mod->getSettingValue<double>("micro-timing-ms")), 0.0f, 3.0f);
    p.debugAcousticLog = mod->getSettingValue<bool>("debug-acoustic-log");

    // In preset mode, still respect user's master volume & background depth adjustments.
    if (preset != RealismPreset::Custom) {
        p.masterVolume = std::clamp(static_cast<float>(mod->getSettingValue<double>("base-volume")), 0.0f, 2.0f);
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_params = p;
        m_effectiveDsp = computeEffectiveDsp(p);
    }

    applyDspSettings();
}

void AudioEngine::applyDspSettings() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized) return;

    EffectiveDsp const& e = m_effectiveDsp;
    AcousticParams const& p = m_params;

    // Stage 1a: High-Pass Filter (removes sub-bass kick clashes).
    if (m_highpassDsp) {
        bool hpOn = e.highpassHz > 22.0f;
        m_highpassDsp->setBypass(!hpOn);
        if (hpOn) {
            m_highpassDsp->setParameterFloat(FMOD_DSP_HIGHPASS_CUTOFF, e.highpassHz);
            m_highpassDsp->setParameterFloat(FMOD_DSP_HIGHPASS_RESONANCE, 1.0f);
        }
    }

    // Stage 1b: Subtle Desk / Switch Housing Body Bump (~225 Hz).
    if (m_deskEqDsp) {
        bool bumpOn = e.deskBodyDb > 0.05f;
        m_deskEqDsp->setBypass(!bumpOn);
        if (bumpOn) {
            m_deskEqDsp->setParameterFloat(FMOD_DSP_PARAMEQ_CENTER, kDeskBodyCenterHz);
            m_deskEqDsp->setParameterFloat(FMOD_DSP_PARAMEQ_BANDWIDTH, kDeskBodyBandwidthOct);
            m_deskEqDsp->setParameterFloat(FMOD_DSP_PARAMEQ_GAIN, e.deskBodyDb);
        }
    }

    // Stage 2: Anti-Fatigue Spectral Scoop (~3150 Hz so music leads stay unobstructed).
    if (m_scoopEqDsp) {
        bool scoopOn = e.midScoopDb < -0.05f;
        m_scoopEqDsp->setBypass(!scoopOn);
        if (scoopOn) {
            m_scoopEqDsp->setParameterFloat(FMOD_DSP_PARAMEQ_CENTER, kAntiFatigueCenterHz);
            m_scoopEqDsp->setParameterFloat(FMOD_DSP_PARAMEQ_BANDWIDTH, kAntiFatigueBandwidthOct);
            m_scoopEqDsp->setParameterFloat(FMOD_DSP_PARAMEQ_GAIN, e.midScoopDb);
        }
    }

    // Stage 3: Behind-the-Audio Air Absorption Low-Pass (flat non-resonant roll-off).
    if (m_lowpassDsp) {
        bool lpOn = e.lowpassHz < 21900.0f;
        m_lowpassDsp->setBypass(!lpOn);
        if (lpOn) {
            m_lowpassDsp->setParameterFloat(FMOD_DSP_LOWPASS_CUTOFF, e.lowpassHz);
            m_lowpassDsp->setParameterFloat(FMOD_DSP_LOWPASS_RESONANCE, 1.0f);
        }
    }

    // Stage 4: Gentle Microphone Preamp / ADC Warmth.
    if (m_warmthDsp) {
        bool warmthOn = e.distortionLevel > 0.002f;
        m_warmthDsp->setBypass(!warmthOn);
        if (warmthOn) {
            m_warmthDsp->setParameterFloat(FMOD_DSP_DISTORTION_LEVEL, e.distortionLevel);
        }
    }

    // Stage 5: Small Treated Bedroom / Desk Early Reflections.
    if (m_reverbDsp) {
        bool revOn = (p.roomReverbMix > 0.005f || p.backgroundDepth > 0.05f);
        m_reverbDsp->setBypass(!revOn);
        if (revOn) {
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DECAYTIME, e.reverbDecayMs);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_EARLYDELAY, e.reverbEarlyDelayMs);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LATEDELAY, 14.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HFREFERENCE, 3600.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HFDECAYRATIO, 52.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DIFFUSION, 68.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DENSITY, 76.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LOWSHELFFREQUENCY, 260.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LOWSHELFGAIN, -4.5f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HIGHCUT, e.reverbHighCutHz);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_EARLYLATEMIX, 32.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_WETLEVEL, e.reverbWetDb);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DRYLEVEL, 0.0f);
        }
    }

    // Stage 7a: Glue Compressor (fuses clicks + releases + room reverb).
    if (m_glueCompDsp) {
        m_glueCompDsp->setBypass(!p.glueEnabled);
        if (p.glueEnabled) {
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_THRESHOLD, e.glueThresholdDb);
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_RATIO, e.glueRatio);
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_ATTACK, e.glueAttackMs);
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_RELEASE, e.glueReleaseMs);
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_GAINMAKEUP, e.glueMakeupDb);
            m_glueCompDsp->setParameterBool(FMOD_DSP_COMPRESSOR_LINKED, true);
        }
    }

    // Stage 7b: Safety Soft-Limiter (hard ceiling -0.8 dB).
    if (m_limiterDsp) {
        m_limiterDsp->setBypass(false);
        m_limiterDsp->setParameterFloat(FMOD_DSP_LIMITER_RELEASETIME, 35.0f);
        m_limiterDsp->setParameterFloat(FMOD_DSP_LIMITER_CEILING, e.limiterCeilingDb);
        m_limiterDsp->setParameterFloat(FMOD_DSP_LIMITER_MAXIMIZERGAIN, 0.0f);
        m_limiterDsp->setParameterFloat(FMOD_DSP_LIMITER_MODE, 1.0f); // Linked stereo
    }

    if (p.debugAcousticLog) {
        log::info(
            "[Acoustic] preset='{}' depth={:.0f}% | HP={:.0f}Hz desk={:+.1f}dB scoop={:+.1f}dB LP={:.0f}Hz warmth={:.3f} | rev={:.1f}dB/{:.0f}ms pre={:.1f}ms hiCut={:.0f}Hz | glue={} thr={:.1f}dB ratio={:.2f}:1 atk={:.0f}ms rel={:.0f}ms",
            presetToString(p.preset),
            p.backgroundDepth * 100.0f,
            e.highpassHz,
            e.deskBodyDb,
            e.midScoopDb,
            e.lowpassHz,
            e.distortionLevel,
            e.reverbWetDb,
            e.reverbDecayMs,
            e.reverbEarlyDelayMs,
            e.reverbHighCutHz,
            p.glueEnabled ? "ON" : "OFF",
            e.glueThresholdDb,
            e.glueRatio,
            e.glueAttackMs,
            e.glueReleaseMs
        );
    }
}

PackLoadStats AudioEngine::reloadPack() {
    if (!m_initialized) {
        init();
        return m_packManager.lastStats();
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    stopTrackedVoices();
    if (m_clickBus) {
        m_clickBus->stop();
    }
    return m_packManager.reload(m_system);
}

AcousticParams AudioEngine::params() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_params;
}

float AudioEngine::computeMusicTuckScale() const noexcept {
    if (!m_params.tuckWithMusic) {
        return 1.0f;
    }
    auto* fmodEngine = FMODAudioEngine::sharedEngine();
    if (!fmodEngine) {
        return 1.0f;
    }
    float musicVol = std::clamp(fmodEngine->m_musicVolume, 0.0f, 1.0f);
    // Non-invasive tracking: 100% -> 1.00x (0 dB), 50% -> 0.84x (-1.5 dB),
    // 20% -> 0.70x (-3.1 dB), 0% -> 0.45x (-6.9 dB).
    return lerpF(0.45f, 1.0f, std::sqrt(musicVol));
}

void AudioEngine::playSample(
    LoadedSample const& sample,
    bool isRelease,
    int playerIdx,
    bool isDualMode,
    float holdMs,
    float liveCps,
    bool applyPerformance
) {
    if (!m_system || !m_clickBus || !sample.sound) {
        return;
    }

    FMOD::Channel* channel = nullptr;
    FMOD_RESULT res = m_system->playSound(sample.sound, m_clickBus, true, &channel);
    if (res != FMOD_OK || !channel) {
        logFmodIfError("playSound", res);
        return;
    }

    float const h = std::clamp(m_params.humanization, 0.0f, 1.0f);

    // Base volume * background distance attenuation * non-invasive music tuck.
    float volume = m_params.masterVolume
        * m_effectiveDsp.distanceGainLinear
        * computeMusicTuckScale()
        * (isRelease ? m_params.releaseVolumeRatio : 1.0f);

    // Humanization: asymmetric micro-gain jitter (±0.8 dB to ±2.5 dB scaled by h).
    if (h > 0.005f) {
        float maxDb = lerpF(0.0f, 2.5f, h);
        std::uniform_real_distribution<float> dbDist(-maxDb, maxDb * 0.65f);
        volume *= dbToLinear(dbDist(m_rng));
    }

    // Humanization: micro-pitch jitter (±1.5% to ±3.5% scaled by h).
    float pitch = 1.0f;
    if (h > 0.005f) {
        float maxPitch = lerpF(0.0f, 0.035f, h);
        std::uniform_real_distribution<float> pitchDist(-maxPitch, maxPitch);
        pitch += pitchDist(m_rng);
    }

    // Hold-duration-aware release physics.
    if (applyPerformance && isRelease && m_params.holdAwareRelease) {
        if (holdMs < 45.0f) {
            // Ultra-short tap: softer, tighter release.
            volume *= 0.76f;
            pitch *= 1.015f;
        } else if (holdMs > 250.0f) {
            // Long hold: fuller switch rebound.
            volume *= 1.12f;
            pitch *= 0.990f;
        }
    }

    // CPS-aware dynamic scaling (8 -> 25+ CPS).
    if (applyPerformance && m_params.cpsScalingEnabled && m_params.cpsScalingStrength > 0.01f) {
        float cpsNorm = std::clamp((liveCps - 8.0f) / 17.0f, 0.0f, 1.0f);
        if (cpsNorm > 0.0f) {
            float s = m_params.cpsScalingStrength;
            // Smoothly pull clicks down by -0.5 dB to -3.5 dB during fast wave spam.
            float clickDropDb = -(0.5f + 3.0f * cpsNorm) * s;
            float releaseExtraDb = isRelease ? (-1.8f * cpsNorm * s) : 0.0f;
            volume *= dbToLinear(clickDropDb + releaseExtraDb);
            pitch *= (1.0f + 0.018f * cpsNorm * s);
        }
    }

    volume = std::clamp(volume, 0.0f, 2.5f);
    pitch = std::clamp(pitch, 0.80f, 1.25f);

    // Stage 6: Off-axis stereo mic offset + micro-pan drift + optional dual P1/P2 separation.
    float pan = m_params.stereoMicOffset;
    if (isDualMode && m_params.dualPanSeparation) {
        pan += (playerIdx == 0) ? -0.07f : 0.07f;
    }
    if (h > 0.005f) {
        float maxDrift = lerpF(0.0f, 0.06f, h);
        std::uniform_real_distribution<float> panDist(-maxDrift, maxDrift);
        pan += panDist(m_rng);
    }
    pan = std::clamp(pan, -1.0f, 1.0f);

    channel->setVolume(volume);
    channel->setPitch(pitch);
    channel->setPan(pan);

    // Optional micro-timing jitter (default 0 ms = zero live input lag).
    if (applyPerformance && m_params.microTimingMs > 0.01f) {
        int sampleRate = 48000;
        if (m_system->getSoftwareFormat(&sampleRate, nullptr, nullptr) != FMOD_OK || sampleRate <= 0) {
            sampleRate = 48000;
        }
        unsigned long long parentClock = 0;
        if (channel->getDSPClock(nullptr, &parentClock) == FMOD_OK && parentClock > 0) {
            std::uniform_real_distribution<float> delayDist(0.0f, m_params.microTimingMs);
            float delayMs = delayDist(m_rng);
            auto delaySamples = static_cast<unsigned long long>(
                (delayMs / 1000.0f) * static_cast<float>(sampleRate)
            );
            channel->setDelay(parentClock + delaySamples, 0, false);
        }
    }

    trackVoice(channel);
    channel->setPaused(false);

    if (m_params.debugAcousticLog) {
        log::debug(
            "[Click] {} p{} cps={:.1f} hold={:.0f}ms vol={:.2f} pitch={:.3f} pan={:+.2f}",
            isRelease ? "UP" : "DN",
            playerIdx + 1,
            liveCps,
            holdMs,
            volume,
            pitch,
            pan
        );
    }
}

void AudioEngine::onPress(int playerIdx, int buttonIdx, bool isDualMode) {
    if (playerIdx < 0 || playerIdx >= kMaxPlayers || buttonIdx < 0 || buttonIdx >= kMaxButtons) {
        return;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized || !m_params.enabled) {
        return;
    }
    if (m_buttonDown[playerIdx][buttonIdx]) {
        return;
    }

    int64_t nowNs = steadyNowNs();
    // 22 ms debounce prevents GD/input double-triggers on the same tap
    // while still allowing up to ~45 CPS genuine spam without dropping hits.
    constexpr int64_t kMinPressIntervalNs = 22'000'000LL;
    if (m_lastAcceptedPressNs > 0 && (nowNs - m_lastAcceptedPressNs) < kMinPressIntervalNs) {
        return;
    }

    m_lastAcceptedPressNs = nowNs;
    m_buttonDown[playerIdx][buttonIdx] = true;
    m_pressStartNs[playerIdx][buttonIdx] = nowNs;

    float liveCps = m_cpsTracker.recordAndGetCps(nowNs);
    LoadedSample const* sample = m_packManager.drawNextClick();
    if (!sample) {
        return;
    }

    playSample(*sample, false, playerIdx, isDualMode, 0.0f, liveCps, true);
}

void AudioEngine::onRelease(int playerIdx, int buttonIdx, bool isDualMode) {
    if (playerIdx < 0 || playerIdx >= kMaxPlayers || buttonIdx < 0 || buttonIdx >= kMaxButtons) {
        return;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_buttonDown[playerIdx][buttonIdx]) {
        return;
    }

    int64_t nowNs = steadyNowNs();
    float holdMs = static_cast<float>(nowNs - m_pressStartNs[playerIdx][buttonIdx]) / 1'000'000.0f;
    if (holdMs < 0.0f) holdMs = 0.0f;
    m_buttonDown[playerIdx][buttonIdx] = false;

    if (!m_initialized || !m_params.enabled || !m_params.releasesEnabled) {
        return;
    }

    float liveCps = m_cpsTracker.currentCps(nowNs);
    LoadedSample const* sample = m_packManager.drawNextRelease();
    if (!sample) {
        return;
    }

    playSample(*sample, true, playerIdx, isDualMode, holdMs, liveCps, true);
}

bool AudioEngine::playTestClick() {
    if (!m_initialized && !init()) {
        return false;
    }

    syncParamsFromSettings();

    std::lock_guard<std::mutex> lock(m_mutex);
    LoadedSample const* sample = m_packManager.drawNextClick();
    if (!sample) {
        return false;
    }

    playSample(*sample, false, 0, false, 0.0f, 1.0f, false);
    return true;
}

void AudioEngine::resetInputState() {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& btns : m_buttonDown) {
        btns.fill(false);
    }
    for (auto& ts : m_pressStartNs) {
        ts.fill(0);
    }
    m_cpsTracker.reset();
    m_lastAcceptedPressNs = 0;
}

} // namespace rce
