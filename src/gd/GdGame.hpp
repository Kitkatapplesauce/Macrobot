#pragma once
// Adapter: the only place that turns engine requests into Geometry Dash calls.
// Every call into the game goes through Runtime::passThrough so our own hooks don't intercept it.
#include <Geode/Geode.hpp>
#include "Runtime.hpp"

namespace mbgd {

class GdGame final : public mb::IGame {
public:
    explicit GdGame(GJBaseGameLayer* layer, bool gameIsLastTick = true) : layer_(layer), gameLast_(gameIsLastTick) {}

    void runStep(double dt, bool finalPart) override {
        PassThrough pt;
        // VERIFY (2.2091): processCommands(float dt, bool isHalfTick, bool isLastTick) runs exactly ONE physics step.
        // Earlier pieces of a split tick are never "last"; the final piece inherits the game's own isLastTick.
        layer_->processCommands(static_cast<float>(dt), false, finalPart ? gameLast_ : false);
    }
    void setButton(bool down, uint8_t button, bool p2) override {
        Injecting inj;
        layer_->handleButton(down, button, !p2);   // VERIFY signature: handleButton(bool down, int button, bool isPlayer1)
    }

    struct Snap { geode::Ref<CheckpointObject> cp; bool held1 = false, held2 = false; };

    mb::SnapshotHandle capture() override {
        auto* pl = PlayLayer::get();
        if (!pl) return nullptr;
        auto snap = std::make_shared<Snap>();
        snap->cp = pl->createCheckpoint();         // VERIFY: createCheckpoint() returns CheckpointObject*
        snap->held1 = layer_->m_player1 && layer_->m_player1->m_holdingButtons[1];   // VERIFY field
        snap->held2 = layer_->m_player2 && layer_->m_player2->m_holdingButtons[1];
        return snap;
    }
    void restore(const mb::SnapshotHandle& h) override {
        auto* pl = PlayLayer::get();
        auto snap = std::static_pointer_cast<Snap>(h);
        if (!pl || !snap) return;
        { PassThrough pt; pl->loadFromCheckpoint(snap->cp); }
        // loadFromCheckpoint does not restore held buttons: put them back explicitly.
        setButton(snap->held1, 1, false);
        setButton(snap->held2, 1, true);
    }
    uint64_t stateHash() override {
        mb::Hasher h;
        for (PlayerObject* p : {layer_->m_player1, layer_->m_player2}) {
            if (!p) continue;
            // VERIFY fields: position, y velocity, rotation, gravity and ground flags.
            h.add(p->getPositionX()); h.add(p->getPositionY()); h.add(p->m_yVelocity);
            h.add(p->getRotation()); h.add(p->m_isUpsideDown); h.add(p->m_isOnGround);
        }
        return h.value();
    }
    void setTurbo(bool t) override { turbo_ = t; }   // TODO: skip particles/audio while t is true (visual-only work)

private:
    struct Injecting {
        bool prev; Injecting() : prev(Runtime::get().injecting) { Runtime::get().injecting = true; }
        ~Injecting() { Runtime::get().injecting = prev; }
    };
    struct PassThrough {
        bool prev; PassThrough() : prev(Runtime::get().passThrough) { Runtime::get().passThrough = true; }
        ~PassThrough() { Runtime::get().passThrough = prev; }
    };
    GJBaseGameLayer* layer_;
    bool gameLast_;
    bool turbo_ = false;
};

} // namespace mbgd
