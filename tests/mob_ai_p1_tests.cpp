#include "../src/world/level/raid_spawn.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/entity/ai/sensing/sensing.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/path.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/allay.hpp"
#include "tuff/world/entity/mob/end_mobs.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "../src/world/entity/block_clip.hpp"
#include <cassert>
#include <iostream>
#include <vector>

namespace {
using namespace tuff;
void floor(World &w) {
  w.setSeed(4501);
  w.setDayTime(18000);
  w.rules.randomTickSpeed = 0;
  for (int x = -1; x <= 2; ++x)
    for (int z = -1; z <= 1; ++z)
      w.loadChunk(x, z);
  for (int x = -12; x < 40; ++x)
    for (int z = -12; z < 24; ++z)
      w.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
}

template <class T = Mob>
std::shared_ptr<T> spawn(World &w, std::string_view type, double x,
                         int id = 0) {
  auto mob = std::dynamic_pointer_cast<T>(createMob(w, type));
  assert(mob);
  mob->setPos({x, 64, 4.5});
  mob->onGround = true;
  mob->setPersistenceRequired();
  mob->getRandom().setSeed(29);
  if (id)
    w.addEntityWithId(mob, id);
  else
    w.addEntity(mob);
  mob->ensureAiInitialized();
  return mob;
}
std::shared_ptr<ServerPlayer> player(World &w, double x) {
  auto p = std::make_shared<ServerPlayer>(w);
  p->username = "Test";
  p->creative = false;
  p->setPos(x, 64, 4.5);
  p->uuid = {31, 32, 33, 34};
  w.addEntity(p);
  return p;
}
void team(World &w, Entity &e) {
  auto &b = w.scoreboard();
  if (!b.getPlayerTeam("blue"))
    b.addPlayerTeam("blue");
  b.addPlayerToTeam(
      e.isPlayer() ? "Test" : PlayerDataStorage::formatUuid(e.uuid), "blue");
}
template <class T> T *goal(GoalSelector &selector, int priority) {
  for (const auto &g : selector.availableGoals())
    if (g->getPriority() == priority)
      if (auto *p = dynamic_cast<T *>(g->getGoal()))
        return p;
  return nullptr;
}

void angerAndTeams() {
  World w;
  floor(w);
  w.rules.universalAnger = true;
  auto p = player(w, 7.5);
  auto zp = spawn<ZombifiedPiglin>(w, "minecraft:zombified_piglin", 4.5, 10);
  auto other =
      spawn<ZombifiedPiglin>(w, "minecraft:zombified_piglin", 14.5, 11);
  assert(!goal<FloatGoal>(zp->goalSelector(), 0));
  for (int i = 0; i < 10; ++i)
    w.tick();
  zp->hurtServer(
      w, DamageSource::fromKind(DamageKind::PlayerAttack, p.get(), p.get()), 2);
  w.tick();
  assert(!zp->angerState().isAngry());
  w.tick();
  for (auto &z : {zp, other}) {
    assert(z->angerState().remainingTime() >= 400 &&
           z->angerState().remainingTime() <= 780);
    assert(!z->angerState().persistentAngerTarget && !z->getTarget() &&
           !z->lastHurtByMob());
  }
  // Broadcast is enabled for bees and wolves, but not the three solo species.
  for (auto spec : {std::pair{"minecraft:bee", 3},
                    {"minecraft:wolf", 8},
                    {"minecraft:polar_bear", 5},
                    {"minecraft:iron_golem", 4},
                    {"minecraft:enderman", 4}}) {
    World scene;
    floor(scene);
    scene.rules.universalAnger = true;
    auto pl = player(scene, 10.5);
    auto me = spawn(scene, spec.first, 3.5),
         peer = spawn(scene, spec.first, 4.5);
    me->tickCount = 10;
    me->setLastHurtByMob(pl);
    peer->setLastHurtByMob(pl);
    auto *reset = goal<Goal>(me->targetSelector(), spec.second);
    assert(reset && reset->canUse(scene));
    reset->start(scene);
    assert(!me->lastHurtByMob());
    const bool broadcast = spec.second == 3 || spec.second == 8;
    assert(bool(peer->lastHurtByMob()) != broadcast);
  }
  World v;
  floor(v);
  auto z = spawn<Zombie>(v, "minecraft:zombie", 4.5);
  auto ally = spawn<Zombie>(v, "minecraft:zombie", 8.5);
  auto enemy = spawn(v, "minecraft:skeleton", 2.5);
  auto excluded = spawn(v, "minecraft:zombified_piglin", 6.5);
  auto *hurt = goal<HurtByTargetGoal>(z->targetSelector(), 1);
  z->setLastHurtByMob(enemy);
  assert(hurt && hurt->canUse(v));
  hurt->start(v);
  assert(ally->getTarget() == enemy && !excluded->getTarget());
  assert(hurt->canContinueToUse(v));
  team(v, *enemy);
  team(v, *z);
  assert(!hurt->canContinueToUse(v));
  assert(!TargetingConditions::forCombat().test(v, z.get(), *enemy));
  auto pl = player(v, 5.5);
  team(v, *pl);
  assert(z->isAlliedTo(*pl));
}

void allay() {
  World w;
  floor(w);
  auto a = spawn<Allay>(w, "minecraft:allay", 4.5);
  auto p = player(w, 24.5);
  a->brain().setMemory(MemoryModuleType::LikedPlayer, p->uuid);
  w.tick();
  assert(a->navigation().getTargetPos().has_value());
  w.rawSetBlock({5, 64, 4}, Blocks::STONE.defaultState());
  w.rawSetBlock({5, 65, 4}, Blocks::STONE.defaultState());
  a->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::APPLE, 1));
  auto item = [&](double x, double z) {
    auto it = std::make_shared<ItemEntity>(w, Vec3{x, 64, z},
                                           ItemStack(Items::APPLE, 1));
    it->pickupDelay = 100;
    w.addEntity(it);
    return it;
  };
  auto hidden = item(7.5, 4.5), visible = item(4.5, 10.5);
  for (int i = 0; i < 15; ++i) {
    a->setPos({4.5, 64, 4.5});
    a->setDeltaMovement({});
    w.tick();
  }
  auto seen = a->brain().getMemoryAs<std::weak_ptr<Entity>>(
      MemoryModuleType::NearestVisibleWantedItem);
  assert(seen && seen->lock() == visible && visible->pickupDelay > 0);
  // A route to a point immediately above a solid ceiling must leave its
  // footprint.
  a->setPos({4.5, 64, 4.5});
  for (int x = 2; x <= 6; ++x)
    for (int z = 2; z <= 6; ++z)
      w.rawSetBlock({x, 66, z}, Blocks::STONE.defaultState());
  auto path = a->navigation().createPath(w, Pos{4, 69, 4}, 0);
  assert(path && path->canReach());
  bool around = false;
  for (int i = 0; i < path->getNodeCount(); ++i) {
    auto node = path->getNodePos(i);
    if (node.y == 66) {
      assert(node.x < 2 || node.x > 6 || node.z < 2 || node.z > 6);
      around = true;
    }
  }
  assert(around);
}

