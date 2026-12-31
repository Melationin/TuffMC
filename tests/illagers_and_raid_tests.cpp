#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/flying_and_witch.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "illagers_and_raid_tests failed at line %d: %s\n",
                 line, expr);
    std::abort();
  }
}

#define IAR_CHECK(cond) require((cond), #cond, __LINE__)

void loadArea(World &world, int minX, int maxX, int minZ, int maxZ) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
}

void fillFloor(World &world, const BlockState &state, int minX, int maxX, int y,
               int minZ, int maxZ) {
  loadArea(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, state, 18);
    }
  }
  world.primeHeightmaps();
}

std::shared_ptr<ServerPlayer> makeSurvivalPlayer(World &world, Vec3 pos) {
  auto sp = std::make_shared<ServerPlayer>(world, pos);
  sp->creative = false;
  return sp;
}

std::vector<std::shared_ptr<Entity>> findByType(World &world,
                                                std::string_view typeId) {
  std::vector<std::shared_ptr<Entity>> out;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && e->typeName() == typeId)
      out.push_back(e);
  }
  return out;
}

void testSupportedMobCount() {
  IAR_CHECK(supportedMobTypeIds().size() >= 87);
  for (std::string_view id :
       {"minecraft:pillager", "minecraft:vindicator", "minecraft:evoker",
        "minecraft:vex", "minecraft:illusioner", "minecraft:ravager"}) {
    IAR_CHECK(isSupportedMobType(id));
  }
}

void testPillager() {
  World world;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  auto mob = createMob(world, "minecraft:pillager");
  auto pillager = std::dynamic_pointer_cast<Pillager>(mob);
  IAR_CHECK(pillager != nullptr);
  IAR_CHECK(pillager->maxHealth() == 24.0f);
  IAR_CHECK(std::abs(pillager->attributeValue(AttributeId::MovementSpeed) -
                     0.35) < 1e-6);
  IAR_CHECK(std::abs(pillager->attributeValue(AttributeId::FollowRange) -
                     32.0) < 1e-6);
  IAR_CHECK(std::abs(pillager->attributeValue(AttributeId::AttackDamage) -
                     5.0) < 1e-6);

  pillager->setPos(0.5, 64.0, 0.5);
  pillager->finalizeSpawn(world, EntitySpawnReason::Patrol);
  IAR_CHECK(pillager->getItemBySlot(EquipmentSlot::MainHand).is(Items::CROSSBOW));
  IAR_CHECK(pillager->isPatrolling());

  // Crossbow ranged attack spawns Arrow (26.1 requires a loaded crossbow).
  auto target = makeSurvivalPlayer(world, Vec3{8.5, 64.0, 0.5});
  world.addEntity(pillager);
  world.addEntity(target);
  {
    ItemComponentData loaded;
    loaded.getOrEmplace<ComponentId::ChargedProjectiles>().push_back(ItemStack(Items::ARROW, 1));
    pillager->setItemSlot(
        EquipmentSlot::MainHand,
        withItemComponents(pillager->getItemBySlot(EquipmentSlot::MainHand),
                           std::move(loaded)));
  }
  pillager->performRangedAttack(world, *target, 1.0f);
  IAR_CHECK(!findByType(world, "minecraft:arrow").empty());

  // Captain drops Ominous Bottle (amplifier 0..4) when killed outside raid.
  auto captain = std::dynamic_pointer_cast<Pillager>(
      createMob(world, "minecraft:pillager"));
  captain->setPos(2.5, 64.0, 2.5);
  captain->setPatrolLeader(true);
  captain->setItemSlot(EquipmentSlot::Head, Raid::getOminousBannerInstance());
  captain->setDropChance(EquipmentSlot::Head, 2.0f);
  IAR_CHECK(captain->isCaptain());
  IAR_CHECK(!captain->hasRaid());
  world.addEntity(captain);
  captain->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, target.get(), target.get()),
      100.0f);

  bool droppedBottle = false;
  for (const auto &e : findByType(world, "minecraft:item")) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
      if (ie->item.is(Items::OMINOUS_BOTTLE) && ie->item.components) {
        if (const auto *ampTag = ie->item.components->getExtra(
                "minecraft:ominous_bottle_amplifier");
            ampTag != nullptr && ampTag->isInteger()) {
          const int amp = static_cast<int>(ampTag->asNumber());
          IAR_CHECK(amp >= 0 && amp <= 4);
          droppedBottle = true;
        }
      }
    }
  }
  IAR_CHECK(droppedBottle);

  // Inventory + Patrol/Raider NBT round-trip.
  IAR_CHECK(pillager->addToInventory(ItemStack(Items::EMERALD, 3)));
  pillager->setPatrolTarget(Pos{12, 64, -5});
  pillager->setWave(2);
  pillager->setCanJoinRaid(true);
  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*pillager, err);
  IAR_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  auto p2 = std::dynamic_pointer_cast<Pillager>(decoded.entity);
  IAR_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && p2 != nullptr);
  IAR_CHECK(p2->inventory()[0].is(Items::EMERALD) &&
            p2->inventory()[0].count == 3);
  IAR_CHECK((p2->patrolTarget().has_value() &&
             *p2->patrolTarget() == Pos{12, 64, -5}));
  IAR_CHECK(p2->wave() == 2 && p2->canJoinRaid());
}

