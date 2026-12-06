// UI: HUD overlay, control popup (F6) and a compact macro editor popup.
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include "Runtime.hpp"

using namespace geode::prelude;
using namespace mbgd;

namespace mbgd {

void updateOverlay(PlayLayer* pl) {
    auto& rt = Runtime::get();
    static CCLabelBMFont* label = nullptr; static int counter = 0;
    if (!rt.botActive() || rt.renderActive) { if (label) label->setVisible(false); return; }
    if (!label || label->getParent() != pl) {
        label = CCLabelBMFont::create("", "chatFont.fnt");
        label->setAnchorPoint({0.f, 1.f}); label->setScale(0.5f); label->setZOrder(10001);
        label->setPosition(6.f, CCDirector::get()->getWinSize().height - 6.f);
        pl->addChild(label);
    }
    label->setVisible(true);
    if (++counter % 4) return;                                   // text changes are cheap but not free
    const auto s = rt.engine.status();
    const char* mode = s.mode == mb::Mode::Record ? "REC" : s.mode == mb::Mode::Replay ? "PLAY" : "IDLE";
    std::string t = fmt::format("{} tick {}  {} TPS  x{:.2f}{}{}", mode, s.tick, s.tps, s.speed,
                                s.locked ? "  [TPS LOCKED]" : "", s.paused ? "  [PAUSED]" : "");
    if (s.substep) t += fmt::format("\nsubstep x{}", s.subdivisions);
    if (s.lagging) t += "\nCANNOT KEEP UP";
    if (s.desync) t += fmt::format("\nDESYNC at tick {}", *s.desync);
    label->setString(t.c_str());
}

} // namespace mbgd

namespace {

// ------------------------------------------------------------------ editor -------------
class EditorPopup : public geode::Popup {
protected:
    CCMenu* rows_ = nullptr; CCLabelBMFont* info_ = nullptr;
    size_t page_ = 0, sel_ = SIZE_MAX;
    static constexpr size_t kRows = 8;

    bool init() {
        if (!Popup::init(360.f, 270.f)) return false;
        setTitle("Macro Editor");
        info_ = CCLabelBMFont::create("", "chatFont.fnt"); info_->setScale(0.55f);
        m_mainLayer->addChildAtPosition(info_, Anchor::Top, {0.f, -38.f});
        rows_ = CCMenu::create(); rows_->setContentSize({300.f, 120.f});
        rows_->setLayout(ColumnLayout::create()->setAxisReverse(true)->setGap(2.f)->setAutoScale(false));
        m_mainLayer->addChildAtPosition(rows_, Anchor::Center, {0.f, 18.f});
        auto* ops = CCMenu::create(); ops->setContentSize({330.f, 60.f});
        ops->setLayout(RowLayout::create()->setGrowCrossAxis(true)->setCrossAxisOverflow(false)->setGap(4.f));
        auto add = [&](const char* txt, SEL_MenuHandler h) {
            ops->addChild(CCMenuItemSpriteExtra::create(ButtonSprite::create(txt, 40, true, "bigFont.fnt", "GJ_button_04.png", 22.f, .5f), this, h));
        };
        add("Del", menu_selector(EditorPopup::onDel)); add("-1t", menu_selector(EditorPopup::onLeft));
        add("+1t", menu_selector(EditorPopup::onRight)); add("Snap", menu_selector(EditorPopup::onSnap));
        add("Trim>", menu_selector(EditorPopup::onTrim)); add("Undo", menu_selector(EditorPopup::onUndo));
        add("Redo", menu_selector(EditorPopup::onRedo)); add("Go", menu_selector(EditorPopup::onGo));
        add("<", menu_selector(EditorPopup::onPrev)); add(">", menu_selector(EditorPopup::onNext));
        ops->updateLayout();
        m_mainLayer->addChildAtPosition(ops, Anchor::Bottom, {0.f, 36.f});
        refresh();
        return true;
    }
    mb::Macro& macro() { return Runtime::get().engine.macroMut(); }
    bool canEdit() {
        if (Runtime::get().engine.mode() == mb::Mode::Record) { Notification::create("Stop recording first", NotificationIcon::Warning, 1.f)->show(); return false; }
        return sel_ < macro().inputs.size();
    }
    void commit(std::vector<mb::Input> next) {
        auto& rt = Runtime::get();
        rt.history.commit(macro(), std::move(next)); rt.engine.onMacroEdited(); refresh();
    }
    void refresh() {
        rows_->removeAllChildren();
        auto& m = macro(); const size_t n = m.inputs.size(); const size_t pages = std::max<size_t>(1, (n + kRows - 1) / kRows);
        page_ = std::min(page_, pages - 1);
        info_->setString(fmt::format("{} inputs  page {}/{}  substep x{}", n, page_ + 1, pages, m.header.subdivisions()).c_str());
        for (size_t i = page_ * kRows; i < std::min(n, (page_ + 1) * kRows); ++i) {
            const auto& in = m.inputs[i];
            auto txt = fmt::format("#{}  t={}{}  P{}  {}", i, in.tick, in.sub ? fmt::format(" +{}", in.sub) : "", in.p2 ? 2 : 1, in.down ? "down" : "up");
            auto* spr = ButtonSprite::create(txt.c_str(), 300, true, "chatFont.fnt", i == sel_ ? "GJ_button_02.png" : "GJ_button_01.png", 14.f, .5f);
            auto* btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(EditorPopup::onRow)); btn->setTag(static_cast<int>(i));
            rows_->addChild(btn);
        }
        rows_->updateLayout();
    }
    void onRow(CCObject* s) { sel_ = static_cast<size_t>(static_cast<CCNode*>(s)->getTag()); refresh(); }
    void onPrev(CCObject*) { if (page_) { --page_; refresh(); } }
    void onNext(CCObject*) { ++page_; refresh(); }
    void onDel(CCObject*) { if (canEdit()) { commit(mb::ops::erase(macro(), sel_)); } }
    void onLeft(CCObject*) { if (canEdit()) commit(mb::ops::shift(macro(), sel_, sel_, -1)); }
    void onRight(CCObject*) { if (canEdit()) commit(mb::ops::shift(macro(), sel_, sel_, +1)); }
    void onSnap(CCObject*) { if (canEdit()) commit(mb::ops::snapToTick(macro(), sel_, sel_)); }
    void onTrim(CCObject*) { if (canEdit()) commit(mb::ops::trimAfter(macro(), macro().inputs[sel_].tick)); }
    void onUndo(CCObject*) { auto& rt = Runtime::get(); if (rt.history.undo(macro())) { rt.engine.onMacroEdited(); refresh(); } }
    void onRedo(CCObject*) { auto& rt = Runtime::get(); if (rt.history.redo(macro())) { rt.engine.onMacroEdited(); refresh(); } }
    void onGo(CCObject*) { if (sel_ < macro().inputs.size()) { doGoto(macro().inputs[sel_].tick); onClose(nullptr); } }
public:
    static EditorPopup* create() {
        auto* r = new EditorPopup();
        if (r->init()) { r->autorelease(); return r; }
        delete r; return nullptr;
    }
};

