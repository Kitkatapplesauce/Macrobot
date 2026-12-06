#include <Geode/loader/SettingV3.hpp>
#include "Runtime.hpp"
using namespace geode::prelude;

namespace mbgd {

bool isPlay(GJBaseGameLayer* l) { return l && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == l; }

void Runtime::syncSettings() {
    auto* m = Mod::get();
    // TPS / substep are ignored by the engine while recording or replaying (locked); they apply once idle.
    engine.setTps(static_cast<double>(m->getSettingValue<int64_t>("tps")));
    engine.setSpeed(m->getSettingValue<double>("speed"));
    engine.setSubstep(m->getSettingValue<bool>("substep"), static_cast<uint32_t>(m->getSettingValue<int64_t>("substep-rate")));
    engine.setKeyframeInterval(static_cast<uint32_t>(m->getSettingValue<int64_t>("keyframe-interval")));
    engine.setHashInterval(static_cast<uint32_t>(m->getSettingValue<int64_t>("hash-interval")));
    safeMode = m->getSettingValue<bool>("safe-mode");
    hb.enabled = m->getSettingValue<bool>("hb-enabled");
    hb.pOuter = m->getSettingValue<bool>("hb-player-outer");
    hb.pRot = m->getSettingValue<bool>("hb-player-rotated");
    hb.pInner = m->getSettingValue<bool>("hb-player-inner");
    hb.pCircle = m->getSettingValue<bool>("hb-player-circle");
    hb.oRect = m->getSettingValue<bool>("hb-obj-rect");
    hb.oRot = m->getSettingValue<bool>("hb-obj-rotrect");
    hb.oCircle = m->getSettingValue<bool>("hb-obj-circle");
    hb.onlyHazards = m->getSettingValue<bool>("hb-only-hazards");
    hb.lookahead = static_cast<float>(m->getSettingValue<double>("hb-lookahead"));
    hb.margin = static_cast<float>(m->getSettingValue<double>("hb-margin"));
    hb.innerScale = static_cast<float>(m->getSettingValue<double>("hb-inner-scale"));
    hb.opacity = static_cast<int>(m->getSettingValue<int64_t>("hb-opacity"));
}

} // namespace mbgd

$on_mod(Loaded) {
    using namespace mbgd;
    Runtime::get().syncSettings();
    Runtime::get().engine.setLevel(0, 2091,
#if defined(GEODE_IS_WINDOWS)
        0
#elif defined(GEODE_IS_ANDROID)
        1
#elif defined(GEODE_IS_MACOS)
        2
#else
        3
#endif
    );
    listenForSettingChanges("tps", [](int64_t) { Runtime::get().syncSettings(); });
    listenForSettingChanges("speed", [](double) { Runtime::get().syncSettings(); });
    listenForSettingChanges("substep", [](bool) { Runtime::get().syncSettings(); });
    listenForSettingChanges("substep-rate", [](int64_t) { Runtime::get().syncSettings(); });
    listenForSettingChanges("hb-enabled", [](bool) { Runtime::get().syncSettings(); });
    listenForSettingChanges("hb-only-hazards", [](bool) { Runtime::get().syncSettings(); });
    // The remaining hitbox/safe-mode settings are picked up whenever syncSettings() runs (menu close, mode change).
}
