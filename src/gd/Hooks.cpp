// Hooks: the glue between Geometry Dash and the engine (written for Geode 6.x / GD 2.2091).
// Every "VERIFY" marks a binding/signature/field written from memory of the 2.208x bindings; check it against your SDK.
#include <Geode/Geode.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <asp/fs/std.hpp>
#include <fstream>
#include <iterator>
#include "GdGame.hpp"
#include "Runtime.hpp"

using namespace geode::prelude;
using namespace mbgd;

namespace {

// Geode 6 returns asp::fs::Path from Mod::getSaveDir(); convert to std::filesystem only for plain file IO.
std::filesystem::path macroPath() {
    asp::fs::Path dir = Mod::get()->getSaveDir() / "macros";
    std::filesystem::path stdDir = dir.toStdPath().unwrapOr(std::filesystem::path{});   // Result<std::filesystem::path>
    std::error_code ec; std::filesystem::create_directories(stdDir, ec);
    auto* pl = PlayLayer::get();
    int id = pl && pl->m_level ? static_cast<int>(pl->m_level->m_levelID.value()) : 0;
    return stdDir / (std::to_string(id) + ".mbot");
}

void notify(const std::string& s) { Notification::create(s, NotificationIcon::None, 1.2f)->show(); }

void saveMacro() {
    auto bytes = Runtime::get().engine.macro().serialize();
    std::ofstream f(macroPath(), std::ios::binary);
    if (f) f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    notify(f ? "Macro saved" : "Save failed");
}
void loadMacro() {
    auto& rt = Runtime::get();
    if (rt.engine.mode() != mb::Mode::Idle) return notify("Stop first");
    std::ifstream f(macroPath(), std::ios::binary);
    if (!f) return notify("No macro for this level");
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto m = mb::Macro::deserialize(data.data(), data.size());
    if (!m) return notify("Macro file is corrupt");
    rt.engine.macroMut() = *m; rt.history.clear();
    notify("Macro loaded: " + std::to_string(m->inputs.size()) + " inputs");
}

void startRecord() {
    auto& rt = Runtime::get(); auto* pl = PlayLayer::get();
    if (!pl) return;
    rt.syncSettings();
    rt.engine.setLevel(static_cast<uint32_t>(pl->m_level->m_levelID.value()), 2091, 0);
    rt.engine.startRecord(); rt.history.clear(); rt.cpInfo.clear();
    pl->resetLevel();                                   // resetLevel hook calls onFullRestart + onRunStart
    notify("Recording (TPS locked)");
}
void startReplay() {
    auto& rt = Runtime::get(); auto* pl = PlayLayer::get();
    if (!pl || rt.engine.macro().inputs.empty()) return notify("No macro");
    mb::Macro m = rt.engine.macro();
    rt.engine.startReplay(std::move(m));
    pl->resetLevel();
    notify("Replaying");
}
void stopAll() {
    auto& rt = Runtime::get();
    if (rt.renderActive) stopRender();
    rt.engine.stop(); rt.engine.setPaused(false); rt.syncSettings();
    notify("Stopped");
}
void togglePause() {
    auto& rt = Runtime::get();
    rt.engine.setPaused(!rt.engine.paused());
    notify(rt.engine.paused() ? "Paused: step with the step keys" : "Resumed");
}
void scaleSpeed(double factor, bool reset) {
    auto* m = Mod::get();                                // go through the setting so UI and engine stay in sync
    m->setSettingValue<double>("speed", reset ? 1.0 : m->getSettingValue<double>("speed") * factor);
    Runtime::get().syncSettings();
}

} // namespace

namespace mbgd {
void doSave() { saveMacro(); }
void doLoad() { loadMacro(); }
void doRecord() { Runtime::get().engine.mode() == mb::Mode::Record ? stopAll() : startRecord(); }
void doReplay() { Runtime::get().engine.mode() == mb::Mode::Replay ? stopAll() : startReplay(); }
void doStop() { stopAll(); }
void doPause() { togglePause(); }
void doStep(int dir) {
    auto& rt = Runtime::get();
    if (!rt.engine.paused()) return;
    if (dir > 0) rt.engine.requestStep();
    else if (rt.engine.clock().tick() > 0) rt.pendingRewind = rt.engine.clock().tick() - 1;
}
void doGoto(uint64_t tick) {            // used by the editor: replay paused at a tick
    auto& rt = Runtime::get(); auto* pl = PlayLayer::get();
    if (!pl) return;
    if (rt.engine.mode() != mb::Mode::Replay) startReplay();
    rt.engine.setPaused(true);
    rt.pendingRewind = tick;
}
} // namespace mbgd

// ---- speedhack + offline render clock -------------------------------------------------
class $modify(MBScheduler, CCScheduler) {
    void update(float dt) {
        auto& rt = Runtime::get();
        rt.lastRealDt = dt;
        if (++rt.pollCounter % 30 == 0) rt.syncSettings();          // cheap: ~20 lookups twice a second
        if (rt.engine.renderFps() > 0) dt = 1.f / static_cast<float>(rt.engine.renderFps());   // fixed game time per frame
        else if (rt.engine.clock().speed() != 1.0) dt *= static_cast<float>(rt.engine.clock().speed());
        CCScheduler::update(dt);
    }
};

// ---- game layer: timing, stepping, input ---------------------------------------------
class $modify(MBGameLayer, GJBaseGameLayer) {
    void update(float dt) {
        auto& rt = Runtime::get();
        if (isPlay(this) && rt.engineNeeded()) {
            if (rt.pendingRewind) {
                GdGame g(this);
                rt.engine.rewindTo(*rt.pendingRewind, g);
                rt.pendingRewind.reset();
            } else if (rt.engine.paused() && rt.engine.pendingSteps() == 0) {
                return;                                   // frozen while paused
            }
        }
        GJBaseGameLayer::update(dt);
    }