void testVindicator() {
  World world;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  auto vind = std::dynamic_pointer_cast<Vindicator>(
      createMob(world, "minecraft:vindicator"));
  IAR_CHECK(vind != nullptr);
  IAR_CHECK(vind->maxHealth() == 24.0f);
  IAR_CHECK(std::abs(vind->attributeValue(AttributeId::MovementSpeed) - 0.35) <
            1e-6);
  IAR_CHECK(std::abs(vind->attributeValue(AttributeId::FollowRange) - 12.0) <
            1e-6);
  IAR_CHECK(std::abs(vind->attributeValue(AttributeId::AttackDamage) - 5.0) <
            1e-6);
  vind->setPos(0.5, 64.0, 0.5);
  vind->finalizeSpawn(world, EntitySpawnReason::Natural);
  IAR_CHECK(vind->getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_AXE));

  // Johnny name + illager ally exemption.
  vind->setCustomName(std::string("Johnny"));
  IAR_CHECK(vind->isJohnny());
  auto cow = createMob(world, "minecraft:cow");
  auto allyPillager = createMob(world, "minecraft:pillager");
  cow->setPos(2.5, 64.0, 0.5);
  allyPillager->setPos(2.5, 64.0, 1.5);
  world.addEntity(vind);
  world.addEntity(cow);
  world.addEntity(allyPillager);
  IAR_CHECK(vind->isAlliedTo(allyPillager.get()));
  IAR_CHECK(!vind->isAlliedTo(cow.get()));
  for (int i = 0; i < 10; ++i)
    world.tick();
  IAR_CHECK(vind->getTarget() != nullptr &&
            vind->getTarget().get() == cow.get());

  // ApplyRaidBuffs enchants axe with Sharpness when raidOmenLevel == 5 (0.75 odds).
  auto dummyRaid = std::make_shared<Raid>(Pos{0, 64, 0}, Difficulty::Hard);
  dummyRaid->setRaidOmenLevel(5);
  vind->setCurrentRaid(dummyRaid);
  world.random.setSeed(1);
  bool gotSharpness = false;
  for (int i = 0; i < 10; ++i) {
    vind->applyRaidBuffs(world, 6, false);
    if (EnchantmentHelper::getEnchantmentLevel(*vind, "minecraft:sharpness") >
        0) {
      gotSharpness = true;
      break;
    }
  }
  IAR_CHECK(gotSharpness);
  vind->setCurrentRaid(nullptr);

  // Door breaking in active raid on Hard.
  world.setDifficulty(Difficulty::Hard);
  world.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
  world.setBlock(Pos{0, 64, 1}, Blocks::OAK_DOOR.defaultState());
  Raid *activeRaid = world.raids().get(0);
  (void)activeRaid;
  auto player = makeSurvivalPlayer(world, Vec3{0.5, 64.0, 0.5});
  player->addEffect(MobEffectInstance{MobEffectId::RaidOmen, 1, 0});
  Raid *raid = world.raids().createOrExtendRaid(world, *player, Pos{0, 64, 0});
  IAR_CHECK(raid != nullptr);
  auto breaker = std::dynamic_pointer_cast<Vindicator>(
      createMob(world, "minecraft:vindicator"));
  breaker->setPos(0.5, 64.0, 0.5);
  world.addEntity(breaker);
  raid->joinRaid(world, 1, breaker, std::nullopt, true);
  bool doorBroken = false;
  for (int i = 0; i < 300; ++i) {
    world.tick();
    if (world.getBlock(Pos{0, 64, 1}).isAir()) {
      doorBroken = true;
      break;
    }
  }
  IAR_CHECK(doorBroken);

  // Johnny NBT round-trip.
  std::string err;
  const nbt::Tag vTag = entity_codec::encodeEntityNbt(*vind, err);
  IAR_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, vTag);
  auto v2 = std::dynamic_pointer_cast<Vindicator>(decoded.entity);
  IAR_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && v2 != nullptr);
  IAR_CHECK(v2->isJohnny());
}

