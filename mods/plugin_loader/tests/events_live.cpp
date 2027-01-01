// Integration at the core/ActionSink boundary. No network, mock World or plugin ABI shim.
#include "../bridge/action.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/level/world.hpp"
#include <algorithm>
#include <stdexcept>
#include <vector>

namespace {
using namespace tuff;
using namespace tuff::plugin;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

struct Record {
  uint32_t kind;
  bool after, success;
  uint64_t id;
  std::string text, data;
  double value;
  uint32_t flags;
  EntityUuid uuid;
  Pos pos;
  std::array<double, 3> destination;
};

struct Fixture final : ActionSink {
  World world;
  std::vector<Record> log;
  uint32_t deny = 0;

  Fixture() {
    world.loadChunk(0, 0);
    bindActions(world, this, ActionMask{}.set());
  }
  ~Fixture() { bindActions(world, nullptr, 0); }
  void identify(Action &a, Entity *entity) override {
    a.uuid = entity->uuid;
    a.pos = entity->blockPosition();
  }
  bool action(const Action &a, bool after, bool success) override {
    check(&a.world == &world && a.id, "world or action id");
    log.push_back({a.kind, after, success, a.id, a.text, a.data, a.value,
                   a.flags, a.uuid, a.pos, a.destination});
    return after || deny != a.kind;
  }
  size_t count(uint32_t kind) const {
    return std::count_if(log.begin(), log.end(),
                         [=](const Record &r) { return r.kind == kind; });
  }
  const Record &last(uint32_t kind, bool after = true) const {
    for (auto it = log.rbegin(); it != log.rend(); ++it)
      if (it->kind == kind && it->after == after)
        return *it;
    throw std::runtime_error("missing event " + std::to_string(kind));
  }
};

void pickupAndDrop() {
  Fixture f;
  auto &w = f.world;
  auto p = std::make_shared<ServerPlayer>(w, Vec3{2.5, 64, 2.5}, "Collector");
  w.addEntity(p);
  check(f.count(TP_SPAWN) == 1 && f.last(TP_SPAWN).uuid == p->uuid &&
        !w.addEntity(p) && f.count(TP_SPAWN) == 1, "join once");
  auto *drop = p->drop(w, itemStack("minecraft:stone", 7), false, true);
  check(drop && f.count(TP_DROP) == 1 && f.last(TP_DROP).uuid == p->uuid &&
        f.last(TP_DROP).flags == 1 && f.last(TP_DROP).value == 7, "hand drop");
  int space = 3, calls = 0, received = 0;
  p->onItemPickup = [&](const ItemStack &s) {
    ++calls;
    int n = std::min(space, s.count);
    received += n;
    space -= n;
    return n;
  };
  drop->playerTouch(w, *p);
  drop->pickupDelay = 0;
  drop->setTarget(EntityUuid{1, 2, 3, 4});
  drop->playerTouch(w, *p);
  check(!calls && !f.count(TP_PICKUP), "delay and owner gate");
  drop->setTarget(p->uuid);
  f.deny = TP_PICKUP;
  drop->playerTouch(w, *p);
  check(!calls && drop->item.count == 7 && f.count(TP_PICKUP) == 1,
        "veto before inventory");
  f.deny = 0;
  drop->playerTouch(w, *p);
  const auto &partial = f.last(TP_PICKUP);
  check(partial.id == f.last(TP_PICKUP, false).id && partial.success &&
        partial.flags == 4 && partial.value == 3 && partial.uuid == p->uuid &&
        partial.text == "minecraft:stone" && received + drop->item.count == 7,
        "partial insertion");
  drop->playerTouch(w, *p);
  check(!f.last(TP_PICKUP).success && f.last(TP_PICKUP).flags == 4 &&
        !drop->isRemoved() && drop->item.count == 4, "full inventory");
  space = 4;
  drop->playerTouch(w, *p);
  drop->discard();
  check(drop->isRemoved() && received == 7 && f.last(TP_PICKUP).flags == 0 &&
        f.count(TP_REMOVE) == 1 && f.last(TP_REMOVE).uuid == drop->uuid &&
        !f.last(TP_REMOVE).flags && !f.count(TP_DEATH), "collect once");
  w.spawnItemAt({3.5, 64, 4.5}, itemStack("minecraft:stone", 2), false);
  check(f.count(TP_DROP) == 2 && f.last(TP_DROP).value == 2 &&
        f.last(TP_DROP).pos == Pos{3, 64, 4}, "world drop");
}

void mobPickup() {
  Fixture f;
  auto &w = f.world;
  auto piglin = std::make_shared<Piglin>();
  piglin->setPos(3.5, 64, 3.5);
  piglin->setSpawnReason(EntitySpawnReason::Command);
  w.addEntity(piglin);
  piglin->ensureAiInitialized();
  check(f.last(TP_SPAWN).value == 1 + static_cast<int>(EntitySpawnReason::Command),
        "mob spawn reason");
  auto gold = std::make_shared<ItemEntity>(w, piglin->position,
                                           itemStack("minecraft:gold_ingot", 2));
  w.addEntity(gold);
  f.deny = TP_PICKUP;
  PiglinAi::pickUpItem(w, *piglin, *gold);
  check(gold->item.count == 2 && piglin->getItemBySlot(EquipmentSlot::OffHand).empty(),
        "piglin veto");
  f.deny = 0;
  PiglinAi::pickUpItem(w, *piglin, *gold);
  check(gold->item.count == 1 && f.last(TP_PICKUP).flags == 1 &&
        f.last(TP_PICKUP).uuid == piglin->uuid && f.last(TP_PICKUP).value == 1 &&
        piglin->getItemBySlot(EquipmentSlot::OffHand).count == 1, "piglin takes one");
}

void damageAndDeath() {
  Fixture f;
  auto &w = f.world;
  auto body = std::make_shared<LivingEntity>("minecraft:villager");
  body->setPos(1.5, 64, 1.5);
  w.addEntity(body);
  body->attributes().ensure(AttributeId::MaxAbsorption).setBaseValue(4);
  body->setAbsorptionAmount(2);
  const auto start = body->health();
  f.deny = TP_DAMAGE;
  check(!body->hurt(w, DamageKind::Generic, 5) && body->health() == start &&
        body->absorptionAmount() == 2 && !body->invulnerableTime, "damage veto");
  f.deny = 0;
  check(body->hurt(w, DamageKind::Generic, 5) && body->health() == start - 3 &&
        f.last(TP_DAMAGE, false).value == 5 && f.last(TP_DAMAGE).value == 3,
        "post absorption health delta");
  check(!body->hurt(w, DamageKind::Generic, 5) && !f.last(TP_DAMAGE).success &&
        f.last(TP_DAMAGE).value == 0, "cooldown");
  body->setItemSlot(EquipmentSlot::OffHand, itemStack("minecraft:totem_of_undying", 1));
  check(body->hurt(w, DamageKind::Generic, 100) && body->isAlive() &&
        !f.count(TP_DEATH), "totem");
  body->invulnerableTime = 0;
  check(body->hurt(w, DamageKind::Generic, 100) && !body->isAlive() &&
        f.count(TP_DEATH) == 1 && f.last(TP_DEATH).uuid == body->uuid &&
        &f.last(TP_DAMAGE) < &f.last(TP_DEATH), "lethal damage before death");
}

void teleport() {
  Fixture f;
  auto &w = f.world;
  auto p = std::make_shared<ServerPlayer>(w, Vec3{1.5, 64, 1.5}, "Traveller");
  w.addEntity(p);
  w.setBlock({6, 63, 5}, defaultState("stone"), 2);
  f.deny = TP_TELEPORT;
  check(!p->randomTeleport(w, 6.5, 68, 5.5, false) && p->position.x == 1.5 &&
        f.last(TP_TELEPORT, false).destination[1] == 64, "landing veto");
  f.deny = 0;
  check(!p->randomTeleport(w, 100.5, 68, 5.5, false) &&
        !f.last(TP_TELEPORT).success && p->position.x == 1.5, "unloaded landing");
  check(p->randomTeleport(w, 6.5, 68, 5.5, false) && p->position.y == 64 &&
        f.last(TP_TELEPORT).success && p->position.x == 6.5, "land");
  f.deny = TP_TELEPORT;
  p->setAsInsidePortal({6, 64, 5}, PortalKind::EndPortal);
  p->handlePortal(w);
  check(!w.hasPendingPortalTransfer(p->id) && !p->portalCooldown &&
        f.last(TP_TELEPORT, false).text == "portal_request", "portal veto");
  f.deny = 0;
  p->setAsInsidePortal({6, 64, 5}, PortalKind::EndPortal);
  p->handlePortal(w);
  check(w.hasPendingPortalTransfer(p->id) && f.last(TP_TELEPORT).success,
        "portal admission");
  check(w.detachEntityForDimensionTransfer(p) && !p->isRemoved() &&
        f.last(TP_REMOVE).flags == 1 && !f.count(TP_DEATH), "live detach");
}

void pearl(bool veto) {
  Fixture f;
  auto &w = f.world;
  auto p = std::make_shared<ServerPlayer>(w, Vec3{1.5, 64, 1.5}, "Thrower");
  p->creative = false;
  w.addEntity(p);
  w.setBlock({8, 63, 8}, defaultState("stone"), 2);
  auto pearl = std::make_shared<ThrownEnderpearl>();
  pearl->setOwner(p.get());
  pearl->setPos(8.5, 64.5, 8.5);
  pearl->deltaMovement = {0, -1, 0};
  w.addEntity(pearl);
  const float initial = p->health();
  int packets = 0;
  p->onPositionTeleport = [&](const Vec3 &) { ++packets; };
  if (veto)
    f.deny = TP_TELEPORT;
  w.tick();
  check(pearl->isRemoved() && f.last(TP_TELEPORT, false).text == "ender_pearl",
        "pearl impact");
  check(packets == !veto && p->position.x == (veto ? 1.5 : 8.5) &&
        p->health() == initial - (veto ? 0 : 5), "pearl teleport and damage");
}
} // namespace

int main() {
  pickupAndDrop();
  mobPickup();
  damageAndDeath();
  teleport();
  pearl(true);
  pearl(false);
}
