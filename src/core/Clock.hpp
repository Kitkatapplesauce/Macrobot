#pragma once
// Tick clock: TPS is the physics tick rate; speed is a multiplier on top of it.
// ticks per real second = TPS * speed; each tick is always 1/TPS game seconds.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mb {

class Clock {
public:
    void setTps(double t) { tps_ = std::max(t, 1.0); }
    void setSpeed(double s) { speed_ = std::max(s, 0.0); }
    void setMaxTicksPerFrame(uint32_t m) { maxTicks_ = std::max(m, 1u); }

    double tps() const { return tps_; }
    double speed() const { return speed_; }
    double tickDt() const { return 1.0 / tps_; }
    uint64_t tick() const { return tick_; }
    double fraction() const { return acc_; }      // part of the next tick already elapsed (0..1)
    bool lagging() const { return lagging_; }     // last frame hit the tick cap
    double gameTime() const { return static_cast<double>(tick_) / tps_; }

    void reset(uint64_t tick = 0) { tick_ = tick; acc_ = 0; lagging_ = false; }
    void onTickDone() { ++tick_; }

    // Real-time frame: returns how many ticks to run.
    uint32_t advance(double realDt) { return advanceGame(realDt * speed_); }

    // Fixed game-time frame (offline render): speed and real time are irrelevant.
    uint32_t advanceGame(double gameDt) {
        if (!(gameDt > 0)) return 0;
        acc_ += gameDt * tps_;
        double whole = std::floor(acc_ + 1e-9);
        acc_ = std::max(acc_ - whole, 0.0);
        lagging_ = false;
        if (whole > maxTicks_) { whole = maxTicks_; acc_ = 0; lagging_ = true; }
        return static_cast<uint32_t>(whole);
    }

private:
    double tps_ = 240.0, speed_ = 1.0, acc_ = 0.0;
    uint64_t tick_ = 0;
    uint32_t maxTicks_ = 2000;
    bool lagging_ = false;
};

struct SubPos { uint64_t tick; uint32_t sub; };

// Map a real-time offset (seconds since the start of the current frame) to a (tick, sub) position.
// Uses game time (offset * speed), so it stays correct under speedhack.
inline SubPos locateInput(uint64_t frameStartTick, double accAtFrameStart, double secondsIntoFrame,
                          double speed, double tps, uint32_t n) {
    double pos = accAtFrameStart + std::max(0.0, secondsIntoFrame) * speed * tps;
    double whole = std::floor(pos);
    double frac = pos - whole;
    uint32_t sub = 0;
    if (n > 1) sub = static_cast<uint32_t>(std::min<double>(n - 1, std::floor(frac * n)));
    return {frameStartTick + static_cast<uint64_t>(whole), sub};
}

} // namespace mb
