// Core tests. Build: g++ -std=c++20 -O1 -Wall -Wextra -I../src/core test_core.cpp -pthread -o test_core
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include "Engine.hpp"
#include "HitboxGeom.hpp"
#include "VideoPipe.hpp"

using namespace mb;
static int g_checks = 0, g_fail = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

// Deterministic toy "game": 1D jumper whose state depends on exact step lengths and held input.
struct Toy : IGame {
    struct S { double x = 0, y = 0, vy = 0; bool held = false; };
    S s; bool turbo = false; long steps = 0;
    void runStep(double dt, bool) override {
        s.vy += (s.held ? 30.0 : -20.0) * dt; s.y += s.vy * dt; s.x += 10.0 * dt; ++steps;
    }
    void setButton(bool d, uint8_t, bool) override { s.held = d; }
    SnapshotHandle capture() override { return std::make_shared<S>(s); }
    void restore(const SnapshotHandle& h) override { s = *std::static_pointer_cast<S>(h); }
    uint64_t stateHash() override { Hasher h; h.add(s.x); h.add(s.y); h.add(s.vy); h.add(s.held); return h.value(); }
    void setTurbo(bool t) override { turbo = t; }
};

static void frame(Engine& e, Toy& g, double dt, double now) {
    uint32_t n = e.beginFrame(dt, now);
    for (uint32_t i = 0; i < n; ++i) e.executeTick(g);
}

static void testMacroFormat() {
    Macro m; m.header.tps = 360; m.header.substep = true; m.header.substepRate = 36000; m.header.levelId = 12345;
    for (uint32_t i = 0; i < 1000; ++i) m.append({i * 7, (i % 5) ? i % 100 : 0, 1, bool(i % 2 == 0), bool(i % 3 == 0)});
    m.hashes = {{120, 0xdeadbeefcafef00dull}, {240, 42}};
    auto bytes = m.serialize();
    auto r = Macro::deserialize(bytes.data(), bytes.size());
    CHECK(r.has_value());
    CHECK(r->inputs == m.inputs); CHECK(r->header.tps == 360); CHECK(r->header.substep);
    CHECK(r->header.substepRate == 36000); CHECK(r->header.levelId == 12345);
    CHECK(r->hashes.size() == 2 && r->hashes[0].hash == 0xdeadbeefcafef00dull);
    CHECK(bytes.size() < 1000 * 4 + 100);                    // compact
    auto bad = bytes; bad[20] ^= 1;
    CHECK(!Macro::deserialize(bad.data(), bad.size()));      // checksum
    for (size_t cut : {size_t(0), size_t(5), bytes.size() / 2, bytes.size() - 1})
        CHECK(!Macro::deserialize(bytes.data(), cut));       // truncated
}

static void testMacroOps() {
    Macro m; m.header.substep = true; m.header.tps = 240; m.header.substepRate = 480;
    m.append({10, 1, 1, true, false}); m.append({4, 0, 1, true, false}); m.append({10, 0, 1, false, false});
    CHECK(m.inputs[0].tick == 4 && m.inputs[1].tick == 10 && m.inputs[1].sub == 0);   // sorted insert
    CHECK(m.truncateFrom(10, 1) == 1 && m.inputs.size() == 2);
    // validate
    Macro v; v.append({1, 0, 1, true, false}); v.append({1, 0, 1, true, false}); v.append({1, 0, 1, false, false}); v.append({9, 0, 1, false, false});
    CHECK(v.validate().size() == 3);   // double press, zero-length click, release without press
    Macro z; z.append({5, 0, 1, true, false}); z.append({5, 0, 1, false, false});
    CHECK(z.validate().size() == 1);   // zero-length
    // substep conversion
    Macro c; c.header.tps = 240; c.header.substep = true; c.header.substepRate = 480;
    c.append({3, 1, 1, true, false});
    CHECK(!c.configureSubstep(true, 24000));                  // 2 -> 100 subdivisions: lossless
    CHECK(c.inputs[0].sub == 50);
    CHECK(c.configureSubstep(true, 240) == true && c.inputs[0].sub == 0);    // 100 -> 1 subdivisions: lossy, reported
}

