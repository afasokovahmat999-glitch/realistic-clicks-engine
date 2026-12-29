#pragma once

#include "PackManager.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <random>
#include <string>
#include <string_view>

namespace FMOD {
    class System;
    class ChannelGroup;
    class Channel;
    class DSP;
}

namespace rce {

enum class RealismPreset {
    NaturalDesk = 0,
    FarBackground = 1,
    CloseStudio = 2,
    QuietNight = 3,
    Custom = 4
};

struct AcousticParams {
    // Master
    bool enabled = true;
    bool releasesEnabled = true;
    RealismPreset preset = RealismPreset::NaturalDesk;
    float masterVolume = 1.10f;        // 0.0 - 2.0 (linear gain)
    float releaseVolumeRatio = 0.42f;  // 0.0 - 1.5 (subtle lift, never a double-click)

    // Background Depth Macro (0.0 = close, 1.0 = far behind music)
    float backgroundDepth = 0.38f;     // 0.0 - 1.0

    // Stage 1: High-Pass & Desk Resonance Body Bump
    float highpassHz = 90.0f;          // 20 - 220 Hz
    float deskBodyDb = 1.6f;           // 0.0 - 4.0 dB (@ 225 Hz, bw 1.2 oct)

    // Stage 2: Spectral Separation / Anti-Fatigue Mid Scoop
    float midScoopDb = -2.4f;          // -6.0 - 0.0 dB (@ 3150 Hz, bw 0.95 oct)

    // Stage 3: Behind-the-Audio Muffle (Low-Pass)
    float lowpassHz = 5400.0f;         // 1800 - 22000 Hz

    // Stage 4: Subtle Mic Warmth / Soft Saturation
    float micWarmth = 0.25f;           // 0.0 - 1.0 (maps safely to 0.00 - 0.12 FMOD distortion)

    // Stage 5: Bedroom / Desk Early Reflections & Room Reverb
    float roomReverbMix = 0.14f;       // 0.0 - 1.0 (subtle wet blend)
    float reverbDecaySec = 0.28f;      // 0.15 - 0.60 s

    // Stage 6: Off-Axis Stereo Imaging
    float stereoMicOffset = 0.04f;     // -1.0 - +1.0
    bool dualPanSeparation = true;     // subtle P1/P2 offset in dual mode

    // Stage 7: Glue Compressor & Safety Soft-Limiter
    bool glueEnabled = true;
    float glueAmount = 0.55f;          // 0.0 - 1.0

    // Physical & Human Performance Engine
    float humanization = 0.65f;        // 0.0 - 1.0 (pitch + gain + micro-pan drift)
    bool cpsScalingEnabled = true;
    float cpsScalingStrength = 0.65f;  // 0.0 - 1.0
    bool holdAwareRelease = true;
    float microTimingMs = 0.0f;        // 0.0 - 3.0 ms (default 0 for zero live lag)

    // Non-invasive Music Context Awareness (reads m_musicVolume, never mutates it!)
    bool tuckWithMusic = true;

    // Diagnostics
    bool debugAcousticLog = false;
};

// Zero-allocation fixed-size sliding-window CPS tracker (1-second window).
class CpsTracker {
public:
    void reset() noexcept;
    // Records an event at `nowNs` and returns current events-per-second in the last 1000 ms.
    float recordAndGetCps(int64_t nowNs) noexcept;
    float currentCps(int64_t nowNs) const noexcept;

private:
    static constexpr size_t kCapacity = 64;
    static constexpr int64_t kWindowNs = 1'000'000'000LL;

    std::array<int64_t, kCapacity> m_timestamps{};
    size_t m_head = 0;
    size_t m_count = 0;
};

class AudioEngine {
public:
    static AudioEngine& get();

    // Initializes dedicated RealisticClickBus (never modifies GD master/music channels).
    bool init();
    void shutdown();

    // Preset helpers (single source of truth for mod.json, DSP, and UI).
    static char const* presetToString(RealismPreset preset) noexcept;
    static RealismPreset presetFromString(std::string_view name) noexcept;
    static AcousticParams makePresetDefaults(RealismPreset preset) noexcept;
    static void applyPresetToModSettings(RealismPreset preset);

    // Reads Geode settings, resolves preset overrides, and updates DSP chain live.
    void syncParamsFromSettings();
    void applyDspSettings();

