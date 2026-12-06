#pragma once
// Engine: the state machine tying Clock + Macro + Snapshots together. Game-agnostic:
// the game is reached only through IGame, so all of this is unit-testable without Geometry Dash.
#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>
#include "Clock.hpp"
#include "Macro.hpp"
#include "Snapshots.hpp"

namespace mb {

using SnapshotHandle = std::shared_ptr<void>;

struct IGame {
    virtual ~IGame() = default;
    virtual void runStep(double dt, bool finalPart) = 0;          // one physics step of dt game-seconds; finalPart = last piece of the tick
    virtual void setButton(bool down, uint8_t button, bool p2) = 0;
    virtual SnapshotHandle capture() = 0;                         // full state incl. held buttons
    virtual void restore(const SnapshotHandle&) = 0;
    virtual uint64_t stateHash() = 0;
    virtual void setTurbo(bool) {}                                // skip rendering/audio during re-simulation
};

enum class Mode : uint8_t { Idle, Record, Replay };

struct Settings {
    double tps = 240.0;
    double speed = 1.0;
    bool substep = false;
    uint32_t substepRate = 480;
    uint32_t keyframeInterval = 60;   // ticks between rewind keyframes (0 = none)
    uint32_t hashInterval = 120;      // ticks between desync hash samples (0 = none)
    size_t maxSnapshots = 2048;
    uint32_t maxTicksPerFrame = 2000;
    uint32_t levelId = 0, gdVersion = 0;
    uint8_t platform = 0;
};

struct Status {
    Mode mode; uint64_t tick; double tps, speed; bool paused, lagging, locked, substep;
    uint32_t subdivisions; std::optional<uint64_t> desync; size_t inputs, snapshots; int renderFps;
};

class Engine {
public:
    explicit Engine(Settings s = {}) : s_(s), snaps_(s.maxSnapshots) {
        clock_.setTps(s_.tps); clock_.setSpeed(s_.speed); clock_.setMaxTicksPerFrame(s_.maxTicksPerFrame);
    }

    // ---- configuration (TPS and substep are locked while recording or replaying) ----
    bool locked() const { return mode_ != Mode::Idle; }
    bool setTps(double tps) {
        if (std::max(tps, 1.0) == s_.tps) return true;      // unchanged: nothing to invalidate
        if (locked()) return false;
        s_.tps = std::max(tps, 1.0); clock_.setTps(s_.tps); invalidate(); return true;
    }
    bool setSubstep(bool on, uint32_t rate) {
        if (on == s_.substep && std::max(rate, 1u) == s_.substepRate) return true;
        if (locked()) return false;
        s_.substep = on; s_.substepRate = std::max(rate, 1u); invalidate(); return true;
    }
    void setSpeed(double v) { s_.speed = std::max(v, 0.0); clock_.setSpeed(s_.speed); }   // always allowed
    void setKeyframeInterval(uint32_t k) { s_.keyframeInterval = k; }
    void setHashInterval(uint32_t k) { s_.hashInterval = k; }
    void setLevel(uint32_t id, uint32_t gdVersion, uint8_t platform) { s_.levelId = id; s_.gdVersion = gdVersion; s_.platform = platform; }

    // ---- accessors ----
    Mode mode() const { return mode_; }
    const Settings& settings() const { return s_; }
    const Clock& clock() const { return clock_; }
    const Macro& macro() const { return macro_; }
    Macro& macroMut() { return macro_; }
    void onMacroEdited() { syncCursors(); }
    bool paused() const { return paused_; }
    uint32_t pendingSteps() const { return pendingSteps_; }
    std::optional<uint64_t> desyncTick() const { return desync_; }
    size_t snapshotCount() const { return snaps_.size(); }
    bool replayFinished() const { return mode_ == Mode::Replay && idx_ >= macro_.inputs.size(); }
    Status status() const {
        return {mode_, clock_.tick(), clock_.tps(), clock_.speed(), paused_, clock_.lagging(), locked(),
                macro_.header.substep && mode_ != Mode::Idle ? true : s_.substep,
                mode_ != Mode::Idle ? macro_.header.subdivisions() : (s_.substep ? subdivisionsFor(s_.tps, s_.substepRate) : 1u),
                desync_, macro_.inputs.size(), snaps_.size(), renderFps_};
    }

    // ---- modes ----
    void startRecord() {
        macro_.clear(); macro_.header = makeHeader();
        mode_ = Mode::Record; resetRun();
    }
    void startReplay(Macro m) {
        user_ = s_; macro_ = std::move(m);
        s_.tps = macro_.header.tps; s_.substep = macro_.header.substep; s_.substepRate = macro_.header.substepRate;
        clock_.setTps(s_.tps);
        mode_ = Mode::Replay; resetRun();
    }
    void stop() {
        if (mode_ == Mode::Replay) { s_.tps = user_.tps; s_.substep = user_.substep; s_.substepRate = user_.substepRate; clock_.setTps(s_.tps); }
        mode_ = Mode::Idle; renderFps_ = 0;
    }
    // Call after the level has been (re)started, so tick 0 gets a snapshot to rewind to.
    void onRunStart(IGame& g) { if (s_.keyframeInterval) snaps_.put(clock_.tick(), g.capture()); }

