#include "PackManager.hpp"

#include <Geode/loader/Log.hpp>
#include <Geode/loader/Mod.hpp>
#include <matjson.hpp>
#include <fmod.hpp>
#include <fmod_errors.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <limits>
#include <numeric>
#include <system_error>

using namespace geode;
using namespace geode::prelude;

namespace rce {

namespace {

std::mt19937 makeSeededRng() {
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

std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

void writeHelperNoteIfEmpty(
    std::filesystem::path const& baseDir,
    std::filesystem::path const& clicksDir,
    std::filesystem::path const& releasesDir
) {
    std::error_code ec;
    bool clicksEmpty = !std::filesystem::exists(clicksDir, ec) ||
        std::filesystem::is_empty(clicksDir, ec);
    bool releasesEmpty = !std::filesystem::exists(releasesDir, ec) ||
        std::filesystem::is_empty(releasesDir, ec);

    if (!clicksEmpty || !releasesEmpty) {
        return;
    }

    auto notePath = baseDir / "README_PACKS.txt";
    if (std::filesystem::exists(notePath, ec)) {
        return;
    }

    std::ofstream out(notePath, std::ios::binary | std::ios::trunc);
    if (!out) {
        return;
    }

    out << "Realistic Clicks Engine - Pack Folder\n"
        << "=====================================\n\n"
        << "Place your .wav or .ogg click samples in:\n"
        << "  clicks/\n\n"
        << "Place your optional .wav or .ogg release samples in:\n"
        << "  releases/\n\n"
        << "Subfolders are scanned recursively with no file count limit.\n"
        << "Then press 'Reload Pack' inside the mod UI (or restart the game).\n"
        << "Run 'Auto-Tune Pack' to calibrate volume, variance, and mic DSP.\n";
}

} // namespace

// ---------------------------------------------------------------------------
// ShuffleBag
// ---------------------------------------------------------------------------

ShuffleBag::ShuffleBag()
    : m_rng(makeSeededRng()) {}

void ShuffleBag::reset(size_t count) {
    m_count = count;
    m_cursor = 0;
    m_historyLen = 0;
    m_historyHead = 0;
    m_recentHistory.fill(0);
    m_bag.resize(count);
    std::iota(m_bag.begin(), m_bag.end(), size_t{0});
    if (count > 0) {
        refillAndShuffle();
    }
}

bool ShuffleBag::isInRecentHistory(size_t idx) const {
    for (size_t i = 0; i < m_historyLen; ++i) {
        if (m_recentHistory[i] == idx) {
            return true;
        }
    }
    return false;
}

size_t ShuffleBag::recentHistoryAge(size_t idx) const {
    // Returns 0 for oldest slot, larger for more recent; kMaxHistory if absent.
    if (m_historyLen == 0) {
        return 0;
    }
    size_t start = (m_historyLen == kMaxHistory) ? m_historyHead : 0;
    for (size_t age = 0; age < m_historyLen; ++age) {
        size_t pos = (start + age) % kMaxHistory;
        if (m_recentHistory[pos] == idx) {
            return age;
        }
    }
    return 0;
}

void ShuffleBag::pushHistory(size_t idx) {
    if (m_count <= 1) {
        return;
    }
    size_t cap = std::min(kMaxHistory, m_count - 1);
    if (cap == 0) {
        return;
    }
    if (m_historyLen < cap) {
        size_t writePos = (m_historyHead + m_historyLen) % kMaxHistory;
        m_recentHistory[writePos] = idx;
        ++m_historyLen;
    } else {
        m_recentHistory[m_historyHead] = idx;
        m_historyHead = (m_historyHead + 1) % kMaxHistory;
        if (m_historyLen > cap) {
            m_historyLen = cap;
        }
    }
}

void ShuffleBag::refillAndShuffle() {
    if (m_count == 0) {
        m_cursor = 0;
        return;
    }

    std::shuffle(m_bag.begin(), m_bag.end(), m_rng);
    m_cursor = 0;
}

size_t ShuffleBag::next() {
    if (m_count == 0 || m_count == 1) {
        return 0;
    }

    if (m_cursor >= m_bag.size()) {
        refillAndShuffle();
    }

    // Zero-allocation selection: prefer the first shuffled candidate outside
    // the fixed-size recent ring buffer.
    size_t chosenPos = m_cursor;
    bool foundFresh = false;
    for (size_t i = m_cursor; i < m_bag.size(); ++i) {
        if (!isInRecentHistory(m_bag[i])) {
            chosenPos = i;
            foundFresh = true;
            break;
        }
    }

    // Near cycle boundaries on smaller packs, select the oldest played item
    // to maximize repeat distance and guarantee zero back-to-back repeats.
    if (!foundFresh && m_historyLen > 0) {
        size_t oldestAge = std::numeric_limits<size_t>::max();
        for (size_t i = m_cursor; i < m_bag.size(); ++i) {
            size_t age = recentHistoryAge(m_bag[i]);
            if (age < oldestAge) {
                oldestAge = age;
                chosenPos = i;
            }
        }
    }

    std::swap(m_bag[m_cursor], m_bag[chosenPos]);
    size_t chosen = m_bag[m_cursor++];
    pushHistory(chosen);
    return chosen;
}

// ---------------------------------------------------------------------------
// PackManager
// ---------------------------------------------------------------------------

PackManager::~PackManager() {
    clear();
}

std::string PackManager::pathToUtf8(std::filesystem::path const& path) {
    auto u8 = path.u8string();
    return std::string(reinterpret_cast<char const*>(u8.data()), u8.size());
}

void PackManager::installBundledDefaultPack(std::filesystem::path const& packsDir) {
    auto* mod = Mod::get();
    if (!mod) return;

    auto destPack = packsDir / "arshadow-default";
    std::error_code ec;
    if (std::filesystem::exists(destPack / "pack.json", ec)) {
        return;
    }

    auto resDir = mod->getResourcesDir();
    if (resDir.empty()) return;

    // Geode bundles resources flat or preserving relative paths depending on loader version.
    auto srcPack = resDir / "packs" / "arshadow-default";
    if (!std::filesystem::exists(srcPack, ec)) {
        return;
    }

    std::filesystem::create_directories(destPack, ec);
    std::filesystem::copy(
        srcPack,
        destPack,
        std::filesystem::copy_options::recursive | std::filesystem::copy_options::skip_existing,
        ec
    );
    if (ec) {
        log::warn("Could not copy bundled default pack: {}", ec.message());
    } else {
        log::info("Installed bundled default pack: arshadow-default");
    }
}

bool PackManager::ensureDirectories() {
    auto* mod = Mod::get();
    if (!mod) {
        return false;
    }

    m_baseDir = mod->getConfigDir(true);
    m_packsDir = m_baseDir / "packs";
    m_clicksDir = m_baseDir / "clicks";
    m_releasesDir = m_baseDir / "releases";

    std::error_code ec;
    std::filesystem::create_directories(m_packsDir, ec);
    if (ec) {
        log::error("Failed to create packs dir '{}': {}", pathToUtf8(m_packsDir), ec.message());
        return false;
    }

    ec.clear();
    std::filesystem::create_directories(m_clicksDir, ec);
    if (ec) {
        log::error("Failed to create clicks dir '{}': {}", pathToUtf8(m_clicksDir), ec.message());
        return false;
    }

    ec.clear();
    std::filesystem::create_directories(m_releasesDir, ec);
    if (ec) {
        log::error("Failed to create releases dir '{}': {}", pathToUtf8(m_releasesDir), ec.message());
        return false;
    }

    installBundledDefaultPack(m_packsDir);
    writeHelperNoteIfEmpty(m_baseDir, m_clicksDir, m_releasesDir);
    refreshPackList();
    return true;
}

void PackManager::refreshPackList() {
    m_availablePacks.clear();

    std::error_code ec;
    if (std::filesystem::exists(m_packsDir, ec) && std::filesystem::is_directory(m_packsDir, ec)) {
        for (auto const& entry : std::filesystem::directory_iterator(
                 m_packsDir, std::filesystem::directory_options::skip_permission_denied, ec)) {
            std::error_code entryEc;
            if (!entry.is_directory(entryEc) || entryEc) continue;

            auto root = entry.path();
            std::string folderId = pathToUtf8(root.filename());
            PackInfo info;
            info.id = folderId;
            info.name = folderId;
            info.rootDir = root;
            info.clicksDir = root / "clicks";
            info.releasesDir = root / "releases";

            auto metaPath = root / "pack.json";
            bool hasMeta = std::filesystem::exists(metaPath, entryEc);
            if (hasMeta) {
                std::ifstream in(metaPath, std::ios::binary);
                std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (auto parsed = matjson::parse(raw); parsed.isOk()) {
                    auto const& obj = parsed.unwrap();
                    if (auto v = obj.get<std::string>("name"); v.isOk() && !v.unwrap().empty()) {
                        info.name = v.unwrap();
                    }
                    if (auto v = obj.get<std::string>("author"); v.isOk()) {
                        info.author = v.unwrap();
                    }
                    if (auto v = obj.get<std::string>("clicks"); v.isOk() && !v.unwrap().empty()) {
                        info.clicksDir = root / v.unwrap();
                    }
                    if (auto v = obj.get<std::string>("releases"); v.isOk() && !v.unwrap().empty()) {
                        info.releasesDir = root / v.unwrap();
                    }
                }
            }

            bool hasAudioSubdir =
                std::filesystem::is_directory(info.clicksDir, entryEc) ||
                std::filesystem::is_directory(info.releasesDir, entryEc);
            if (hasMeta || hasAudioSubdir) {
                m_availablePacks.push_back(std::move(info));
            }
        }
    }

    std::sort(m_availablePacks.begin(), m_availablePacks.end(), [](PackInfo const& a, PackInfo const& b) {
        return a.name < b.name;
    });

    // Always expose legacy root clicks/ and releases/ for backward compatibility.
    PackInfo legacy;
    legacy.id = "__legacy__";
    legacy.name = "Root (clicks/ & releases/)";
    legacy.rootDir = m_baseDir;
    legacy.clicksDir = m_baseDir / "clicks";
    legacy.releasesDir = m_baseDir / "releases";
    legacy.isLegacy = true;
    m_availablePacks.push_back(std::move(legacy));

    if (auto* mod = Mod::get()) {
        m_activePackId = mod->getSettingValue<std::string>("active-pack");
    }

    // Fallback to first valid pack if saved id doesn't exist anymore.
    bool found = std::any_of(m_availablePacks.begin(), m_availablePacks.end(), [this](PackInfo const& p) {
        return p.id == m_activePackId;
    });
    if (!found && !m_availablePacks.empty()) {
        m_activePackId = m_availablePacks.front().id;
    }
}

PackInfo const* PackManager::activePack() const noexcept {
    for (auto const& p : m_availablePacks) {
        if (p.id == m_activePackId) {
            return &p;
        }
    }
    return m_availablePacks.empty() ? nullptr : &m_availablePacks.front();
}

void PackManager::setActivePackId(std::string const& packId) {
    m_activePackId = packId;
    if (auto* mod = Mod::get()) {
        mod->setSettingValue<std::string>("active-pack", packId);
    }
}

bool PackManager::isSupportedAudioExtension(std::filesystem::path const& path) {
    if (!path.has_extension()) {
        return false;
    }
    auto ext = toLowerAscii(pathToUtf8(path.extension()));
    return ext == ".wav" || ext == ".ogg";
}

std::vector<std::filesystem::path> PackManager::collectAudioFiles(std::filesystem::path const& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) {
        return files;
    }