// ------------------------------------------------------------------ control menu ----------
class MenuPopup : public geode::Popup {
protected:
    bool init() {
        if (!Popup::init(340.f, 230.f)) return false;
        setTitle("Macro Bot");
        auto* menu = CCMenu::create(); menu->setContentSize({320.f, 150.f});
        menu->setLayout(RowLayout::create()->setGrowCrossAxis(true)->setCrossAxisOverflow(false)->setGap(6.f));
        auto add = [&](const char* txt, SEL_MenuHandler h) {
            menu->addChild(CCMenuItemSpriteExtra::create(ButtonSprite::create(txt, 90, true, "bigFont.fnt", "GJ_button_01.png", 28.f, .55f), this, h));
        };
        add("Record", menu_selector(MenuPopup::onRecord)); add("Replay", menu_selector(MenuPopup::onReplay));
        add("Stop", menu_selector(MenuPopup::onStop));     add("Pause", menu_selector(MenuPopup::onPause));
        add("Step <", menu_selector(MenuPopup::onBack));   add("Step >", menu_selector(MenuPopup::onFwd));
        add("Save", menu_selector(MenuPopup::onSave));     add("Load", menu_selector(MenuPopup::onLoad));
        add("Hitbox", menu_selector(MenuPopup::onHitbox)); add("Render", menu_selector(MenuPopup::onRender));
        add("Editor", menu_selector(MenuPopup::onEditor)); add("Settings", menu_selector(MenuPopup::onSettings));
        menu->updateLayout();
        m_mainLayer->addChildAtPosition(menu, Anchor::Center, {0.f, -6.f});
        return true;
    }
    void closeThen(std::function<void()> f) { onClose(nullptr); f(); }
    void onRecord(CCObject*) { closeThen(doRecord); }
    void onReplay(CCObject*) { closeThen(doReplay); }
    void onStop(CCObject*) { doStop(); }
    void onPause(CCObject*) { doPause(); }
    void onBack(CCObject*) { doStep(-1); }
    void onFwd(CCObject*) { doStep(+1); }
    void onSave(CCObject*) { doSave(); }
    void onLoad(CCObject*) { doLoad(); }
    void onHitbox(CCObject*) { auto& rt = Runtime::get(); rt.hb.enabled = !rt.hb.enabled; }
    void onRender(CCObject*) { closeThen([] { auto& rt = Runtime::get(); rt.renderActive ? stopRender() : startRender(); }); }
    void onEditor(CCObject*) { EditorPopup::create()->show(); }
    void onSettings(CCObject*) { openSettingsPopup(Mod::get(), false); }
public:
    static MenuPopup* create() {
        auto* r = new MenuPopup();
        if (r->init()) { r->autorelease(); return r; }
        delete r; return nullptr;
    }
};

} // namespace

namespace mbgd {
void openMenu() { if (auto* p = MenuPopup::create()) p->show(); }
void openEditor() { if (auto* p = EditorPopup::create()) p->show(); }
} // namespace mbgd