    // Computes effective DSP parameters after applying the Background Depth macro.
    struct EffectiveDsp {
        float highpassHz = 90.0f;
        float deskBodyDb = 1.6f;
        float midScoopDb = -2.4f;
        float lowpassHz = 4600.0f;
        float distortionLevel = 0.03f;
        float reverbWetDb = -24.0f;
        float reverbDecayMs = 280.0f;
        float reverbEarlyDelayMs = 10.5f;
        float reverbHighCutHz = 3000.0f;
        float distanceGainLinear = 0.78f;
        float glueThresholdDb = -16.0f;
        float glueRatio = 2.5f;
        float glueAttackMs = 12.0f;
        float glueReleaseMs = 95.0f;
        float glueMakeupDb = 1.2f;
        float limiterCeilingDb = -0.8f;
    };
    static EffectiveDsp computeEffectiveDsp(AcousticParams const& p) noexcept;

    // Reloads active pack without restarting GD.
    PackLoadStats reloadPack();

    // Zero-allocation hot-path hooks invoked on verified PlayLayer button edges.
    void onPress(int playerIdx, int buttonIdx, bool isDualMode);
    void onRelease(int playerIdx, int buttonIdx, bool isDualMode);

    // Plays a random click sample with live DSP & humanization.
    bool playTestClick();

    // Input & lifecycle guards (Practice Mode, Restarts, Pause, Platformer, Dual).
    void resetInputState();
    void setInPauseMenu(bool inPause) noexcept { m_inPauseMenu.store(inPause, std::memory_order_relaxed); }
    bool isInPauseMenu() const noexcept { return m_inPauseMenu.load(std::memory_order_relaxed); }
    void setInResetOrDestroy(bool active) noexcept { m_inResetOrDestroy.store(active, std::memory_order_relaxed); }
    bool isInResetOrDestroy() const noexcept { return m_inResetOrDestroy.load(std::memory_order_relaxed); }

    PackManager& packManager() noexcept { return m_packManager; }
    PackManager const& packManager() const noexcept { return m_packManager; }
    AcousticParams params() const;
    bool isInitialized() const noexcept { return m_initialized; }

private:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(AudioEngine const&) = delete;
    AudioEngine& operator=(AudioEngine const&) = delete;

    bool initDspChain();
    void releaseDspChain();
    void stopTrackedVoices();
    void trackVoice(FMOD::Channel* channel);
    void playSample(
        LoadedSample const& sample,
        bool isRelease,
        int playerIdx,
        bool isDualMode,
        float holdMs,
        float liveCps,
        bool applyPerformance
    );
    float computeMusicTuckScale() const noexcept;

    static constexpr int kMaxPlayers = 2;
    static constexpr int kMaxButtons = 8;
    static constexpr size_t kMaxVoices = 24;

    mutable std::mutex m_mutex;
    FMOD::System* m_system = nullptr;
    FMOD::ChannelGroup* m_clickBus = nullptr;

    // 7-Stage Studio DSP Chain on RealisticClickBus ONLY:
    FMOD::DSP* m_highpassDsp = nullptr;   // Stage 1a: sub-rumble cleanup
    FMOD::DSP* m_deskEqDsp = nullptr;     // Stage 1b: desk/housing body bump (~225 Hz)
    FMOD::DSP* m_scoopEqDsp = nullptr;    // Stage 2:  anti-fatigue scoop (~3150 Hz)
    FMOD::DSP* m_lowpassDsp = nullptr;    // Stage 3:  behind-the-audio air roll-off
    FMOD::DSP* m_warmthDsp = nullptr;     // Stage 4:  subtle mic preamp/ADC warmth
    FMOD::DSP* m_reverbDsp = nullptr;     // Stage 5:  small bedroom early reflections
    FMOD::DSP* m_glueCompDsp = nullptr;   // Stage 7a: glue compressor (clicks+releases+room)
    FMOD::DSP* m_limiterDsp = nullptr;    // Stage 7b: safety soft-limiter (-0.8 dB ceiling)

    bool m_initialized = false;
    AcousticParams m_params;
    EffectiveDsp m_effectiveDsp;
    PackManager m_packManager;
    std::mt19937 m_rng;

    // Zero-allocation voice pool & performance trackers.
    std::array<FMOD::Channel*, kMaxVoices> m_voices{};
    size_t m_voiceCursor = 0;

    CpsTracker m_cpsTracker;
    int64_t m_lastAcceptedPressNs = 0;
    std::array<std::array<bool, kMaxButtons>, kMaxPlayers> m_buttonDown{};
    std::array<std::array<int64_t, kMaxButtons>, kMaxPlayers> m_pressStartNs{};

    std::atomic<bool> m_inPauseMenu{false};
    std::atomic<bool> m_inResetOrDestroy{false};
};

} // namespace rce
