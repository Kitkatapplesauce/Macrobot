#pragma once
// Hitbox geometry: shapes, overlap tests, the live "active window" (camera + lookahead),
// a lazy cache with hysteresis, and outline tessellation. No game dependencies.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace mb::hb {

struct Vec2 { float x = 0, y = 0; };

enum class Role : uint8_t { Solid, Hazard, Interactive, Other };   // Hazard is drawn red
enum class Kind : uint8_t { Rect, RotRect, Circle };               // obstacle shapes
enum class PlayerBox : uint8_t { Outer, Rotated, Inner, Circle };  // player hitbox types

struct Shape {
    uint32_t id = 0; Kind kind = Kind::Rect; Role role = Role::Solid;
    Vec2 c; Vec2 half; float rot = 0; float r = 0;   // rot in radians, counter-clockwise
};

inline Shape makeRect(uint32_t id, Role role, float x0, float y0, float x1, float y1) {
    Shape s; s.id = id; s.kind = Kind::Rect; s.role = role;
    s.c = {(x0 + x1) * 0.5f, (y0 + y1) * 0.5f}; s.half = {(x1 - x0) * 0.5f, (y1 - y0) * 0.5f}; return s;
}
inline Shape makeRot(uint32_t id, Role role, Vec2 c, Vec2 half, float rot) {
    Shape s; s.id = id; s.kind = Kind::RotRect; s.role = role; s.c = c; s.half = half; s.rot = rot; return s;
}
inline Shape makeCircle(uint32_t id, Role role, Vec2 c, float r) {
    Shape s; s.id = id; s.kind = Kind::Circle; s.role = role; s.c = c; s.r = r; return s;
}

struct Aabb { float x0, y0, x1, y1; };

inline Aabb aabb(const Shape& s) {
    if (s.kind == Kind::Circle) return {s.c.x - s.r, s.c.y - s.r, s.c.x + s.r, s.c.y + s.r};
    float ex = s.half.x, ey = s.half.y;
    if (s.kind == Kind::RotRect) {
        const float c = std::fabs(std::cos(s.rot)), n = std::fabs(std::sin(s.rot));
        ex = c * s.half.x + n * s.half.y; ey = n * s.half.x + c * s.half.y;
    }
    return {s.c.x - ex, s.c.y - ey, s.c.x + ex, s.c.y + ey};
}

namespace detail {
inline float dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline void axes(const Shape& s, Vec2& ax, Vec2& ay) {
    const float c = s.kind == Kind::RotRect ? std::cos(s.rot) : 1.f, n = s.kind == Kind::RotRect ? std::sin(s.rot) : 0.f;
    ax = {c, n}; ay = {-n, c};
}
inline float projRadius(const Shape& s, Vec2 axis) {
    Vec2 ax, ay; axes(s, ax, ay);
    return std::fabs(dot(axis, ax)) * s.half.x + std::fabs(dot(axis, ay)) * s.half.y;
}
} // namespace detail

inline std::array<Vec2, 4> corners(const Shape& s) {
    Vec2 ax, ay; detail::axes(s, ax, ay);
    const Vec2 a{ax.x * s.half.x, ax.y * s.half.x}, b{ay.x * s.half.y, ay.y * s.half.y};
    return {Vec2{s.c.x - a.x - b.x, s.c.y - a.y - b.y}, Vec2{s.c.x + a.x - b.x, s.c.y + a.y - b.y},
            Vec2{s.c.x + a.x + b.x, s.c.y + a.y + b.y}, Vec2{s.c.x - a.x + b.x, s.c.y - a.y + b.y}};
}