void testEvokerVexAndFangs() {
  World world;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  auto evoker = std::dynamic_pointer_cast<Evoker>(
      createMob(world, "minecraft:evoker"));
  IAR_CHECK(evoker != nullptr);
  IAR_CHECK(evoker->maxHealth() == 24.0f);
  IAR_CHECK(std::abs(evoker->attributeValue(AttributeId::MovementSpeed) - 0.5) <
            1e-6);
  IAR_CHECK(std::abs(evoker->attributeValue(AttributeId::FollowRange) - 12.0) <
            1e-6);
  evoker->setPos(0.5, 64.0, 0.5);
  world.addEntity(evoker);

  // EvokerFangs deals 6.0 damage to enemy but spares owner & illager allies.
  evoker->setNoAi(true);
  auto victim = makeSurvivalPlayer(world, Vec3{4.5, 64.0, 0.5});
  auto allyVind = std::dynamic_pointer_cast<Vindicator>(
      createMob(world, "minecraft:vindicator"));
  allyVind->setNoAi(true);
  allyVind->setPos(4.5, 64.0, 0.5);
  world.addEntity(victim);
  world.addEntity(allyVind);

  auto fangs = std::make_shared<EvokerFangs>(4.5, 64.0, 0.5, 0.0f, 1,
                                             evoker.get());
  world.addEntity(fangs);
  const float victimHpBefore = victim->health();
  const float allyHpBefore = allyVind->health();
  for (int i = 0; i < 15; ++i)
    world.tick();
  IAR_CHECK(victim->health() == victimHpBefore - 6.0f);
  IAR_CHECK(allyVind->health() == allyHpBefore);
  evoker->setNoAi(false);

  // EvokerFangs NBT round-trip.
  auto fangNbtSrc = std::make_shared<EvokerFangs>(2.0, 64.0, 2.0, 1.0f, 5,
                                                  evoker.get());
  std::string err;
  const nbt::Tag fTag = entity_codec::encodeEntityNbt(*fangNbtSrc, err);
  IAR_CHECK(err.empty());
  auto fDec = entity_codec::decodeEntityNbt(world, fTag);
  auto fangs2 = std::dynamic_pointer_cast<EvokerFangs>(fDec.entity);
  IAR_CHECK(fDec.status == entity_codec::DecodeStatus::Ok && fangs2 != nullptr);
  IAR_CHECK(fangs2->warmupDelayTicks() == 5);
  IAR_CHECK(fangs2->ownerUuid() == evoker->uuid);

  // Wololo spell turns blue sheep red.
  auto sheep = std::dynamic_pointer_cast<Sheep>(
      createMob(world, "minecraft:sheep"));
  sheep->setColor(11); // Blue
  sheep->setPos(3.5, 64.0, 0.5);
  world.addEntity(sheep);
  victim->discard();
  allyVind->discard();
  evoker->setTarget(nullptr);
  for (int i = 0; i < 120; ++i) {
    world.tick();
    if (sheep->color() == 14)
      break;
  }
  IAR_CHECK(sheep->color() == 14);
  sheep->discard();

  // Combat target triggers Fangs / SummonVex spells.
  auto enemy = makeSurvivalPlayer(world, Vec3{6.5, 64.0, 0.5});
  world.addEntity(enemy);
  evoker->setTarget(enemy);
  bool sawFangs = false;
  bool sawVex = false;
  for (int i = 0; i < 200; ++i) {
    world.tick();
    if (!findByType(world, "minecraft:evoker_fangs").empty())
      sawFangs = true;
    if (!findByType(world, "minecraft:vex").empty())
      sawVex = true;
    if (sawFangs && sawVex)
      break;
  }
  IAR_CHECK(sawFangs && sawVex);

  // Evoker drops Totem of Undying on death.
  evoker->hurtServer(world, DamageSource::fromKind(DamageKind::PlayerAttack, enemy.get(), enemy.get()),
                     100.0f);
  bool droppedTotem = false;
  for (const auto &e : findByType(world, "minecraft:item")) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
      if (ie->item.is(Items::TOTEM_OF_UNDYING))
        droppedTotem = true;
    }
  }
  IAR_CHECK(droppedTotem);

  // Vex noclip + limited life starve + NBT round-trip.
  auto vex = std::dynamic_pointer_cast<Vex>(createMob(world, "minecraft:vex"));
  IAR_CHECK(vex != nullptr);
  IAR_CHECK(vex->maxHealth() == 14.0f);
  IAR_CHECK(std::abs(vex->attributeValue(AttributeId::MovementSpeed) - 0.7) <
            1e-6);
  vex->setPos(0.5, 66.0, 0.5);
  world.setBlock(Pos{0, 66, 0}, Blocks::STONE.defaultState());
  vex->finalizeSpawn(world, EntitySpawnReason::MobSummoned);
  IAR_CHECK(vex->getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_SWORD));
  vex->setOwner(evoker.get());
  vex->setBoundOrigin(Pos{0, 66, 0});
  vex->setLimitedLife(2);
  vex->deltaMovement = {0.2, 0.0, 0.0};
  world.addEntity(vex);
  const float vexHpBefore = vex->health();
  world.tick();
  const double movedX = vex->position.x;
  world.tick();
  IAR_CHECK(movedX > 0.5); // Noclip moved inside solid STONE block!
  IAR_CHECK(vex->health() < vexHpBefore); // Starve damage when life_ticks expired.

  vex->setLimitedLife(500);
  const nbt::Tag vTag = entity_codec::encodeEntityNbt(*vex, err);
  IAR_CHECK(err.empty());
  auto vDec = entity_codec::decodeEntityNbt(world, vTag);
  auto vex2 = std::dynamic_pointer_cast<Vex>(vDec.entity);
  IAR_CHECK(vDec.status == entity_codec::DecodeStatus::Ok && vex2 != nullptr);
  IAR_CHECK((vex2->boundOrigin().has_value() &&
             *vex2->boundOrigin() == Pos{0, 66, 0}));
  IAR_CHECK(vex2->hasLimitedLife() && vex2->limitedLifeTicks() == 500);
}