void monsters() {
  World w;
  floor(w);
  for (auto type : {"minecraft:witch", "minecraft:pillager", "minecraft:evoker",
                    "minecraft:illusioner"}) {
    auto mob = spawn(w, type, 8.5);
    assert(!goal<MeleeAttackGoal>(mob->goalSelector(), 2));
    if (mob->typeName() != "minecraft:witch") {
      int count = 0;
      for (auto &g : mob->targetSelector().availableGoals())
        if (g->getPriority() == 3 &&
            dynamic_cast<NearestAttackableTargetGoal *>(g->getGoal()))
          ++count;
      assert(count == 2);
    }
  }
  w.rawSetBlock({2, 64, 4}, Blocks::TORCH.defaultState());
  w.rawSetBlock({3, 64, 4}, Blocks::DIRT.defaultState());
  const Vec3 start{1.5, 64.5, 4.5}, end{3.5, 64.5, 4.5};
  assert(w.clipBlock(start, end, false).pos.x == 3);
  assert(clipBlockOutline(w, start, end).pos.x == 2);

  World s;
  floor(s);
  auto shell = spawn<Shulker>(s, "minecraft:shulker", 4.5);
  auto attacker = spawn<Shulker>(s, "minecraft:shulker", 8.5);
  shell->setLastHurtByMob(attacker);
  auto *hurt = goal<HurtByTargetGoal>(shell->targetSelector(), 1);
  assert(hurt && !hurt->canUse(s));
  auto *defend = goal<NearestAttackableTargetGoal>(shell->targetSelector(), 3);
  assert(defend && !defend->canUse(s));
  team(s, *shell);
  team(s, *attacker);
  auto enemy = spawn(s, "minecraft:zombie", 1.5);
  shell->setAttachFace(Direction::Down);
  enemy->setPos({1.5, 71, 4.5});
  for (int i = 0; i < 100; ++i)
    assert(!defend->canUse(s));
  enemy->setPos({1.5, 64, 4.5});
  bool found = false;
  for (int i = 0; i < 100 && !found; ++i)
    found = defend->canUse(s);
  assert(found);
  defend->start(s);
  assert(shell->getTarget() == enemy);
  s.worldBorder().setCenter(4.5, 4.5);
  s.worldBorder().setSize(1);
  // Find a draw whose first destination has floor support on the other
  // side of the border. Verify both refusal and success for the same draw.
  int seed = 0;
  for (; seed < 10000; ++seed) {
    Random r(seed);
    int dx = r.nextInt(17) - 8, dy = r.nextInt(17) - 8, dz = r.nextInt(17) - 8;
    if (dx >= 5 && !dy && dz >= 3)
      break;
  }
  assert(seed < 10000);
  s.random.setSeed(seed);
  auto before = shell->position;
  shell->move(s, MoverType::ShulkerBox, {.3, 0, 0});
  assert((shell->position - before).lengthSqr() == 0);
  s.worldBorder().setSize(100);
  s.random.setSeed(seed);
  shell->move(s, MoverType::ShulkerBox, {.3, 0, 0});
  assert((shell->position - before).lengthSqr() > 20);
}

