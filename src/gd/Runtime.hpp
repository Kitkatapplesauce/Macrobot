#pragma once
#include <Geode/Geode.hpp>
#include <chrono>
#include <optional>
#include <string>
#include <unordered_map>
#include "../core/Engine.hpp"
#include "../core/HitboxGeom.hpp"
#include "../core/VideoPipe.hpp"

namespace mbgd {

struct HitboxCfg {
    bool enabled = false, pOuter = true, pRot = true, pInner = true, pCircle = false;
    bool oRect = true, oRot = true, oCircle = true, onlyHazards = false;
    float lookahead = 300.f, margin = 120.f, innerScale = 0.3f;
    int opacity = 40;
};

struct Runtime {
    mb::Engine engine;
    mb::EditHistory history;
    mb::VideoPipe video;
    mb::VideoOptions videoOpts;
    HitboxCfg hb;

    bool passThrough = false;          // we are calling processCommands / loadFromCheckpoint ourselves: hooks must not intercept
    bool injecting = false;            // we are calling handleButton ourselves (scheduler applying a recorded input)
    bool safeMode = true;
    bool renderActive = false;
    struct CpInfo { uint64_t tick; uint8_t held; };
    std::unordered_map<void*, CpInfo> cpInfo;   // practice checkpoints we saw being stored (keyed by game object)
    std::optional<uint64_t> pendingRewind;
    uint32_t pollCounter = 0;
    double lastRealDt = 1.0 / 60.0;    // real frame time, before speedhack scaling
    uint64_t renderFrames = 0;
    std::string renderRawPath, renderFinalPath, songPath;

    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    double now() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }

    // Only take over the game's timing when something needs it; otherwise stay fully vanilla.
    bool engineNeeded() const {
        return engine.mode() != mb::Mode::Idle || engine.paused() || engine.renderFps() > 0 ||
               engine.clock().tps() != 240.0 || engine.clock().speed() != 1.0;
    }
    bool botActive() const { return engineNeeded(); }

    void syncSettings();               // Runtime.cpp: Geode settings -> engine / hitbox config
    static Runtime& get() { static Runtime r; return r; }
};

bool isPlay(GJBaseGameLayer* l);       // true when l is the active PlayLayer
void startRender();                    // Capture.cpp
void stopRender();
void captureFrame();
void openMenu();                       // Ui.cpp
void updateHitboxes(PlayLayer* pl);    // HitboxView.cpp
void updateOverlay(PlayLayer* pl);     // Ui.cpp
void openEditor();                     // Ui.cpp
// Controls (Hooks.cpp)
void doSave(); void doLoad(); void doRecord(); void doReplay(); void doStop(); void doPause();
void doStep(int dir); void doGoto(uint64_t tick);

} // namespace mbgd