void testIllusionerAndRavager() {
  World world;
  world.rules.spawnMobs = false;
  world.setDifficulty(Difficulty::Hard);
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  // Illusioner
  auto ill = std::dynamic_pointer_cast<Illusioner>(
      createMob(world, "minecraft:illusioner"));
  IAR_CHECK(ill != nullptr);
  IAR_CHECK(ill->maxHealth() == 32.0f);
  IAR_CHECK(std::abs(ill->attributeValue(AttributeId::MovementSpeed) - 0.5) <
            1e-6);
  IAR_CHECK(std::abs(ill->attributeValue(AttributeId::FollowRange) - 18.0) <
            1e-6);
  ill->setPos(0.5, 64.0, 0.5);
  ill->finalizeSpawn(world, EntitySpawnReason::Natural);
  IAR_CHECK(ill->getItemBySlot(EquipmentSlot::MainHand).is(Items::BOW));
  auto target = makeSurvivalPlayer(world, Vec3{8.5, 64.0, 0.5});
  world.addEntity(ill);
  world.addEntity(target);
  ill->setTarget(target);
  ill->performRangedAttack(world, *target, 1.0f);
  IAR_CHECK(!findByType(world, "minecraft:arrow").empty());
  for (int i = 0; i < 60; ++i) {
    world.tick();
    if (ill->hasEffect(MobEffectId::Invisibility) &&
        target->hasEffect(MobEffectId::Blindness)) {
      break;
    }
  }
  IAR_CHECK(ill->hasEffect(MobEffectId::Invisibility));
  IAR_CHECK(target->hasEffect(MobEffectId::Blindness));

  // Ravager
  auto rav = std::dynamic_pointer_cast<Ravager>(
      createMob(world, "minecraft:ravager"));
  IAR_CHECK(rav != nullptr);
  IAR_CHECK(rav->maxHealth() == 100.0f);
  IAR_CHECK(std::abs(rav->attributeValue(AttributeId::AttackDamage) - 12.0) <
            1e-6);
  IAR_CHECK(std::abs(rav->attributeValue(AttributeId::KnockbackResistance) -
                     0.75) < 1e-6);
  rav->setPos(0.5, 64.0, 6.5);
  world.setBlock(Pos{2, 64, 6}, Blocks::OAK_LEAVES.defaultState());
  world.addEntity(rav);
  rav->deltaMovement = {0.8, 0.0, 0.0};
  world.tick();
  IAR_CHECK(world.getBlock(Pos{2, 64, 6}).isAir()); // Broke oak leaves on collision.

  // Rideable by Pillager.
  auto rider = std::dynamic_pointer_cast<Pillager>(
      createMob(world, "minecraft:pillager"));
  rider->setPos(0.5, 64.0, 6.5);
  world.addEntity(rider);
  IAR_CHECK(rider->startRiding(*rav));
  rider->stopRiding();

  // Shield block stun -> roar -> 6.0 dmg + knockback + NBT round-trip.
  auto victim = makeSurvivalPlayer(world, Vec3{2.5, 64.0, 6.5});
  world.addEntity(victim);
  rav->setPos(0.5, 64.0, 6.5);
  // Test stun->roar transition via loaded NBT StunTick=2 -> RoarTick=20 -> roar().
  std::string err;
  nbt::Tag rTag = entity_codec::encodeEntityNbt(*rav, err);
  IAR_CHECK(err.empty());
  rTag.put("AttackTick", nbt::Tag::makeInt(7));
  rTag.put("StunTick", nbt::Tag::makeInt(2));
  rTag.put("RoarTick", nbt::Tag::makeInt(0));
  auto rDec = entity_codec::decodeEntityNbt(world, rTag);
  auto rav2 = std::dynamic_pointer_cast<Ravager>(rDec.entity);
  IAR_CHECK(rDec.status == entity_codec::DecodeStatus::Ok && rav2 != nullptr);
  IAR_CHECK(rav2->attackTick() == 7 && rav2->stunnedTick() == 2);
  rav->discard();
  world.addEntity(rav2);
  const float victimHpBefore = victim->health();
  for (int i = 0; i < 15; ++i)
    world.tick();
  IAR_CHECK(rav2->roarTick() > 0);
  // World difficulty is Hard (line 380): Ravager roar (6.0f MobAttack) scales 1.5x to 9.0f on ServerPlayer.
  IAR_CHECK(victim->health() == victimHpBefore - 9.0f);

  // Ravager drops saddle on death.
  rav2->hurtServer(world, DamageSource::fromKind(DamageKind::PlayerAttack, victim.get(), victim.get()),
                   500.0f);
  bool droppedSaddle = false;
  for (const auto &e : findByType(world, "minecraft:item")) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
      if (ie->item.is(Items::SADDLE))
        droppedSaddle = true;
    }
  }
  IAR_CHECK(droppedSaddle);
}

