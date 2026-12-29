#include "AudioEngine.hpp"
#include "SettingsUI.hpp"

#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>

using namespace geode::prelude;

namespace {

bool isPlayableInputContext(PlayerObject* player, PlayLayer*& outPlayLayer, bool& outIsDual) {
    outPlayLayer = PlayLayer::get();
    outIsDual = false;
    if (!outPlayLayer) return false;
    if (player->m_gameLayer != outPlayLayer) return false;
    if (rce::AudioEngine::get().isInPauseMenu() ||
        rce::AudioEngine::get().isInResetOrDestroy()) {
        return false;
    }
    if (outPlayLayer->m_isPaused ||
        outPlayLayer->m_hasCompletedLevel ||
        outPlayLayer->m_levelEndAnimationStarted) {
        return false;
    }
    if (player->m_isDead) return false;

    bool twoPlayer = outPlayLayer->m_levelSettings &&
                     outPlayLayer->m_levelSettings->m_twoPlayerMode;
    outIsDual = twoPlayer;
    if (player->m_isSecondPlayer && !twoPlayer) {
        return false;
    }
    return true;
}

void registerSettingListeners() {
    auto* mod = Mod::get();
    if (!mod) return;

    auto syncBool = [](bool) { rce::AudioEngine::get().syncParamsFromSettings(); };
    auto syncDouble = [](double) { rce::AudioEngine::get().syncParamsFromSettings(); };
    auto syncString = [](std::string_view) { rce::AudioEngine::get().syncParamsFromSettings(); };

    listenForSettingChanges<std::string>("realism-preset", syncString);

    listenForSettingChanges<bool>("enabled", syncBool);
    listenForSettingChanges<bool>("releases-enabled", syncBool);
    listenForSettingChanges<bool>("tuck-with-music", syncBool);
    listenForSettingChanges<bool>("glue-enabled", syncBool);
    listenForSettingChanges<bool>("cps-scaling-enabled", syncBool);
    listenForSettingChanges<bool>("hold-aware-release", syncBool);
    listenForSettingChanges<bool>("dual-pan-separation", syncBool);
    listenForSettingChanges<bool>("debug-acoustic-log", syncBool);

    listenForSettingChanges<double>("base-volume", syncDouble);
    listenForSettingChanges<double>("background-depth", syncDouble);
    listenForSettingChanges<double>("lowpass-hz", syncDouble);
    listenForSettingChanges<double>("highpass-hz", syncDouble);
    listenForSettingChanges<double>("desk-body-db", syncDouble);
    listenForSettingChanges<double>("mid-scoop-db", syncDouble);
    listenForSettingChanges<double>("room-reverb-mix", syncDouble);
    listenForSettingChanges<double>("reverb-decay-s", syncDouble);
    listenForSettingChanges<double>("glue-amount", syncDouble);
    listenForSettingChanges<double>("mic-warmth", syncDouble);
    listenForSettingChanges<double>("stereo-mic-offset", syncDouble);
    listenForSettingChanges<double>("humanization", syncDouble);
    listenForSettingChanges<double>("cps-scaling-strength", syncDouble);
    listenForSettingChanges<double>("release-volume-ratio", syncDouble);
    listenForSettingChanges<double>("micro-timing-ms", syncDouble);

    ButtonSettingPressedEventV3(mod, "open-studio").listen([](std::string_view) {
        if (auto* popup = rce::SettingsPopup::create()) {
            popup->show();
        }
    }).leak();
}

} // namespace

$on_mod(Loaded) {
    auto& engine = rce::AudioEngine::get();
    engine.packManager().ensureDirectories();
    engine.init();
    engine.syncParamsFromSettings();
    registerSettingListeners();
}

class $modify(RCPlayerObject, PlayerObject) {
    bool pushButton(PlayerButton button) {
        bool result = PlayerObject::pushButton(button);

        PlayLayer* playLayer = nullptr;
        bool isDual = false;
        if (!isPlayableInputContext(this, playLayer, isDual)) {
            return result;
        }

        auto& engine = rce::AudioEngine::get();
        if (!engine.isInitialized()) {
            engine.init();
            engine.syncParamsFromSettings();
        }

        int playerIdx = this->m_isSecondPlayer ? 1 : 0;
        int btnIdx = static_cast<int>(button);
        engine.onPress(playerIdx, btnIdx, isDual);
        return result;
    }

    bool releaseButton(PlayerButton button) {
        bool result = PlayerObject::releaseButton(button);

        PlayLayer* playLayer = nullptr;
        bool isDual = false;
        if (!isPlayableInputContext(this, playLayer, isDual)) {
            return result;
        }

        int playerIdx = this->m_isSecondPlayer ? 1 : 0;
        int btnIdx = static_cast<int>(button);
        rce::AudioEngine::get().onRelease(playerIdx, btnIdx, isDual);
        return result;
    }

    void releaseAllButtons() {
        auto& engine = rce::AudioEngine::get();
        bool prev = engine.isInResetOrDestroy();
        engine.setInResetOrDestroy(true);
        PlayerObject::releaseAllButtons();
        engine.resetInputState();
        engine.setInResetOrDestroy(prev);
    }
};

class $modify(RCPlayLayer, PlayLayer) {
    void resetLevel() {
        auto& engine = rce::AudioEngine::get();
        engine.setInPauseMenu(false);
        engine.setInResetOrDestroy(true);
        engine.resetInputState();
        PlayLayer::resetLevel();
        engine.resetInputState();
        engine.setInResetOrDestroy(false);
    }

    void onQuit() {
        auto& engine = rce::AudioEngine::get();
        engine.setInPauseMenu(false);
        engine.setInResetOrDestroy(true);
        engine.resetInputState();
        PlayLayer::onQuit();
        engine.setInResetOrDestroy(false);
    }

    void pauseGame(bool unfocused) {
        auto& engine = rce::AudioEngine::get();
        engine.setInPauseMenu(true);
        engine.resetInputState();
        PlayLayer::pauseGame(unfocused);
    }

    void resume() {
        auto& engine = rce::AudioEngine::get();
        engine.resetInputState();
        PlayLayer::resume();
        engine.setInPauseMenu(false);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto& engine = rce::AudioEngine::get();
        engine.setInResetOrDestroy(true);
        PlayLayer::destroyPlayer(player, object);
        if (player && player->m_isDead) {
            engine.resetInputState();
        }
        engine.setInResetOrDestroy(false);
    }

    void levelComplete() {
        auto& engine = rce::AudioEngine::get();
        engine.resetInputState();
        PlayLayer::levelComplete();
    }
};

class $modify(RCPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        rce::AudioEngine::get().setInPauseMenu(true);
        rce::AudioEngine::get().resetInputState();

        auto* btn = CCMenuItemExt::createSpriteExtra(
            rce::createMinimalPauseIcon(),
            [](auto*) {
                if (auto* popup = rce::SettingsPopup::create()) {
                    popup->show();
                }
            }
        );
        btn->setID("realistic-clicks-engine-btn"_spr);

        if (auto* rightMenu = this->getChildByID("right-button-menu")) {
            rightMenu->addChild(btn);
            rightMenu->updateLayout();
        } else {
            auto winSize = CCDirector::get()->getWinSize();
            auto* fallbackMenu = CCMenu::create();
            fallbackMenu->setID("realistic-clicks-fallback-menu"_spr);
            fallbackMenu->setPosition({0.0f, 0.0f});
            btn->setPosition({winSize.width - 28.0f, winSize.height - 28.0f});
            fallbackMenu->addChild(btn);
            this->addChild(fallbackMenu, 10);
        }
    }
};
