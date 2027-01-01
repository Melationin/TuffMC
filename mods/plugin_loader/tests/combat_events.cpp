// Run against a plugin-enabled core. Exercise real simulation and registration.
#include "../bridge/combat.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/wither.hpp"
#include "tuff/world/level/world.hpp"
#include <functional>
#include <limits>
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::plugin;
constexpr Vec3 origin{2.5, 64.5, 2.5};
constexpr Pos block{2, 64, 2};
constexpr double invalid = std::numeric_limits<double>::quiet_NaN();

void check(bool ok, const char *why) {
  if (!ok) throw std::runtime_error(why);
}

struct Fixture final : ActionSink {
  World w;
  std::function<bool(Action &)> edit;
  int pre[TP_EVENT_LAST + 1]{}, post[TP_EVENT_LAST + 1]{};
  bool ok[TP_EVENT_LAST + 1]{};
  double value[TP_EVENT_LAST + 1]{};
  std::string text[TP_EVENT_LAST + 1];
  Fixture() {
    w.loadChunk(0, 0);
    bindActions(w, this, ActionMask{}.set());
  }
  ~Fixture() { bindActions(w, nullptr, 0); }
  void identify(Action &a, Entity *e) override {
    a.uuid = e->uuid;
    a.pos = e->blockPosition();
  }
  bool decide(Action &a) override {
    ++pre[a.kind];
    return !edit || edit(a);
  }
  bool action(const Action &a, bool after, bool success) override {
    check(after && a.id, "unexpected dispatch");
    ++post[a.kind];
    ok[a.kind] = success;
    value[a.kind] = a.value;
    text[a.kind] = a.text;
    return true;
  }
};

void damage() {
  Fixture f;
  auto e = std::make_shared<LivingEntity>("minecraft:villager");
  e->setPos(origin);
  f.w.addEntity(e);
  e->attributes().ensure(AttributeId::MaxAbsorption).setBaseValue(4);
  e->setAbsorptionAmount(2);
  double amount = 5;
  f.edit = [&](Action &a) {
    if (a.kind == TP_DAMAGE) {
      check(a.mutableFields == TP_EDIT_VALUE, "damage mask");
      a.value = amount;
    }
    return true;
  };
  auto start = e->health();
  check(e->hurt(f.w, DamageKind::Generic, 1) && e->health() == start - 3 &&
        f.value[TP_DAMAGE] == 3, "edited damage before absorption");
  check(!e->hurt(f.w, DamageKind::Generic, 10) && !f.ok[TP_DAMAGE] &&
        e->health() == start - 3, "cooldown uses edited amount");
  auto item = std::make_shared<ItemEntity>(f.w, origin, itemStack("minecraft:stone"));
  f.w.addEntity(item);
  amount = invalid;
  check(!item->hurtServer(f.w, DamageSource::fromKind(DamageKind::Generic), 1) &&
        item->health == 5, "invalid damage");
  amount = 2;
  check(item->hurtServer(f.w, DamageSource::fromKind(DamageKind::Generic), 1) &&
        item->health == 3 && f.value[TP_DAMAGE] == 2, "item damage");
}

void explosion() {
  Fixture f;
  f.w.setBlock(block, Blocks::DIRT.defaultState(), 2);
  f.edit = [](Action &a) { return a.kind != TP_EXPLODE; };
  auto blast = [&] {
    f.w.explode(nullptr, origin, 0.01f, false, nullptr, ExplosionInteraction::Block);
  };
  blast();
  check(!f.post[TP_EXPLOSION] && f.w.getBlock(block).is(Blocks::DIRT), "blast veto");
  bool keep = true;
  f.edit = [&](Action &a) {
    if (a.kind == TP_EXPLODE) {
      check(a.mutableFields == (TP_EDIT_FLAGS | TP_EDIT_VALUE), "blast mask");
      a.value = 3;
      if (keep) a.flags = 0;
    }
    return true;
  };
  blast();
  check(f.value[TP_EXPLOSION] == 3 && f.w.getBlock(block).is(Blocks::DIRT),
        "suppress block damage");
  keep = false;
  blast();
  check(f.w.getBlock(block).isAir() && f.post[TP_EXPLOSION] == 2, "power applied");
  f.w.explodeTriggerBlock(nullptr, origin, 1);
  check(f.post[TP_EXPLOSION] == 3 && f.value[TP_EXPLOSION] == 3 &&
        f.text[TP_EXPLODE] == "trigger", "wind trigger");
}