void testRaidLifecycleAndPersistence() {
  World world;
  world.rules.spawnMobs = false;
  world.setDifficulty(Difficulty::Easy);
  fillFloor(world, Blocks::STONE.defaultState(), -32, 32, 63, -32, 32);

  // Place occupied village POI at (0, 64, 0).
  world.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
  IAR_CHECK(world.isVillage(Pos{0, 64, 0}));

  auto player = makeSurvivalPlayer(world, Vec3{0.5, 64.0, 0.5});
  world.addEntity(player);

  // BadOmen converts into RaidOmen (600t, same amplifier) + saves raidOmenPosition.
  player->addEffect(MobEffectInstance{MobEffectId::BadOmen, 200, 1}); // Bad Omen II -> Bonus wave!
  world.tick();
  IAR_CHECK(!player->hasEffect(MobEffectId::BadOmen));
  const MobEffectInstance *ro = player->getEffect(MobEffectId::RaidOmen);
  IAR_CHECK(ro != nullptr && ro->duration >= 599 && ro->amplifier == 1);
  IAR_CHECK(player->raidOmenPosition().has_value());

  // Tick down RaidOmen until it triggers createOrExtendRaid.
  for (int i = 0; i < 605; ++i) {
    world.tick();
    if (world.raids().activeRaidCount() > 0)
      break;
  }
  Raid *raid = world.getRaidAt(Pos{0, 64, 0});
  IAR_CHECK(raid != nullptr);
  IAR_CHECK(raid->raidOmenLevel() == 2);
  IAR_CHECK(raid->numGroups() == 3); // Easy = 3 waves (+1 bonus wave because raidOmenLevel > 1 -> 4 total waves).

  // Tick through 300t pre-raid cooldown to spawn Wave 1.
  for (int i = 0; i < 310 && raid->groupsSpawned() == 0; ++i)
    world.tick();
  raid = world.getRaidAt(Pos{0, 64, 0});
  IAR_CHECK(raid != nullptr);
  IAR_CHECK(raid->groupsSpawned() == 1);
  IAR_CHECK(raid->getTotalRaidersAlive() >= 4);
  IAR_CHECK(raid->getLeader(1) != nullptr &&
            raid->getLeader(1)->isCaptain());

  // Kill all waves until Victory (3 base + 1 bonus = 4 groups).
  int safety = 0;
  int lastSpawn = -1;
  while (!raid->isVictory() && safety < 2500) {
    for (const auto &r : raid->getAllRaiders()) {
      r->hurtServer(world,
                    DamageSource::fromKind(DamageKind::PlayerAttack,
                                           player.get(), player.get()),
                    500.0f);
    }
    world.tick();
    ++safety;
    if (raid->groupsSpawned() == 4 && lastSpawn < 0) {
      lastSpawn = safety;
      IAR_CHECK(raid->getTotalRaidersAlive() > 0);
      IAR_CHECK(raid->postRaidTicks() == 1);
    }
  }
  IAR_CHECK(lastSpawn >= 0 && safety - lastSpawn == 40);
  IAR_CHECK(raid->isVictory());
  IAR_CHECK(raid->groupsSpawned() == 4);
  const MobEffectInstance *hotv =
      player->getEffect(MobEffectId::HeroOfTheVillage);
  IAR_CHECK(hotv != nullptr && hotv->amplifier == 1 &&
            hotv->duration >= Raid::kHeroOfTheVillageDuration - 1 &&
            hotv->duration <= Raid::kHeroOfTheVillageDuration);

  // Test Loss + Raider Celebration when village POIs are removed.
  World lossWorld;
  lossWorld.rules.spawnMobs = false;
  lossWorld.setDifficulty(Difficulty::Easy);
  fillFloor(lossWorld, Blocks::STONE.defaultState(), -32, 32, 63, -32, 32);
  lossWorld.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
  auto p2 = makeSurvivalPlayer(lossWorld, Vec3{0.5, 64.0, 0.5});
  lossWorld.addEntity(p2);
  p2->addEffect(MobEffectInstance{MobEffectId::RaidOmen, 1, 0});
  p2->setRaidOmenPosition(Pos{0, 64, 0});
  lossWorld.tick();
  Raid *lossRaid = lossWorld.getRaidAt(Pos{0, 64, 0});
  IAR_CHECK(lossRaid != nullptr);
  for (int i = 0; i < 310 && lossRaid->groupsSpawned() == 0; ++i)
    lossWorld.tick();
  IAR_CHECK(lossRaid->groupsSpawned() == 1);
  lossWorld.pois().remove(PoiPos{0, 64, 0});
  IAR_CHECK(!lossWorld.isVillage(Pos{0, 64, 0}));
  for (int i = 0; i < 5; ++i)
    lossWorld.tick();
  IAR_CHECK(lossRaid->isLoss());
  bool sawCelebrating = false;
  for (const auto &r : lossRaid->getAllRaiders()) {
    if (r->isCelebrating())
      sawCelebrating = true;
  }
  IAR_CHECK(sawCelebrating);

  // Raids SavedData (raids.dat) file round-trip.
  const std::filesystem::path tmpDir =
      std::filesystem::temp_directory_path() / "tuff_raids_test";
  std::filesystem::create_directories(tmpDir);
  const std::filesystem::path raidsPath = tmpDir / "raids.dat";
  std::filesystem::remove(raidsPath);
  lossWorld.raids().setDirty(true);
  IAR_CHECK(lossWorld.raids().saveIfDirty(raidsPath));
  Raids loadedRaids;
  IAR_CHECK(loadedRaids.loadFile(raidsPath));
  IAR_CHECK(loadedRaids.activeRaidCount() == lossWorld.raids().activeRaidCount());
  const Raid *loadedLoss = loadedRaids.getNearbyRaid(Pos{0, 64, 0}, 1000);
  IAR_CHECK(loadedLoss != nullptr && loadedLoss->isLoss() &&
            loadedLoss->groupsSpawned() == 1);
  std::filesystem::remove_all(tmpDir);
}

