#include "AudioEngine.hpp"
#include "SettingsUI.hpp"

#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>

using namespace geode::prelude;

namespace {

bool isPlayableInputContext(PlayerObject* player, PlayLayer*& outPlayLayer) {
    outPlayLayer = PlayLayer::get();
    if (!outPlayLayer) {
        return false;
    }
    if (player->m_gameLayer != outPlayLayer) {
        return false;
    }
    if (rce::AudioEngine::get().isInPauseMenu() ||
        rce::AudioEngine::get().isInResetOrDestroy()) {
        return false;
    }
    if (outPlayLayer->m_isPaused ||
        outPlayLayer->m_hasCompletedLevel ||
        outPlayLayer->m_levelEndAnimationStarted) {
        return false;
    }
    if (player->m_isDead) {
        return false;
    }
    // Avoid double-triggering in standard dual mode where GD mirrors input to P2.
    bool twoPlayer = outPlayLayer->m_levelSettings &&
                     outPlayLayer->m_levelSettings->m_twoPlayerMode;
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

    listenForSettingChanges<bool>("enabled", syncBool);
    listenForSettingChanges<bool>("releases-enabled", syncBool);
    listenForSettingChanges<bool>("spam-dynamics", syncBool);
    listenForSettingChanges<bool>("limiter-enabled", syncBool);
    listenForSettingChanges<bool>("glue-enabled", syncBool);

    listenForSettingChanges<double>("base-volume", syncDouble);
    listenForSettingChanges<double>("release-volume-ratio", syncDouble);
    listenForSettingChanges<double>("volume-variance", syncDouble);
    listenForSettingChanges<double>("spam-volume-drop", syncDouble);
    listenForSettingChanges<double>("spam-pitch-shift", syncDouble);
    listenForSettingChanges<double>("accent-boost", syncDouble);
    listenForSettingChanges<double>("pitch-variance", syncDouble);
    listenForSettingChanges<double>("micro-timing-ms", syncDouble);
    listenForSettingChanges<double>("micro-pan", syncDouble);
    listenForSettingChanges<double>("mic-realism", syncDouble);
    listenForSettingChanges<double>("highpass-hz", syncDouble);
    listenForSettingChanges<double>("lowpass-hz", syncDouble);
    listenForSettingChanges<double>("reverb-decay-ms", syncDouble);
    listenForSettingChanges<double>("glue-amount", syncDouble);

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
        if (!isPlayableInputContext(this, playLayer)) {
            return result;
        }

        auto& engine = rce::AudioEngine::get();
        if (!engine.isInitialized()) {
            engine.init();
            engine.syncParamsFromSettings();
        }

        int playerIdx = this->m_isSecondPlayer ? 1 : 0;
        int btnIdx = static_cast<int>(button);
        engine.onPress(playerIdx, btnIdx);
        return result;
    }

    bool releaseButton(PlayerButton button) {
        bool result = PlayerObject::releaseButton(button);

        PlayLayer* playLayer = nullptr;
        if (!isPlayableInputContext(this, playLayer)) {
            return result;
        }

        int playerIdx = this->m_isSecondPlayer ? 1 : 0;
        int btnIdx = static_cast<int>(button);
        rce::AudioEngine::get().onRelease(playerIdx, btnIdx);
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