    auto opts = std::filesystem::directory_options::skip_permission_denied;
    std::filesystem::recursive_directory_iterator it(dir, opts, ec);
    std::filesystem::recursive_directory_iterator end;

    while (!ec && it != end) {
        std::error_code entryEc;
        bool isRegular = it->is_regular_file(entryEc);
        if (!entryEc && isRegular && isSupportedAudioExtension(it->path())) {
            files.push_back(it->path());
        }
        it.increment(ec);
        if (ec) {
            log::warn("Directory scan error under '{}': {}", pathToUtf8(dir), ec.message());
            ec.clear();
            break;
        }
    }

    std::sort(files.begin(), files.end(), [](auto const& a, auto const& b) {
        return pathToUtf8(a) < pathToUtf8(b);
    });
    return files;
}

void PackManager::loadFolder(
    FMOD::System* system,
    std::filesystem::path const& dir,
    char const* label,
    std::vector<LoadedSample>& outSamples,
    size_t& outFailed,
    size_t& outScanned,
    unsigned long long& outTotalBytes
) {
    auto files = collectAudioFiles(dir);
    outScanned += files.size();
    outSamples.reserve(files.size());

    constexpr FMOD_MODE kSampleMode =
        FMOD_CREATESAMPLE | FMOD_LOWMEM | FMOD_LOOP_OFF | FMOD_2D;

    for (auto const& file : files) {
        auto utf8Path = pathToUtf8(file);
        auto fileName = pathToUtf8(file.filename());

        std::error_code sizeEc;
        auto fileSize = std::filesystem::file_size(file, sizeEc);
        if (sizeEc || fileSize == 0) {
            log::warn("Skipping empty/unreadable {} file '{}'", label, fileName);
            ++outFailed;
            continue;
        }

        FMOD::Sound* sound = nullptr;
        FMOD_RESULT res = system->createSound(utf8Path.c_str(), kSampleMode, nullptr, &sound);
        if (res != FMOD_OK || !sound) {
            log::warn(
                "Skipping invalid {} file '{}': {} ({})",
                label, fileName, FMOD_ErrorString(res), static_cast<int>(res)
            );
            ++outFailed;
            continue;
        }

        FMOD_SOUND_TYPE soundType = FMOD_SOUND_TYPE_UNKNOWN;
        FMOD_SOUND_FORMAT soundFmt = FMOD_SOUND_FORMAT_NONE;
        int channels = 0;
        int bits = 0;
        unsigned int lenMs = 0;
        unsigned int lenPcm = 0;
        unsigned int lenBytes = 0;
        float defaultFreq = 48000.0f;
        int defaultPrio = 128;

        bool valid =
            sound->getFormat(&soundType, &soundFmt, &channels, &bits) == FMOD_OK &&
            sound->getLength(&lenMs, FMOD_TIMEUNIT_MS) == FMOD_OK &&
            sound->getLength(&lenPcm, FMOD_TIMEUNIT_PCM) == FMOD_OK &&
            sound->getLength(&lenBytes, FMOD_TIMEUNIT_PCMBYTES) == FMOD_OK &&
            channels > 0 && lenPcm > 0 && lenBytes > 0;

        if (sound->getDefaults(&defaultFreq, &defaultPrio) != FMOD_OK || defaultFreq <= 1000.0f) {
            defaultFreq = 48000.0f;
        }

        if (!valid) {
            log::warn("Skipping corrupt/empty decoded {} sample '{}'", label, fileName);
            sound->release();
            ++outFailed;
            continue;
        }

        LoadedSample sample;
        sample.sound = sound;
        sample.path = file;
        sample.fileName = std::move(fileName);
        sample.lengthMs = lenMs;
        sample.lengthPcm = lenPcm;
        sample.lengthBytes = lenBytes;
        sample.channels = channels;
        sample.bits = bits;
        sample.defaultFreq = defaultFreq;

        outTotalBytes += lenBytes;
        outSamples.push_back(std::move(sample));
    }
}

void PackManager::releaseSamples(std::vector<LoadedSample>& samples) {
    for (auto& s : samples) {
        if (s.sound) {
            s.sound->release();
            s.sound = nullptr;
        }
    }
    samples.clear();
}

PackLoadStats PackManager::reload(FMOD::System* system) {
    ensureDirectories();

    PackLoadStats newStats;
    if (!system) {
        log::error("PackManager::reload called with null FMOD::System");
        return newStats;
    }

    std::vector<LoadedSample> newClicks;
    std::vector<LoadedSample> newReleases;
    unsigned long long totalBytes = 0;

    auto const* active = activePack();
    auto activeClicksDir = active ? active->clicksDir : m_clicksDir;
    auto activeReleasesDir = active ? active->releasesDir : m_releasesDir;

    loadFolder(
        system, activeClicksDir, "click",
        newClicks, newStats.clicksFailed, newStats.totalScanned, totalBytes
    );
    loadFolder(
        system, activeReleasesDir, "release",
        newReleases, newStats.releasesFailed, newStats.totalScanned, totalBytes
    );

    releaseSamples(m_clicks);
    releaseSamples(m_releases);

    m_clicks = std::move(newClicks);
    m_releases = std::move(newReleases);

    m_clickBag.reset(m_clicks.size());
    m_releaseBag.reset(m_releases.size());

    newStats.clicksLoaded = m_clicks.size();
    newStats.releasesLoaded = m_releases.size();
    newStats.memoryMb = static_cast<double>(totalBytes) / (1024.0 * 1024.0);
    m_stats = newStats;

    log::info(
        "Pack reloaded from '{}': {} clicks ({} failed), {} releases ({} failed), {:.2f} MB PCM",
        pathToUtf8(m_baseDir),
        m_stats.clicksLoaded,
        m_stats.clicksFailed,
        m_stats.releasesLoaded,
        m_stats.releasesFailed,
        m_stats.memoryMb
    );

    return m_stats;
}

void PackManager::clear() {
    releaseSamples(m_clicks);
    releaseSamples(m_releases);
    m_clickBag.reset(0);
    m_releaseBag.reset(0);
    m_stats = {};
}

LoadedSample const* PackManager::drawNextClick() {
    if (m_clicks.empty()) {
        return nullptr;
    }
    return &m_clicks[m_clickBag.next()];
}

LoadedSample const* PackManager::drawNextRelease() {
    if (m_releases.empty()) {
        return nullptr;
    }
    return &m_releases[m_releaseBag.next()];
}

} // namespace rce
