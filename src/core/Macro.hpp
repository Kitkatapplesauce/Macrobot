#pragma once
// Macro data model, binary format, and editing operations. No game dependencies.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "Hash.hpp"

namespace mb {

static_assert(std::endian::native == std::endian::little, "macro format assumes little endian");

// Subdivisions per tick for a substep rate S (per game second) at a given TPS.
// S is snapped to the nearest whole multiple of TPS (N >= 1); N == 1 means "tick resolution".
inline uint32_t subdivisionsFor(double tps, uint32_t rate) {
    if (tps <= 0) return 1;
    double n = std::round(static_cast<double>(rate) / tps);
    if (n < 1) return 1;
    if (n > 1e9) return 1000000000u;
    return static_cast<uint32_t>(n);
}

struct Input {
    uint32_t tick = 0;
    uint32_t sub = 0;     // index inside the tick, 0 .. N-1 (always 0 when substep is off)
    uint8_t button = 1;   // 1 = jump (2/3 = platformer left/right)
    bool down = false;
    bool p2 = false;
};
inline bool inputLess(const Input& a, const Input& b) {
    return a.tick != b.tick ? a.tick < b.tick : a.sub < b.sub;
}
inline bool operator==(const Input& a, const Input& b) {
    return a.tick == b.tick && a.sub == b.sub && a.button == b.button && a.down == b.down && a.p2 == b.p2;
}

struct HashSample { uint32_t tick; uint64_t hash; };

struct Header {
    uint16_t version = 1;
    double tps = 240.0;
    bool substep = false;
    uint32_t substepRate = 240;
    uint32_t levelId = 0;
    uint32_t gdVersion = 0;
    uint8_t platform = 0;   // 0 win, 1 android, 2 mac, 3 ios
    uint32_t subdivisions() const { return substep ? subdivisionsFor(tps, substepRate) : 1u; }
};

namespace detail {
struct Writer {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    template <class T> void raw(T v) {
        uint8_t t[sizeof(T)]; std::memcpy(t, &v, sizeof(T)); b.insert(b.end(), t, t + sizeof(T));
    }
    void var(uint64_t v) {
        while (v >= 0x80) { b.push_back(static_cast<uint8_t>(v) | 0x80); v >>= 7; }
        b.push_back(static_cast<uint8_t>(v));
    }
};
struct Reader {
    const uint8_t* p; size_t n; size_t i = 0; bool ok = true;
    bool need(size_t k) { if (i + k > n) { ok = false; return false; } return true; }
    uint8_t u8() { if (!need(1)) return 0; return p[i++]; }
    template <class T> T raw() { T v{}; if (!need(sizeof(T))) return v; std::memcpy(&v, p + i, sizeof(T)); i += sizeof(T); return v; }
    uint64_t var() {
        uint64_t v = 0; int shift = 0;
        for (;;) {
            if (!need(1)) return 0;
            uint8_t c = p[i++];
            v |= static_cast<uint64_t>(c & 0x7f) << shift;
            if (!(c & 0x80)) break;
            shift += 7;
            if (shift > 63) { ok = false; return 0; }
        }
        return v;
    }
};
} // namespace detail

class Macro {
public:
    Header header;
    std::vector<Input> inputs;       // sorted by (tick, sub); equal keys keep insertion order
    std::vector<HashSample> hashes;  // optional desync samples, sorted by tick

    void clear() { inputs.clear(); hashes.clear(); }

    size_t lowerIndex(uint32_t tick, uint32_t sub = 0) const {
        Input k; k.tick = tick; k.sub = sub;
        return static_cast<size_t>(std::lower_bound(inputs.begin(), inputs.end(), k, inputLess) - inputs.begin());
    }

    // Fast path for recording: O(1) when the input is not earlier than the last one.
    void append(const Input& in) {
        if (inputs.empty() || !inputLess(in, inputs.back())) inputs.push_back(in);
        else inputs.insert(std::upper_bound(inputs.begin(), inputs.end(), in, inputLess), in);
    }

    // Drop every input at or after (tick, sub) and every hash sample at or after tick.
    size_t truncateFrom(uint32_t tick, uint32_t sub = 0) {
        size_t i = lowerIndex(tick, sub);
        size_t removed = inputs.size() - i;
        inputs.resize(i);
        hashes.erase(std::remove_if(hashes.begin(), hashes.end(),
                     [&](const HashSample& h) { return h.tick >= tick; }), hashes.end());
        return removed;
    }

