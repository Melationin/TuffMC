// Standalone TUFF_PLUGIN_LOADER core/bridge test. No network session required.
#include "../bridge/action.hpp"
#include "../host/entity.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::plugin;
void check(bool ok, const char *what) {
  if (!ok) throw std::runtime_error(what);
}
struct Probe final : ActionSink {
  World world;
  uint32_t deny = 0;
  int attempts = 0, mounted = 0, failed = 0, left = 0, moves = 0;
  int target = 0;
  uint64_t pending = 0;
  std::array<double,3> end{};
  Probe() {
    world.loadChunk(0, 0);
    bindActions(world, this, (1ULL << TP_MOUNT) | (1ULL << TP_DISMOUNT) |
                            (1ULL << TP_VEHICLE_MOVE));
  }
  ~Probe() { bindActions(world, nullptr, 0); }
  void identify(Action &a, Entity *e) override { a.uuid = e->uuid; }
  bool action(const Action &a, bool after, bool ok) override {
    check(a.value == target && !a.text.empty() && a.id, "vehicle identity");
    if (!after) {
      check(a.kind != TP_VEHICLE_MOVE, "move must be post-only");
      ++attempts;
      pending = a.id;
      return a.kind != deny;
    }
    if (a.kind == TP_VEHICLE_MOVE) {
      ++moves;
      end = a.destination;
    } else {
      if (a.kind == TP_MOUNT || a.flags)
        check(a.id == pending, "transaction mismatch");
      if (!ok) ++failed;
      else if (a.kind == TP_MOUNT) ++mounted;
      else ++left;
    }
    return true;
  }
};
void run() {
  Probe f;
  auto &w = f.world;
  auto rider = std::make_shared<ServerPlayer>(w, Vec3{2,65,2}, "Travel");
  auto cart = std::make_shared<Minecart>(w, Vec3{2,65,2});
  auto boat = std::make_shared<Boat>(w, Vec3{10,65,10});
  check(w.addEntity(rider) && w.addEntity(cart) && w.addEntity(boat), "register");
  f.target = cart->id;
  f.deny = TP_MOUNT;
  check(!rider->startRiding(*cart) && !cart->isVehicle() && !rider->isPassenger() &&
        f.attempts == 1 && !f.mounted, "mount veto");
  f.deny = 0;
  check(rider->startRiding(*cart) && f.mounted == 1 && cart->getFirstPassenger() == rider,
        "mount");
  check(!rider->startRiding(*cart) && f.failed == 1, "duplicate ride");
  f.deny = TP_DISMOUNT;
  check(!requestDismount(*rider) && rider->getVehicle() == cart &&
        !rider->boardingCooldown && !f.left, "dismount veto");
  f.deny = 0;
  check(requestDismount(*rider) && !cart->isVehicle() && f.left == 1 &&
        rider->boardingCooldown == 60, "explicit detach");
  check(!rider->startRiding(*cart) && rider->startRiding(*cart, true), "cooldown");
  f.deny = TP_DISMOUNT;
  int before = f.attempts;
  cart->ejectPassengers();
  check(f.left == 2 && !rider->isPassenger() && before == f.attempts, "forced eject");
  f.deny = TP_MOUNT;
  check(rider->startRiding(*cart, true, false) && f.attempts == before,
        "silent restore must not be vetoed");
  rider->stopRiding();
  auto tick = [&](Entity &vehicle) {
    f.target = vehicle.id;
    int old = f.moves;
    vehicle.setDeltaMovement({0.2, -0.1, 0});
    vehicle.tick(w);
    auto p = vehicle.position;
    check(f.moves == old + 1 && f.end == std::array<double,3>{p.x,p.y,p.z},
          "one move per actual vehicle tick");
  };
  tick(*cart);
  tick(*boat);
}
} // namespace
int main() { run(); }