void testOminousBottleAndRaiderHierarchy() {
  World world;
  world.rules.spawnMobs = false;
  world.setDifficulty(Difficulty::Hard);
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  // Witch inherits Raider; illagers share #minecraft:illager_friends alliance.
  auto witchMob = createMob(world, "minecraft:witch");
  auto witch = std::dynamic_pointer_cast<Raider>(witchMob);
  IAR_CHECK(witch != nullptr);
  auto pillager = std::dynamic_pointer_cast<Pillager>(
      createMob(world, "minecraft:pillager"));
  auto vindicator = std::dynamic_pointer_cast<Vindicator>(
      createMob(world, "minecraft:vindicator"));
  IAR_CHECK(pillager != nullptr && vindicator != nullptr);
  IAR_CHECK(pillager->isAlliedTo(*vindicator));
  IAR_CHECK(vindicator->isAlliedTo(*pillager));
  IAR_CHECK(!pillager->isAlliedTo(*witch));

  // Pillager::applyRaidBuffs enchants Crossbow with quick_charge II at wave > Normal(5).
  auto player = makeSurvivalPlayer(world, Vec3{0.5, 64.0, 0.5});
  world.addEntity(player);
  player->addEffect(MobEffectInstance{MobEffectId::RaidOmen, 100, 4});
  auto dummyRaid = std::make_shared<Raid>(Pos{0, 64, 0}, Difficulty::Hard);
  IAR_CHECK(dummyRaid->absorbRaidOmen(*player));
  IAR_CHECK(dummyRaid->raidOmenLevel() == 5);
  pillager->setCurrentRaid(dummyRaid);
  bool gotQuickCharge2 = false;
  for (int attempt = 0; attempt < 20; ++attempt) {
    pillager->setItemSlot(EquipmentSlot::MainHand,
                          ItemStack{Items::CROSSBOW, 1});
    pillager->applyRaidBuffs(world, 6, false);
    const ItemStack buffedCrossbow =
        pillager->getItemBySlot(EquipmentSlot::MainHand);
    if (buffedCrossbow.components &&
        buffedCrossbow.components->get<ComponentId::Enchantments>() &&
        buffedCrossbow.components->get<ComponentId::Enchantments>()->count(
            "minecraft:quick_charge") > 0 &&
        buffedCrossbow.components->get<ComponentId::Enchantments>()->at("minecraft:quick_charge") ==
            2) {
      gotQuickCharge2 = true;
      break;
    }
  }
  IAR_CHECK(gotQuickCharge2);

  // Drinking Ominous Bottle grants BadOmen matching ominous_bottle_amplifier.
  ItemStack bottle{Items::OMINOUS_BOTTLE, 1};
  auto comps = std::make_shared<ItemComponentData>();
  comps->setExtra("minecraft:ominous_bottle_amplifier",
      nbt::Tag::makeInt(3));
  bottle.components = std::move(comps);
  IAR_CHECK(consumeFoodItem(world, bottle, player.get(), false) ==
            InteractionOutcome::Consume);
  const MobEffectInstance *badOmen = player->getEffect(MobEffectId::BadOmen);
  IAR_CHECK(badOmen != nullptr && badOmen->amplifier == 3 &&
            badOmen->duration == 120000);
}

void testRaidBannerPickupAndUnbuffedCrossbow() {
  World world;
  loadArea(world, -2, 2, -2, 2);
  auto raid = std::make_shared<Raid>(Pos{0, 64, 0}, Difficulty::Normal);
  auto pillager = std::make_shared<Pillager>();
  pillager->setPos({0.5, 64.0, 0.5});
  pillager->setCurrentRaid(raid);
  pillager->setWave(1);
  world.addEntity(pillager);

  ItemComponentData loaded;
  loaded.getOrEmplace<ComponentId::ChargedProjectiles>().push_back(ItemStack(Items::ARROW, 1));
  const ItemStack crossbow =
      withItemComponents(ItemStack(Items::CROSSBOW, 1), std::move(loaded));
  pillager->setItemSlot(EquipmentSlot::MainHand, crossbow);
  pillager->applyRaidBuffs(world, 1, false);
  IAR_CHECK(pillager->getItemBySlot(EquipmentSlot::MainHand).components ==
            crossbow.components);
  world.setSeed(1);
  pillager->applyRaidBuffs(world, 6, false);
  IAR_CHECK(pillager->getItemBySlot(EquipmentSlot::MainHand).components ==
            crossbow.components);

  pillager->setItemSlot(EquipmentSlot::Head, ItemStack(Items::IRON_HELMET, 1));
  pillager->setGuaranteedDrop(EquipmentSlot::Head);
  auto banner = std::make_shared<ItemEntity>(
      world, pillager->position, Raid::getOminousBannerInstance());
  world.addEntity(banner);
  pillager->pickUpItem(world, *banner);
  IAR_CHECK(banner->isRemoved() && raid->getLeader(1) == pillager);
  IAR_CHECK(pillager->isCaptain());
  const auto items = findByType(world, "minecraft:item");
  IAR_CHECK(std::any_of(items.begin(), items.end(), [](const auto &item) {
    return static_cast<const ItemEntity &>(*item).item.is(Items::IRON_HELMET);
  }));
}

void testRavagerLeafBreaks() {
  for (bool griefing : {false, true}) {
    World world;
    world.loadChunk(0, 0);
    world.rules.mobGriefing = griefing;
    const std::vector<Pos> leaves{{8, 64, 7}, {8, 65, 7}, {8, 64, 8}};
    for (Pos p : leaves)
      world.setBlock(p, Blocks::OAK_LEAVES.defaultState(), 3);
    auto ravager = std::make_shared<Ravager>();
    ravager->setPos({6.9, 64.0, 8.0});
    ravager->setDeltaMovement(0.4, 0, 0);
    world.addEntity(ravager);
    std::vector<Pos> broken;
    world.observers().gameEventObserver =
        [&](GameEventId event, Vec3 pos, const GameEventContext &ctx) {
          if (event != GameEventId::BlockDestroy)
            return;
          IAR_CHECK(ctx.sourceEntity == ravager.get());
          IAR_CHECK(ctx.affectedState && ctx.affectedState->is(Blocks::OAK_LEAVES));
          Pos p{int(pos.x), int(pos.y), int(pos.z)};
          IAR_CHECK(world.getBlock(p).isAir());
          broken.push_back(p);
        };
    ravager->aiStep(world);
    world.observers().gameEventObserver = {};
    IAR_CHECK(ravager->horizontalCollision);
    IAR_CHECK(griefing ? broken == leaves : broken.empty());
    for (Pos p : leaves)
      IAR_CHECK(world.getBlock(p).isAir() == griefing);
  }
}