void spiderAndZombie() {
  for (auto type :
       {"minecraft:spider", "minecraft:cave_spider", "minecraft:zombie"}) {
    World w;
    floor(w);
    auto mob = spawn(w, type, 4.5);
    w.rawSetBlock({4, 64, 4}, Blocks::COBWEB.defaultState());
    mob->fallDistance = 8;
    mob->applyEffectsFromBlocks(w, mob->position, mob->position);
    const bool spider = mob->typeName() != "minecraft:zombie";
    assert((mob->fallDistance > 0) == spider);
    const double x = mob->position.x;
    mob->move(w, MoverType::Self, {.4, 0, 0});
    assert(std::abs(mob->position.x - x - (spider ? .4 : .1)) < 1e-6);
  }
  World w;
  floor(w);
  auto spider = spawn(w, "minecraft:spider", 4.5);
  auto arm = spawn<Armadillo>(w, "minecraft:armadillo", 8.5);
  auto *avoid = goal<AvoidEntityGoal>(spider->goalSelector(), 2);
  assert(avoid);
  arm->switchToState(Armadillo::ArmadilloState::Scared);
  assert(!avoid->canUse(w));
  arm->switchToState(Armadillo::ArmadilloState::Idle);
  bool fled = false;
  for (int i = 0; i < 20 && !fled; ++i)
    fled = avoid->canUse(w);
  assert(fled);

  bool usedExisting = false, usedNew = false;
  for (int seed = 0; seed < 300 && (!usedExisting || !usedNew); ++seed) {
    World v;
    v.loadChunk(0, 0);
    v.setSeed(seed);
    auto chicken = spawn<Chicken>(v, "minecraft:chicken", 3.5);
    auto baby = spawn<Zombie>(v, "minecraft:zombie", 4.5);
    SpawnGroupData data;
    data.isZombieGroup = data.provided = data.isBaby = true;
    baby->finalizeSpawn(v, data, EntitySpawnReason::Natural);
    if (auto mount = std::dynamic_pointer_cast<Chicken>(baby->getVehicle())) {
      assert(mount->isChickenJockey());
      if (mount == chicken)
        usedExisting = true;
      else
        usedNew = true;
    }
  }
  assert(usedExisting && usedNew);
}
void doorsAndVillage() {
  World w;
  floor(w);
  w.difficulty = Difficulty::Hard;
  for (int x = 0; x < 13; ++x)
    for (int y = 64; y < 67; ++y)
      for (int z : {3, 5})
        w.rawSetBlock({x, y, z}, Blocks::STONE.defaultState());
  w.rawSetBlock({5, 64, 4}, Blocks::OAK_DOOR.defaultState()
                                .with("half", "lower")
                                .with("facing", "east"));
  w.rawSetBlock({5, 65, 4}, Blocks::OAK_DOOR.defaultState()
                                .with("half", "upper")
                                .with("facing", "east"));
  auto z = spawn<Zombie>(w, "minecraft:zombie", 4.5);
  z->setCanBreakDoors(true);
  auto *door = goal<Goal>(z->goalSelector(), 1);
  assert(door && z->canBreakDoors());
  z->horizontalCollision = true;
  assert(z->navigation().moveTo(w, 8.5, 64, 4.5, 1));
  w.rules.mobGriefing = false;
  assert(!door->canUse(w));
  w.rules.mobGriefing = true;
  w.difficulty = Difficulty::Normal;
  assert(!door->canUse(w));
  w.difficulty = Difficulty::Hard;
  assert(door->canUse(w));
  door->start(w);
  for (int i = 0; i < 239; ++i) {
    assert(door->canContinueToUse(w));
    door->tick(w);
  }
  assert(w.getBlock({5, 65, 4}).is(Blocks::OAK_DOOR));
  door->tick(w);
  assert(w.getBlock({5, 65, 4}).isAir());
  assert(w.getBlock({5, 64, 4}).isAir());
  z->setCanBreakDoors(false);
  assert(!goal<Goal>(z->goalSelector(), 1));

  World v;
  floor(v);
  auto walker = spawn<Zombie>(v, "minecraft:zombie", 2.5);
  v.pois().add({10, 64, 4}, PoiTypeId::Home);
  v.pois().acquireTicket({10, 64, 4});
  auto *village = goal<Goal>(walker->goalSelector(), 6);
  assert(village);
  v.setSkyDarken(0);
  assert(!village->canUse(v));
  v.setSkyDarken(11);
  bool path = false;
  for (int i = 0; i < 30 && !path; ++i)
    path = village->canUse(v);
  assert(path);
  village->start(v);
  assert(!walker->navigation().isDone());
}
void raids() {
  for (int remaining : {1, 0}) {
    const float radius = 0.22f * remaining - 0.24f;
    Random rolls(81);
    auto expected = rolls;
    bool negative = false;
    for (int i = 0; i < 32; ++i) {
      const Pos pos = raid_detail::candidate({0, 64, 0}, 0, radius, rolls);
      const int dx = expected.nextInt(3), dz = expected.nextInt(3);
      assert(pos.x == int(std::floor(32 * radius)) - dx && pos.z == -dz);
      negative |= (dz == 2);
    }
    assert(negative);
  }
  World w;
  floor(w);
  auto raid = std::make_shared<Raid>(Pos{32, 64, 4}, Difficulty::Normal);
  auto pillager = spawn<Pillager>(w, "minecraft:pillager", 2.5);
  pillager->setCurrentRaid(raid);
  auto *approach = goal<Goal>(pillager->goalSelector(), 3);
  assert(approach && approach->canUse(w));
  for (int i = 0; i < 50 && pillager->navigation().isDone(); ++i)
    approach->tick(w);
  auto pos = pillager->navigation().getTargetPos();
  assert(pos && pos->x != 32);
  w.pois().add({8, 64, 4}, PoiTypeId::Home);
  w.pois().add({16, 64, 4}, PoiTypeId::Home);
  // LongDistancePatrolGoal shares priority 4; only the raid goal can use HOME.
  Goal *village = nullptr;
  for (const auto &entry : pillager->goalSelector().availableGoals())
    if (entry->getPriority() == 4 && entry->getGoal()->canUse(w))
      village = entry->getGoal();
  bool near = false, far = false, retried = false;
  for (int i = 0; i < 32; ++i) {
    assert(village && village->canUse(w));
    village->start(w);
    pos = pillager->navigation().getTargetPos();
    assert(pos);
    near |= pos->x == 8;
    far |= pos->x == 16;
    pillager->navigation().stop();
    village->tick(w);
    retried |= !pillager->navigation().isDone();
    village->stop(w);
  }
  assert(near && far && retried);
  World villageWorld;
  floor(villageWorld);
  auto ravager = spawn<Ravager>(villageWorld, "minecraft:ravager", 2.5);
  auto child = spawn(villageWorld, "minecraft:villager", 8.5);
  child->setBaby(true);
  auto *villagers =
      goal<NearestAttackableTargetGoal>(ravager->targetSelector(), 4);
  assert(villagers);
  for (int i = 0; i < 100; ++i)
    assert(!villagers->canUse(villageWorld));
  child->setBaby(false);
  bool adultSeen = false;
  for (int i = 0; i < 100 && !adultSeen; ++i)
    adultSeen = villagers->canUse(villageWorld);
  assert(adultSeen);

  World v;
  floor(v);
  auto attacker = spawn<Pillager>(v, "minecraft:pillager", 2.5);
  auto target = spawn(v, "minecraft:villager", 8.5);
  auto *seek = goal<NearestAttackableTargetGoal>(attacker->targetSelector(), 3);
  assert(seek);
  bool found = false;
  for (int i = 0; i < 100 && !found; ++i)
    found = seek->canUse(v);
  assert(found);
  seek->start(v);
  assert(attacker->getTarget() == target);
  for (int y = 64; y <= 67; ++y)
    v.rawSetBlock({5, y, 4}, Blocks::STONE.defaultState());
  attacker->sensing().tick();
  assert(!attacker->hasLineOfSight(v, *target));
  for (int i = 0; i < 100; ++i)
    assert(seek->canContinueToUse(v));
}