    // ---- pause / step / render ----
    void setPaused(bool p) { paused_ = p; pendingSteps_ = 0; }
    void requestStep(uint32_t n = 1) { if (paused_) pendingSteps_ += n; }
    void setRenderFps(int fps) { renderFps_ = std::max(fps, 0); }
    int renderFps() const { return renderFps_; }

    // ---- per-frame driver: returns how many ticks the game must run this frame ----
    uint32_t beginFrame(double realDt, double nowSec) {
        frameStartTick_ = clock_.tick(); frameAcc_ = clock_.fraction(); frameBegin_ = nowSec - realDt; haveFrame_ = true;
        if (renderFps_ > 0) return clock_.advanceGame(1.0 / renderFps_);   // offline: real time and speed ignored
        if (paused_) { uint32_t n = pendingSteps_; pendingSteps_ = 0; return n; }
        return clock_.advance(realDt);
    }

    // Live player input. Returns true if consumed (the game must NOT apply it itself).
    // Record: resolved to (tick, sub) and written to the macro; the same scheduler that replays
    // inputs applies it, so recording and replay take exactly the same code path.
    bool liveInput(bool down, uint8_t button, bool p2, double tSec) {
        if (mode_ == Mode::Idle) return false;
        if (mode_ == Mode::Replay || paused_ || renderFps_ > 0) return true;
        const uint32_t n = macro_.header.subdivisions();
        uint64_t tick = clock_.tick(); uint32_t sub = 0;
        if (haveFrame_) {
            SubPos sp = locateInput(frameStartTick_, frameAcc_, tSec - frameBegin_, clock_.speed(), clock_.tps(), n);
            tick = sp.tick; sub = sp.sub;
        }
        const uint64_t minTick = clock_.tick() + (inTick_ ? 1 : 0);
        if (tick < minTick) { tick = minTick; sub = 0; }
        Input in{static_cast<uint32_t>(tick), sub, button, down, p2};
        if (!macro_.inputs.empty() && inputLess(in, macro_.inputs.back())) { in.tick = macro_.inputs.back().tick; in.sub = macro_.inputs.back().sub; }
        macro_.append(in);
        return true;
    }

    // Live input that the game itself already assigned to "now" (GD 2.2081+ queues clicks per physics step):
    // recorded for the next tick boundary (this tick if no tick is running), applied by the scheduler.
    bool liveInputNow(bool down, uint8_t button, bool p2) {
        if (mode_ == Mode::Idle) return false;
        if (mode_ == Mode::Replay || paused_ || renderFps_ > 0) return true;
        Input in{static_cast<uint32_t>(clock_.tick() + (inTick_ ? 1 : 0)), 0, button, down, p2};
        if (!macro_.inputs.empty() && inputLess(in, macro_.inputs.back())) { in.tick = macro_.inputs.back().tick; in.sub = macro_.inputs.back().sub; }
        macro_.append(in);
        return true;
    }

    // Run ONE tick. dt = the game's own step length (defaults to 1/TPS). With substep on, a tick that
    // contains sub-tick inputs is split: step to the input, apply it, step the remainder.
    void executeTick(IGame& g, double dt = 0) {
        if (!(dt > 0)) dt = clock_.tickDt();
        const uint64_t tick = clock_.tick();
        inTick_ = true;
        double prevFrac = 0.0;
        size_t end = idx_;
        if (mode_ != Mode::Idle) {
            while (idx_ < macro_.inputs.size() && macro_.inputs[idx_].tick < tick) ++idx_;
            end = idx_;
            while (end < macro_.inputs.size() && macro_.inputs[end].tick == tick) ++end;
            const uint32_t N = std::max(1u, macro_.header.subdivisions());
            auto subOf = [&](size_t i) { return N > 1 ? std::min(macro_.inputs[i].sub, N - 1) : 0u; };
            size_t i = idx_;
            while (i < end) {
                const uint32_t sub = subOf(i);
                size_t j = i;
                while (j < end && subOf(j) == sub) ++j;
                const double frac = static_cast<double>(sub) / N;
                if (frac > prevFrac) { g.runStep(dt * (frac - prevFrac), false); prevFrac = frac; }
                for (size_t k = i; k < j; ++k) applyInput(g, macro_.inputs[k]);
                i = j;
            }
        }
        g.runStep(dt * (1.0 - prevFrac), true);
        idx_ = end;
        clock_.onTickDone();
        inTick_ = false;
        afterTick(g, clock_.tick());
    }