static void testEditHistory() {
    Macro m; for (uint32_t i = 0; i < 20; ++i) m.append({i * 10, 0, 1, bool(i % 2 == 0), false});
    const auto orig = m.inputs; EditHistory h;
    h.commit(m, ops::erase(m, 3)); CHECK(m.inputs.size() == 19);
    h.commit(m, ops::shift(m, 5, 8, 4)); auto afterShift = m.inputs;
    h.commit(m, ops::insert(m, {7, 3, 1, true, true}));
    h.commit(m, ops::trimAfter(m, 100));
    CHECK(h.undo(m)); CHECK(h.undo(m)); CHECK(m.inputs == afterShift);
    CHECK(h.redo(m)); CHECK(h.undo(m)); CHECK(h.undo(m)); CHECK(h.undo(m));
    CHECK(m.inputs == orig); CHECK(!h.undo(m)); CHECK(h.canRedo());
}

static void testClock() {
    auto ticksIn = [](double tps, double speed, double seconds, double fps) {
        Clock c; c.setTps(tps); c.setSpeed(speed); uint64_t n = 0;
        for (int i = 0; i < int(seconds * fps); ++i) n += c.advance(1.0 / fps);
        return n;
    };
    CHECK(ticksIn(240, 1, 1, 60) == 240);
    CHECK(ticksIn(240, 0.25, 1, 60) == 60);      // slow: ticks stay 1/240 each, only fewer per second
    CHECK(ticksIn(240, 5, 1, 60) == 1200);
    CHECK(ticksIn(60, 0.25, 4, 60) == 60);
    Clock c; c.setTps(240); CHECK(std::fabs(c.tickDt() - 1.0 / 240) < 1e-15);
    c.setSpeed(0.25); CHECK(std::fabs(c.tickDt() - 1.0 / 240) < 1e-15);   // speed never changes tick size
    Clock cap; cap.setMaxTicksPerFrame(10); CHECK(cap.advance(1.0) == 10 && cap.lagging());
    Clock r; r.setTps(240); uint64_t n = 0;                                 // offline render: 240 TPS @ 90 fps
    for (int i = 0; i < 90; ++i) n += r.advanceGame(1.0 / 90);
    CHECK(n == 240);
    Clock r2; r2.setTps(240); CHECK(r2.advanceGame(1.0 / 60) == 4);
    // input location
    auto p = locateInput(100, 0.0, 0.5 / 240.0, 1.0, 240, 2); CHECK(p.tick == 100 && p.sub == 1);
    p = locateInput(100, 0.0, 0.25 / 240.0, 1.0, 240, 2);     CHECK(p.tick == 100 && p.sub == 0);
    p = locateInput(100, 0.0, 3.5 / 240.0, 1.0, 240, 100);    CHECK(p.tick == 103 && p.sub == 50);
    p = locateInput(100, 0.0, 3.5 / 60.0, 0.25, 240, 100);    CHECK(p.tick == 103 && p.sub == 50);   // speedhack-correct
    p = locateInput(100, 0.5, 0.25 / 240.0, 1.0, 240, 2);     CHECK(p.tick == 100 && p.sub == 1);    // carries the accumulator
}

static void testSnapshots() {
    SnapshotStore<int> s(16);
    for (int i = 0; i < 1000; ++i) s.put(i * 10, i);
    CHECK(s.size() <= 16);
    CHECK(s.nearestAtOrBefore(9995)->tick == 9990);                      // newest always kept
    CHECK(s.entries().front().tick == 0);
    auto* e = s.nearestAtOrBefore(5000); CHECK(e && e->tick <= 5000);
    s.truncateAfter(9000); CHECK(s.nearestAtOrBefore(99999)->tick <= 9000);
    CHECK(!SnapshotStore<int>(8).nearestAtOrBefore(5));
}

static Macro recordRandom(bool substep, uint32_t rate, double tps, double speed, uint64_t& finalHash, int frames, unsigned seed) {
    Settings st; st.tps = tps; st.substep = substep; st.substepRate = rate; st.keyframeInterval = 30; st.hashInterval = 60;
    Engine e(st); Toy g; e.setSpeed(speed); e.startRecord(); e.onRunStart(g);
    std::mt19937 rng(seed); bool held = false; const double dt = 1.0 / 60.0; double now = 0;
    for (int f = 0; f < frames; ++f) {
        now += dt;
        if (rng() % 7 == 0) { held = !held; e.liveInput(held, 1, false, now - dt * (double(rng() % 1000) / 1000.0)); }
        frame(e, g, dt, now);
    }
    finalHash = g.stateHash();
    return e.macro();
}