void testRavagerShieldRecoil() {
  World world;
  world.setSeed(9481);
  Ravager ravager;
  ravager.setPos({0.5, 64.0, 0.5});
  auto defender = makeSurvivalPlayer(world, {2.5, 64.0, 0.5});
  int stuns = 0;
  world.observers().soundEntityObserver = [&](const EntitySoundBroadcast &sound) {
    if (sound.soundId == "minecraft:entity.ravager.stunned")
      ++stuns;
  };
  for (int i = 0; i < 100 && ravager.stunnedTick() == 0; ++i) {
    defender->setDeltaMovement({});
    defender->hurtMarked = false;
    ravager.blockedByItem(world, *defender);
    IAR_CHECK(defender->hurtMarked);
  }
  IAR_CHECK(ravager.stunnedTick() == Ravager::kStunDuration && stuns == 1);
  IAR_CHECK(ravager.deltaMovement.x < 0.0);
  IAR_CHECK(defender->deltaMovement.x > 0.0 && defender->deltaMovement.y == 0.0);
}

Goal &getGoalWithPriority(GoalSelector &selector, int priority) {
  const auto &goals = selector.availableGoals();
  const auto it = std::find_if(goals.begin(), goals.end(), [&](const auto &goal) {
    return goal->getPriority() == priority;
  });
  IAR_CHECK(it != goals.end());
  return *(*it)->getGoal();
}

void testRaidBannerPathAndCache() {
  World world;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -5, 25, 63, -6, 6);
  auto raid = std::make_shared<Raid>(Pos{0, 64, 0}, Difficulty::Normal);
  auto pillager = std::make_shared<Pillager>();
  pillager->setPos({0.5, 64.0, 0.5});
  pillager->onGround = true;
  pillager->setCurrentRaid(raid);
  pillager->setWave(1);
  world.addEntity(pillager);
  auto &goal = getGoalWithPriority(pillager->goalSelector(), 1);
  auto &nav = pillager->navigation();
  auto addBanner = [&](Vec3 pos) {
    auto banner = std::make_shared<ItemEntity>(
        world, pos, Raid::getOminousBannerInstance(), Vec3{});
    banner->pickupDelay = 0;
    world.addEntity(banner);
    return banner;
  };
  auto seal = [&](bool closed) {
    const auto state = closed ? Blocks::STONE.defaultState()
                              : Blocks::AIR.defaultState();
    for (int y = 64; y <= 66; ++y)
      for (int x = 5; x <= 7; ++x)
        for (int z = -1; z <= 1; ++z)
          if (x != 6 || z != 0)
            world.setBlock(Pos{x, y, z}, state, 18);
  };

  auto blocked = addBanner({6.5, 64.0, 0.5});
  // No path while airborne. A failed scan without the item prunes its entry.
  pillager->onGround = false;
  IAR_CHECK(!goal.canUse(world));
  pillager->onGround = true;
  IAR_CHECK(!goal.canUse(world));
  blocked->pickupDelay = 1;
  IAR_CHECK(!goal.canUse(world));
  blocked->pickupDelay = 0;
  IAR_CHECK(goal.canUse(world));
  goal.start(world);
  goal.stop(world);
  nav.stop();

  seal(true);
  auto farther = addBanner({20.5, 64.0, 0.5});
  auto partial = nav.createPath(world, *blocked, 1);
  IAR_CHECK(partial && !partial->canReach());
  IAR_CHECK(goal.canUse(world));
  IAR_CHECK(nav.isDone());
  goal.start(world);
  IAR_CHECK(goal.canContinueToUse(world));
  IAR_CHECK(nav.getPath()->getTarget() == farther->blockPosition());
  nav.getPath()->setNextNodeIndex(nav.getPath()->getNodeCount());
  IAR_CHECK(!goal.canContinueToUse(world));
  goal.stop(world);
  nav.stop();

  // A successful scan does not commit failures seen before the winner.
  farther->discard();
  seal(false);
  IAR_CHECK(goal.canUse(world));
  goal.start(world);
  IAR_CHECK(nav.getPath() && nav.getPath()->getTarget() == blocked->blockPosition());
  goal.stop(world);
  nav.stop();

  // A failed scan remembers the entity until exactly gameTime + 600.
  seal(true);
  world.setGameTime(100);
  IAR_CHECK(!goal.canUse(world));
  IAR_CHECK(nav.isDone());
  seal(false);
  world.setGameTime(699);
  IAR_CHECK(!goal.canUse(world));
  auto other = addBanner({3.5, 64.0, 0.5});
  other->pickupDelay = 1;
  IAR_CHECK(!goal.canUse(world));
  other->pickupDelay = 0;
  IAR_CHECK(goal.canUse(world));
  goal.start(world);
  IAR_CHECK(nav.getPath() && nav.getPath()->getTarget() == other->blockPosition());
  other->discard();
  IAR_CHECK(!goal.canContinueToUse(world));
  goal.stop(world);
  nav.stop();
  IAR_CHECK(!goal.canUse(world));
  world.setGameTime(700);
  IAR_CHECK(goal.canUse(world));
  goal.start(world);
  IAR_CHECK(goal.canContinueToUse(world));
  pillager->setItemSlot(EquipmentSlot::Head, Raid::getOminousBannerInstance());
  IAR_CHECK(!goal.canContinueToUse(world));
  pillager->setItemSlot(EquipmentSlot::Head, ItemStack{});
  goal.stop(world);
  nav.stop();

  // Exercise normal selection and pickup. A moving banner must not cause
  // tick() to issue another moveTo or replace the initial path.
  pillager->goalSelector().tick(world);
  IAR_CHECK(nav.getPath() && nav.getPath()->getTarget() == blocked->blockPosition());
  const Pos original = blocked->blockPosition();
  blocked->setPos(0.5, 64.0, 0.5 + 1.4141);
  pillager->goalSelector().tick(world);
  IAR_CHECK(!blocked->isRemoved());
  IAR_CHECK(nav.getPath() && nav.getPath()->getTarget() == original);
  blocked->setPos(0.5, 64.0, 1.5);
  pillager->goalSelector().tick(world);
  IAR_CHECK(blocked->isRemoved() && raid->getLeader(1) == pillager);
  IAR_CHECK(pillager->isCaptain());
}

