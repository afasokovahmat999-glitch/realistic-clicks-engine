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

float smoothstep01(float x) {
    float t = std::clamp(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float lerpF(float a, float b, float t) {
    return a + (b - a) * std::clamp(t, 0.0f, 1.0f);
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
        releaseDspChain();
        m_packManager.clear();
        if (m_channelGroup) {
            m_channelGroup->release();
            m_channelGroup = nullptr;
        }
        m_initialized = false;
    }

    m_system = fmodEngine->m_system;
    FMOD_RESULT res = m_system->createChannelGroup("RealisticClicksGroup", &m_channelGroup);
    if (res != FMOD_OK || !m_channelGroup) {
        logFmodIfError("createChannelGroup", res);
        m_system = nullptr;
        return false;
    }

    // Attach to master group directly so custom clicks stay audible and
    // consistent even when vanilla GD SFX volume is lowered or muted.
    m_masterGroup = nullptr;
    if (m_system->getMasterChannelGroup(&m_masterGroup) == FMOD_OK && m_masterGroup) {
        logFmodIfError("master->addGroup", m_masterGroup->addGroup(m_channelGroup, true, nullptr));
    }

    initDspChain();
    m_initialized = true;

    // Unlock not required for reading settings, but keep state consistent.
    m_packManager.ensureDirectories();
    m_packManager.reload(m_system);

    return true;
}

void AudioEngine::shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_channelGroup) {
        m_channelGroup->stop();
    }
    m_packManager.clear();
    releaseDspChain();
    if (m_channelGroup) {
        m_channelGroup->release();
        m_channelGroup = nullptr;
    }
    m_system = nullptr;
    m_initialized = false;
}

bool AudioEngine::initDspChain() {
    if (!m_system || !m_channelGroup) {
        return false;
    }

    // FMOD signal flow enters at TAIL and exits at HEAD.
    // Adding each unit at FMOD_CHANNELCONTROL_DSP_HEAD in sequence builds:
    //   Input -> Highpass -> Lowpass -> SFXReverb -> Compressor -> Limiter -> Output
    auto attachDsp = [this](FMOD_DSP_TYPE type, char const* label, FMOD::DSP*& outDsp) {
        FMOD::DSP* dsp = nullptr;
        FMOD_RESULT r = m_system->createDSPByType(type, &dsp);
        if (r != FMOD_OK || !dsp) {
            logFmodIfError(label, r);
            return;
        }
        r = m_channelGroup->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, dsp);
        if (r != FMOD_OK) {
            logFmodIfError("addDSP", r);
            dsp->release();
            return;
        }
        outDsp = dsp;
    };

    attachDsp(FMOD_DSP_TYPE_HIGHPASS, "create Highpass DSP", m_highpassDsp);
    attachDsp(FMOD_DSP_TYPE_LOWPASS, "create Lowpass DSP", m_lowpassDsp);
    attachDsp(FMOD_DSP_TYPE_SFXREVERB, "create SFXReverb DSP", m_reverbDsp);
    attachDsp(FMOD_DSP_TYPE_COMPRESSOR, "create Compressor DSP", m_compressorDsp);
    attachDsp(FMOD_DSP_TYPE_LIMITER, "create Limiter DSP", m_limiterDsp);

    // Shared master glue bus (music + clicks together):
    //   Master -> Glue Reverb -> Glue Compressor -> Glue Limiter -> Speakers
    if (m_masterGroup) {
        auto attachMasterDsp = [this](FMOD_DSP_TYPE type, char const* label, FMOD::DSP*& outDsp) {
            FMOD::DSP* dsp = nullptr;
            FMOD_RESULT r = m_system->createDSPByType(type, &dsp);
            if (r != FMOD_OK || !dsp) {
                logFmodIfError(label, r);
                return;
            }
            r = m_masterGroup->addDSP(FMOD_CHANNELCONTROL_DSP_HEAD, dsp);
            if (r != FMOD_OK) {
                logFmodIfError("master addDSP", r);
                dsp->release();
                return;
            }
            outDsp = dsp;
        };

        attachMasterDsp(FMOD_DSP_TYPE_SFXREVERB, "create Glue Reverb DSP", m_glueReverbDsp);
        attachMasterDsp(FMOD_DSP_TYPE_COMPRESSOR, "create Glue Compressor DSP", m_glueCompDsp);
        attachMasterDsp(FMOD_DSP_TYPE_LIMITER, "create Glue Limiter DSP", m_glueLimiterDsp);
    }

    return true;
}