static void testRecordReplay() {
    for (bool sub : {false, true}) for (double speed : {1.0, 0.25, 3.0}) {
        uint64_t h = 0; Macro m = recordRandom(sub, 2400, 240, speed, h, 1800, 7);
        CHECK(m.inputs.size() > 50);
        bool anySub = false; for (auto& in : m.inputs) anySub |= in.sub != 0;
        CHECK(anySub == sub);
        Engine e; Toy g; e.startReplay(m); e.onRunStart(g);
        const uint64_t endTick = e.macro().hashes.empty() ? 0 : e.macro().hashes.back().tick;
        // replay at a different real-time pacing and different speed: result must be identical
        e.setSpeed(1.7); double now = 0;
        while (e.clock().tick() < endTick) { now += 1.0 / 144; frame(e, g, 1.0 / 144, now); }
        CHECK(!e.desyncTick().has_value());
        CHECK(e.settings().tps == 240);
    }
}

static void testLocks() {
    Engine e; CHECK(e.setTps(360) && e.setSubstep(true, 24000));
    e.startRecord(); CHECK(!e.setTps(60)); CHECK(!e.setSubstep(false, 240)); e.setSpeed(0.5); CHECK(e.clock().speed() == 0.5);
    CHECK(e.macro().header.tps == 360 && e.macro().header.substep);
    e.stop(); CHECK(e.setTps(60));
    Macro m; m.header.tps = 480; m.header.substep = true; m.header.substepRate = 960;
    e.startReplay(m); CHECK(e.clock().tps() == 480 && e.settings().tps == 480); CHECK(!e.setTps(60));
    e.stop(); CHECK(e.clock().tps() == 60);     // user's own settings restored
}

static void testRewind() {
    uint64_t h; Macro m = recordRandom(true, 2400, 240, 1.0, h, 1200, 99);
    Engine e; Toy g; e.startReplay(m); e.onRunStart(g);
    std::vector<uint64_t> hashAt; hashAt.push_back(g.stateHash());
    double now = 0;
    while (e.clock().tick() < 900) { now += 1.0 / 60; uint32_t n = e.beginFrame(1.0 / 60, now);
        for (uint32_t i = 0; i < n; ++i) { e.executeTick(g); hashAt.push_back(g.stateHash()); } }
    for (uint64_t target : {uint64_t(899), uint64_t(840), uint64_t(500), uint64_t(61), uint64_t(1), uint64_t(0)}) {
        CHECK(e.rewindTo(target, g)); CHECK(e.clock().tick() == target); CHECK(g.stateHash() == hashAt[target]);
    }
    // after rewinding, running forward again reproduces the same states
    CHECK(e.rewindTo(300, g));
    for (int i = 0; i < 100; ++i) { e.executeTick(g); CHECK(g.stateHash() == hashAt[301 + i]); }
    CHECK(e.stepBack(g) && e.clock().tick() == 399 && g.stateHash() == hashAt[399]);
}

static void testSubstepSplit() {
    Settings st; st.tps = 240; st.substep = true; st.substepRate = 960;     // N = 4
    Engine e(st); Toy g; e.startRecord(); e.onRunStart(g);
    e.macroMut().append({2, 1, 1, true, false}); e.macroMut().append({2, 3, 1, false, false});
    for (int i = 0; i < 4; ++i) e.executeTick(g);
    Toy ref; const double dt = 1.0 / 240;
    ref.runStep(dt, true); ref.runStep(dt, true);                                       // ticks 0,1
    ref.runStep(dt * 0.25, true); ref.setButton(true, 1, false); ref.runStep(dt * 0.5, true);
    ref.setButton(false, 1, false); ref.runStep(dt * 0.25, true);                 // tick 2 split at 1/4 and 3/4
    ref.runStep(dt, true);                                                        // tick 3
    CHECK(g.stateHash() == ref.stateHash());
    // substep off: sub is ignored, inputs apply at the tick start
    Settings off; off.tps = 240; Engine e2(off); Toy g2; e2.startRecord();
    e2.macroMut().append({2, 3, 1, true, false});
    for (int i = 0; i < 3; ++i) e2.executeTick(g2);
    Toy r2; r2.runStep(dt, true); r2.runStep(dt, true); r2.setButton(true, 1, false); r2.runStep(dt, true);
    CHECK(g2.stateHash() == r2.stateHash());
}

