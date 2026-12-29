#pragma once

#include <Geode/ui/Popup.hpp>
#include <cocos2d.h>
#include <array>
#include <functional>
#include <string>
#include <vector>

namespace rce {

class FlatSlider : public cocos2d::CCLayer {
public:
    using ValueCallback = std::function<void(float)>;

    static FlatSlider* create(
        float width,
        float minVal,
        float maxVal,
        float step,
        float initialVal,
        ValueCallback onChange
    );

    void setValue(float value, bool triggerCallback = false);
    float getValue() const noexcept { return m_value; }

    void registerWithTouchDispatcher() override;
    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchMoved(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchCancelled(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void onExit() override;

private:
    bool initSlider(
        float width,
        float minVal,
        float maxVal,
        float step,
        float initialVal,
        ValueCallback onChange
    );
    bool isEffectivelyVisible();
    void updateFromTouch(cocos2d::CCTouch* touch);
    void refreshVisuals();

    float m_trackWidth = 140.0f;
    float m_min = 0.0f;
    float m_max = 1.0f;
    float m_step = 0.0f;
    float m_value = 0.0f;
    bool m_dragging = false;
    bool m_touchRegistered = false;
    ValueCallback m_onChange;

    cocos2d::CCLayerColor* m_trackBg = nullptr;
    cocos2d::CCLayerColor* m_trackFill = nullptr;
    cocos2d::CCLayerColor* m_thumbBorder = nullptr;
    cocos2d::CCLayerColor* m_thumbFill = nullptr;
};

class SettingsPopup : public geode::Popup {
public:
    static SettingsPopup* create();

protected:
    bool init();

private:
    static constexpr size_t kTabCount = 4;

    enum class Tab : size_t {
        Engine = 0,
        DepthEq = 1,
        RoomGlue = 2,
        Humanize = 3
    };

    struct SliderBinding {
        std::string key;
        FlatSlider* slider = nullptr;
        cocos2d::CCLabelBMFont* valueLabel = nullptr;
        std::function<std::string(float)> format;
    };

    struct ToggleBinding {
        std::string key;
        cocos2d::CCLayerColor* track = nullptr;
        cocos2d::CCLayerColor* border = nullptr;
        cocos2d::CCLayerColor* knob = nullptr;
        cocos2d::CCLabelBMFont* stateLabel = nullptr;
    };

    void buildChrome();
    void buildTabBar();
    void buildTabs();
    void buildFooter();
    void switchTab(Tab tab);

    void addSliderRow(
        size_t tabIdx,
        float y,
        char const* label,
        char const* settingKey,
        float minVal,
        float maxVal,
        float step,
        bool marksCustom,
        std::function<std::string(float)> formatter
    );
    void addToggleRow(
        size_t tabIdx,
        float y,
        char const* label,
        char const* settingKey,
        bool marksCustom
    );
    void addRowDivider(cocos2d::CCNode* parent, float y);

    void refreshAllControlsFromSettings();
    void refreshStatusText();
    void refreshPackSelectorLabel();
    void refreshPresetSelectorLabel();
    void updateToggleVisual(ToggleBinding const& binding, bool on);
    void markPresetCustomIfNeeded();

    void onReloadPack(cocos2d::CCObject*);
    void onAutoTunePack(cocos2d::CCObject*);
    void onTestClick(cocos2d::CCObject*);
    void onSwitchPack(int delta);
    void onSwitchPreset(int delta);

    cocos2d::CCLabelBMFont* m_statusLabel = nullptr;
    cocos2d::CCLabelBMFont* m_packPathLabel = nullptr;
    cocos2d::CCLabelBMFont* m_activePackLabel = nullptr;
    cocos2d::CCLabelBMFont* m_activePresetLabel = nullptr;

    Tab m_activeTab = Tab::Engine;
    std::array<cocos2d::CCNode*, kTabCount> m_tabContainers{};
    std::array<cocos2d::CCMenu*, kTabCount> m_contentMenus{};
    std::array<cocos2d::CCLabelBMFont*, kTabCount> m_tabLabels{};
    std::array<cocos2d::CCLayerColor*, kTabCount> m_tabUnderlines{};

    std::vector<SliderBinding> m_sliders;
    std::vector<ToggleBinding> m_toggles;
};

cocos2d::CCNode* createMinimalPauseIcon();

} // namespace rce