void AudioEngine::releaseDspChain() {
    auto detachAndRelease = [this](FMOD::DSP*& dsp) {
        if (!dsp) return;
        if (m_channelGroup) {
            m_channelGroup->removeDSP(dsp);
        }
        releaseDsp(dsp);
    };

    detachAndRelease(m_limiterDsp);
    detachAndRelease(m_compressorDsp);
    detachAndRelease(m_reverbDsp);
    detachAndRelease(m_lowpassDsp);
    detachAndRelease(m_highpassDsp);

    auto detachMasterAndRelease = [this](FMOD::DSP*& dsp) {
        if (!dsp) return;
        if (m_masterGroup) {
            m_masterGroup->removeDSP(dsp);
        }
        releaseDsp(dsp);
    };

    detachMasterAndRelease(m_glueLimiterDsp);
    detachMasterAndRelease(m_glueCompDsp);
    detachMasterAndRelease(m_glueReverbDsp);
    m_masterGroup = nullptr;
}

void AudioEngine::syncParamsFromSettings() {
    auto* mod = Mod::get();
    if (!mod) {
        return;
    }

    EngineParams p;
    p.enabled = mod->getSettingValue<bool>("enabled");
    p.releasesEnabled = mod->getSettingValue<bool>("releases-enabled");
    p.baseVolume = std::clamp(static_cast<float>(mod->getSettingValue<double>("base-volume")), 0.0f, 2.0f);
    p.releaseVolumeRatio = std::clamp(static_cast<float>(mod->getSettingValue<double>("release-volume-ratio")), 0.2f, 1.2f);
    p.volumeVariance = std::clamp(static_cast<float>(mod->getSettingValue<double>("volume-variance")) * 0.01f, 0.0f, 0.40f);
    p.spamDynamics = mod->getSettingValue<bool>("spam-dynamics");
    p.spamVolumeDrop = std::clamp(static_cast<float>(mod->getSettingValue<double>("spam-volume-drop")) * 0.01f, 0.0f, 0.20f);
    p.spamPitchShift = std::clamp(static_cast<float>(mod->getSettingValue<double>("spam-pitch-shift")) * 0.01f, 0.0f, 0.05f);
    p.accentBoost = std::clamp(static_cast<float>(mod->getSettingValue<double>("accent-boost")) * 0.01f, 0.0f, 0.15f);
    p.pitchVariance = std::clamp(static_cast<float>(mod->getSettingValue<double>("pitch-variance")) * 0.01f, 0.0f, 0.12f);
    p.microTimingMs = std::clamp(static_cast<float>(mod->getSettingValue<double>("micro-timing-ms")), 0.0f, 4.0f);
    p.microPan = std::clamp(static_cast<float>(mod->getSettingValue<double>("micro-pan")), 0.0f, 0.08f);
    p.micRealism = std::clamp(static_cast<float>(mod->getSettingValue<double>("mic-realism")) * 0.01f, 0.0f, 1.0f);
    p.highpassHz = std::clamp(static_cast<float>(mod->getSettingValue<double>("highpass-hz")), 20.0f, 220.0f);
    p.lowpassHz = std::clamp(static_cast<float>(mod->getSettingValue<double>("lowpass-hz")), 8000.0f, 22000.0f);
    p.reverbDecayMs = std::clamp(static_cast<float>(mod->getSettingValue<double>("reverb-decay-ms")), 100.0f, 600.0f);
    p.limiterEnabled = mod->getSettingValue<bool>("limiter-enabled");
    p.glueEnabled = mod->getSettingValue<bool>("glue-enabled");
    p.glueAmount = std::clamp(static_cast<float>(mod->getSettingValue<double>("glue-amount")) * 0.01f, 0.0f, 1.0f);

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_params = p;
    }

    applyDspSettings();
}