    // VERIFY: the game derives its step count from this value, and what the return value means differs between
    // versions. If TPS != 240 has no effect, compare with the open-source TPS bypass in Eclipse Menu (TPSBypass.cpp).
    float getModifiedDelta(float dt) {
        auto& rt = Runtime::get();
        if (!isPlay(this) || !rt.engineNeeded()) return GJBaseGameLayer::getModifiedDelta(dt);
        const uint32_t n = rt.engine.beginFrame(rt.lastRealDt, rt.now());
        m_extraDelta = 0.f;                               // VERIFY field name
        return static_cast<float>(n * rt.engine.clock().tickDt());
    }

    // VERIFY (2.2091): processCommands(float dt, bool isHalfTick, bool isLastTick) runs once per physics step.
    // Half ticks are passed through untouched; only full steps count as engine ticks.
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto& rt = Runtime::get();
        if (isHalfTick || rt.passThrough || !isPlay(this) || !rt.engineNeeded()) {
            GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick); return;
        }
        GdGame g(this, isLastTick);
        rt.engine.executeTick(g, dt);
    }

    // The game itself calls this when it applies a queued click (2.2081+ assigns clicks to physics steps).
    // Record: we take the click and re-apply it at the next tick boundary (same path as replay).
    // Replay: live clicks are swallowed. Our own injected calls (rt.injecting) pass through.
    void handleButton(bool down, int button, bool isPlayer1) {
        auto& rt = Runtime::get();
        if (rt.injecting || !isPlay(this) || rt.engine.mode() == mb::Mode::Idle) {
            GJBaseGameLayer::handleButton(down, button, isPlayer1); return;
        }
        if (rt.engine.liveInputNow(down, static_cast<uint8_t>(button), !isPlayer1)) return;
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

// ---- play layer: practice mode, restarts, completion, per-frame visuals ----------------
class $modify(MBPlayLayer, PlayLayer) {
    struct Fields { bool cpLoaded = false; };

    // Checkpoints are identified by the game's own CheckpointObject, so removing a checkpoint needs no hook.
    void storeCheckpoint(CheckpointObject* cp) {
        PlayLayer::storeCheckpoint(cp);
        auto& rt = Runtime::get();
        if (!rt.passThrough && rt.engine.mode() != mb::Mode::Idle)
            rt.cpInfo[cp] = {rt.engine.clock().tick(), rt.engine.heldMask()};
    }
    void loadFromCheckpoint(CheckpointObject* cp) {
        PlayLayer::loadFromCheckpoint(cp);
        auto& rt = Runtime::get();
        if (rt.passThrough || rt.engine.mode() == mb::Mode::Idle) return;
        auto it = rt.cpInfo.find(cp);
        if (it == rt.cpInfo.end()) return;                        // unknown checkpoint: resetLevel treats it as a restart
        rt.engine.onCheckpointLoadedAt(it->second.tick, it->second.held);   // truncates the macro (Record), resets the clock
        m_fields->cpLoaded = true;
    }
    void resetLevel() {
        auto& rt = Runtime::get();
        m_fields->cpLoaded = false;
        if (rt.renderActive && rt.engine.clock().tick() > 0) stopRender();   // death/restart ends an offline render
        PlayLayer::resetLevel();                                             // may call loadFromCheckpoint
        if (rt.engine.mode() != mb::Mode::Idle && !m_fields->cpLoaded) {
            rt.engine.onFullRestart();
            rt.cpInfo.clear();
            GdGame g(this);
            rt.engine.onRunStart(g);
        }
    }
    void levelComplete() {
        auto& rt = Runtime::get();
        if (rt.renderActive) stopRender();
        if (rt.safeMode && rt.botActive()) m_isTestMode = true;   // VERIFY: test mode prevents saving progress
        PlayLayer::levelComplete();
    }
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& rt = Runtime::get();
        if (rt.hb.enabled) updateHitboxes(this);
        updateOverlay(this);
    }
};

// ---- offline render capture: read the frame right after it is drawn -------------------
class $modify(MBDirector, CCDirector) {
    void drawScene() {
        CCDirector::drawScene();
        if (Runtime::get().renderActive) captureFrame();
    }
};

// ---- keybinds: Geode 6 native keybind settings (rebindable in the mod's settings) -----------
$on_game(Loaded) {
    auto bind = [](const char* key, void (*fn)()) {
        listenForKeybindSettingPresses(key, [fn](Keybind const&, bool down, bool repeat, double) {
            if (down && !repeat && PlayLayer::get()) fn();
        });
    };
    bind("key-menu", +[] { openMenu(); });
    bind("key-record", +[] { doRecord(); });
    bind("key-replay", +[] { doReplay(); });
    bind("key-pause", +[] { doPause(); });
    bind("key-step-back", +[] { doStep(-1); });
    bind("key-step-forward", +[] { doStep(+1); });
    bind("key-hitboxes", +[] { auto* m = Mod::get(); m->setSettingValue<bool>("hb-enabled", !m->getSettingValue<bool>("hb-enabled")); Runtime::get().syncSettings(); });
    bind("key-render", +[] { auto& rt = Runtime::get(); rt.renderActive ? stopRender() : startRender(); });
    bind("key-speed-up", +[] { scaleSpeed(1.25, false); });
    bind("key-speed-down", +[] { scaleSpeed(1.0 / 1.25, false); });
    bind("key-speed-reset", +[] { scaleSpeed(1.0, true); });
}
