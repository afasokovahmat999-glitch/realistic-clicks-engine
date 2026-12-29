#pragma once

#include "PackManager.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <random>

namespace FMOD {
    class System;
    class ChannelGroup;
    class DSP;
}

namespace rce {

struct EngineParams {
    bool enabled = true;
    bool releasesEnabled = true;
    float baseVolume = 1.2f;          // 0.0 - 2.0 (boost supported)
    float releaseVolumeRatio = 0.78f; // 0.2 - 1.2
    float volumeVariance = 0.16f;     // 0.0 - 0.40 (fractional)
    bool spamDynamics = true;
    float spamVolumeDrop = 0.10f;     // 0.0 - 0.20 (fractional)
    float spamPitchShift = 0.02f;     // 0.0 - 0.05 (fractional)
    float accentBoost = 0.06f;        // 0.0 - 0.15 (fractional)
    float pitchVariance = 0.05f;      // 0.0 - 0.12 (fractional)
    float microTimingMs = 1.5f;       // 0.0 - 4.0 ms
    float microPan = 0.02f;           // 0.0 - 0.08
    float micRealism = 0.70f;         // 0.0 - 1.0 (fractional)
    float highpassHz = 85.0f;         // 20 - 220 Hz
    float lowpassHz = 10800.0f;       // 8000 - 22000 Hz
    float reverbDecayMs = 340.0f;     // 100 - 600 ms
    bool limiterEnabled = true;
    bool glueEnabled = true;
    float glueAmount = 0.65f;         // 0.0 - 1.0 (shared music + clicks bus)
};

class AudioEngine {
public:
    static AudioEngine& get();

    // Initializes FMOD channel group, external-mic DSP chain, and preloads pack.
    // Safe to call repeatedly if FMODAudioEngine initializes lazily.
    bool init();
    void shutdown();

    // Reads latest settings from Geode Mod settings storage and updates DSP.
    void syncParamsFromSettings();
    void applyDspSettings();

    // Reloads clicks/ and releases/ without restarting the game.
    PackLoadStats reloadPack();

    // Zero-truncation playback hooks invoked on verified PlayLayer button edges.
    void onPress(int playerIdx, int buttonIdx);
    void onRelease(int playerIdx, int buttonIdx);

    // Plays a random click sample directly using current humanization & DSP.
    bool playTestClick();

    // Input state tracking to avoid stuck/duplicate/phantom releases.
    void resetInputState();
    void setInPauseMenu(bool inPause) noexcept { m_inPauseMenu.store(inPause, std::memory_order_relaxed); }
    bool isInPauseMenu() const noexcept { return m_inPauseMenu.load(std::memory_order_relaxed); }

    void setInResetOrDestroy(bool active) noexcept {
        m_inResetOrDestroy.store(active, std::memory_order_relaxed);
    }
    bool isInResetOrDestroy() const noexcept {
        return m_inResetOrDestroy.load(std::memory_order_relaxed);
    }

    PackManager& packManager() noexcept { return m_packManager; }
    PackManager const& packManager() const noexcept { return m_packManager; }
    EngineParams params() const;
    bool isInitialized() const noexcept { return m_initialized; }

private:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(AudioEngine const&) = delete;
    AudioEngine& operator=(AudioEngine const&) = delete;

    bool initDspChain();
    void releaseDspChain();
    void playSample(LoadedSample const& sample, bool isRelease, float dtMs, bool applyDynamics);
    float sampleAsymmetricVolumeFactor(float variance);
    float measureAndUpdateDtMs(bool isRelease);

    static constexpr int kMaxPlayers = 2;
    static constexpr int kMaxButtons = 8;

    mutable std::mutex m_mutex;
    FMOD::System* m_system = nullptr;
    FMOD::ChannelGroup* m_channelGroup = nullptr;
    FMOD::ChannelGroup* m_masterGroup = nullptr;
    FMOD::DSP* m_highpassDsp = nullptr;
    FMOD::DSP* m_lowpassDsp = nullptr;
    FMOD::DSP* m_reverbDsp = nullptr;
    FMOD::DSP* m_compressorDsp = nullptr;
    FMOD::DSP* m_limiterDsp = nullptr;

    // Shared master glue bus (applies to GD music + clicks together)
    FMOD::DSP* m_glueReverbDsp = nullptr;
    FMOD::DSP* m_glueCompDsp = nullptr;
    FMOD::DSP* m_glueLimiterDsp = nullptr;

    bool m_initialized = false;
    EngineParams m_params;
    PackManager m_packManager;
    std::mt19937 m_rng;

    std::chrono::steady_clock::time_point m_lastPressTime{};
    std::chrono::steady_clock::time_point m_lastReleaseTime{};
    bool m_hasPressTime = false;
    bool m_hasReleaseTime = false;

    std::array<std::array<bool, kMaxButtons>, kMaxPlayers> m_buttonDown{};
    std::atomic<bool> m_inPauseMenu{false};
    std::atomic<bool> m_inResetOrDestroy{false};
};

} // namespace rce