void AudioEngine::applyDspSettings() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized) {
        return;
    }

    float const amt = m_params.micRealism;
    bool const micActive = amt > 0.01f;

    // 1. Highpass: clears sub-bass rumble cleanly without thinning click body.
    if (m_highpassDsp) {
        m_highpassDsp->setBypass(!micActive);
        if (micActive) {
            float hpCutoff = lerpF(20.0f, m_params.highpassHz, amt);
            m_highpassDsp->setParameterFloat(FMOD_DSP_HIGHPASS_CUTOFF, std::clamp(hpCutoff, 10.0f, 22000.0f));
            m_highpassDsp->setParameterFloat(FMOD_DSP_HIGHPASS_RESONANCE, 1.0f);
        }
    }

    // 2. Lowpass: open, gentle grit smoothing — keeps full crisp transient.
    if (m_lowpassDsp) {
        bool useLp = micActive && m_params.lowpassHz < 21950.0f;
        m_lowpassDsp->setBypass(!useLp);
        if (useLp) {
            float lpCutoff = lerpF(22000.0f, m_params.lowpassHz, amt);
            m_lowpassDsp->setParameterFloat(FMOD_DSP_LOWPASS_CUTOFF, std::clamp(lpCutoff, 8000.0f, 22000.0f));
            m_lowpassDsp->setParameterFloat(FMOD_DSP_LOWPASS_RESONANCE, 1.0f);
        }
    }

    // 3. SFXReverb: short natural desk/room reflection, dry signal stays at 0 dB.
    if (m_reverbDsp) {
        m_reverbDsp->setBypass(!micActive);
        if (micActive) {
            float decayMs = std::clamp(m_params.reverbDecayMs, 100.0f, 600.0f);
            // Maps 0.01..1.0 cleanly toward -30..-16 dB (default 70% lands near -20 dB).
            float wetDb = lerpF(-30.0f, -16.0f, amt);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DECAYTIME, decayMs);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_EARLYDELAY, 10.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LATEDELAY, 16.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HFREFERENCE, 4500.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HFDECAYRATIO, 60.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DIFFUSION, 72.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DENSITY, 78.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LOWSHELFFREQUENCY, 250.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LOWSHELFGAIN, -3.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HIGHCUT, 7500.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_EARLYLATEMIX, 38.0f);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_WETLEVEL, wetDb);
            m_reverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DRYLEVEL, 0.0f);
        }
    }

    // 4. Gentle transient-preserving compressor glue when realism or boost is active.
    if (m_compressorDsp) {
        bool compActive = micActive || m_params.baseVolume > 1.05f;
        m_compressorDsp->setBypass(!compActive);
        if (compActive) {
            float ratio = lerpF(1.6f, 3.2f, amt);
            float threshold = lerpF(-4.0f, -10.0f, amt);
            m_compressorDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_THRESHOLD, threshold);
            m_compressorDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_RATIO, ratio);
            m_compressorDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_ATTACK, 8.0f);
            m_compressorDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_RELEASE, 55.0f);
            m_compressorDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_GAINMAKEUP, 0.0f);
            m_compressorDsp->setParameterBool(FMOD_DSP_COMPRESSOR_LINKED, true);
        }
    }

    // 5. Peak limiter: prevents digital clipping during >100% boost or fast spam overlap.
    if (m_limiterDsp) {
        m_limiterDsp->setBypass(!m_params.limiterEnabled);
        if (m_params.limiterEnabled) {
            m_limiterDsp->setParameterFloat(FMOD_DSP_LIMITER_RELEASETIME, 25.0f);
            m_limiterDsp->setParameterFloat(FMOD_DSP_LIMITER_CEILING, -0.3f);
            m_limiterDsp->setParameterFloat(FMOD_DSP_LIMITER_MAXIMIZERGAIN, 0.0f);
            m_limiterDsp->setParameterFloat(FMOD_DSP_LIMITER_MODE, 1.0f); // Linked stereo channels
        }
    }

    // 6. Shared Master Glue Bus (music + clicks together = one mic recording feel).
    bool const glueActive = m_params.glueEnabled && m_params.glueAmount > 0.01f;
    float const g = m_params.glueAmount;
    if (m_glueReverbDsp) {
        m_glueReverbDsp->setBypass(!glueActive);
        if (glueActive) {
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DECAYTIME, lerpF(180.0f, 320.0f, g));
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_EARLYDELAY, 9.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LATEDELAY, 14.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HFREFERENCE, 4200.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HFDECAYRATIO, 58.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DIFFUSION, 72.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DENSITY, 78.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LOWSHELFFREQUENCY, 260.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_LOWSHELFGAIN, -4.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_HIGHCUT, 7200.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_EARLYLATEMIX, 32.0f);
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_WETLEVEL, lerpF(-36.0f, -22.0f, g));
            m_glueReverbDsp->setParameterFloat(FMOD_DSP_SFXREVERB_DRYLEVEL, 0.0f);
        }
    }
    if (m_glueCompDsp) {
        m_glueCompDsp->setBypass(!glueActive);
        if (glueActive) {
            // Subtle AGC glue: clicks gently kiss the music down ~1-2 dB like a phone mic.
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_THRESHOLD, lerpF(-10.0f, -18.0f, g));
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_RATIO, lerpF(1.6f, 3.6f, g));
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_ATTACK, 6.0f);
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_RELEASE, 90.0f);
            m_glueCompDsp->setParameterFloat(FMOD_DSP_COMPRESSOR_GAINMAKEUP, lerpF(0.0f, 1.5f, g));
            m_glueCompDsp->setParameterBool(FMOD_DSP_COMPRESSOR_LINKED, true);
        }
    }
    if (m_glueLimiterDsp) {
        m_glueLimiterDsp->setBypass(!glueActive);
        if (glueActive) {
            m_glueLimiterDsp->setParameterFloat(FMOD_DSP_LIMITER_RELEASETIME, 35.0f);
            m_glueLimiterDsp->setParameterFloat(FMOD_DSP_LIMITER_CEILING, -0.3f);
            m_glueLimiterDsp->setParameterFloat(FMOD_DSP_LIMITER_MAXIMIZERGAIN, 0.0f);
            m_glueLimiterDsp->setParameterFloat(FMOD_DSP_LIMITER_MODE, 1.0f);
        }
    }
}