void nether() {
  for (bool allow : {false, true}) {
    World w;
    floor(w);
    w.rules.mobGriefing = allow;
    auto p = spawn<Piglin>(w, "minecraft:piglin", 2.5);
    p->setCanPickUpLoot(true);
    auto gold = std::make_shared<ItemEntity>(
        w, Vec3{allow ? 11. : 6.5, 64, 4.5}, ItemStack(Items::GOLD_INGOT, 1));
    w.addEntity(gold);
    bool tracked = false;
    for (int gt = 0; gt < 24; ++gt) {
      p->setPos({2.5, 64, 4.5});
      p->setDeltaMovement({});
      w.tick();
      tracked |=
          p->brain().hasMemoryValue(MemoryModuleType::NearestVisibleWantedItem);
    }
    assert(tracked == allow);
  }
  World w;
  floor(w);
  w.rawSetBlock({4, 64, 4}, Blocks::WARPED_FUNGUS.defaultState());
  w.rawSetBlock({5, 63, 4}, Blocks::CRIMSON_NYLIUM.defaultState());
  auto h = spawn<Hoglin>(w, "minecraft:hoglin", 2.5);
  w.tick();
  assert(h->nearestRepellent() && !h->canFallInLove());
  assert(h->getWalkTargetValue(w, {5, 64, 4}) == -1);
  assert(h->getWalkTargetValue(w, {12, 64, 4}) == 0);
  for (bool baby : {false, true}) {
    World v;
    floor(v);
    auto a = spawn<Hoglin>(v, "minecraft:hoglin", 4.5);
    a->setBaby(baby);
    auto p = player(v, 5.1);
    std::vector<int> attacks;
    for (int i = 0; i < 160; ++i) {
      a->setPos({4.5, 64, 4.5});
      a->setDeltaMovement({});
      p->setPos({5.1, 64, 4.5});
      p->setDeltaMovement({});
      p->setHealth(p->maxHealth());
      v.tick();
      if (a->getAttackAnimationRemainingTicks() >= 9 &&
          (attacks.empty() || i - attacks.back() > 2))
        attacks.push_back(i);
    }
    std::cout << (baby ? "baby" : "adult");
    for (int tick : attacks)
      std::cout << " " << tick + 1;
    std::cout << std::endl;
    assert(attacks.size() >= 3);
    for (std::size_t i = 1; i < attacks.size(); ++i)
      assert(attacks[i] - attacks[i - 1] == (baby ? 16 : 41));
  }
  World water;
  floor(water);
  for (int x = 1; x < 9; ++x)
    for (int z = 1; z < 9; ++z)
      for (int y = 64; y <= 66; ++y)
        water.rawSetBlock({x, y, z}, Blocks::WATER.defaultState());
  auto zp = spawn<ZombifiedPiglin>(water, "minecraft:zombified_piglin", 4.5);
  zp->setPos({4.5, 65, 4.5});
  for (int i = 0; i < 10; ++i)
    water.tick();
  assert(zp->position.y < 65 && !zp->navigation().canFloat());

  World b;
  floor(b);
  auto blaze = spawn<Blaze>(b, "minecraft:blaze", 4.5);
  blaze->persistenceRequired = false;
  for (int i = 0; i < 100; ++i)
    b.tick();
  assert(blaze->noActionTime == 300);
}
} // namespace

int main() {
  angerAndTeams();
  allay();
  monsters();
  spiderAndZombie();
  doorsAndVillage();
  raids();
  nether();
  std::cout << "P1 mob behavior checks passed\n";
}
