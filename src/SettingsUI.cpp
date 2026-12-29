#include "SettingsUI.hpp"
#include "AudioEngine.hpp"
#include "PackAnalyzer.hpp"

#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/loader/Mod.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/cocos.hpp>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>

using namespace geode::prelude;

namespace rce {

namespace {

// Strict matte-graphite monochrome palette (zero neon, zero glow, zero gradients).
constexpr ccColor4B kSurfaceBg       = {22, 22, 24, 248};
constexpr ccColor4B kSurfaceElevated = {30, 30, 33, 255};
constexpr ccColor4B kSurfacePrimary  = {46, 55, 66, 255};
constexpr ccColor4B kTrackBg         = {40, 40, 44, 255};
constexpr ccColor4B kBorderSubtle    = {52, 52, 58, 255};
constexpr ccColor4B kRowDivider      = {35, 35, 39, 255};
constexpr ccColor4B kAccentFill      = {123, 143, 166, 255};
constexpr ccColor4B kThumbFill       = {226, 226, 230, 255};
constexpr ccColor4B kThumbBorder     = {18, 18, 20, 255};

constexpr ccColor3B kTextPrimary     = {226, 226, 230};
constexpr ccColor3B kTextSecondary   = {155, 155, 163};
constexpr ccColor3B kTextMuted       = {116, 116, 124};

constexpr float kPopupW = 448.0f;
constexpr float kPopupH = 290.0f;
constexpr float kPadX   = 20.0f;

constexpr float kRowLabelX   = kPadX;
constexpr float kSliderX     = 176.0f;
constexpr float kSliderW     = 190.0f;
constexpr float kValueRightX = kPopupW - kPadX;

CCLayerColor* makeRect(float w, float h, ccColor4B color) {
    auto* node = CCLayerColor::create(color, w, h);
    node->ignoreAnchorPointForPosition(false);
    node->setAnchorPoint({0.0f, 0.0f});
    return node;
}

void addBorderBox(CCNode* parent, float w, float h, ccColor4B fill, ccColor4B border) {
    auto* bg = makeRect(w, h, fill);
    parent->addChild(bg, 0);

    auto* top = makeRect(w, 1.0f, border);
    top->setPosition({0.0f, h - 1.0f});
    parent->addChild(top, 1);

    auto* bot = makeRect(w, 1.0f, border);
    bot->setPosition({0.0f, 0.0f});
    parent->addChild(bot, 1);

    auto* left = makeRect(1.0f, h, border);
    left->setPosition({0.0f, 0.0f});
    parent->addChild(left, 1);

    auto* right = makeRect(1.0f, h, border);
    right->setPosition({w - 1.0f, 0.0f});
    parent->addChild(right, 1);
}

CCNode* makeFlatButtonVisual(
    char const* text,
    float w,
    float h,
    ccColor4B fill,
    ccColor4B border,
    ccColor3B textColor,
    float fontScale = 0.56f
) {
    auto* container = CCNode::create();
    container->setContentSize({w, h});
    container->ignoreAnchorPointForPosition(false);
    container->setAnchorPoint({0.5f, 0.5f});

    addBorderBox(container, w, h, fill, border);

    auto* lbl = CCLabelBMFont::create(text, "chatFont.fnt");
    lbl->setColor(textColor);
    lbl->limitLabelWidth(w - 12.0f, fontScale, 0.34f);
    lbl->setPosition({w * 0.5f, h * 0.5f + 0.5f});
    container->addChild(lbl, 2);
    return container;
}

CCNode* makeCloseIconVisual() {
    constexpr float s = 22.0f;
    auto* node = CCNode::create();
    node->setContentSize({s, s});
    node->ignoreAnchorPointForPosition(false);
    node->setAnchorPoint({0.5f, 0.5f});

    addBorderBox(node, s, s, kSurfaceElevated, kBorderSubtle);

    auto* draw = CCDrawNode::create();
    ccColor4F lineCol = {155.0f / 255.0f, 155.0f / 255.0f, 163.0f / 255.0f, 1.0f};
    constexpr float m = 7.0f;
    draw->drawSegment({m, m}, {s - m, s - m}, 0.85f, lineCol);
    draw->drawSegment({m, s - m}, {s - m, m}, 0.85f, lineCol);
    node->addChild(draw, 2);
    return node;
}

std::string shortenPathForDisplay(std::string const& fullPath, size_t maxChars = 68) {
    if (fullPath.size() <= maxChars) return fullPath;
    return "..." + fullPath.substr(fullPath.size() - (maxChars - 3));
}

constexpr std::array<RealismPreset, 5> kPresetOrder = {
    RealismPreset::NaturalDesk,
    RealismPreset::FarBackground,
    RealismPreset::CloseStudio,
    RealismPreset::QuietNight,
    RealismPreset::Custom
};

} // namespace

// ---------------------------------------------------------------------------
// FlatSlider
// ---------------------------------------------------------------------------

FlatSlider* FlatSlider::create(
    float width,
    float minVal,
    float maxVal,
    float step,
    float initialVal,
    ValueCallback onChange
) {
    auto* ret = new FlatSlider();
    if (ret && ret->initSlider(width, minVal, maxVal, step, initialVal, std::move(onChange))) {
        ret->autorelease();
        return ret;
    }
    CC_SAFE_DELETE(ret);
    return nullptr;
}

bool FlatSlider::initSlider(
    float width,
    float minVal,
    float maxVal,
    float step,
    float initialVal,
    ValueCallback onChange
) {
    if (!CCLayer::init()) return false;

    m_trackWidth = width;
    m_min = minVal;
    m_max = maxVal > minVal ? maxVal : minVal + 1.0f;
    m_step = step;
    m_onChange = std::move(onChange);

    constexpr float hitH = 22.0f;
    this->ignoreAnchorPointForPosition(false);
    this->setAnchorPoint({0.0f, 0.5f});
    this->setContentSize({m_trackWidth, hitH});
    this->setTouchEnabled(true);

    m_trackBg = makeRect(m_trackWidth, 2.0f, kTrackBg);
    m_trackBg->setPosition({0.0f, (hitH - 2.0f) * 0.5f});
    this->addChild(m_trackBg, 0);

    m_trackFill = makeRect(1.0f, 2.0f, kAccentFill);
    m_trackFill->setPosition({0.0f, (hitH - 2.0f) * 0.5f});
    this->addChild(m_trackFill, 1);

    m_thumbBorder = makeRect(10.0f, 14.0f, kThumbBorder);
    m_thumbBorder->setAnchorPoint({0.5f, 0.5f});
    this->addChild(m_thumbBorder, 2);

    m_thumbFill = makeRect(8.0f, 12.0f, kThumbFill);
    m_thumbFill->setAnchorPoint({0.5f, 0.5f});
    this->addChild(m_thumbFill, 3);

    setValue(initialVal, false);
    return true;
}

void FlatSlider::registerWithTouchDispatcher() {
    if (!m_touchRegistered) {
        CCTouchDispatcher::get()->addTargetedDelegate(this, -504, true);
        m_touchRegistered = true;
    }
}

void FlatSlider::onExit() {
    if (m_touchRegistered) {
        CCTouchDispatcher::get()->removeDelegate(this);
        m_touchRegistered = false;
    }
    CCLayer::onExit();
}

bool FlatSlider::isEffectivelyVisible() {
    CCNode* node = this;
    while (node) {
        if (!node->isVisible()) return false;
        node = node->getParent();
    }
    return true;
}

bool FlatSlider::ccTouchBegan(CCTouch* touch, CCEvent*) {
    if (!touch || !isEffectivelyVisible()) return false;
    CCPoint local = this->convertToNodeSpace(touch->getLocation());
    CCSize size = this->getContentSize();
    if (local.x >= -10.0f && local.x <= size.width + 10.0f &&
        local.y >= -3.0f && local.y <= size.height + 3.0f) {
        m_dragging = true;
        updateFromTouch(touch);
        return true;
    }
    return false;
}

void FlatSlider::ccTouchMoved(CCTouch* touch, CCEvent*) {
    if (!m_dragging || !touch) return;
    updateFromTouch(touch);
}

void FlatSlider::ccTouchEnded(CCTouch* touch, CCEvent*) {
    if (!m_dragging) return;
    if (touch) updateFromTouch(touch);
    m_dragging = false;
}

void FlatSlider::ccTouchCancelled(CCTouch*, CCEvent*) {
    m_dragging = false;
}

void FlatSlider::updateFromTouch(CCTouch* touch) {
    CCPoint local = this->convertToNodeSpace(touch->getLocation());
    float t = std::clamp(local.x / m_trackWidth, 0.0f, 1.0f);
    setValue(m_min + t * (m_max - m_min), true);
}

void FlatSlider::setValue(float value, bool triggerCallback) {
    float v = std::clamp(value, m_min, m_max);
    if (m_step > 0.0f) {
        v = std::round((v - m_min) / m_step) * m_step + m_min;
        v = std::clamp(v, m_min, m_max);
    }

    bool changed = std::fabs(v - m_value) > 1e-5f;
    m_value = v;
    refreshVisuals();

    if (triggerCallback && changed && m_onChange) {
        m_onChange(m_value);
    }
}

void FlatSlider::refreshVisuals() {
    float t = (m_max > m_min) ? std::clamp((m_value - m_min) / (m_max - m_min), 0.0f, 1.0f) : 0.0f;
    float fillW = std::max(0.0f, m_trackWidth * t);
    float centerY = this->getContentSize().height * 0.5f;

    m_trackFill->setVisible(fillW > 0.5f);
    m_trackFill->setContentSize({std::max(1.0f, fillW), 2.0f});
    m_thumbBorder->setPosition({fillW, centerY});
    m_thumbFill->setPosition({fillW, centerY});
}

// ---------------------------------------------------------------------------
// SettingsPopup
// ---------------------------------------------------------------------------

SettingsPopup* SettingsPopup::create() {
    auto* ret = new SettingsPopup();
    if (ret && ret->init()) {
        ret->autorelease();
        return ret;
    }
    CC_SAFE_DELETE(ret);
    return nullptr;
}

bool SettingsPopup::init() {
    if (!Popup::init(kPopupW, kPopupH, "GJ_square01.png")) {
        return false;
    }

    if (m_bgSprite) m_bgSprite->setVisible(false);
    if (m_closeBtn) {
        m_closeBtn->setVisible(false);
        m_closeBtn->setEnabled(false);
    }
    if (m_buttonMenu) m_buttonMenu->setTouchPriority(-503);

    buildChrome();
    buildTabBar();
    buildTabs();
    buildFooter();

    refreshStatusText();
    refreshAllControlsFromSettings();
    switchTab(Tab::Engine);
    return true;
}

void SettingsPopup::buildChrome() {
    auto* panel = CCNode::create();
    panel->setContentSize({kPopupW, kPopupH});
    panel->setPosition({0.0f, 0.0f});
    addBorderBox(panel, kPopupW, kPopupH, kSurfaceBg, kBorderSubtle);
    m_mainLayer->addChild(panel, -1);

    auto* title = CCLabelBMFont::create("Realistic Clicks Engine", "chatFont.fnt");
    title->setAnchorPoint({0.0f, 0.5f});
    title->setColor(kTextPrimary);
    title->setScale(0.84f);
    title->setPosition({kPadX, kPopupH - 19.0f});
    m_mainLayer->addChild(title, 2);

    m_statusLabel = CCLabelBMFont::create("", "chatFont.fnt");
    m_statusLabel->setAnchorPoint({0.0f, 0.5f});
    m_statusLabel->setColor(kTextSecondary);
    m_statusLabel->setScale(0.45f);
    m_statusLabel->setPosition({kPadX, kPopupH - 33.0f});
    m_mainLayer->addChild(m_statusLabel, 2);

    auto* closeBtn = CCMenuItemExt::createSpriteExtra(
        makeCloseIconVisual(),
        [this](auto*) { this->onClose(nullptr); }
    );
    closeBtn->setPosition({kPopupW - kPadX - 11.0f, kPopupH - 22.0f});
    m_buttonMenu->addChild(closeBtn);

    auto* headerRule = makeRect(kPopupW - kPadX * 2.0f, 1.0f, kBorderSubtle);
    headerRule->setPosition({kPadX, kPopupH - 43.0f});
    m_mainLayer->addChild(headerRule, 2);
}

void SettingsPopup::buildTabBar() {
    static constexpr std::array<char const*, kTabCount> kNames = {
        "Engine", "Depth & EQ", "Room & Glue", "Humanize"
    };
    constexpr float tabW = 94.0f;
    constexpr float gap = 8.0f;
    constexpr float tabY = kPopupH - 57.0f;

    for (size_t i = 0; i < kTabCount; ++i) {
        float centerX = kPadX + tabW * 0.5f + static_cast<float>(i) * (tabW + gap);

        auto* label = CCLabelBMFont::create(kNames[i], "chatFont.fnt");
        label->setColor(kTextMuted);
        label->limitLabelWidth(tabW - 8.0f, 0.55f, 0.36f);
        m_tabLabels[i] = label;

        auto* hitNode = CCNode::create();
        hitNode->setContentSize({tabW, 20.0f});
        hitNode->ignoreAnchorPointForPosition(false);
        hitNode->setAnchorPoint({0.5f, 0.5f});
        label->setPosition({tabW * 0.5f, 10.5f});
        hitNode->addChild(label);

        auto* btn = CCMenuItemExt::createSpriteExtra(
            hitNode,
            [this, i](auto*) { switchTab(static_cast<Tab>(i)); }
        );
        btn->setPosition({centerX, tabY});
        m_buttonMenu->addChild(btn);

        auto* underline = makeRect(tabW - 10.0f, 2.0f, kAccentFill);
        underline->setAnchorPoint({0.5f, 0.0f});
        underline->setPosition({centerX, tabY - 12.0f});
        m_mainLayer->addChild(underline, 3);
        m_tabUnderlines[i] = underline;
    }

    auto* tabRule = makeRect(kPopupW - kPadX * 2.0f, 1.0f, kRowDivider);
    tabRule->setPosition({kPadX, tabY - 12.0f});
    m_mainLayer->addChild(tabRule, 2);
}

void SettingsPopup::buildTabs() {
    for (size_t i = 0; i < kTabCount; ++i) {
        auto* container = CCNode::create();
        container->setContentSize({kPopupW, kPopupH});
        container->setPosition({0.0f, 0.0f});
        m_mainLayer->addChild(container, 5);
        m_tabContainers[i] = container;

        auto* menu = CCMenu::create();
        menu->setPosition({0.0f, 0.0f});
        menu->setContentSize({kPopupW, kPopupH});
        menu->setTouchPriority(-503);
        container->addChild(menu, 10);
        m_contentMenus[i] = menu;
    }

    // Tab 0: Engine (Enable, Preset selector, Master Volume, Releases, Tuck, Active Pack selector)
    {
        auto* tab = m_tabContainers[0];
        addToggleRow(0, 200.0f, "Custom Clicks", "enabled", false);
        addToggleRow(0, 178.0f, "Release Sounds", "releases-enabled", false);
        addToggleRow(0, 156.0f, "Tuck With Music", "tuck-with-music", true);
        addRowDivider(tab, 143.0f);
        addSliderRow(0, 127.0f, "Master Volume", "base-volume", 0.0f, 2.0f, 0.02f, false,
            [](float v) { return fmt::format("{:.0f}%", v * 100.0f); });
        addRowDivider(tab, 111.0f);

        // Realism Preset selector
        auto* presetTitle = CCLabelBMFont::create("Realism Preset", "chatFont.fnt");
        presetTitle->setAnchorPoint({0.0f, 0.5f});
        presetTitle->setColor(kTextSecondary);
        presetTitle->setScale(0.53f);
        presetTitle->setPosition({kRowLabelX, 95.0f});
        tab->addChild(presetTitle, 2);

        auto* pPrev = CCMenuItemExt::createSpriteExtra(
            makeFlatButtonVisual("<", 24.0f, 20.0f, kSurfaceElevated, kBorderSubtle, kTextPrimary, 0.55f),
            [this](auto*) { this->onSwitchPreset(-1); }
        );
        pPrev->setPosition({kSliderX + 12.0f, 95.0f});
        m_contentMenus[0]->addChild(pPrev);

        m_activePresetLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_activePresetLabel->setAnchorPoint({0.5f, 0.5f});
        m_activePresetLabel->setColor(kTextPrimary);
        m_activePresetLabel->setPosition({kSliderX + kSliderW * 0.5f + 22.0f, 95.0f});
        tab->addChild(m_activePresetLabel, 2);

        auto* pNext = CCMenuItemExt::createSpriteExtra(
            makeFlatButtonVisual(">", 24.0f, 20.0f, kSurfaceElevated, kBorderSubtle, kTextPrimary, 0.55f),
            [this](auto*) { this->onSwitchPreset(1); }
        );
        pNext->setPosition({kValueRightX - 12.0f, 95.0f});
        m_contentMenus[0]->addChild(pNext);

        // Active Pack selector
        auto* packTitle = CCLabelBMFont::create("Active Pack", "chatFont.fnt");
        packTitle->setAnchorPoint({0.0f, 0.5f});
        packTitle->setColor(kTextSecondary);
        packTitle->setScale(0.53f);
        packTitle->setPosition({kRowLabelX, 69.0f});
        tab->addChild(packTitle, 2);

        auto* kPrev = CCMenuItemExt::createSpriteExtra(
            makeFlatButtonVisual("<", 24.0f, 20.0f, kSurfaceElevated, kBorderSubtle, kTextPrimary, 0.55f),
            [this](auto*) { this->onSwitchPack(-1); }
        );
        kPrev->setPosition({kSliderX + 12.0f, 69.0f});
        m_contentMenus[0]->addChild(kPrev);

        m_activePackLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_activePackLabel->setAnchorPoint({0.5f, 0.5f});
        m_activePackLabel->setColor(kTextPrimary);
        m_activePackLabel->setPosition({kSliderX + kSliderW * 0.5f + 22.0f, 69.0f});
        tab->addChild(m_activePackLabel, 2);

        auto* kNext = CCMenuItemExt::createSpriteExtra(
            makeFlatButtonVisual(">", 24.0f, 20.0f, kSurfaceElevated, kBorderSubtle, kTextPrimary, 0.55f),
            [this](auto*) { this->onSwitchPack(1); }
        );
        kNext->setPosition({kValueRightX - 12.0f, 69.0f});
        m_contentMenus[0]->addChild(kNext);

        std::string dirStr = PackManager::pathToUtf8(AudioEngine::get().packManager().packsDir());
        if (dirStr.empty()) {
            dirStr = PackManager::pathToUtf8(Mod::get()->getConfigDir(true) / "packs");
        }
        m_packPathLabel = CCLabelBMFont::create(shortenPathForDisplay(dirStr).c_str(), "chatFont.fnt");
        m_packPathLabel->setAnchorPoint({0.0f, 0.5f});
        m_packPathLabel->setColor(kTextMuted);
        m_packPathLabel->limitLabelWidth(kPopupW - kPadX * 2.0f, 0.40f, 0.28f);
        m_packPathLabel->setPosition({kRowLabelX, 50.0f});
        tab->addChild(m_packPathLabel, 2);
    }

    // Tab 1: Depth & EQ (Stages 1, 2, 3 + Background Depth macro)
    {
        auto* tab = m_tabContainers[1];
        addSliderRow(1, 196.0f, "Background Depth", "background-depth", 0.0f, 100.0f, 1.0f, true,
            [](float v) { return fmt::format("{:.0f}%", v); });
        addRowDivider(tab, 179.0f);
        addSliderRow(1, 161.0f, "Low-Pass Muffle", "lowpass-hz", 1800.0f, 22000.0f, 100.0f, true,
            [](float v) { return fmt::format("{:.0f} Hz", v); });
        addSliderRow(1, 134.0f, "High-Pass Cut", "highpass-hz", 20.0f, 220.0f, 2.0f, true,
            [](float v) { return fmt::format("{:.0f} Hz", v); });
        addSliderRow(1, 107.0f, "Desk Body (225Hz)", "desk-body-db", 0.0f, 4.0f, 0.1f, true,
            [](float v) { return fmt::format("+{:.1f} dB", v); });
        addSliderRow(1, 80.0f, "Mid Scoop (3.1kHz)", "mid-scoop-db", -6.0f, 0.0f, 0.1f, true,
            [](float v) { return fmt::format("{:.1f} dB", v); });
        addSliderRow(1, 53.0f, "Mic Warmth", "mic-warmth", 0.0f, 100.0f, 1.0f, true,
            [](float v) { return fmt::format("{:.0f}%", v); });
    }

    // Tab 2: Room & Glue (Stages 5, 6, 7)
    {
        auto* tab = m_tabContainers[2];
        addToggleRow(2, 198.0f, "Glue Compressor", "glue-enabled", true);
        addRowDivider(tab, 184.0f);
        addSliderRow(2, 166.0f, "Glue Strength", "glue-amount", 0.0f, 100.0f, 1.0f, true,
            [](float v) { return fmt::format("{:.0f}%", v); });
        addSliderRow(2, 138.0f, "Room Reverb Mix", "room-reverb-mix", 0.0f, 100.0f, 1.0f, true,
            [](float v) { return fmt::format("{:.0f}%", v); });
        addSliderRow(2, 110.0f, "Room Decay", "reverb-decay-s", 0.15f, 0.60f, 0.01f, true,
            [](float v) { return fmt::format("{:.2f} s", v); });
        addSliderRow(2, 82.0f, "Stereo Mic Offset", "stereo-mic-offset", -1.0f, 1.0f, 0.02f, true,
            [](float v) { return fmt::format("{:+.2f}", v); });
        addToggleRow(2, 55.0f, "Debug Acoustic Log", "debug-acoustic-log", false);
    }

    // Tab 3: Humanize (Performance Engine)
    {
        auto* tab = m_tabContainers[3];
        addToggleRow(3, 200.0f, "CPS Scaling", "cps-scaling-enabled", true);
        addToggleRow(3, 178.0f, "Hold-Aware Release", "hold-aware-release", true);
        addToggleRow(3, 156.0f, "Dual P1/P2 Pan", "dual-pan-separation", false);
        addRowDivider(tab, 143.0f);
        addSliderRow(3, 127.0f, "Humanization", "humanization", 0.0f, 100.0f, 1.0f, true,
            [](float v) { return fmt::format("{:.0f}%", v); });
        addSliderRow(3, 102.0f, "CPS Strength", "cps-scaling-strength", 0.0f, 100.0f, 1.0f, true,
            [](float v) { return fmt::format("{:.0f}%", v); });
        addSliderRow(3, 77.0f, "Release Balance", "release-volume-ratio", 0.0f, 1.5f, 0.02f, true,
            [](float v) { return fmt::format("{:.0f}%", v * 100.0f); });
        addSliderRow(3, 52.0f, "Micro-Timing", "micro-timing-ms", 0.0f, 3.0f, 0.1f, false,
            [](float v) { return fmt::format("{:.1f} ms", v); });
    }
}

void SettingsPopup::buildFooter() {
    auto* footerRule = makeRect(kPopupW - kPadX * 2.0f, 1.0f, kBorderSubtle);
    footerRule->setPosition({kPadX, 39.0f});
    m_mainLayer->addChild(footerRule, 2);

    constexpr float btnH = 24.0f;
    constexpr float btnY = 19.5f;

    auto* reloadBtn = CCMenuItemExt::createSpriteExtra(
        makeFlatButtonVisual("Reload Pack", 114.0f, btnH, kSurfaceElevated, kBorderSubtle, kTextPrimary),
        [this](auto* sender) { this->onReloadPack(sender); }
    );
    reloadBtn->setPosition({kPadX + 57.0f, btnY});
    m_buttonMenu->addChild(reloadBtn);

    auto* testBtn = CCMenuItemExt::createSpriteExtra(
        makeFlatButtonVisual("Test Click", 100.0f, btnH, kSurfaceElevated, kBorderSubtle, kTextPrimary),
        [this](auto* sender) { this->onTestClick(sender); }
    );
    testBtn->setPosition({kPadX + 114.0f + 10.0f + 50.0f, btnY});
    m_buttonMenu->addChild(testBtn);

    auto* tuneBtn = CCMenuItemExt::createSpriteExtra(
        makeFlatButtonVisual("Auto-Tune Pack", 126.0f, btnH, kSurfacePrimary, kAccentFill, kTextPrimary),
        [this](auto* sender) { this->onAutoTunePack(sender); }
    );
    tuneBtn->setPosition({kPopupW - kPadX - 63.0f, btnY});
    m_buttonMenu->addChild(tuneBtn);
}

void SettingsPopup::addRowDivider(CCNode* parent, float y) {
    auto* div = makeRect(kPopupW - kPadX * 2.0f, 1.0f, kRowDivider);
    div->setPosition({kPadX, y});
    parent->addChild(div, 1);
}

void SettingsPopup::markPresetCustomIfNeeded() {
    auto* mod = Mod::get();
    if (!mod) return;
    if (mod->getSettingValue<std::string>("realism-preset") != "Custom") {
        mod->setSettingValue<std::string>("realism-preset", "Custom");
        refreshPresetSelectorLabel();
    }
}

void SettingsPopup::addSliderRow(
    size_t tabIdx,
    float y,
    char const* label,
    char const* settingKey,
    float minVal,
    float maxVal,
    float step,
    bool marksCustom,
    std::function<std::string(float)> formatter
) {
    auto* parent = m_tabContainers[tabIdx];
    auto* nameLbl = CCLabelBMFont::create(label, "chatFont.fnt");
    nameLbl->setAnchorPoint({0.0f, 0.5f});
    nameLbl->setColor(kTextSecondary);
    nameLbl->limitLabelWidth(146.0f, 0.52f, 0.34f);
    nameLbl->setPosition({kRowLabelX, y});
    parent->addChild(nameLbl, 2);

    auto* valLbl = CCLabelBMFont::create("", "chatFont.fnt");
    valLbl->setAnchorPoint({1.0f, 0.5f});
    valLbl->setColor(kTextPrimary);
    valLbl->setScale(0.52f);
    valLbl->setPosition({kValueRightX, y});
    parent->addChild(valLbl, 2);

    std::string keyCopy = settingKey;
    auto fmtCopy = formatter;
    auto* slider = FlatSlider::create(
        kSliderW,
        minVal,
        maxVal,
        step,
        static_cast<float>(Mod::get()->getSettingValue<double>(settingKey)),
        [this, keyCopy, valLbl, fmtCopy, marksCustom](float v) {
            if (auto* mod = Mod::get()) {
                mod->setSettingValue<double>(keyCopy, static_cast<double>(v));
            }
            if (marksCustom) {
                markPresetCustomIfNeeded();
            }
            AudioEngine::get().syncParamsFromSettings();
            if (valLbl && fmtCopy) {
                valLbl->setString(fmtCopy(v).c_str());
            }
        }
    );
    slider->setPosition({kSliderX, y});
    parent->addChild(slider, 4);

    m_sliders.push_back(SliderBinding{
        .key = std::move(keyCopy),
        .slider = slider,
        .valueLabel = valLbl,
        .format = std::move(formatter)
    });
}

void SettingsPopup::addToggleRow(
    size_t tabIdx,
    float y,
    char const* label,
    char const* settingKey,
    bool marksCustom
) {
    auto* parent = m_tabContainers[tabIdx];
    auto* nameLbl = CCLabelBMFont::create(label, "chatFont.fnt");
    nameLbl->setAnchorPoint({0.0f, 0.5f});
    nameLbl->setColor(kTextSecondary);
    nameLbl->limitLabelWidth(160.0f, 0.53f, 0.34f);
    nameLbl->setPosition({kRowLabelX, y});
    parent->addChild(nameLbl, 2);

    auto* stateLbl = CCLabelBMFont::create("ON", "chatFont.fnt");
    stateLbl->setAnchorPoint({1.0f, 0.5f});
    stateLbl->setColor(kTextPrimary);
    stateLbl->setScale(0.47f);
    stateLbl->setPosition({kValueRightX - 38.0f, y});
    parent->addChild(stateLbl, 2);

    constexpr float tw = 30.0f;
    constexpr float th = 14.0f;

    auto* visual = CCNode::create();
    visual->setContentSize({tw, th});
    visual->ignoreAnchorPointForPosition(false);
    visual->setAnchorPoint({0.5f, 0.5f});

    auto* border = makeRect(tw, th, kBorderSubtle);
    visual->addChild(border, 0);

    auto* track = makeRect(tw - 2.0f, th - 2.0f, kTrackBg);
    track->setPosition({1.0f, 1.0f});
    visual->addChild(track, 1);

    auto* knob = makeRect(10.0f, 10.0f, kThumbFill);
    knob->setPosition({2.0f, 2.0f});
    visual->addChild(knob, 2);

    std::string keyCopy = settingKey;
    size_t idx = m_toggles.size();

    auto* toggleBtn = CCMenuItemExt::createSpriteExtra(
        visual,
        [this, keyCopy, idx, marksCustom](auto*) {
            auto* mod = Mod::get();
            if (!mod) return;
            bool next = !mod->getSettingValue<bool>(keyCopy);
            mod->setSettingValue<bool>(keyCopy, next);
            if (marksCustom) {
                markPresetCustomIfNeeded();
            }
            AudioEngine::get().syncParamsFromSettings();
            if (idx < m_toggles.size()) {
                updateToggleVisual(m_toggles[idx], next);
            }
        }
    );
    toggleBtn->setPosition({kValueRightX - tw * 0.5f, y});
    m_contentMenus[tabIdx]->addChild(toggleBtn);

    m_toggles.push_back(ToggleBinding{
        .key = std::move(keyCopy),
        .track = track,
        .border = border,
        .knob = knob,
        .stateLabel = stateLbl
    });
}

void SettingsPopup::updateToggleVisual(ToggleBinding const& binding, bool on) {
    if (binding.track) {
        binding.track->setColor({on ? kAccentFill.r : kTrackBg.r, on ? kAccentFill.g : kTrackBg.g, on ? kAccentFill.b : kTrackBg.b});
    }
    if (binding.border) {
        binding.border->setColor({on ? kAccentFill.r : kBorderSubtle.r, on ? kAccentFill.g : kBorderSubtle.g, on ? kAccentFill.b : kBorderSubtle.b});
    }
    if (binding.knob) {
        binding.knob->setPosition({on ? 18.0f : 2.0f, 2.0f});
    }
    if (binding.stateLabel) {
        binding.stateLabel->setString(on ? "ON" : "OFF");
        binding.stateLabel->setColor(on ? kTextPrimary : kTextMuted);
    }
}

void SettingsPopup::switchTab(Tab tab) {
    m_activeTab = tab;
    for (size_t i = 0; i < kTabCount; ++i) {
        bool active = (static_cast<size_t>(tab) == i);
        if (m_tabContainers[i]) m_tabContainers[i]->setVisible(active);
        if (m_contentMenus[i]) m_contentMenus[i]->setEnabled(active);
        if (m_tabLabels[i]) m_tabLabels[i]->setColor(active ? kTextPrimary : kTextMuted);
        if (m_tabUnderlines[i]) m_tabUnderlines[i]->setVisible(active);
    }
}

void SettingsPopup::refreshAllControlsFromSettings() {
    auto* mod = Mod::get();
    if (!mod) return;

    for (auto const& s : m_sliders) {
        float val = static_cast<float>(mod->getSettingValue<double>(s.key));
        if (s.slider) s.slider->setValue(val, false);
        if (s.valueLabel && s.format) s.valueLabel->setString(s.format(val).c_str());
    }
    for (auto const& t : m_toggles) {
        updateToggleVisual(t, mod->getSettingValue<bool>(t.key));
    }
    refreshPresetSelectorLabel();
    refreshPackSelectorLabel();
}

void SettingsPopup::refreshStatusText() {
    auto const& stats = AudioEngine::get().packManager().lastStats();
    std::string status = fmt::format(
        "{} clicks / {} releases | {:.1f} MB",
        stats.clicksLoaded,
        stats.releasesLoaded,
        stats.memoryMb
    );
    if (stats.clicksFailed + stats.releasesFailed > 0) {
        status += fmt::format(" | {} skipped", stats.clicksFailed + stats.releasesFailed);
    }
    if (m_statusLabel) m_statusLabel->setString(status.c_str());
}

void SettingsPopup::refreshPresetSelectorLabel() {
    if (!m_activePresetLabel) return;
    auto* mod = Mod::get();
    std::string name = mod ? mod->getSettingValue<std::string>("realism-preset") : "Natural Desk (Background)";
    m_activePresetLabel->setString(name.c_str());
    m_activePresetLabel->limitLabelWidth(174.0f, 0.48f, 0.30f);
}

void SettingsPopup::refreshPackSelectorLabel() {
    if (!m_activePackLabel) return;
    auto const* active = AudioEngine::get().packManager().activePack();
    std::string label = active ? active->name : "None";
    m_activePackLabel->setString(label.c_str());
    m_activePackLabel->limitLabelWidth(174.0f, 0.48f, 0.30f);
}

void SettingsPopup::onSwitchPreset(int delta) {
    auto* mod = Mod::get();
    if (!mod) return;

    RealismPreset curPreset = AudioEngine::presetFromString(
        mod->getSettingValue<std::string>("realism-preset")
    );
    int cur = static_cast<int>(curPreset);
    int n = static_cast<int>(kPresetOrder.size());
    RealismPreset next = kPresetOrder[((cur + delta) % n + n) % n];

    AudioEngine::applyPresetToModSettings(next);
    AudioEngine::get().syncParamsFromSettings();
    refreshAllControlsFromSettings();

    Notification::create(
        fmt::format("Preset: {}", AudioEngine::presetToString(next)),
        NotificationIcon::Info,
        1.6f
    )->show();
}

void SettingsPopup::onSwitchPack(int delta) {
    auto& pm = AudioEngine::get().packManager();
    pm.refreshPackList();
    auto const& packs = pm.availablePacks();
    if (packs.empty()) return;

    int cur = 0;
    for (size_t i = 0; i < packs.size(); ++i) {
        if (packs[i].id == pm.activePackId()) {
            cur = static_cast<int>(i);
            break;
        }
    }
    int n = static_cast<int>(packs.size());
    int next = ((cur + delta) % n + n) % n;
    pm.setActivePackId(packs[next].id);

    auto stats = AudioEngine::get().reloadPack();
    refreshStatusText();
    refreshPackSelectorLabel();
    Notification::create(
        fmt::format("{}: {} clicks, {} releases", packs[next].name, stats.clicksLoaded, stats.releasesLoaded),
        NotificationIcon::Info,
        1.8f
    )->show();
}

void SettingsPopup::onReloadPack(CCObject*) {
    auto stats = AudioEngine::get().reloadPack();
    refreshStatusText();
    refreshPackSelectorLabel();

    std::string msg = fmt::format(
        "Loaded {} clicks, {} releases",
        stats.clicksLoaded,
        stats.releasesLoaded
    );
    if (stats.clicksFailed + stats.releasesFailed > 0) {
        msg += fmt::format(" ({} invalid)", stats.clicksFailed + stats.releasesFailed);
    }
    Notification::create(msg, NotificationIcon::Info, 2.0f)->show();
}

void SettingsPopup::onAutoTunePack(CCObject*) {
    PackAnalysisReport report = PackAnalyzer::analyzeAndApply();
    refreshAllControlsFromSettings();
    refreshStatusText();

    FLAlertLayer::create("Auto-Tune Report", report.toAlertText(), "OK")->show();
}

void SettingsPopup::onTestClick(CCObject*) {
    if (!AudioEngine::get().playTestClick()) {
        Notification::create(
            "No click samples loaded in active pack",
            NotificationIcon::Warning,
            2.2f
        )->show();
    }
}

CCNode* createMinimalPauseIcon() {
    constexpr float s = 26.0f;
    auto* container = CCNode::create();
    container->setContentSize({s, s});
    container->ignoreAnchorPointForPosition(false);
    container->setAnchorPoint({0.5f, 0.5f});

    addBorderBox(container, s, s, kSurfaceElevated, kBorderSubtle);

    auto* draw = CCDrawNode::create();
    ccColor4F col = {226.0f / 255.0f, 226.0f / 255.0f, 230.0f / 255.0f, 1.0f};
    constexpr float baseY = 13.0f;
    draw->drawSegment({7.0f, baseY - 2.5f},  {7.0f, baseY + 2.5f},  1.0f, col);
    draw->drawSegment({11.0f, baseY - 6.5f}, {11.0f, baseY + 6.5f}, 1.0f, col);
    draw->drawSegment({15.0f, baseY - 4.0f}, {15.0f, baseY + 4.0f}, 1.0f, col);
    draw->drawSegment({19.0f, baseY - 1.5f}, {19.0f, baseY + 1.5f}, 1.0f, col);
    container->addChild(draw, 2);

    return container;
}

} // namespace rce