PackLoadStats AudioEngine::reloadPack() {
    if (!m_initialized) {
        init();
        return m_packManager.lastStats();
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_channelGroup) {
        // Stop active overlapping voices right before releasing Sound objects.
        m_channelGroup->stop();
    }
    return m_packManager.reload(m_system);
}

EngineParams AudioEngine::params() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_params;
}

float AudioEngine::sampleAsymmetricVolumeFactor(float variance) {
    if (variance <= 0.0001f) {
        return 1.0f;
    }

    // Asymmetric effort distribution:
    //   75% firm hits clustered near the top (e.g. 85-100% at max variance)
    //   25% slightly softer secondary hits filling the lower tail.
    std::uniform_real_distribution<float> dist01(0.0f, 1.0f);
    float u = dist01(m_rng);
    float r = dist01(m_rng);

    float strongFloor = 1.0f - (0.375f * variance);
    float softFloor = 1.0f - variance;

    if (u < 0.75f) {
        return lerpF(strongFloor, 1.0f, r);
    }
    return lerpF(softFloor, strongFloor, r);
}

float AudioEngine::measureAndUpdateDtMs(bool isRelease) {
    auto now = std::chrono::steady_clock::now();
    float dtMs = 1000.0f;

    if (isRelease) {
        if (m_hasReleaseTime) {
            dtMs = std::chrono::duration<float, std::milli>(now - m_lastReleaseTime).count();
        }
        m_lastReleaseTime = now;
        m_hasReleaseTime = true;
    } else {
        if (m_hasPressTime) {
            dtMs = std::chrono::duration<float, std::milli>(now - m_lastPressTime).count();
        }
        m_lastPressTime = now;
        m_hasPressTime = true;
    }

    return std::max(0.0f, dtMs);
}