void spawn() {
  Fixture f;
  auto entity = createEntityById(f.w, "minecraft:pig", origin);
  check(bool(entity), "summon factory");
  f.edit = [](Action &a) { return a.kind != TP_SPAWN_BEFORE; };
  f.w.setBlock(block, Blocks::TNT.defaultState(), 2);
  check(!f.w.primeTntBlock(block, nullptr) && f.w.getBlock(block).is(Blocks::TNT)
        && !f.post[TP_SPAWN], "veto before consuming TNT");
  double x = invalid;
  f.edit = [&](Action &a) {
    if (a.kind == TP_SPAWN_BEFORE) {
      check(a.mutableFields == TP_EDIT_DESTINATION, "spawn mask");
      a.destination = {x, 65, 4};
    }
    return true;
  };
  for (double bad : {invalid, 100.0, 1e99}) {
    x = bad;
    check(!spawnFresh(f.w, entity, "plugin") && !entity->id &&
          !f.post[TP_SPAWN], "reject invalid/unloaded spawn");
  }
  x = 8.5;
  check(spawnFresh(f.w, entity, "plugin") && entity->position.x == x &&
        entity->oldPosition.x == x && entity->blockPosition().y == 65 &&
        f.post[TP_SPAWN] == 1, "position edited before registration");
  int n = f.pre[TP_SPAWN_BEFORE];
  auto restored = std::make_shared<ItemEntity>(f.w, origin, itemStack("minecraft:stone"));
  check(f.w.addEntityWithId(restored, 77) && restored->position.x == origin.x &&
        f.pre[TP_SPAWN_BEFORE] == n && f.post[TP_SPAWN] == 2, "fixed ID bypass");
}

void directLoot() {
  Fixture f;
  auto boss = std::make_shared<WitherBoss>();
  boss->setPos(origin);
  f.w.addEntity(boss);
  f.edit = [&](Action &a) {
    if (a.kind == TP_DEATH_DROP) {
      check(a.text == "minecraft:nether_star" && a.uuid == boss->uuid,
            "custom drop victim");
      f.w.spawnItemAt(origin, "minecraft:stone", 1);
      a.text = "minecraft:diamond";
      a.value = 4;
    }
    return true;
  };
  check(boss->hurt(f.w, DamageKind::Generic, 1000), "kill boss");
  ItemEntity *drop = nullptr;
  for (const auto &e : f.w.entities)
    if (auto *item = dynamic_cast<ItemEntity *>(e.get()))
      if (item->item.id() == "minecraft:diamond")
        drop = item;
  check(f.pre[TP_DEATH_DROP] == 1 && f.pre[TP_SPAWN_BEFORE] == 2 &&
        drop && drop->item.id() == "minecraft:diamond" && drop->item.count == 4 &&
        drop->age == -6000 && drop->pickupDelay == 10, "direct loot and nested spawn");
}

void loot(const std::string &id, double count, bool success, bool veto = false) {
  Fixture f;
  auto victim = std::make_shared<Mob>("minecraft:villager");
  victim->setPos(origin);
  victim->setItemSlotAndDropWhenKilled(EquipmentSlot::MainHand,
                                      itemStack("minecraft:stone", 2));
  f.w.addEntity(victim);
  f.edit = [&](Action &a) {
    if (a.kind == TP_DEATH_DROP) {
      check(a.uuid == victim->uuid && a.text == "minecraft:stone" &&
            a.value == 2 && a.mutableFields == (TP_EDIT_TEXT | TP_EDIT_VALUE),
            "victim and stack");
      a.text = id;
      a.value = count;
      return !veto;
    }
    return true;
  };
  check(victim->hurt(f.w, DamageKind::Generic, 100) && !victim->isAlive() &&
        f.pre[TP_DEATH_DROP] == 1 && f.ok[TP_DEATH_DROP] == success,
        "equipment death drop");
  int items = 0;
  for (const auto &e : f.w.entities)
    if (auto *drop = dynamic_cast<ItemEntity *>(e.get())) {
      ++items;
      check(drop->item.id() == id && drop->item.count == count &&
            f.text[TP_DROP] == id && f.value[TP_DROP] == count, "live stack");
    }
  check(items == int(success), "unexpected drop");
  f.w.spawnItemAt(origin, "minecraft:stone", 1);
  check(f.pre[TP_DEATH_DROP] == 1 && f.ok[TP_DROP], "loot scope restored");
}
} // namespace

int main() {
  damage();
  explosion();
  spawn();
  directLoot();
  loot("minecraft:diamond", 7, true);
  loot("minecraft:stone", 3, true);
  loot("minecraft:stone", 2, false, true);
  loot("minecraft:unknown_item", 1, false);
  loot("minecraft:air", 1, false);
  loot("minecraft:diamond_sword", 2, false);
  for (double bad : {invalid, 0., -1., 1.5, 65., 1e99})
    loot("minecraft:stone", bad, false);
}