static void testPractice() {
    Settings st; st.tps = 240; st.keyframeInterval = 20; st.hashInterval = 40;
    Engine e(st); Toy g; e.startRecord(); e.onRunStart(g);
    auto run = [&](int ticks) { for (int i = 0; i < ticks; ++i) e.executeTick(g); };
    run(30); e.liveInput(true, 1, false, 0); run(30);          // press lands in tick 30
    e.onCheckpointStored(); const auto cpState = g.capture(); const uint32_t cpTick = uint32_t(e.clock().tick());
    run(10); e.liveInput(false, 1, false, 0); run(40);         // die later
    CHECK(e.macro().inputs.size() == 2);
    g.restore(cpState); CHECK(e.onCheckpointLoaded());         // practice-mode respawn
    CHECK(e.clock().tick() == cpTick); CHECK(e.macro().inputs.size() == 1);    // later input truncated
    for (auto& h : e.macro().hashes) CHECK(h.tick < cpTick);
    run(20); e.liveInput(false, 1, false, 0); run(20);          // re-do the section
    Macro m = e.macro(); CHECK(m.validate().empty());
    const uint64_t endHash = g.stateHash(), endTick = e.clock().tick();
    Engine r; Toy g2; r.startReplay(m); r.onRunStart(g2);
    while (r.clock().tick() < endTick) r.executeTick(g2);
    CHECK(g2.stateHash() == endHash); CHECK(!r.desyncTick());
    // a tampered macro is reported as a desync at the right place
    Macro bad = m; bad.inputs.front().tick += 3;
    Engine r3; Toy g3; r3.startReplay(bad); r3.onRunStart(g3);
    while (r3.clock().tick() < endTick) r3.executeTick(g3);
    CHECK(r3.desyncTick().has_value());
    // checkpoint removal and full restart
    e.onCheckpointRemoved(); CHECK(!e.onCheckpointLoaded());
    e.onFullRestart(); CHECK(e.macro().inputs.empty() && e.clock().tick() == 0);
}

static void testLiveNow() {
    Settings st; st.tps = 240; Engine e(st); Toy g; e.startRecord(); e.onRunStart(g);
    e.executeTick(g);                                        // tick 0 done
    CHECK(e.liveInputNow(true, 1, false));                   // between ticks -> tick 1
    e.executeTick(g);
    CHECK(e.macro().inputs.size() == 1 && e.macro().inputs[0].tick == 1 && e.macro().inputs[0].sub == 0);
    Engine r; Toy g2; r.startRecord(); r.executeTick(g2); r.liveInputNow(true, 1, false); r.executeTick(g2);
    Toy ref; ref.runStep(1.0 / 240, true); ref.setButton(true, 1, false); ref.runStep(1.0 / 240, true);
    CHECK(g2.stateHash() == ref.stateHash());                // recorded click is applied at the start of tick 1
    Engine rep; rep.startReplay(Macro{}); CHECK(rep.liveInputNow(true, 1, false));   // replay swallows live input
    Engine idle; CHECK(!idle.liveInputNow(true, 1, false));
}

static void testPauseStep() {
    Engine e; Toy g; e.setPaused(true);
    CHECK(e.beginFrame(1.0 / 60, 1.0 / 60) == 0);
    e.requestStep(); CHECK(e.beginFrame(1.0 / 60, 2.0 / 60) == 1);
    CHECK(e.beginFrame(1.0 / 60, 3.0 / 60) == 0);
    e.setPaused(false); CHECK(e.beginFrame(1.0 / 60, 4.0 / 60) == 4);
    e.setRenderFps(60); CHECK(e.beginFrame(0.5, 5.0) == 4);      // offline render: real dt ignored
}