void AudioEngine::playSample(
    LoadedSample const& sample,
    bool isRelease,
    float dtMs,
    bool applyDynamics
) {
    if (!m_system || !m_channelGroup || !sample.sound) {
        return;
    }

    FMOD::Channel* channel = nullptr;
    // Start paused so gain, pitch, pan, and micro-delay apply cleanly before frame 0.
    FMOD_RESULT res = m_system->playSound(sample.sound, m_channelGroup, true, &channel);
    if (res != FMOD_OK || !channel) {
        logFmodIfError("playSound", res);
        return;
    }

    float volume = m_params.baseVolume * (isRelease ? m_params.releaseVolumeRatio : 1.0f);
    volume *= sampleAsymmetricVolumeFactor(m_params.volumeVariance);

    float pitch = 1.0f;
    if (m_params.pitchVariance > 0.0001f) {
        std::uniform_real_distribution<float> pitchDist(
            -m_params.pitchVariance, m_params.pitchVariance
        );
        pitch += pitchDist(m_rng);
    }

    if (applyDynamics && m_params.spamDynamics) {
        if (dtMs < 85.0f) {
            float fatigue = smoothstep01((85.0f - dtMs) / 45.0f);
            volume *= (1.0f - m_params.spamVolumeDrop * fatigue);
            pitch *= (1.0f + m_params.spamPitchShift * fatigue);
        } else if (!isRelease && dtMs > 280.0f) {
            volume *= (1.0f + m_params.accentBoost);
        }
    }

    volume = std::clamp(volume, 0.0f, 2.5f);
    pitch = std::clamp(pitch, 0.75f, 1.35f);

    channel->setVolume(volume);
    channel->setPitch(pitch);

    if (m_params.microPan > 0.0001f) {
        std::uniform_real_distribution<float> panDist(-m_params.microPan, m_params.microPan);
        channel->setPan(std::clamp(panDist(m_rng), -0.08f, 0.08f));
    } else {
        channel->setPan(0.0f);
    }

    // Optional start jitter only: dspclock_end = 0 and stopchannels = false
    // guarantees the entire sample and natural tail always play uncut.
    if (m_params.microTimingMs > 0.01f) {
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

    channel->setPaused(false);
}

void AudioEngine::onPress(int playerIdx, int buttonIdx) {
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
    m_buttonDown[playerIdx][buttonIdx] = true;

    LoadedSample const* sample = m_packManager.drawNextClick();
    if (!sample) {
        return;
    }

    float dtMs = measureAndUpdateDtMs(false);
    playSample(*sample, false, dtMs, true);
}

void AudioEngine::onRelease(int playerIdx, int buttonIdx) {
    if (playerIdx < 0 || playerIdx >= kMaxPlayers || buttonIdx < 0 || buttonIdx >= kMaxButtons) {
        return;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_buttonDown[playerIdx][buttonIdx]) {
        return;
    }
    m_buttonDown[playerIdx][buttonIdx] = false;

    if (!m_initialized || !m_params.enabled || !m_params.releasesEnabled) {
        return;
    }

    LoadedSample const* sample = m_packManager.drawNextRelease();
    if (!sample) {
        return;
    }

    float dtMs = measureAndUpdateDtMs(true);
    playSample(*sample, true, dtMs, true);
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

    playSample(*sample, false, 1000.0f, false);
    return true;
}

void AudioEngine::resetInputState() {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& playerBtns : m_buttonDown) {
        playerBtns.fill(false);
    }
}

} // namespace rce