    // Change substep settings; rescales every input's sub index. Returns true if precision was lost.
    bool configureSubstep(bool on, uint32_t rate) {
        const uint32_t oldN = header.subdivisions();
        header.substep = on;
        header.substepRate = std::max(rate, 1u);
        const uint32_t newN = header.subdivisions();
        bool lossy = false;
        for (auto& in : inputs) {
            uint64_t scaled = static_cast<uint64_t>(in.sub) * newN;
            if (scaled % oldN) lossy = true;
            in.sub = static_cast<uint32_t>(scaled / oldN);
        }
        return lossy;
    }

    struct Issue { size_t index; std::string text; };
    std::vector<Issue> validate() const {
        std::vector<Issue> out;
        struct Held { bool down = false; uint32_t tick = 0, sub = 0; };
        Held held[2][256] = {};
        for (size_t i = 0; i < inputs.size(); ++i) {
            const Input& in = inputs[i];
            Held& h = held[in.p2 ? 1 : 0][in.button];
            if (in.down) {
                if (h.down) out.push_back({i, "press while already held"});
                h = {true, in.tick, in.sub};
            } else {
                if (!h.down) out.push_back({i, "release without press"});
                else if (h.tick == in.tick && h.sub == in.sub) out.push_back({i, "zero-length click"});
                h.down = false;
            }
        }
        return out;
    }

    // ---- binary format -------------------------------------------------------
    // "MBOT" | u16 version | f64 tps | u8 flags | u32 rate | u32 levelId | u32 gdVersion | u8 platform
    // | varint count | inputs (varint tickDelta, u8 flags, [varint sub]) | [varint n, (varint tickDelta, u64 hash)*]
    // | u64 fnv1a of everything before
    std::vector<uint8_t> serialize() const {
        detail::Writer w;
        w.u8('M'); w.u8('B'); w.u8('O'); w.u8('T');
        w.raw<uint16_t>(header.version);
        w.raw<double>(header.tps);
        w.u8(static_cast<uint8_t>((header.substep ? 1 : 0) | (hashes.empty() ? 0 : 2)));
        w.raw<uint32_t>(header.substepRate);
        w.raw<uint32_t>(header.levelId);
        w.raw<uint32_t>(header.gdVersion);
        w.u8(header.platform);
        w.var(inputs.size());
        uint32_t prev = 0;
        for (const Input& in : inputs) {
            w.var(in.tick - prev); prev = in.tick;
            const uint8_t btn = static_cast<uint8_t>(std::min<int>(std::max<int>(in.button, 1), 4) - 1);
            w.u8(static_cast<uint8_t>((in.down ? 1 : 0) | (in.p2 ? 2 : 0) | (in.sub ? 4 : 0) | (btn << 3)));
            if (in.sub) w.var(in.sub);
        }
        if (!hashes.empty()) {
            w.var(hashes.size());
            uint32_t hp = 0;
            for (const auto& h : hashes) { w.var(h.tick - hp); hp = h.tick; w.raw<uint64_t>(h.hash); }
        }
        w.raw<uint64_t>(fnv1a(w.b.data(), w.b.size()));
        return std::move(w.b);
    }