    // ---- stepping backward: restore nearest keyframe, then re-simulate in turbo mode ----
    bool rewindTo(uint64_t target, IGame& g) {
        const auto* e = snaps_.nearestAtOrBefore(target);
        if (!e) return false;
        g.restore(e->handle);
        clock_.reset(e->tick);
        syncCursors();
        recomputeHeld(static_cast<uint32_t>(e->tick));
        turbo_ = true; g.setTurbo(true);
        while (clock_.tick() < target) executeTick(g);
        turbo_ = false; g.setTurbo(false);
        syncCursors();
        return true;
    }
    bool stepBack(IGame& g) { return clock_.tick() > 0 && rewindTo(clock_.tick() - 1, g); }

    // ---- practice mode ----
    void onCheckpointStored() { cps_.push_back({clock_.tick(), heldMask()}); }
    void onCheckpointRemoved() { if (!cps_.empty()) cps_.pop_back(); }
    // Game already restored its own state; we fix up macro / clock / cursors. False = no checkpoint (treat as restart).
    bool onCheckpointLoaded() {
        if (cps_.empty()) return false;
        onCheckpointLoadedAt(cps_.back().tick, cps_.back().held);
        return true;
    }
    // Same, but for a checkpoint the caller identified itself (tick and held mask taken at store time).
    void onCheckpointLoadedAt(uint64_t tick, uint8_t held) {
        if (mode_ == Mode::Record) macro_.truncateFrom(static_cast<uint32_t>(tick), 0);
        clock_.reset(tick);
        snaps_.truncateAfter(tick);
        loadHeld(held);
        desync_.reset();
        syncCursors();
    }
    uint8_t heldMask() const { uint8_t m = 0; for (int i = 0; i < 8; ++i) if (held_[i]) m |= uint8_t(1u << i); return m; }
    void onFullRestart() {
        if (mode_ == Mode::Record) macro_.clear();
        resetRun();
    }

private:
    struct Cp { uint64_t tick; uint8_t held; };

    Header makeHeader() const {
        Header h; h.tps = s_.tps; h.substep = s_.substep; h.substepRate = s_.substepRate;
        h.levelId = s_.levelId; h.gdVersion = s_.gdVersion; h.platform = s_.platform; return h;
    }
    void invalidate() { snaps_.clear(); cps_.clear(); }
    void resetRun() {
        clock_.reset(0); idx_ = 0; hashIdx_ = 0; snaps_.clear(); cps_.clear();
        std::fill(std::begin(held_), std::end(held_), false);
        desync_.reset(); haveFrame_ = false; inTick_ = false; turbo_ = false; pendingSteps_ = 0;
    }
    void syncCursors() {
        const uint32_t t = static_cast<uint32_t>(clock_.tick());
        idx_ = macro_.lowerIndex(t, 0);
        hashIdx_ = 0;
        while (hashIdx_ < macro_.hashes.size() && macro_.hashes[hashIdx_].tick <= t) ++hashIdx_;
    }
    static size_t slot(const Input& in) { return (in.p2 ? 4u : 0u) + (std::min<unsigned>(std::max<unsigned>(in.button, 1), 4) - 1); }
    void applyInput(IGame& g, const Input& in) { held_[slot(in)] = in.down; g.setButton(in.down, in.button, in.p2); }
    void loadHeld(uint8_t m) { for (int i = 0; i < 8; ++i) held_[i] = (m >> i) & 1; }
    void recomputeHeld(uint32_t tick) {
        std::fill(std::begin(held_), std::end(held_), false);
        const size_t n = macro_.lowerIndex(tick, 0);
        for (size_t i = 0; i < n; ++i) held_[slot(macro_.inputs[i])] = macro_.inputs[i].down;
    }
    void afterTick(IGame& g, uint64_t newTick) {
        if (turbo_) return;
        if (s_.keyframeInterval && newTick % s_.keyframeInterval == 0) snaps_.put(newTick, g.capture());
        if (mode_ == Mode::Record) {
            if (s_.hashInterval && newTick % s_.hashInterval == 0)
                macro_.hashes.push_back({static_cast<uint32_t>(newTick), g.stateHash()});
        } else if (mode_ == Mode::Replay && !desync_) {
            while (hashIdx_ < macro_.hashes.size() && macro_.hashes[hashIdx_].tick < newTick) ++hashIdx_;
            if (hashIdx_ < macro_.hashes.size() && macro_.hashes[hashIdx_].tick == newTick &&
                g.stateHash() != macro_.hashes[hashIdx_].hash) desync_ = newTick;
        }
    }

    Settings s_, user_;
    Clock clock_;
    Macro macro_;
    SnapshotStore<SnapshotHandle> snaps_;
    std::vector<Cp> cps_;
    Mode mode_ = Mode::Idle;
    bool paused_ = false, turbo_ = false, inTick_ = false, haveFrame_ = false;
    uint32_t pendingSteps_ = 0;
    int renderFps_ = 0;
    size_t idx_ = 0, hashIdx_ = 0;
    bool held_[8] = {};
    uint64_t frameStartTick_ = 0; double frameAcc_ = 0, frameBegin_ = 0;
    std::optional<uint64_t> desync_;
};

} // namespace mb