void testWololoTargetingConditions() {
  World world;
  loadArea(world, -16, 16, -16, 16);
  auto evoker = std::make_shared<Evoker>();
  evoker->setPos({0.5, 64.0, 0.5});
  world.addEntity(evoker);

  auto spawnBlueSheep = [&](Vec3 pos) {
    auto sheep = std::make_shared<Sheep>();
    sheep->setColor(11);
    sheep->setPos(pos);
    world.addEntity(sheep);
    return sheep;
  };
  spawnBlueSheep({12.5, 64.0, 12.5}); // Inside the scan box, outside the radius.
  spawnBlueSheep({4.5, 64.0, 0.5});
  for (int y = 64; y <= 66; ++y)
    world.setBlock(Pos{2, y, 0}, Blocks::STONE.defaultState(), 18);
  auto &wololo = getGoalWithPriority(evoker->goalSelector(), 6);
  IAR_CHECK(!wololo.canUse(world));

  auto visible = spawnBlueSheep({0.5, 64.0, 4.5});
  IAR_CHECK(wololo.canUse(world));
  IAR_CHECK(evoker->wololoTarget() == visible.get());
}

void testWitchHeldPotionAndHealCooldown() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -6, 6, 63, -6, 6);
  auto witch = std::make_shared<Witch>();
  witch->setPos({0.5, 64.0, 0.5});
  world.addEntity(witch);
  int drinks = 0;
  world.observers().gameEventObserver =
      [&](GameEventId event, Vec3, const GameEventContext &ctx) {
        if (event == GameEventId::Drink && ctx.sourceEntity == witch.get())
          ++drinks;
      };
  ItemComponentData potion;
  potion.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:swiftness";
  potion.setExtra("minecraft:potion_duration_scale",
      nbt::Tag::makeFloat(0.5f));
  witch->setItemSlot(EquipmentSlot::MainHand,
                    withItemComponents(ItemStack(Items::POTION, 1),
                                       std::move(potion)));
  witch->setUsingItem(true);
  witch->aiStep(world);
  const auto *speed = witch->getEffect(MobEffectId::Speed);
  IAR_CHECK(speed && speed->duration == 1800);
  IAR_CHECK(witch->getItemBySlot(EquipmentSlot::MainHand).empty());
  IAR_CHECK(!witch->isDrinkingPotion() && drinks == 1);

  auto raid = std::make_shared<Raid>(Pos{0, 64, 0}, Difficulty::Normal);
  witch->setCurrentRaid(raid);
  auto raider = std::make_shared<Pillager>();
  raider->setPos({3.5, 64.0, 0.5});
  world.addEntity(raider);
  auto player = makeSurvivalPlayer(world, {0.5, 64.0, 3.5});
  world.addEntity(player);
  auto &healRaider = getGoalWithPriority(witch->targetSelector(), 2);
  auto &attackPlayer = getGoalWithPriority(witch->targetSelector(), 3);
  const auto canAcquire = [&](Goal &goal) {
    for (int i = 0; i < 100; ++i) {
      if (goal.canUse(world))
        return true;
    }
    return false;
  };
  IAR_CHECK(canAcquire(healRaider));
  healRaider.start(world);
  healRaider.stop(world);
  for (const auto &goal : witch->targetSelector().availableGoals())
    IAR_CHECK(!canAcquire(*goal->getGoal()));
  world.setGameTime(world.gameTime() + 200);
  IAR_CHECK(canAcquire(attackPlayer));
}

} // namespace

int main() {
  testSupportedMobCount();
  testPillager();
  testVindicator();
  testEvokerVexAndFangs();
  testIllusionerAndRavager();
  testRaidLifecycleAndPersistence();
  testOminousBottleAndRaiderHierarchy();
  testRaidBannerPickupAndUnbuffedCrossbow();
  testRaidBannerPathAndCache();
  testRavagerLeafBreaks();
  testRavagerShieldRecoil();
  testWololoTargetingConditions();
  testWitchHeldPotionAndHealCooldown();
  std::cout << "illagers_and_raid_tests: all tests passed!\n";
  return 0;
}
