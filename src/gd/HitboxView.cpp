// Live hitbox drawing: only what is inside (camera + lookahead + conservative margin) is processed.
// All reads of GD object fields live in this file (VERIFY-marked) so they are easy to adjust.
#include <Geode/Geode.hpp>
#include "Runtime.hpp"

using namespace geode::prelude;
using namespace mb::hb;

namespace mbgd {
namespace {

constexpr float kPi = 3.14159265f;

Role roleOf(GameObject* o) {
    switch (o->m_objectType) {                       // VERIFY enumerators
        case GameObjectType::Hazard: case GameObjectType::AnimatedHazard: return Role::Hazard;
        case GameObjectType::Solid: case GameObjectType::Slope: return Role::Solid;
        case GameObjectType::Decoration: case GameObjectType::Modifier: return Role::Other;
        default: return Role::Interactive;           // portals, pads, rings, orbs...
    }
}

// Build a shape from an object's four oriented-box corners (p1..p4 in order).
Shape fromCorners(uint32_t id, Role role, CCPoint p1, CCPoint p2, CCPoint p3, CCPoint p4) {
    const Vec2 c{(p1.x + p3.x) * .5f, (p1.y + p3.y) * .5f};
    const float e1x = p2.x - p1.x, e1y = p2.y - p1.y, e2x = p4.x - p1.x, e2y = p4.y - p1.y;
    const float rot = std::atan2(e1y, e1x);
    Vec2 half{std::sqrt(e1x * e1x + e1y * e1y) * .5f, std::sqrt(e2x * e2x + e2y * e2y) * .5f};
    return std::fabs(rot) < 1e-3f ? makeRect(id, role, c.x - half.x, c.y - half.y, c.x + half.x, c.y + half.y)
                                  : makeRot(id, role, c, half, rot);
}

// The OBB2D field names differ between versions, so detect them at compile time instead of hardcoding.
// If none of the known layouts matches, this returns false and the object is drawn as its bounding rectangle
// (rotated hazards then show a larger axis-aligned box). To fix: look up OBB2D's fields on
// docs.geode-sdk.org/classes/OBB2D and add a branch here.
template <class B>
bool orientedShape(B* b, uint32_t id, Role role, Shape& out) {
    if constexpr (requires { b->m_corners[0].x; b->m_corners[3].y; }) {
        out = fromCorners(id, role, b->m_corners[0], b->m_corners[1], b->m_corners[2], b->m_corners[3]);
        return true;
    } else if constexpr (requires { b->m_center.x; b->m_rotation; b->m_width; b->m_height; }) {
        out = makeRot(id, role, {b->m_center.x, b->m_center.y}, {b->m_width * .5f, b->m_height * .5f}, b->m_rotation * kPi / 180.f);
        return true;
    } else {
        return false;
    }
}

bool objectShape(GameObject* o, Shape& out) {
    const Role role = roleOf(o);
    if (role == Role::Other) return false;
    const uint32_t id = static_cast<uint32_t>(o->m_uniqueID);                  // VERIFY field
    if (o->m_objectRadius > 0.f) {                                             // VERIFY: circle objects (saws, orbs)
        const auto p = o->getPosition();
        out = makeCircle(id, role, {p.x, p.y}, o->m_objectRadius * std::max(o->getScaleX(), o->getScaleY()));
        return true;
    }
    if (auto* box = o->m_orientedBox) {
        if (orientedShape(box, id, role, out)) return true;                    // rotated rectangle
    }
    const auto r = o->getObjectRect();
    out = makeRect(id, role, r.origin.x, r.origin.y, r.origin.x + r.size.width, r.origin.y + r.size.height);
    return true;
}

bool kindEnabled(const HitboxCfg& c, const Shape& s) {
    if (c.onlyHazards && s.role != Role::Hazard) return false;
    switch (s.kind) { case Kind::Rect: return c.oRect; case Kind::RotRect: return c.oRot; case Kind::Circle: return c.oCircle; }
    return true;
}

ccColor4F colorOf(Role r, float a) {
    switch (r) {
        case Role::Hazard: return {1.f, 0.f, 0.f, a};         // red = hazard
        case Role::Solid: return {0.f, 0.4f, 1.f, a};
        case Role::Interactive: return {0.f, 1.f, 0.4f, a};
        default: return {0.6f, 0.6f, 0.6f, a};
    }
}
ccColor4F playerColor(PlayerBox b) {
    switch (b) {
        case PlayerBox::Outer: return {1.f, 0.6f, 0.f, 1.f};
        case PlayerBox::Rotated: return {1.f, 0.f, 1.f, 1.f};
        case PlayerBox::Inner: return {1.f, 1.f, 0.f, 1.f};
        default: return {0.f, 1.f, 1.f, 1.f};
    }
}

void drawShape(CCDrawNode* n, const Shape& s, ccColor4F border, ccColor4F fill, float ppu, std::vector<Vec2>& tmp, std::vector<CCPoint>& pts) {
    outline(s, ppu, tmp);
    pts.clear();
    for (auto v : tmp) pts.push_back({v.x, v.y});
    n->drawPolygon(pts.data(), static_cast<unsigned>(pts.size()), fill, 0.6f, border);
}

// Player hitboxes. VERIFY: outer = getObjectRect(); inner/circle sizes are the assumed ones below.
void playerShapes(PlayerObject* p, const HitboxCfg& c, std::vector<std::pair<PlayerBox, Shape>>& out) {
    if (!p) return;
    const auto r = p->getObjectRect();
    const Vec2 ctr{r.origin.x + r.size.width * .5f, r.origin.y + r.size.height * .5f};
    const Vec2 half{r.size.width * .5f, r.size.height * .5f};
    if (c.pOuter) out.push_back({PlayerBox::Outer, makeRect(0, Role::Other, ctr.x - half.x, ctr.y - half.y, ctr.x + half.x, ctr.y + half.y)});
    if (c.pRot) out.push_back({PlayerBox::Rotated, makeRot(0, Role::Other, ctr, half, -p->getRotation() * kPi / 180.f)});
    if (c.pInner) out.push_back({PlayerBox::Inner, makeRect(0, Role::Other, ctr.x - half.x * c.innerScale, ctr.y - half.y * c.innerScale, ctr.x + half.x * c.innerScale, ctr.y + half.y * c.innerScale)});
    if (c.pCircle) out.push_back({PlayerBox::Circle, makeCircle(0, Role::Other, ctr, half.x)});
}

} // namespace

void updateHitboxes(PlayLayer* pl) {
    auto& rt = Runtime::get();
    static CCDrawNode* node = nullptr;
    static std::vector<Vec2> tmp; static std::vector<CCPoint> pts;
    static std::vector<std::pair<PlayerBox, Shape>> ps;

    auto* layer = pl->m_objectLayer;                                           // VERIFY
    if (!layer) return;
    if (!node || node->getParent() != layer) {
        node = CCDrawNode::create(); node->setZOrder(10000); layer->addChild(node);
    }
    node->clear();

    // Active window in object-layer coordinates: camera rect + lookahead along travel + conservative margin.
    const auto win = CCDirector::get()->getWinSize();
    const float sc = std::max(layer->getScale(), 0.001f);
    WindowParams wp{-layer->getPositionX() / sc, -layer->getPositionY() / sc, 0, 0};
    wp.camX1 = wp.camX0 + win.width / sc; wp.camY1 = wp.camY0 + win.height / sc;
    wp.dirX = pl->m_player1 && pl->m_player1->m_isGoingLeft ? -1.f : 1.f;       // VERIFY field
    wp.lookahead = rt.hb.lookahead;
    wp.margin = rt.hb.margin;
    const Window w = makeWindow(wp);
    const float ppu = sc;

    const float fillA = static_cast<float>(rt.hb.opacity) / 255.f;
    for (auto* o : CCArrayExt<GameObject*>(pl->m_objects)) {                    // TODO(perf): iterate the game's sections instead
        if (!o) continue;
        const auto p = o->getPosition();
        if (p.x < w.x0 || p.x > w.x1 || p.y < w.y0 || p.y > w.y1) continue;   // cheap, conservative reject
        Shape s;
        if (!objectShape(o, s) || !kindEnabled(rt.hb, s)) continue;
        if (!w.touches(aabb(s))) continue;
        const auto col = colorOf(s.role, 1.f);
        drawShape(node, s, col, colorOf(s.role, fillA), ppu, tmp, pts);
    }
    ps.clear();
    playerShapes(pl->m_player1, rt.hb, ps);
    playerShapes(pl->m_player2, rt.hb, ps);
    for (auto& [kind, s] : ps) drawShape(node, s, playerColor(kind), {0, 0, 0, 0}, ppu, tmp, pts);
}

} // namespace mbgd