static void testHitbox() {
    using namespace hb;
    auto A = makeRect(1, Role::Solid, 0, 0, 30, 30);
    CHECK(overlap(A, makeRect(2, Role::Solid, 29, 29, 60, 60)));
    CHECK(!overlap(A, makeRect(2, Role::Solid, 31, 0, 60, 30)));
    auto R = makeRot(3, Role::Hazard, {15, 15}, {10, 2}, 0.7853982f);     // thin bar rotated 45 degrees
    CHECK(overlap(A, R));
    CHECK(!overlap(makeRect(4, Role::Solid, 40, 0, 50, 10), R));
    auto D = makeRot(5, Role::Hazard, {100, 0}, {10, 10}, 0.7853982f);     // diamond: AABB overlaps, shape does not
    CHECK(!overlap(makeRect(6, Role::Solid, 85, 8, 90, 14), D) && overlap(makeRect(6, Role::Solid, 90, -2, 95, 2), D));
    CHECK(overlap(makeCircle(7, Role::Hazard, {45, 15}, 16), A) && !overlap(makeCircle(7, Role::Hazard, {47, 15}, 16), A));
    CHECK(overlap(makeCircle(8, Role::Hazard, {0, 0}, 5), makeCircle(9, Role::Hazard, {8, 0}, 5)));
    CHECK(!overlap(makeCircle(8, Role::Hazard, {0, 0}, 5), makeCircle(9, Role::Hazard, {11, 0}, 5)));
    CHECK(overlap(makeCircle(10, Role::Hazard, {15, 15}, 2), R));
    // window: conservative margin keeps anything that could touch the player
    WindowParams wp{0, 0, 600, 320}; wp.dirX = 1; wp.lookahead = 200; wp.margin = conservativeMargin(60, 30);
    Window w = makeWindow(wp);
    CHECK(w.touches(aabb(makeRect(1, Role::Solid, 750, 100, 790, 140))));     // ahead of the camera, inside lookahead
    CHECK(w.touches(aabb(makeRect(1, Role::Solid, -80, 100, -60, 140))));     // behind the camera, inside margin
    CHECK(!w.touches(aabb(makeRect(1, Role::Solid, 1000, 100, 1040, 140))));
    // cache: built once while static, rebuilt every frame while dynamic, evicted only outside the larger window
    HitboxCache c; int builds = 0; auto build = [&] { ++builds; return makeRect(1, Role::Solid, 0, 0, 10, 10); };
    for (int i = 0; i < 5; ++i) { c.beginFrame(); c.get(1, false, build); } CHECK(builds == 1);
    for (int i = 0; i < 5; ++i) { c.beginFrame(); c.get(1, true, build); }  CHECK(builds == 6);
    c.beginFrame(); c.evict(Window{-50, -50, 50, 50}.grown(0)); CHECK(c.size() == 1);   // inside evict window: kept
    c.beginFrame(); c.evict(Window{500, 500, 600, 600}); CHECK(c.size() == 0);
    std::vector<Vec2> o; outline(makeCircle(1, Role::Hazard, {0, 0}, 4), 1.f, o); size_t small = o.size();
    outline(makeCircle(1, Role::Hazard, {0, 0}, 400), 1.f, o); CHECK(small < o.size() && o.size() <= 48);
}

static void testVideoPipe() {
#ifndef _WIN32
    { std::ofstream f("fakeffmpeg.sh"); f << "#!/bin/sh\nfor last; do :; done\ncat > \"$last\"\n"; }
    if (std::system("chmod +x fakeffmpeg.sh") != 0) return;
    VideoOptions o; o.ffmpegPath = "./fakeffmpeg.sh"; o.outPath = "out.raw"; o.width = 8; o.height = 4; o.fps = 60;
    VideoPipe p; CHECK(p.open(o));
    std::vector<uint8_t> all;
    for (int i = 0; i < 20; ++i) {
        auto b = p.acquire(); for (auto& x : b) x = uint8_t(i * 13); all.insert(all.end(), b.begin(), b.end());
        CHECK(p.push(std::move(b)));
    }
    p.close(); CHECK(!p.failed());
    std::ifstream in("out.raw", std::ios::binary); std::vector<uint8_t> got((std::istreambuf_iterator<char>(in)), {});
    CHECK(got == all);
    auto cmd = buildEncodeCommand(o);
    CHECK(cmd.find("-s 8x4") != std::string::npos && cmd.find("vflip") != std::string::npos && cmd.find("-crf 18") != std::string::npos);
    o.codec = "h264_nvenc"; CHECK(buildEncodeCommand(o).find("-cq 18") != std::string::npos);
    CHECK(buildMuxCommand("ffmpeg", "v.mp4", "a.mp3", 1.5, 10, "o.mp4").find("-c:v copy") != std::string::npos);
    std::remove("out.raw"); std::remove("fakeffmpeg.sh");
#endif
}

int main() {
    testMacroFormat(); testMacroOps(); testEditHistory(); testClock(); testSnapshots();
    testRecordReplay(); testLocks(); testRewind(); testSubstepSplit(); testPractice(); testLiveNow(); testPauseStep();
    testHitbox(); testVideoPipe();
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
