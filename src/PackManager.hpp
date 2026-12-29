#pragma once

#include <array>
#include <cstddef>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

namespace FMOD {
    class System;
    class Sound;
}

namespace rce {

struct LoadedSample {
    FMOD::Sound* sound = nullptr;
    std::filesystem::path path;
    std::string fileName;
    unsigned int lengthMs = 0;
    unsigned int lengthPcm = 0;
    unsigned int lengthBytes = 0;
    int channels = 0;
    int bits = 0;
    float defaultFreq = 48000.0f;
};

struct PackInfo {
    std::string id;
    std::string name;
    std::string author;
    std::filesystem::path rootDir;
    std::filesystem::path clicksDir;
    std::filesystem::path releasesDir;
    bool isLegacy = false;
};

struct PackLoadStats {
    size_t clicksLoaded = 0;
    size_t releasesLoaded = 0;
    size_t clicksFailed = 0;
    size_t releasesFailed = 0;
    size_t totalScanned = 0;
    double memoryMb = 0.0;
};

class ShuffleBag {
public:
    ShuffleBag();

    void reset(size_t count);
    bool empty() const noexcept { return m_count == 0; }
    size_t size() const noexcept { return m_count; }

    // Returns an index in [0, count), guaranteeing no short-range repeats
    // across both intra-bag draws and bag reshuffle boundaries.
    size_t next();

private:
    void refillAndShuffle();
    bool isInRecentHistory(size_t idx) const;
    size_t recentHistoryAge(size_t idx) const;
    void pushHistory(size_t idx);

    static constexpr size_t kMaxHistory = 15;

    size_t m_count = 0;
    size_t m_cursor = 0;
    std::vector<size_t> m_bag;
    std::array<size_t, kMaxHistory> m_recentHistory{};
    size_t m_historyLen = 0;
    size_t m_historyHead = 0; // points to next write slot (oldest when full)
    std::mt19937 m_rng;
};

class PackManager {
public:
    PackManager() = default;
    ~PackManager();

    PackManager(PackManager const&) = delete;
    PackManager& operator=(PackManager const&) = delete;

    // Ensures open config directories (clicks/ and releases/) exist.
    bool ensureDirectories();

    // Preloads every .wav and .ogg sample into FMOD memory.
    // Skips corrupt/empty files safely and returns detailed stats.
    PackLoadStats reload(FMOD::System* system);

    // Releases all loaded FMOD::Sound handles cleanly.
    void clear();

    LoadedSample const* drawNextClick();
    LoadedSample const* drawNextRelease();

    std::vector<LoadedSample> const& clicks() const noexcept { return m_clicks; }
    std::vector<LoadedSample> const& releases() const noexcept { return m_releases; }
    PackLoadStats const& lastStats() const noexcept { return m_stats; }

    std::filesystem::path const& baseDir() const noexcept { return m_baseDir; }
    std::filesystem::path const& packsDir() const noexcept { return m_packsDir; }
    std::filesystem::path const& clicksDir() const noexcept { return m_clicksDir; }
    std::filesystem::path const& releasesDir() const noexcept { return m_releasesDir; }

    std::vector<PackInfo> const& availablePacks() const noexcept { return m_availablePacks; }
    PackInfo const* activePack() const noexcept;
    void refreshPackList();
    void setActivePackId(std::string const& packId);
    std::string const& activePackId() const noexcept { return m_activePackId; }

    static std::string pathToUtf8(std::filesystem::path const& path);

private:
    static bool isSupportedAudioExtension(std::filesystem::path const& path);
    static std::vector<std::filesystem::path> collectAudioFiles(std::filesystem::path const& dir);
    static void installBundledDefaultPack(std::filesystem::path const& packsDir);
    static void loadFolder(
        FMOD::System* system,
        std::filesystem::path const& dir,
        char const* label,
        std::vector<LoadedSample>& outSamples,
        size_t& outFailed,
        size_t& outScanned,
        unsigned long long& outTotalBytes
    );
    static void releaseSamples(std::vector<LoadedSample>& samples);

    std::filesystem::path m_baseDir;
    std::filesystem::path m_packsDir;
    std::filesystem::path m_clicksDir;
    std::filesystem::path m_releasesDir;

    std::vector<PackInfo> m_availablePacks;
    std::string m_activePackId;

    std::vector<LoadedSample> m_clicks;
    std::vector<LoadedSample> m_releases;
    ShuffleBag m_clickBag;
    ShuffleBag m_releaseBag;
    PackLoadStats m_stats;
};

} // namespace rce
