#include "track.hpp"
#include "rules.hpp"
#include <tuff/world/entity/mob.hpp>
#include <tuff/world/entity/player.hpp>
#include <tuff/world/item/item.hpp>
#include <tuff/world/level/world.hpp>
#include <stdexcept>

using namespace tuff;
using namespace tuff::command;

static void check(bool ok, const char *what) {
  if (!ok)
    throw std::runtime_error(what);
}

int main() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({4,63,4}, Blocks::STONE.defaultState());
  auto v = std::dynamic_pointer_cast<Villager>(createMob(world, "minecraft:villager"));
  check(bool(v), "villager factory");
  v->setPos(4.5,64,4.5);
  v->setNoAi(true);
  world.addEntity(v);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{6,64,4}, "Tester");
  world.addEntity(player);
  Dispatcher d;
  carpet::installTrack(d);
  Context ctx;
  Source src;
  ctx.world = src.world = &world;
  ctx.dispatcher = &d;
  auto run = [&](const char *cmd, bool success = true) {
    src.hadFailure = false;
    int rc = d.run(cmd, src, ctx);
    check((rc > 0 && !src.hadFailure) == success, cmd);
  };
  src.permissionLevel = 1;
  run("track villager breeding", false);
  src.permissionLevel = 2;
  run("track zombie breeding", false);
  run("track villager breeding");
  v->setAge(-32);
  v->setFoodLevel(12);
  v->mutableInventory()[0] = ItemStack(Items::BREAD, 6);
  auto &brain = v->brain();
  brain.setMemory(MemoryModuleType::Home, BrainGlobalPos{world.dimensionId(), {5,64,4}});
  v->tick(world);
  check(v->isCustomNameVisible() && v->customName() == "§2§l☖ §2§l♨§22 §8§l♡§8-32",
        "tick HEAD: home, inventory only, signed age");
  v->tickCount = 21;
  v->setAge(-17);
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::ROTTEN_FLESH));
  check(!v->interact(world, *player) && v->countFoodPointsInInventory() == 0,
        "breeding intercept and digest");
  v->tick(world);
  check(v->customName() == "§2§l☖ §2§l♨§22 §8§l♡§8-17", "cached food, live age");
  v->tickCount = 50;
  brain.eraseMemory(MemoryModuleType::Home);
  v->setAge(0);
  v->tick(world);
  check(v->customName() == "§8§l☖ §8§l♨§80 §2§l♡", "50 tick refresh");
  run("track minecraft:villager iron_golem_spawning");
  brain.setMemory(MemoryModuleType::LastSlept, world.gameTime() - 23999);
  brain.setMemoryWithExpiry(MemoryModuleType::GolemDetectedRecently, true, 173);
  brain.setActiveActivityIfPossible(Activity::Panic);
  check(brain.isActive(Activity::Panic), "panic setup");
  v->tick(world);
  check(v->customName() == "§2§l☽ §a§l☣ §c§l173", "priority, sleep, panic, actual TTL");
  brain.setMemory(MemoryModuleType::LastSlept, world.gameTime() - 24000);
  brain.eraseMemory(MemoryModuleType::GolemDetectedRecently);
  brain.useDefaultActivity();
  v->tick(world);
  check(v->customName() == "§8§l☽ §8§l☣ §a§l0", "sleep boundary, absent TTL");
  player->setCustomName("keep");
  run("track villager clear");
  check(!v->customName() && !v->isCustomNameVisible() && player->customName() == "keep",
        "clear villager names only");
  v->tick(world);
  check(!v->customName(), "clear disabled both trackers");
}