inline bool overlap(const Shape& a, const Shape& b) {
    using namespace detail;
    const bool ac = a.kind == Kind::Circle, bc = b.kind == Kind::Circle;
    if (ac && bc) { const float dx = a.c.x - b.c.x, dy = a.c.y - b.c.y, r = a.r + b.r; return dx * dx + dy * dy <= r * r; }
    if (ac || bc) {
        const Shape& circ = ac ? a : b; const Shape& box = ac ? b : a;
        Vec2 ax, ay; axes(box, ax, ay);
        const Vec2 d{circ.c.x - box.c.x, circ.c.y - box.c.y};
        const float lx = dot(d, ax), ly = dot(d, ay);
        const float dx = lx - std::clamp(lx, -box.half.x, box.half.x), dy = ly - std::clamp(ly, -box.half.y, box.half.y);
        return dx * dx + dy * dy <= circ.r * circ.r;
    }
    const Vec2 d{b.c.x - a.c.x, b.c.y - a.c.y};
    Vec2 axs[4]; axes(a, axs[0], axs[1]); axes(b, axs[2], axs[3]);
    for (const Vec2& ax : axs)
        if (std::fabs(dot(d, ax)) > projRadius(a, ax) + projRadius(b, ax)) return false;
    return true;
}

// ---- live active window: camera + lookahead along the direction of travel ----
struct Window {
    float x0, y0, x1, y1;
    bool touches(const Aabb& a) const { return a.x1 >= x0 && a.x0 <= x1 && a.y1 >= y0 && a.y0 <= y1; }
    Window grown(float g) const { return {x0 - g, y0 - g, x1 + g, y1 + g}; }
};
struct WindowParams {
    float camX0, camY0, camX1, camY1;
    float dirX = 1, dirY = 0;     // direction of travel (from player velocity / camera movement)
    float lookahead = 0;          // game units
    float margin = 0;             // conservative: >= largest object extent + player extent
};
inline Window makeWindow(const WindowParams& p) {
    Window w{p.camX0 - p.margin, p.camY0 - p.margin, p.camX1 + p.margin, p.camY1 + p.margin};
    if (p.dirX > 0.1f) w.x1 += p.lookahead; else if (p.dirX < -0.1f) w.x0 -= p.lookahead;
    if (p.dirY > 0.1f) w.y1 += p.lookahead; else if (p.dirY < -0.1f) w.y0 -= p.lookahead;
    return w;
}
inline float conservativeMargin(float maxObjectExtent, float playerExtent, float safety = 0) {
    return maxObjectExtent + playerExtent + safety;
}
inline float lookaheadFor(float speedUnitsPerSec, float seconds, float minUnits) {
    return std::max(minUnits, speedUnitsPerSec * seconds);
}

// ---- lazy cache: build on enter, reuse while static, recompute while dynamic, evict with hysteresis ----
class HitboxCache {
public:
    void beginFrame() { ++frame_; }
    template <class Build>
    const Shape& get(uint32_t id, bool dynamic, Build&& build) {
        auto it = map_.find(id);
        if (it == map_.end()) it = map_.emplace(id, Entry{build(), frame_}).first;
        else if (dynamic) it->second.shape = build();
        it->second.lastSeen = frame_;
        return it->second.shape;
    }
    void evict(const Window& evictWindow) {   // evictWindow should be larger than the entry window
        for (auto it = map_.begin(); it != map_.end();) {
            if (it->second.lastSeen != frame_ && !evictWindow.touches(aabb(it->second.shape))) it = map_.erase(it);
            else ++it;
        }
    }
    void clear() { map_.clear(); }
    size_t size() const { return map_.size(); }
private:
    struct Entry { Shape shape; uint64_t lastSeen; };
    std::unordered_map<uint32_t, Entry> map_;
    uint64_t frame_ = 0;
};

// Closed outline polygon. Circles get fewer segments when small on screen.
inline void outline(const Shape& s, float pxPerUnit, std::vector<Vec2>& out) {
    out.clear();
    if (s.kind != Kind::Circle) { auto c = corners(s); out.assign(c.begin(), c.end()); return; }
    const int seg = std::clamp(static_cast<int>(std::ceil(std::sqrt(std::max(s.r * pxPerUnit, 0.f)) * 4.f)), 8, 48);
    for (int i = 0; i < seg; ++i) {
        const float a = 6.2831853f * static_cast<float>(i) / static_cast<float>(seg);
        out.push_back({s.c.x + std::cos(a) * s.r, s.c.y + std::sin(a) * s.r});
    }
}

} // namespace mb::hb