    static std::optional<Macro> deserialize(const uint8_t* data, size_t size) {
        if (size < 8 + 8) return std::nullopt;
        uint64_t stored; std::memcpy(&stored, data + size - 8, 8);
        if (stored != fnv1a(data, size - 8)) return std::nullopt;
        detail::Reader r{data, size - 8};
        if (r.u8() != 'M' || r.u8() != 'B' || r.u8() != 'O' || r.u8() != 'T') return std::nullopt;
        Macro m;
        m.header.version = r.raw<uint16_t>();
        if (m.header.version != 1) return std::nullopt;
        m.header.tps = r.raw<double>();
        const uint8_t flags = r.u8();
        m.header.substep = flags & 1;
        m.header.substepRate = r.raw<uint32_t>();
        m.header.levelId = r.raw<uint32_t>();
        m.header.gdVersion = r.raw<uint32_t>();
        m.header.platform = r.u8();
        if (!r.ok || !(m.header.tps >= 1.0)) return std::nullopt;
        const uint64_t count = r.var();
        if (!r.ok || count > size) return std::nullopt;
        m.inputs.reserve(count);
        uint64_t tick = 0;
        for (uint64_t i = 0; i < count; ++i) {
            tick += r.var();
            const uint8_t f = r.u8();
            Input in;
            in.tick = static_cast<uint32_t>(tick);
            in.down = f & 1; in.p2 = f & 2;
            in.button = static_cast<uint8_t>(((f >> 3) & 3) + 1);
            in.sub = (f & 4) ? static_cast<uint32_t>(r.var()) : 0;
            if (!r.ok || tick > 0xffffffffull) return std::nullopt;
            if (!m.inputs.empty() && inputLess(in, m.inputs.back())) return std::nullopt;
            m.inputs.push_back(in);
        }
        if (flags & 2) {
            const uint64_t hc = r.var();
            if (!r.ok || hc > size) return std::nullopt;
            uint64_t ht = 0;
            for (uint64_t i = 0; i < hc; ++i) {
                ht += r.var();
                HashSample s{static_cast<uint32_t>(ht), r.raw<uint64_t>()};
                if (!r.ok) return std::nullopt;
                m.hashes.push_back(s);
            }
        }
        if (!r.ok || r.i != r.n) return std::nullopt;
        return m;
    }
};

// ---- editing operations (each returns the new input list; apply via EditHistory) ----
namespace ops {
inline std::vector<Input> erase(const Macro& m, size_t i) {
    auto v = m.inputs; if (i < v.size()) v.erase(v.begin() + i); return v;
}
inline std::vector<Input> insert(const Macro& m, const Input& in) {
    auto v = m.inputs; v.insert(std::upper_bound(v.begin(), v.end(), in, inputLess), in); return v;
}
// Shift inputs [first, last] (inclusive) by dTicks, clamped at tick 0.
inline std::vector<Input> shift(const Macro& m, size_t first, size_t last, int64_t dTicks) {
    auto v = m.inputs;
    for (size_t i = first; i <= last && i < v.size(); ++i) {
        int64_t t = static_cast<int64_t>(v[i].tick) + dTicks;
        v[i].tick = static_cast<uint32_t>(std::max<int64_t>(t, 0));
    }
    std::stable_sort(v.begin(), v.end(), inputLess);
    return v;
}
inline std::vector<Input> snapToTick(const Macro& m, size_t first, size_t last) {
    auto v = m.inputs;
    for (size_t i = first; i <= last && i < v.size(); ++i) v[i].sub = 0;
    std::stable_sort(v.begin(), v.end(), inputLess);
    return v;
}
inline std::vector<Input> trimAfter(const Macro& m, uint32_t tick) {
    auto v = m.inputs;
    v.resize(m.lowerIndex(tick + 1, 0));
    return v;
}
} // namespace ops

// Undo/redo by storing only the changed span of each edit.
class EditHistory {
public:
    explicit EditHistory(size_t maxDepth = 256) : max_(maxDepth) {}
    void commit(Macro& m, std::vector<Input> next) {
        auto& cur = m.inputs;
        size_t pre = 0;
        while (pre < cur.size() && pre < next.size() && cur[pre] == next[pre]) ++pre;
        size_t suf = 0;
        while (suf < cur.size() - pre && suf < next.size() - pre &&
               cur[cur.size() - 1 - suf] == next[next.size() - 1 - suf]) ++suf;
        Splice s{pre, {cur.begin() + pre, cur.end() - suf}, {next.begin() + pre, next.end() - suf}};
        if (s.removed.empty() && s.inserted.empty()) return;
        apply(m, s.pos, s.removed.size(), s.inserted);
        m.hashes.clear();   // samples after an edit no longer describe this macro
        undo_.push_back(std::move(s)); redo_.clear();
        if (undo_.size() > max_) undo_.erase(undo_.begin());
    }
    bool undo(Macro& m) {
        if (undo_.empty()) return false;
        Splice s = std::move(undo_.back()); undo_.pop_back();
        apply(m, s.pos, s.inserted.size(), s.removed);
        redo_.push_back(std::move(s)); return true;
    }
    bool redo(Macro& m) {
        if (redo_.empty()) return false;
        Splice s = std::move(redo_.back()); redo_.pop_back();
        apply(m, s.pos, s.removed.size(), s.inserted);
        undo_.push_back(std::move(s)); return true;
    }
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    void clear() { undo_.clear(); redo_.clear(); }
private:
    struct Splice { size_t pos; std::vector<Input> removed, inserted; };
    static void apply(Macro& m, size_t pos, size_t removeCount, const std::vector<Input>& ins) {
        m.inputs.erase(m.inputs.begin() + pos, m.inputs.begin() + pos + removeCount);
        m.inputs.insert(m.inputs.begin() + pos, ins.begin(), ins.end());
    }
    std::vector<Splice> undo_, redo_;
    size_t max_;
};

} // namespace mb
