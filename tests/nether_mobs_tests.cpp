#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "../src/world/entity/mob/zombie_turtle_egg_goal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "nether_mobs_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define N1_CHECK(cond) require((cond), #cond, __LINE__)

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
}

void fillBox(World &world, const BlockState &state, int minX, int maxX,
             int minY, int maxY, int minZ, int maxZ) {
  loadArea(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int y = minY; y <= maxY; ++y) {
      for (int z = minZ; z <= maxZ; ++z) {
        world.setBlock(Pos{x, y, z}, state, 18);
      }
    }
  }
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          bool creative = false,
                                          const char *name = "Tester") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->creative = creative;
  player->spectator = false;
  player->onGround = true;
  world.addEntity(player);
  return player;
}

void testSmallAndLargeFireballs() {
  // Part A: SmallFireball entity hit (5 dmg + 5s ignite), block hit (mobGriefing), NBT roundtrip.
  {
    World world;
    world.setSeed(4101);
    fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

    auto target = createMob(world, "minecraft:cow");
    N1_CHECK(target != nullptr);
    target->setPos({4.5, 64.0, 0.5});
    target->onGround = true;
    world.addEntity(target);
    const float initialHp = target->health();

    auto smallFb = std::make_shared<SmallFireball>();
    smallFb->setPos({2.5, 64.5, 0.5});
    smallFb->assignDirectionalMovement({1.0, 0.0, 0.0},
                                       smallFb->accelerationPower());
    smallFb->setDeltaMovement({1.0, 0.0, 0.0});
    world.addEntity(smallFb);

    for (int i = 0; i < 10 && !smallFb->isRemoved(); ++i) {
      world.tick();
    }
    N1_CHECK(smallFb->isRemoved());
    N1_CHECK(target->health() <= initialHp - 5.0f + 1.0e-4f);
    N1_CHECK(target->remainingFireTicks >= 95);

    // Block hit with mobGriefing=true places fire.
    world.rules.mobGriefing = true;
    auto blazeOwner = createMob(world, "minecraft:blaze");
    blazeOwner->setPos({-5.5, 64.0, 5.5});
    world.addEntity(blazeOwner);

    auto blockFb = std::make_shared<SmallFireball>();
    blockFb->setOwner(blazeOwner.get());
    blockFb->setPos({0.5, 65.2, 0.5});
    blockFb->assignDirectionalMovement({0.0, -1.0, 0.0},
                                       blockFb->accelerationPower());
    blockFb->setDeltaMovement({0.0, -0.8, 0.0});
    world.addEntity(blockFb);
    for (int i = 0; i < 6 && !blockFb->isRemoved(); ++i) {
      world.tick();
    }
    N1_CHECK(blockFb->isRemoved());
    N1_CHECK(world.getBlock(Pos{0, 64, 0}).is(Blocks::FIRE));

    // Mob owner with mobGriefing=false does NOT place fire.
    world.rules.mobGriefing = false;
    auto noGriefFb = std::make_shared<SmallFireball>();
    noGriefFb->setOwner(blazeOwner.get());
    noGriefFb->setPos({3.5, 65.2, 3.5});
    noGriefFb->assignDirectionalMovement({0.0, -1.0, 0.0},
                                         noGriefFb->accelerationPower());
    noGriefFb->setDeltaMovement({0.0, -0.8, 0.0});
    world.addEntity(noGriefFb);
    for (int i = 0; i < 6 && !noGriefFb->isRemoved(); ++i) {
      world.tick();
    }
    N1_CHECK(noGriefFb->isRemoved());
    N1_CHECK(world.getBlock(Pos{3, 64, 3}).isAir());

    // SmallFireball NBT roundtrip.
    auto rtSrc = std::make_shared<SmallFireball>();
    rtSrc->uuid = generateEntityUuid();
    rtSrc->setPos({1.25, 66.5, -2.5});
    rtSrc->setAccelerationPower(0.25);
    rtSrc->setItem(itemStack("minecraft:blaze_powder", 1));
    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(*rtSrc, err);
    N1_CHECK(err.empty() && tag.type() == 10);
    const auto decoded = entity_codec::decodeEntityNbt(world, tag);
    N1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *rtDst = dynamic_cast<SmallFireball *>(decoded.entity.get());
    N1_CHECK(rtDst != nullptr);
    N1_CHECK(std::abs(rtDst->accelerationPower() - 0.25) < 1.0e-6);
    N1_CHECK(rtDst->getItem().id() == "minecraft:blaze_powder");
  }

  // Part B: LargeFireball explosion, player deflection, NBT roundtrip.
  {
    World world;
    world.setSeed(4102);
    world.rules.mobGriefing = true;
    fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

    auto ghast = createMob(world, "minecraft:ghast");
    N1_CHECK(ghast != nullptr);
    ghast->setPos({12.5, 68.0, 0.5});
    world.addEntity(ghast);

    auto player = spawnPlayer(world, {0.5, 68.0, 0.5});
    N1_CHECK(EntitySectionManager::setUuid(*player, {1, 2, 3, 4}));
    // Player looking along +X (yaw = -90, pitch = 0 -> look = (+1, 0, 0)).
    player->yaw = -90.0f;
    player->pitch = 0.0f;

    auto largeFb = std::make_shared<LargeFireball>(2);
    largeFb->setOwner(ghast.get());
    largeFb->setPos({1.5, 68.5, 0.5});
    largeFb->assignDirectionalMovement({-1.0, 0.0, 0.0},
                                       largeFb->accelerationPower());
    world.addEntity(largeFb);

    // Deflect with player attack.
    N1_CHECK(largeFb->isPickable());
    N1_CHECK(largeFb->hurtServer(
        world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                                      player.get()),
        1.0f));
    N1_CHECK(largeFb->deltaMovement.x > 0.5);
    N1_CHECK(largeFb->getOwner(world) == player.get());

    // ExplosionPower & block destruction check on a separate fireball.
    auto boomFb = std::make_shared<LargeFireball>(2);
    boomFb->setOwner(player.get());
    boomFb->setPos({-4.5, 64.8, -4.5});
    boomFb->assignDirectionalMovement({0.0, -1.0, 0.0},
                                      boomFb->accelerationPower());
    boomFb->setDeltaMovement({0.0, -0.6, 0.0});
    world.addEntity(boomFb);
    for (int i = 0; i < 6 && !boomFb->isRemoved(); ++i) {
      world.tick();
    }
    N1_CHECK(boomFb->isRemoved());
    N1_CHECK(world.getBlock(Pos{-5, 63, -5}).isAir());

    // LargeFireball NBT roundtrip.
    auto rtSrc = std::make_shared<LargeFireball>(4);
    rtSrc->uuid = generateEntityUuid();
    rtSrc->setPos({2.0, 70.0, 3.0});
    rtSrc->setAccelerationPower(0.15);
    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(*rtSrc, err);
    N1_CHECK(err.empty() && tag.type() == 10);
    const auto decoded = entity_codec::decodeEntityNbt(world, tag);
    N1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *rtDst = dynamic_cast<LargeFireball *>(decoded.entity.get());
    N1_CHECK(rtDst != nullptr);
    N1_CHECK(rtDst->explosionPower() == 4);
    N1_CHECK(std::abs(rtDst->accelerationPower() - 0.15) < 1.0e-6);
  }
}

void testBlazeBehavior() {
  // Part A: Fire immunity, slow fall, 3-burst SmallFireball attack, melee < 2 blocks.
  {
    World world;
    world.setSeed(4201);
    fillFloor(world, Blocks::NETHER_BRICKS.defaultState(), -16, 16, 63, -16, 16);

    auto blazeMob = createMob(world, "minecraft:blaze");
    auto *blaze = dynamic_cast<Blaze *>(blazeMob.get());
    N1_CHECK(blaze != nullptr);
    N1_CHECK(blaze->fireImmune());
    N1_CHECK(blaze->isSensitiveToWater());

    // Fire damage ignored.
    const float hp0 = blaze->health();
    N1_CHECK(!blaze->hurtServer(world, DamageSource::fromKind(DamageKind::Fire),
                                5.0f));
    N1_CHECK(blaze->health() == hp0);

    // Slow-fall when airborne and falling.
    blaze->setPos({0.5, 70.0, 0.5});
    blaze->onGround = false;
    blaze->setDeltaMovement({0.0, -1.0, 0.0});
    blaze->aiStep(world);
    // In aiStep, -1.0 * 0.6 = -0.6 before travel gravity subtraction.
    N1_CHECK(blaze->deltaMovement.y > -0.9);

    // Put blaze on floor and spawn player 10 blocks away for ranged 3-burst.
    blaze->setPos({0.5, 64.0, 0.5});
    blaze->onGround = true;
    blaze->setDeltaMovement({0.0, 0.0, 0.0});
    world.addEntity(blazeMob);

    auto player = spawnPlayer(world, {10.5, 64.0, 0.5});
    N1_CHECK(EntitySectionManager::setUuid(*player, {10, 11, 12, 13}));

    bool sawCharged = false;
    int smallFireballsSeen = 0;
    std::vector<int> seenFbIds;
    for (int t = 0; t < 110; ++t) {
      world.tick();
      if (blaze->isCharged()) {
        sawCharged = true;
      }
      for (const auto &e : world.entities) {
        if (e && !e->isRemoved() && e->typeName() == "minecraft:small_fireball") {
          bool already = false;
          for (int id : seenFbIds) {
            if (id == e->id) {
              already = true;
              break;
            }
          }
          if (!already) {
            seenFbIds.push_back(e->id);
            ++smallFireballsSeen;
            // Verify aimed generally toward +X (player).
            N1_CHECK(e->deltaMovement.x > 0.0);
          }
        }
      }
    }
    N1_CHECK(sawCharged);
    N1_CHECK(smallFireballsSeen >= 3);
  }

  // Part B: Water sensitivity (drown damage) & melee < 2 blocks.
  {
    World world;
    world.setSeed(4202);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);
    fillBox(world, Blocks::WATER.defaultState(), -2, 2, 64, 65, -2, 2);

    auto blazeMob = createMob(world, "minecraft:blaze");
    auto *blaze = dynamic_cast<Blaze *>(blazeMob.get());
    N1_CHECK(blaze != nullptr);
    blaze->setPos({0.5, 64.0, 0.5});
    world.addEntity(blazeMob);

    const float hpBefore = blaze->health();
    for (int t = 0; t < 5; ++t) {
      world.tick();
    }
    N1_CHECK(blaze->health() < hpBefore);

    // Separate dry blaze melees player < 2 blocks.
    World dryWorld;
    dryWorld.setSeed(4203);
    fillFloor(dryWorld, Blocks::NETHER_BRICKS.defaultState(), -16, 16, 63, -16,
              16);
    auto dryBlaze = createMob(dryWorld, "minecraft:blaze");
    dryBlaze->setPos({0.5, 64.0, 0.5});
    dryBlaze->onGround = true;
    dryWorld.addEntity(dryBlaze);

    auto player = spawnPlayer(dryWorld, {1.5, 64.0, 0.5});
    const float playerHp0 = player->health();
    for (int t = 0; t < 25 && player->health() >= playerHp0; ++t) {
      dryWorld.tick();
    }
    N1_CHECK(player->health() < playerHp0);
  }
}

void testGhastBehavior() {
  // Part A: Fire immunity, 3D flying move control, charging + LargeFireball shoot, reflected fireball instant kill.
  World world;
  world.setSeed(4301);
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -32, 32, 63, -32, 32);

  auto ghastMob = createMob(world, "minecraft:ghast");
  auto *ghast = dynamic_cast<Ghast *>(ghastMob.get());
  N1_CHECK(ghast != nullptr);
  N1_CHECK(ghast->fireImmune());
  N1_CHECK(ghast->getMaxSpawnClusterSize() == 1);
  ghast->setExplosionPower(2);
  ghast->setPos({0.5, 72.0, 0.5});
  world.addEntity(ghastMob);

  auto player = spawnPlayer(world, {20.5, 72.0, 0.5});
  N1_CHECK(EntitySectionManager::setUuid(*player, {21, 22, 23, 24}));

  ghast->setTarget(player);
  const auto &goals = ghast->goalSelector().availableGoals();
  auto fireballGoal = std::find_if(goals.begin(), goals.end(), [](const auto &g) {
    return g->getPriority() == 7 && g->getFlags() == 0 &&
           g->requiresUpdateEveryTick();
  });
  N1_CHECK(fireballGoal != goals.end());
  auto &shoot = *(*fireballGoal)->getGoal();
  shoot.start(world);
  for (int t = 0; t < 10; ++t)
    shoot.tick(world);
  N1_CHECK(!ghast->isCharging());
  shoot.tick(world);
  N1_CHECK(ghast->isCharging());
  shoot.stop(world);
  ghast->setTarget(nullptr);

  bool sawCharging = false;
  std::shared_ptr<LargeFireball> shotFireball;
  const Vec3 initialGhastPos = ghast->position;
  for (int t = 0; t < 60; ++t) {
    world.tick();
    if (ghast->isCharging()) {
      sawCharging = true;
    }
    for (const auto &e : world.entities) {
      if (auto fb = std::dynamic_pointer_cast<LargeFireball>(e);
          fb && !fb->isRemoved()) {
        shotFireball = fb;
        break;
      }
    }
    if (shotFireball) {
      break;
    }
  }
  N1_CHECK(sawCharging);
  N1_CHECK(shotFireball != nullptr);
  N1_CHECK(shotFireball->explosionPower() == 2);
  N1_CHECK(shotFireball->deltaMovement.x > 0.0);
  // 3D GhastMoveControl should have moved the ghast without falling onto the floor.
  N1_CHECK(ghast->position.y > 66.0);
  N1_CHECK((ghast->position - initialGhastPos).lengthSqr() > 1.0e-5);

  // Deflect the LargeFireball back into the Ghast (player facing -X, yaw = +90).
  player->yaw = 90.0f;
  player->pitch = 0.0f;
  // Place fireball just outside the 4-wide Ghast's +X face so entry-face AABB.clip hits.
  shotFireball->setPos(ghast->position.x + 2.5, ghast->position.y + 2.0,
                       ghast->position.z);
  N1_CHECK(shotFireball->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                                    player.get()),
      1.0f));
  shotFireball->setDeltaMovement({-1.0, 0.0, 0.0});
  for (int t = 0; t < 15 && !ghast->isDeadOrDying(); ++t) {
    world.tick();
  }
  N1_CHECK(ghast->isDeadOrDying());

  // Part B: Ghast ExplosionPower NBT roundtrip.
  auto rtSrc = std::dynamic_pointer_cast<Ghast>(createMob(world, "minecraft:ghast"));
  N1_CHECK(rtSrc != nullptr);
  rtSrc->uuid = generateEntityUuid();
  rtSrc->setPos({4.0, 80.0, 4.0});
  rtSrc->setExplosionPower(3);
  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*rtSrc, err);
  N1_CHECK(err.empty() && tag.type() == 10);
  const auto decoded = entity_codec::decodeEntityNbt(world, tag);
  N1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
  auto *rtDst = dynamic_cast<Ghast *>(decoded.entity.get());
  N1_CHECK(rtDst != nullptr);
  N1_CHECK(rtDst->getExplosionPower() == 3);
}

void testWitherSkeletonBehavior() {
  World world;
  world.setSeed(4401);
  fillFloor(world, Blocks::NETHER_BRICKS.defaultState(), -16, 16, 63, -16, 16);

  auto wsMob = createMob(world, "minecraft:wither_skeleton");
  auto *ws = dynamic_cast<WitherSkeleton *>(wsMob.get());
  N1_CHECK(ws != nullptr);
  N1_CHECK(ws->fireImmune());
  N1_CHECK(!ws->isSunSensitive());
  N1_CHECK(!ws->canBeAffected(MobEffectId::Wither));
  N1_CHECK(!ws->addEffect(MobEffectInstance{MobEffectId::Wither, 100, 0}));

  ws->finalizeSpawn(world, EntitySpawnReason::Natural);
  N1_CHECK(ws->getItemBySlot(EquipmentSlot::MainHand).id() ==
           "minecraft:stone_sword");
  ws->setPos({0.5, 64.0, 0.5});
  ws->onGround = true;
  world.addEntity(wsMob);

  auto player = spawnPlayer(world, {1.5, 64.0, 0.5});
  const float hp0 = player->health();
  for (int t = 0; t < 25 && !player->hasEffect(MobEffectId::Wither); ++t) {
    world.tick();
  }
  N1_CHECK(player->health() < hp0);
  const auto *wither = player->getEffect(MobEffectId::Wither);
  N1_CHECK(wither != nullptr);
  N1_CHECK(wither->duration > 180 && wither->duration <= 200);

  // Verify WitherSkeleton does not spawn arrows (uses MeleeAttackGoal, not bow).
  for (const auto &e : world.entities) {
    N1_CHECK(!e || e->typeName() != "minecraft:arrow");
  }
}

void testZombifiedPiglinBehavior() {
  World world;
  world.setSeed(4501);
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

  auto zp1Mob = createMob(world, "minecraft:zombified_piglin");
  auto zp2Mob = createMob(world, "minecraft:zombified_piglin");
  auto *zp1 = dynamic_cast<ZombifiedPiglin *>(zp1Mob.get());
  auto *zp2 = dynamic_cast<ZombifiedPiglin *>(zp2Mob.get());
  N1_CHECK(zp1 != nullptr && zp2 != nullptr);
  N1_CHECK(zp1->fireImmune());
  N1_CHECK(!zp1->isSunSensitive());

  zp1->finalizeSpawn(world, EntitySpawnReason::Natural);
  N1_CHECK(zp1->getItemBySlot(EquipmentSlot::MainHand).id() ==
           "minecraft:golden_sword");

  zp1->setPos({0.5, 64.0, 0.5});
  zp1->onGround = true;
  zp2->setPos({4.5, 64.0, 0.5});
  zp2->onGround = true;
  world.addEntity(zp1Mob);
  world.addEntity(zp2Mob);

  auto player = spawnPlayer(world, {2.5, 64.0, 0.5});
  N1_CHECK(EntitySectionManager::setUuid(*player, {31, 32, 33, 34}));

  // Neutral by default: tick 20 times without attacking player.
  const float hp0 = player->health();
  for (int t = 0; t < 20; ++t) {
    world.tick();
  }
  N1_CHECK(!zp1->angerState().isAngry());
  N1_CHECK(!zp2->angerState().isAngry());
  N1_CHECK(zp1->getTarget() == nullptr);
  N1_CHECK(player->health() == hp0);

  const double calmSpeed = zp1->attributeValue(AttributeId::MovementSpeed);

  // Provoke zp1 by player attack -> zp1 becomes angry + speed modifier + alertOthers provokes zp2!
  N1_CHECK(zp1->hurtServer(
      world,
      DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                             player.get()),
      2.0f));
  for (int t = 0; t < 5; ++t) {
    world.tick();
  }
  N1_CHECK(zp1->angerState().isAngry());
  N1_CHECK(zp1->getTarget().get() == player.get());
  if (!zp1->isBaby()) {
    N1_CHECK(zp1->attributeValue(AttributeId::MovementSpeed) >
             calmSpeed + 0.04);
  }
  N1_CHECK(zp2->angerState().isAngry());
  N1_CHECK(zp2->getTarget().get() == player.get());

  // NBT roundtrip preserves AngerTime & AngryAt.
  N1_CHECK(EntitySectionManager::setUuid(*zp1, generateEntityUuid()));
  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*zp1, err);
  N1_CHECK(err.empty() && tag.type() == 10);
  const auto decoded = entity_codec::decodeEntityNbt(world, tag);
  N1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
  auto *rtZp = dynamic_cast<ZombifiedPiglin *>(decoded.entity.get());
  N1_CHECK(rtZp != nullptr);
  N1_CHECK(rtZp->angerState().isAngry());
  N1_CHECK(rtZp->angerState().persistentAngerTarget.has_value() &&
           *rtZp->angerState().persistentAngerTarget == player->uuid);

  auto &anger = rtZp->angerState();
  anger.updatePersistentAnger(*rtZp, world, true, 40, 40);
  N1_CHECK(rtZp->getTarget() == player);
  rtZp->setTarget(nullptr); // Goal abandoned the target after reload.
  world.setGameTime(world.gameTime() + 20);
  anger.updatePersistentAnger(*rtZp, world, true, 40, 40);
  N1_CHECK(!rtZp->getTarget() && anger.remainingTime() == 20);
  world.setGameTime(world.gameTime() + 21);
  anger.updatePersistentAnger(*rtZp, world, true, 40, 40);
  N1_CHECK(!rtZp->getTarget() && !anger.isAngry(world));
  N1_CHECK(!anger.persistentAngerTarget);
}

void testStriderBehavior() {
  // Part A: Fire immunity, floats on top of lava, rises from submerged lava, shivers outside lava, water damage.
  {
    World world;
    world.setSeed(4601);
    fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 61, -16, 16);
    fillBox(world, Blocks::LAVA.defaultState(), -4, 4, 62, 63, -4, 4);

    auto striderMob = createMob(world, "minecraft:strider");
    auto *strider = dynamic_cast<Strider *>(striderMob.get());
    N1_CHECK(strider != nullptr);
    N1_CHECK(strider->fireImmune());
    N1_CHECK(strider->isSensitiveToWater());

    const double baseSpeed =
        strider->attributeValue(AttributeId::MovementSpeed);

    // Submerged in lava at y=62.1 -> rises to surface y>=63.5, onGround=true, !isSuffocating().
    strider->setPos({0.5, 62.1, 0.5});
    world.addEntity(striderMob);
    for (int t = 0; t < 80; ++t) {
      world.tick();
    }
    N1_CHECK(!strider->isSuffocating());
    N1_CHECK(strider->position.y >= 63.49);
    N1_CHECK(strider->onGround);
    N1_CHECK(std::abs(strider->attributeValue(AttributeId::MovementSpeed) -
                      baseSpeed) < 1.0e-5);

    // Move out onto cold netherrack floor -> shivers (isSuffocating() == true) and slows to 0.66x.
    fillFloor(world, Blocks::STONE.defaultState(), 6, 14, 63, -4, 4);
    strider->setPos({10.5, 64.0, 0.5});
    strider->onGround = true;
    for (int t = 0; t < 5; ++t) {
      world.tick();
    }
    N1_CHECK(strider->isSuffocating());
    N1_CHECK(std::abs(strider->attributeValue(AttributeId::MovementSpeed) -
                      baseSpeed * 0.66) < 1.0e-4);

    // Water sensitivity damage.
    fillBox(world, Blocks::WATER.defaultState(), 9, 11, 64, 65, -1, 1);
    const float hpBeforeWater = strider->health();
    for (int t = 0; t < 5; ++t) {
      world.tick();
    }
    N1_CHECK(strider->health() < hpBeforeWater);
  }

  // Part B: Warped fungus isFood & breeding.
  {
    World world;
    world.setSeed(4602);
    fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

    auto s1Mob = createMob(world, "minecraft:strider");
    auto s2Mob = createMob(world, "minecraft:strider");
    auto *s1 = dynamic_cast<Strider *>(s1Mob.get());
    auto *s2 = dynamic_cast<Strider *>(s2Mob.get());
    N1_CHECK(s1 != nullptr && s2 != nullptr);
    N1_CHECK(s1->isFood(itemStack("minecraft:warped_fungus", 1)));
    N1_CHECK(!s1->isFood(itemStack("minecraft:crimson_fungus", 1)));

    s1->setPos({0.5, 64.0, 0.5});
    s1->onGround = true;
    s2->setPos({1.5, 64.0, 0.5});
    s2->onGround = true;
    world.addEntity(s1Mob);
    world.addEntity(s2Mob);

    auto player = spawnPlayer(world, {0.5, 64.0, 2.5});
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:warped_fungus", 4));
    N1_CHECK(s1->interact(world, *player));
    N1_CHECK(s2->interact(world, *player));

    int babyCount = 0;
    for (int t = 0; t < 80; ++t) {
      world.tick();
      babyCount = 0;
      for (const auto &e : world.entities) {
        if (auto *child = dynamic_cast<Strider *>(e.get());
            child && child->isBaby()) {
          ++babyCount;
        }
      }
      if (babyCount > 0) {
        break;
      }
    }
    N1_CHECK(babyCount == 1);
  }
}

void testHoglinBehavior() {
  // Part A: Adult melee fling, baby panic, crimson_fungus breeding.
  {
    const DimensionTypeSpec netherDim = netherDimensionType();
    World world(netherDim.minY, netherDim.minY + netherDim.height);
    world.setSeed(4701);
    world.setDimension(netherDim, "minecraft:the_nether");
    fillFloor(world, Blocks::CRIMSON_NYLIUM.defaultState(), -16, 16, 63, -16,
              16);

    auto adultMob = createMob(world, "minecraft:hoglin");
    auto *adult = dynamic_cast<Hoglin *>(adultMob.get());
    N1_CHECK(adult != nullptr);
    N1_CHECK(adult->isFood(itemStack("minecraft:crimson_fungus", 1)));
    N1_CHECK(!adult->isFood(itemStack("minecraft:warped_fungus", 1)));
    adult->setPos({0.5, 64.0, 0.5});
    adult->onGround = true;
    world.addEntity(adultMob);

    auto player = spawnPlayer(world, {1.5, 64.0, 0.5});
    const float hp0 = player->health();
    bool flungUp = false;
    for (int t = 0; t < 25; ++t) {
      world.tick();
      if (player->health() < hp0 && player->deltaMovement.y > 0.1) {
        flungUp = true;
        break;
      }
    }
    N1_CHECK(player->health() < hp0);
    N1_CHECK(flungUp);

    // Baby hoglin panics on hurt instead of attacking.
    auto babyMob = createMob(world, "minecraft:hoglin");
    auto *baby = dynamic_cast<Hoglin *>(babyMob.get());
    N1_CHECK(baby != nullptr);
    baby->setBaby(true);
    N1_CHECK(std::abs(baby->attributeValue(AttributeId::AttackDamage) - 0.5) <
             1.0e-5);
    baby->setPos({-5.5, 64.0, 0.5});
    baby->onGround = true;
    world.addEntity(babyMob);

    auto babyTarget = spawnPlayer(world, {-6.2, 64.0, 0.5});
    baby->hurtServer(world,
                     DamageSource::fromKind(DamageKind::PlayerAttack,
                                            babyTarget.get(), babyTarget.get()),
                     1.0f);
    const float babyTargetHp0 = babyTarget->health();
    for (int t = 0; t < 20; ++t) {
      world.tick();
    }
    N1_CHECK(babyTarget->health() == babyTargetHp0);

    // Crimson fungus breeding (disable earlier survival test players so adult
    // hoglins don't aggro onto them instead of breeding).
    player->creative = true;
    babyTarget->creative = true;
    auto h1Mob = createMob(world, "minecraft:hoglin");
    auto h2Mob = createMob(world, "minecraft:hoglin");
    auto *h1 = dynamic_cast<Hoglin *>(h1Mob.get());
    auto *h2 = dynamic_cast<Hoglin *>(h2Mob.get());
    h1->setPos({8.5, 64.0, 8.5});
    h1->onGround = true;
    h2->setPos({9.5, 64.0, 8.5});
    h2->onGround = true;
    world.addEntity(h1Mob);
    world.addEntity(h2Mob);

    auto breeder = spawnPlayer(world, {8.5, 64.0, 10.5});
    breeder->setItemSlot(EquipmentSlot::MainHand,
                         itemStack("minecraft:crimson_fungus", 4));
    N1_CHECK(h1->interact(world, *breeder));
    N1_CHECK(h2->interact(world, *breeder));
    breeder->creative = true;
    int babyHoglins = 0;
    for (int t = 0; t < 80; ++t) {
      world.tick();
      babyHoglins = 0;
      for (const auto &e : world.entities) {
        if (auto *ch = dynamic_cast<Hoglin *>(e.get());
            ch && ch->isBaby() && e != babyMob) {
          ++babyHoglins;
        }
      }
      if (babyHoglins > 0) {
        break;
      }
    }
    N1_CHECK(babyHoglins == 1);
  }

  // Part B: Overworld conversion timer + IsImmuneToZombification + NBT roundtrip.
  {
    const DimensionTypeSpec owDim = overworldDimensionType();
    World ow(owDim.minY, owDim.minY + owDim.height);
    ow.setSeed(4702);
    ow.setDimension(owDim, "minecraft:overworld");
    fillFloor(ow, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto hogMob = createMob(ow, "minecraft:hoglin");
    auto *hog = dynamic_cast<Hoglin *>(hogMob.get());
    N1_CHECK(hog != nullptr);
    hog->setPos({0.5, 64.0, 0.5});
    hog->onGround = true;
    ow.addEntity(hogMob);

    for (int t = 0; t < 15; ++t) {
      ow.tick();
    }
    N1_CHECK(hog->isConverting(ow));
    N1_CHECK(hog->timeInOverworld() == 15);

    // Save/load roundtrip with IsImmuneToZombification, TimeInOverworld, CannotBeHunted.
    N1_CHECK(EntitySectionManager::setUuid(*hog, generateEntityUuid()));
    hog->setCannotBeHunted(true);
    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(*hog, err);
    N1_CHECK(err.empty() && tag.type() == 10);
    const auto decoded = entity_codec::decodeEntityNbt(ow, tag);
    N1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *rtHog = dynamic_cast<Hoglin *>(decoded.entity.get());
    N1_CHECK(rtHog != nullptr);
    N1_CHECK(rtHog->timeInOverworld() == 15);
    N1_CHECK(rtHog->cannotBeHunted());
    N1_CHECK(!rtHog->isImmuneToZombification());

    // Setting IsImmuneToZombification resets/stops conversion timer.
    hog->setImmuneToZombification(true);
    N1_CHECK(!hog->isConverting(ow));
    ow.tick();
    N1_CHECK(hog->timeInOverworld() == 0);

    // Roundtrip immune=true as well.
    const nbt::Tag tag2 = entity_codec::encodeEntityNbt(*hog, err);
    N1_CHECK(err.empty());
    const auto decoded2 = entity_codec::decodeEntityNbt(ow, tag2);
    N1_CHECK(decoded2.status == entity_codec::DecodeStatus::Ok);
    auto *rtHog2 = dynamic_cast<Hoglin *>(decoded2.entity.get());
    N1_CHECK(rtHog2 != nullptr && rtHog2->isImmuneToZombification());
  }
}

void testHostileAuditRegressions();

} // namespace

int main() {
  testSmallAndLargeFireballs();
  testBlazeBehavior();
  testGhastBehavior();
  testWitherSkeletonBehavior();
  testZombifiedPiglinBehavior();
  testStriderBehavior();
  testHoglinBehavior();
  testHostileAuditRegressions();
  std::cout << "nether_mobs_tests passed\n";
  return 0;
}

namespace {

std::shared_ptr<Mob> findMob(World &world, std::string_view type) {
  for (const auto &entity : world.entities) {
    if (!entity->isRemoved() && entity->typeName() == type)
      return std::dynamic_pointer_cast<Mob>(entity);
  }
  return nullptr;
}

int countItems(const World &world, std::string_view type) {
  int count = 0;
  for (const auto &entity : world.entities) {
    const auto *item = dynamic_cast<const ItemEntity *>(entity.get());
    if (item && !item->isRemoved() && item->item.id() == type)
      count += item->item.count;
  }
  return count;
}

void testHostileConversions() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -6, 6, 63, -6, 6);

  auto skeleton = std::make_shared<Skeleton>();
  skeleton->setPos({0.5, 64.0, 0.5});
  auto save = nbt::Tag::makeCompound();
  save.asCompound().put("StrayConversionTime", nbt::Tag::makeInt(0));
  skeleton->readAdditionalSaveData(save);
  skeleton->setCustomName("Frost");
  skeleton->setPersistenceRequired();
  skeleton->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::BOW, 1));
  skeleton->setGuaranteedDrop(EquipmentSlot::MainHand);
  skeleton->setCanPickUpLoot(true);
  world.addEntity(skeleton);
  skeleton->isInPowderSnow = true;
  skeleton->tick(world);
  auto stray = findMob(world, "minecraft:stray");
  N1_CHECK(skeleton->isRemoved() && stray);
  N1_CHECK(stray->getItemBySlot(EquipmentSlot::MainHand).is(Items::BOW));
  N1_CHECK(stray->dropChance(EquipmentSlot::MainHand) == 2.0f);
  N1_CHECK(stray->canPickUpLoot() && stray->isPersistenceRequired());
  N1_CHECK(stray->customName() == "Frost");

  auto zombie = createMob(world, "minecraft:zombie");
  zombie->setPos({3.5, 64.0, 3.5});
  fillBox(world, Blocks::WATER.defaultState(), 2, 4, 64, 66, 2, 4);
  save = nbt::Tag::makeCompound();
  save.asCompound().put("InWaterTime", nbt::Tag::makeInt(599));
  zombie->readAdditionalSaveData(save);
  zombie->setCustomName("Sunken");
  zombie->setPersistenceRequired();
  zombie->setBaby(true);
  zombie->setItemSlot(EquipmentSlot::OffHand, ItemStack(Items::SHIELD, 1));
  world.addEntity(zombie);
  zombie->updateFluidInteraction(world);
  N1_CHECK(zombie->isEyeInWater());
  zombie->tick(world);
  save = nbt::Tag::makeCompound();
  zombie->addAdditionalSaveData(save);
  const auto *conversion = save.asCompound().get("DrownedConversionTime");
  N1_CHECK(conversion && conversion->asNumber() == 300);
  save.asCompound().put("DrownedConversionTime", nbt::Tag::makeInt(0));
  zombie->readAdditionalSaveData(save);
  zombie->tick(world);
  auto drowned = findMob(world, "minecraft:drowned");
  N1_CHECK(zombie->isRemoved() && drowned);
  N1_CHECK(drowned->getItemBySlot(EquipmentSlot::OffHand).is(Items::SHIELD));
  N1_CHECK(drowned->isBaby() && drowned->isPersistenceRequired());
  N1_CHECK(drowned->customName() == "Sunken");
}

void testCreeperCloudAndSlimeSplit() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -6, 6, 63, -6, 6);
  world.rules.mobGriefing = false;
  auto creeper = std::make_shared<Creeper>();
  creeper->setPos({0.5, 64.0, 0.5});
  creeper->addEffect(MobEffectInstance{MobEffectId::Speed, 400, 1});
  creeper->setMaxSwell(1);
  creeper->ignite();
  world.addEntity(creeper);
  int primeEvents = 0;
  world.observers().gameEventObserver =
      [&](GameEventId event, Vec3, const GameEventContext &ctx) {
        if (event == GameEventId::PrimeFuse && ctx.sourceEntity == creeper.get())
          ++primeEvents;
      };
  creeper->tick(world);
  N1_CHECK(creeper->isRemoved());
  N1_CHECK(primeEvents == 1);
  const AreaEffectCloud *cloud = nullptr;
  for (const auto &entity : world.entities) {
    if (const auto *candidate = dynamic_cast<const AreaEffectCloud *>(entity.get()))
      cloud = candidate;
  }
  N1_CHECK(cloud && cloud->radius() == 2.5f && cloud->waitTime() == 10);
  N1_CHECK(cloud->duration() == 300 && cloud->potionDurationScale() == 0.25f);
  const auto *pc = cloud->potionContentsData().get<ComponentId::PotionContents>();
  N1_CHECK(pc != nullptr);
  const auto &effects = pc->customEffects;
  N1_CHECK(effects.size() == 1 && effects.front().effect == MobEffectId::Speed);

  auto live = std::make_shared<Slime>();
  live->setSize(2, true);
  world.addEntity(live);
  live->discard();
  N1_CHECK(!findMob(world, "minecraft:slime"));

  auto magma = std::make_shared<MagmaCube>();
  magma->setPos({3.5, 64.0, 3.5});
  magma->setSize(4, true);
  magma->setNoAi(true);
  magma->setInvulnerable(true);
  magma->setPersistenceRequired();
  magma->setCustomName("Split");
  magma->commandTags.insert("inherited");
  magma->addEffect(MobEffectInstance{MobEffectId::Speed, 300});
  world.addEntity(magma);
  magma->setHealth(0.0f);
  magma->discard();
  int children = 0;
  for (const auto &entity : world.entities) {
    const auto *child = dynamic_cast<const MagmaCube *>(entity.get());
    if (!child || child->isRemoved())
      continue;
    ++children;
    N1_CHECK(child->size == 2 && child->customName() == "Split");
    N1_CHECK(child->isNoAi() && child->isPersistenceRequired());
    N1_CHECK(child->isInvulnerable() && child->hasEffect(MobEffectId::Speed));
    N1_CHECK(child->commandTags.contains("inherited"));
  }
  N1_CHECK(children >= 2 && children <= 4);
}

void testOffhandBowAndSlimeContact() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
  auto skeleton = std::make_shared<Skeleton>();
  world.addEntity(skeleton);
  const auto hasBowGoal = [&] {
    const auto &goals = skeleton->goalSelector().availableGoals();
    return std::any_of(goals.begin(), goals.end(), [](const auto &goal) {
      return dynamic_cast<const RangedBowAttackGoal *>(goal->getGoal()) != nullptr;
    });
  };
  skeleton->setItemSlot(EquipmentSlot::MainHand, {});
  N1_CHECK(!hasBowGoal());
  skeleton->setItemSlot(EquipmentSlot::OffHand, ItemStack(Items::BOW, 1));
  N1_CHECK(hasBowGoal());
  skeleton->setItemSlot(EquipmentSlot::OffHand, {});
  N1_CHECK(!hasBowGoal());

  auto slime = std::make_shared<Slime>();
  auto golem = std::make_shared<IronGolem>();
  slime->setPos({0.5, 64.0, 0.5});
  golem->setPos({1.0, 64.0, 0.5});
  world.addEntity(slime);
  world.addEntity(golem);
  const float health = golem->health();
  slime->setSize(1, true);
  slime->push(*golem);
  N1_CHECK(golem->health() == health);
  slime->setSize(2, true);
  slime->push(*golem);
  N1_CHECK(golem->health() < health);
}

void testSpiderPackSharesInfiniteEffect() {
  World world;
  world.setDifficulty(Difficulty::Hard);
  world.setDayTime(151200);
  world.setSeed(8735);
  loadArea(world, -2, 2, -2, 2);
  for (int attempt = 0; attempt < 400; ++attempt) {
    auto first = std::make_shared<Spider>();
    first->setPos({0.5, 64.0, 0.5});
    const SpawnGroupData group =
        first->finalizeSpawn(world, {}, EntitySpawnReason::Natural);
    for (const auto effect : {MobEffectId::Speed, MobEffectId::Strength,
                               MobEffectId::Regeneration, MobEffectId::Invisibility}) {
      const auto *firstEffect = first->getEffect(effect);
      if (!firstEffect)
        continue;
      auto second = std::make_shared<Spider>();
      second->setPos({1.5, 64.0, 0.5});
      second->finalizeSpawn(world, group, EntitySpawnReason::Natural);
      const auto *shared = second->getEffect(effect);
      N1_CHECK(firstEffect->isInfiniteDuration());
      N1_CHECK(shared && shared->isInfiniteDuration());
      return;
    }
  }
  N1_CHECK(false);
}

void testPiglinAngerAndLootRules() {
  DimensionTypeSpec dimension = netherDimensionType();
  dimension.piglinsZombify = true;
  World world(dimension.minY, dimension.maxY());
  world.setDimension(dimension, "minecraft:the_nether");
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -8, 8, 63, -8, 8);
  auto piglin = std::make_shared<Piglin>();
  piglin->setPos({0.5, 64.0, 0.5});
  world.addEntity(piglin);
  Hoglin hoglin;
  N1_CHECK(piglin->isConverting(world) && hoglin.isConverting(world));

  auto opener = spawnPlayer(world, {8.5, 64.0, 0.5}, false, "Opener");
  auto nearest = spawnPlayer(world, {2.5, 64.0, 0.5}, false, "Nearest");
  piglin->ensureAiInitialized();
  piglin->brain().setMemory(MemoryModuleType::NearestVisibleAttackablePlayer,
                            std::weak_ptr<Entity>(nearest));
  world.rules.universalAnger = true;
  PiglinAi::angerNearbyPiglins(world, *opener, false);
  N1_CHECK(piglin->brain().hasMemoryValue(MemoryModuleType::UniversalAnger));
  N1_CHECK(piglin->getAttackTargetFromBrain() == nearest);

  world.rules.mobDrops = false;
  N1_CHECK(piglin->addToInventory(ItemStack(Items::GOLD_NUGGET, 3)).empty());
  piglin->setItemSlot(EquipmentSlot::OffHand, ItemStack(Items::GOLD_INGOT, 1));
  piglin->setGuaranteedDrop(EquipmentSlot::OffHand);
  piglin->die(world, DamageSource::fromKind(DamageKind::Generic));
  N1_CHECK(countItems(world, "minecraft:gold_nugget") == 0);
  N1_CHECK(countItems(world, "minecraft:gold_ingot") == 0);

  auto droppingPiglin = std::make_shared<Piglin>();
  droppingPiglin->setPos({4.5, 64.0, 0.5});
  world.addEntity(droppingPiglin);
  N1_CHECK(droppingPiglin->addToInventory(ItemStack(Items::GOLD_NUGGET, 3)).empty());
  world.rules.mobDrops = true;
  ItemComponentData curse;
  curse.getOrEmplace<ComponentId::Enchantments>().emplace(
      "minecraft:vanishing_curse", 1);
  droppingPiglin->setItemSlot(
      EquipmentSlot::OffHand,
      withItemComponents(ItemStack(Items::GOLD_INGOT, 1), std::move(curse)));
  droppingPiglin->setGuaranteedDrop(EquipmentSlot::OffHand);
  droppingPiglin->die(world, DamageSource::fromKind(DamageKind::Generic));
  N1_CHECK(droppingPiglin->getItemBySlot(EquipmentSlot::OffHand).is(Items::GOLD_INGOT));
  N1_CHECK(countItems(world, "minecraft:gold_nugget") == 3);
  N1_CHECK(countItems(world, "minecraft:gold_ingot") == 0);

  auto trading = std::make_shared<Piglin>();
  trading->setPos({5.5, 64.0, 0.5});
  world.addEntity(trading);
  nearest->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::GOLD_INGOT, 1));
  N1_CHECK(trading->interact(world, *nearest));
  N1_CHECK(trading->dropChance(EquipmentSlot::OffHand) == 2.0f);
  N1_CHECK(!trading->persistenceRequired);
  trading->die(world, DamageSource::fromKind(DamageKind::Generic));
  N1_CHECK(countItems(world, "minecraft:gold_ingot") == 1);
}

void testZoglinRetainsNearbyTarget() {
  World world;
  auto zoglin = std::make_shared<Zoglin>();
  zoglin->setPos({0.5, 64.0, 0.5});
  world.addEntity(zoglin);
  auto nearby = spawnPlayer(world, {2.5, 64.0, 0.5}, false, "Nearby");
  auto farther = spawnPlayer(world, {6.5, 64.0, 0.5}, false, "Farther");
  zoglin->brain().setMemory(MemoryModuleType::AttackTarget,
                            std::weak_ptr<Entity>(nearby));
  N1_CHECK(zoglin->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, farther.get()), 1.0f));
  const auto target = zoglin->brain().getMemoryAs<std::weak_ptr<Entity>>(
      MemoryModuleType::AttackTarget);
  N1_CHECK(target && target->lock() == nearby);
}

void testPiglinBarterAndNetherConversions() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);
  auto player = spawnPlayer(world, {-3.5, 64.0, 0.5});
  auto piglin = std::make_shared<Piglin>();
  piglin->setPos({0.5, 64.0, 0.5});
  world.addEntity(piglin);
  N1_CHECK(piglin->addToInventory(ItemStack(Items::GOLD_NUGGET, 4)).empty());
  piglin->setItemSlot(EquipmentSlot::OffHand, ItemStack(Items::ARROW, 1));
  piglin->setItemSlot(EquipmentSlot::Body, ItemStack(Items::SADDLE, 1));
  piglin->setGuaranteedDrop(EquipmentSlot::Body);
  player->setItemSlot(EquipmentSlot::OffHand, ItemStack(Items::GOLD_INGOT, 2));
  // 26.1 PiglinAi.mobInteract only inspects the interacting hand.
  N1_CHECK(!piglin->interact(world, *player, false));
  N1_CHECK(piglin->interact(world, *player, true));
  N1_CHECK(player->getItemBySlot(EquipmentSlot::OffHand).count == 1);
  N1_CHECK(countItems(world, "minecraft:arrow") == 1);
  static_cast<AbstractPiglin &>(*piglin).finishConversion(world);
  auto zombified = findMob(world, "minecraft:zombified_piglin");
  N1_CHECK(piglin->isRemoved() && zombified);
  N1_CHECK(countItems(world, "minecraft:gold_ingot") == 1);
  N1_CHECK(countItems(world, "minecraft:gold_nugget") == 4);
  N1_CHECK(zombified->getItemBySlot(EquipmentSlot::OffHand).empty());
  N1_CHECK(zombified->getItemBySlot(EquipmentSlot::Body).is(Items::SADDLE));
  N1_CHECK(zombified->dropChance(EquipmentSlot::Body) == 2.0f);
  N1_CHECK(zombified->canPickUpLoot());

  auto hoglin = std::make_shared<Hoglin>();
  hoglin->setPos({4.5, 64.0, 0.5});
  hoglin->onGround = true;
  hoglin->setCanPickUpLoot(true);
  hoglin->setItemSlot(EquipmentSlot::Saddle, ItemStack(Items::SADDLE, 1));
  hoglin->setDropChance(EquipmentSlot::Saddle, 0.75f);
  world.addEntity(hoglin);
  hoglin->setTarget(player);
  const Pos fungus{5, 64, 0};
  world.setBlock(fungus, Blocks::WARPED_FUNGUS.defaultState(), 18);
  hoglin->tick(world);
  N1_CHECK(hoglin->nearestRepellent() == fungus);
  N1_CHECK(!hoglin->getTarget() && !hoglin->canAttack(world, *player));
  hoglin->setTimeInOverworld(Hoglin::kConversionTime);
  hoglin->customServerAiStep(world);
  auto zoglin = findMob(world, "minecraft:zoglin");
  N1_CHECK(hoglin->isRemoved() && zoglin);
  N1_CHECK(zoglin->getItemBySlot(EquipmentSlot::Saddle).is(Items::SADDLE));
  N1_CHECK(zoglin->dropChance(EquipmentSlot::Saddle) == 0.75f);
  N1_CHECK(!zoglin->canPickUpLoot());
}

void testWallShulkerAndDragonWings() {
  World world;
  loadArea(world, 0, 3, 0, 1);
  world.setBlock({0, 64, 0}, Blocks::STONE.defaultState(), 18);
  auto shulker = std::make_shared<Shulker>();
  shulker->setPos(1.5, 64.0, 0.5);
  shulker->setAttachFace(Direction::West);
  shulker->setNoAi(true);
  world.addEntity(shulker);
  const Aabb extension{2.5, 64.2, 0.2, 2.8, 64.8, 0.8};
  const Entity &base = *shulker;
  N1_CHECK(!base.boundingBox().intersects(extension));
  shulker->setRawPeekAmount(100);
  for (int i = 0; i < 20; ++i)
    shulker->tick(world);
  N1_CHECK(base.boundingBox().intersects(extension));
  N1_CHECK(base.boundingBox().maxY - base.boundingBox().minY == 1.0);
  const auto hits = world.entitiesIn(extension);
  N1_CHECK(std::find(hits.begin(), hits.end(), shulker.get()) != hits.end());
  shulker->setAttachFace(Direction::Up);
  N1_CHECK(base.boundingBox().minY == 63.0);
  N1_CHECK(!base.boundingBox().intersects(extension));

  EnderDragon dragon;
  int wings = 0;
  for (const auto *part : dragon.subEntities()) {
    if (part->partName() != "wing")
      continue;
    ++wings;
    N1_CHECK(part->dimensions().width == 4.0f);
    N1_CHECK(part->dimensions().height == 2.0f);
  }
  N1_CHECK(wings == 2);
}

void testPillagerChargedProjectiles() {
  World world;
  world.difficulty = Difficulty::Hard;
  auto pillager = std::make_shared<Pillager>();
  auto target = createMob(world, "minecraft:cow");
  target->setPos({8.0, 0.0, 0.0});
  world.addEntity(pillager);
  world.addEntity(target);

  ItemStack crossbow(Items::CROSSBOW, 1);
  ItemComponentData components;
  components.getOrEmplace<ComponentId::Enchantments>().emplace("minecraft:multishot", 1);
  crossbow = withItemComponents(std::move(crossbow), std::move(components));
  ItemUseParams load{};
  load.findOrConsumeProjectile = [](bool) {
    return std::optional<ItemStack>{ItemStack(Items::SPECTRAL_ARROW, 1)};
  };
  onUseTickItem(world, crossbow, load, 72000 - 25);
  N1_CHECK(releaseUsingItem(world, crossbow, load, 25).consumesAction());
  pillager->setItemSlot(EquipmentSlot::OffHand, crossbow);
  pillager->performRangedAttack(world, *target, 1.0f);
  std::vector<double> fan;
  for (const auto &entity : world.entities) {
    if (const auto *arrow = dynamic_cast<const SpectralArrow *>(entity.get()))
      fan.push_back(arrow->deltaMovement.z);
  }
  N1_CHECK(fan.size() == 3);
  N1_CHECK((fan[1] - fan[0]) * (fan[2] - fan[0]) < 0.0);
  const auto &spent = pillager->getItemBySlot(EquipmentSlot::OffHand);
  N1_CHECK(!spent.components || !spent.components->get<ComponentId::ChargedProjectiles>() || spent.components->get<ComponentId::ChargedProjectiles>()->empty());

  ItemComponentData piercing;
  piercing.getOrEmplace<ComponentId::Enchantments>().emplace("minecraft:piercing", 1);
  piercing.getOrEmplace<ComponentId::ChargedProjectiles>().emplace_back(Items::ARROW, 1);
  pillager->setItemSlot(EquipmentSlot::MainHand,
                        withItemComponents(ItemStack(Items::CROSSBOW, 1),
                                           std::move(piercing)));
  pillager->performRangedAttack(world, *target, 1.0f);
  const auto *arrow = dynamic_cast<const Arrow *>(world.entities.back().get());
  N1_CHECK(arrow && arrow->pierceLevel() == 1);
}

void testDelayedZombifiedPiglinAlert() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -2, 2);
  fillBox(world, Blocks::STONE.defaultState(), -2, -2, 64, 66, -2, 2);
  auto caller = std::make_shared<ZombifiedPiglin>();
  auto ally = std::make_shared<ZombifiedPiglin>();
  caller->setPos({0.5, 64.0, 0.5});
  ally->setPos({-4.5, 64.0, 0.5});
  world.addEntity(caller);
  world.addEntity(ally);
  auto player = spawnPlayer(world, {4.5, 64.0, 0.5});
  N1_CHECK(!caller->hasLineOfSight(world, *ally));
  caller->setTarget(player);
  for (int i = 0; i < 80; ++i)
    caller->customServerAiStep(world);
  N1_CHECK(!ally->getTarget());
  for (int i = 80; i <= 120 && !ally->getTarget(); ++i)
    caller->customServerAiStep(world);
  N1_CHECK(ally->getTarget() == player);
}

void testEndermanCarriedBlockDeathLoot() {
  World world;
  world.rules.blockDrops = false; // Death loot is gated by mob drops instead.
  auto kill = [&](std::optional<BlockState> carried, bool mobDrops) {
    world.rules.mobDrops = mobDrops;
    auto mob = std::make_shared<Enderman>();
    mob->setPos({0.25, 64.0, 0.75});
    mob->setCarriedBlock(carried);
    world.addEntity(mob);
    mob->die(world, DamageSource::fromKind(DamageKind::GenericKill));
  };
  kill(Blocks::SAND.defaultState(), false);
  kill(std::nullopt, true);
  N1_CHECK(countItems(world, "minecraft:sand") == 0);
  kill(Blocks::SAND.defaultState(), true);
  N1_CHECK(countItems(world, "minecraft:sand") == 1);
  // A plain tool would give dirt. The carried block uses Silk Touch I.
  kill(Blocks::GRASS_BLOCK.defaultState(), true);
  N1_CHECK(countItems(world, "minecraft:grass_block") == 1);
  N1_CHECK(countItems(world, "minecraft:dirt") == 0);
}

void testPiglinEquipmentDrops() {
  {
    World world;
    Piglin piglin;
    ItemComponentData curse;
    curse.getOrEmplace<ComponentId::Enchantments>().emplace(
        "minecraft:binding_curse", 1);
    const auto bound = withItemComponents(ItemStack(Items::LEATHER_HELMET, 1),
                                          std::move(curse));
    const ItemStack iron(Items::IRON_HELMET, 1);
    piglin.setItemSlot(EquipmentSlot::Head, bound);
    N1_CHECK(!piglin.canReplaceCurrentItem(iron, bound, EquipmentSlot::Head));
    N1_CHECK(!piglin.canReplaceCurrentItem(ItemStack(Items::GOLDEN_HELMET, 1),
                                           bound, EquipmentSlot::Head));
    // Mob.equipItemIfPossible still tries the empty main hand.
    N1_CHECK(piglin.equipItemIfPossible(world, iron).is(Items::IRON_HELMET));
    N1_CHECK(piglin.getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_HELMET));
    N1_CHECK(piglin.equipItemIfPossible(world, iron).empty());
    N1_CHECK(piglin.getItemBySlot(EquipmentSlot::Head).isSameItemSameComponents(bound));
  }

  // Empty slot, then an existing item with deterministic drop outcomes.
  for (const auto oldChance : {std::optional<float>{}, std::optional{0.0f},
                               std::optional{2.0f}}) {
    World world;
    world.rules.mobDrops = true;
    world.rules.mobGriefing = true;
    fillFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    auto piglin = std::make_shared<Piglin>();
    piglin->setPos({0.5, 64.0, 0.5});
    piglin->setCanPickUpLoot(true);
    if (oldChance) {
      piglin->setItemSlot(EquipmentSlot::Head, ItemStack(Items::LEATHER_HELMET, 1));
      piglin->setDropChance(EquipmentSlot::Head, *oldChance);
    }
    world.addEntity(piglin);
    N1_CHECK(!piglin->isPersistenceRequired());
    auto helmet = std::make_shared<ItemEntity>(
        world, piglin->position, ItemStack(Items::IRON_HELMET, 1));
    helmet->pickupDelay = 0;
    world.addEntity(helmet);
    piglin->aiStep(world);
    N1_CHECK(helmet->isRemoved());
    N1_CHECK(piglin->getItemBySlot(EquipmentSlot::Head).is(Items::IRON_HELMET));
    N1_CHECK(piglin->isPersistenceRequired());
    N1_CHECK(piglin->dropChance(EquipmentSlot::Head) == 2.0f);
    N1_CHECK(countItems(world, "minecraft:leather_helmet") ==
             (oldChance == 2.0f ? 1 : 0));
    piglin->die(world, DamageSource::fromKind(DamageKind::Generic));
    N1_CHECK(countItems(world, "minecraft:iron_helmet") == 1);
  }

  World world;
  auto piglin = std::make_shared<Piglin>();
  piglin->setItemSlot(EquipmentSlot::Head, ItemStack(Items::IRON_HELMET, 1));
  const ItemStack weaker(Items::LEATHER_HELMET, 1);
  N1_CHECK(!piglin->equipItemIfPossible(world, weaker).empty());
  N1_CHECK(piglin->getItemBySlot(EquipmentSlot::MainHand).is(Items::LEATHER_HELMET));
  N1_CHECK(piglin->getItemBySlot(EquipmentSlot::Head).is(Items::IRON_HELMET));
  N1_CHECK(piglin->dropChance(EquipmentSlot::MainHand) == 2.0f);
  N1_CHECK(piglin->equipItemIfPossible(world, weaker).empty());

  // Isolate Mob.equipItemIfPossible from AI and item-spawn random draws.
  piglin->getRandom().setSeed(0);
  world.random.setSeed(4096);
  Random expectedMob = piglin->getRandom();
  Random expectedWorld = world.random;
  Random worldProbe = expectedWorld;
  constexpr float chance = 0.5f;
  N1_CHECK(expectedMob.nextFloat() - 0.1f >= chance);
  N1_CHECK(worldProbe.nextFloat() - 0.1f < chance);
  piglin->setItemSlot(EquipmentSlot::Head, weaker);
  piglin->setDropChance(EquipmentSlot::Head, chance);
  const ItemStack better(Items::IRON_HELMET, 1);
  N1_CHECK(!piglin->equipItemIfPossible(world, better).empty());
  N1_CHECK(countItems(world, "minecraft:leather_helmet") == 0);
  N1_CHECK(piglin->getRandom().nextFloat() == expectedMob.nextFloat());
  N1_CHECK(world.random.nextFloat() == expectedWorld.nextFloat());

  piglin->setItemSlot(EquipmentSlot::Head, ItemStack{});
  N1_CHECK(!piglin->equipItemIfPossible(world, better).empty());
  N1_CHECK(piglin->getRandom().nextFloat() == expectedMob.nextFloat());
  N1_CHECK(world.random.nextFloat() == expectedWorld.nextFloat());
}

void testEndermanCleanWaterDamage() {
  World world;
  auto enderman = std::make_shared<Enderman>();
  enderman->setPos({0.5, 64.0, 0.5});
  const float health = enderman->health();
  ThrownPotion potion;
  const auto damage = DamageSource::fromKind(DamageKind::Magic, nullptr, &potion);
  N1_CHECK(!enderman->hurtServer(world, damage, 1.0f));
  N1_CHECK(enderman->health() == health);
  potion.setWater(true);
  N1_CHECK(enderman->hurtServer(world, damage, 1.0f));
  N1_CHECK(enderman->health() == health - 1.0f);
}

class SonicBoomTarget final : public Monster {
public:
  SonicBoomTarget() : Monster("minecraft:zombie") {}

  bool hurtServer(World &, const DamageSource &source, float amount) override {
    if (source.kind == DamageKind::SonicBoom) {
      sonicDamage = amount;
      sonicSource = source;
    }
    return true;
  }

  float sonicDamage = 0.0f;
  DamageSource sonicSource;
};

void testWardenTargetingAngerAndSonicBoom() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -10, 10, 63, -10, 10);
  world.worldBorder().setSize(32.0);
  auto warden = std::make_shared<Warden>();
  warden->setPos({0.5, 64.0, 0.5});
  world.addEntity(warden);
  auto target = std::make_shared<SonicBoomTarget>();
  target->setPos({8.5, 64.0, 0.5});
  world.addEntity(target);

  target->setInvulnerable(true);
  warden->increaseAngerAt(&world, target.get(), 50, false);
  N1_CHECK(!warden->canTargetEntity(target.get()));
  N1_CHECK(warden->angerManagement().getAngerFor(*target) == 0);
  target->setInvulnerable(false);
  world.worldBorder().setSize(8.0);
  N1_CHECK(!warden->canTargetEntity(target.get()));
  world.worldBorder().setSize(32.0);
  auto &scoreboard = world.scoreboard();
  N1_CHECK(scoreboard.addPlayerTeam("allies"));
  const auto wardenName = PlayerDataStorage::formatUuid(warden->uuid);
  const auto targetName = PlayerDataStorage::formatUuid(target->uuid);
  N1_CHECK(scoreboard.addPlayerToTeam(wardenName, "allies"));
  N1_CHECK(scoreboard.addPlayerToTeam(targetName, "allies"));
  N1_CHECK(!warden->canTargetEntity(target.get()));
  N1_CHECK(scoreboard.removePlayerFromTeam(targetName));
  N1_CHECK(warden->canTargetEntity(target.get()));

  auto &anger = warden->angerManagement();
  warden->increaseAngerAt(&world, target.get(), 50, false);
  const auto targetUuid = target->uuid;
  N1_CHECK(world.detachEntityForDimensionTransfer(target));
  target.reset();
  anger.tick(world);
  N1_CHECK(anger.suspects().empty() && anger.angerByUuid().size() == 1);
  N1_CHECK(anger.angerByUuid().front() == AngerManagement::UuidAngerPair(targetUuid, 49));
  anger.tick(world);
  N1_CHECK(anger.angerByUuid().front().second == 48);
  target = std::make_shared<SonicBoomTarget>();
  target->uuid = targetUuid;
  target->setPos({8.5, 64.0, 0.5});
  world.addEntity(target);
  anger.tick(world);
  anger.tick(world);
  N1_CHECK(anger.angerByUuid().empty() && anger.getAngerFor(*target) == 46);

  warden->increaseAngerAt(&world, target.get(), 100, false);
  warden->setAttackTarget(target);
  warden->brain().eraseMemory(MemoryModuleType::SonicBoomCooldown);
  for (int i = 0; i < 50 && target->sonicDamage == 0.0f; ++i)
    warden->customServerAiStep(world);
  N1_CHECK(target->sonicDamage == 10.0f);
  N1_CHECK(target->sonicSource.causingEntity == warden.get());
  N1_CHECK(target->sonicSource.scaling == DamageScaling::Always);
  N1_CHECK(target->sonicSource.bypassesArmor);
  N1_CHECK(target->sonicSource.bypassesEnchantments);
}

void testZombieTurtleEggRegistrationAndNavigation() {
  // Exercise the normal factory/goal-selector entry point for every Zombie
  // family member (Drowned and ZombifiedPiglin register their own C++ goals).
  for (const char *type : {"minecraft:zombie", "minecraft:husk",
                           "minecraft:zombie_villager", "minecraft:drowned",
                           "minecraft:zombified_piglin"}) {
    World world;
    fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);
    world.setBlock({4, 64, 0}, Blocks::TURTLE_EGG.defaultState(), 18);
    auto mob = createMob(world, type);
    N1_CHECK(mob != nullptr);
    mob->setPos({0.5, 64.0, 0.5});
    mob->onGround = true;
    int eggGoals = 0;
    Goal *eggGoal = nullptr;
    for (const auto &wrapped : mob->goalSelector().availableGoals()) {
      if (dynamic_cast<ZombieAttackTurtleEggGoal *>(wrapped->getGoal())) {
        ++eggGoals;
        eggGoal = wrapped->getGoal();
        N1_CHECK(wrapped->getPriority() == 4);
        N1_CHECK(eggGoal->requiresUpdateEveryTick());
        N1_CHECK(eggGoal->hasFlag(Goal::Flag::Move));
        N1_CHECK(eggGoal->hasFlag(Goal::Flag::Jump));
        N1_CHECK(!eggGoal->hasFlag(Goal::Flag::Target));
      }
    }
    N1_CHECK(eggGoals == 1 && eggGoal);
    mob->goalSelector().tick(world);
    bool running = false;
    for (const auto &wrapped : mob->goalSelector().availableGoals())
      if (wrapped->getGoal() == eggGoal)
        running = wrapped->isRunning();
    N1_CHECK(running);
    const auto target = mob->navigation().getTargetPos();
    N1_CHECK(target.has_value() && target->x == 4 && target->z == 0);
    N1_CHECK(mob->navigation().getPath() != nullptr);
    N1_CHECK(mob->getTarget() == nullptr); // block attraction is not anger
    world.setBlock({4, 65, 0}, Blocks::STONE.defaultState(), 18);
    N1_CHECK(!eggGoal->canContinueToUse(world));
  }
}

void testZombieTurtleEggStompTimingAndEffects() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
  const Pos egg{0, 64, 0};
  world.setBlock(egg, Blocks::TURTLE_EGG.defaultState().with("eggs", "4"), 18);
  auto mob = createMob(world, "minecraft:zombified_piglin");
  auto *zombie = dynamic_cast<PathfinderMob *>(mob.get());
  N1_CHECK(zombie);
  mob->setPos({0.5, 65.0, 0.5});
  mob->onGround = true;
  ZombieAttackTurtleEggGoal goal(*zombie);
  int progress = 0, breaks = 0, items = 0, poofs = 0, gameEvents = 0;
  world.observers().soundObserver = [&](const SoundBroadcast &event) {
    if (event.soundId == "minecraft:entity.zombie.destroy_egg") {
      ++progress;
      N1_CHECK(event.source == SoundSource::Hostile && event.volume == 0.5f);
    } else if (event.soundId == "minecraft:entity.turtle.egg_break") {
      ++breaks;
      N1_CHECK(event.source == SoundSource::Blocks && event.volume == 0.7f);
    }
    N1_CHECK(event.pitch >= 0.9f && event.pitch < 1.1f);
  };
  world.observers().particleObserver = [&](const ParticleBroadcast &event) {
    if (event.particleId == "minecraft:item") {
      ++items;
      N1_CHECK(event.count == 3);
      const auto *payload = std::get_if<ItemParticlePayload>(&event.payload);
      N1_CHECK(payload && payload->item.is(Items::EGG));
    } else if (event.particleId == "minecraft:poof") {
      ++poofs;
      N1_CHECK(event.count == 1);
    }
  };
  world.observers().gameEventObserver =
      [&](GameEventId, Vec3, const GameEventContext &) { ++gameEvents; };
  N1_CHECK(goal.canUse(world));
  goal.start(world);
  // Vanilla does not recheck this rule after entry.
  world.rules.mobGriefing = false;
  N1_CHECK(goal.canContinueToUse(world));
  // No world/physics tick here: isolate the goal's >60 counter from random
  // TurtleEggBlock step/fall destruction and actual bouncing.
  mob->deltaMovement = {0.125, 0.0, -0.125};
  for (int i = 0; i <= 60; ++i) {
    goal.tick(world);
    N1_CHECK(world.getBlock(egg).get("eggs") == "4");
    N1_CHECK(mob->deltaMovement.y == (i % 2 == 0 ? -0.3 : 0.3));
    N1_CHECK(mob->deltaMovement.x == 0.125 && mob->deltaMovement.z == -0.125);
  }
  N1_CHECK(items == 60 && progress == 11 && breaks == 0 && poofs == 0);
  goal.tick(world); // counter=61: remove all four eggs, no drops/game event
  N1_CHECK(world.getBlock(egg).isAir());
  N1_CHECK(items == 61 && progress == 11 && breaks == 1 && poofs == 20);
  N1_CHECK(gameEvents == 0 && world.entities.empty());
  N1_CHECK(!goal.canContinueToUse(world));
  goal.stop(world);
  N1_CHECK(mob->fallDistance == 1.0);
}

void testZombieTurtleEggSearchAndCooldown() {
  World world;
  loadArea(world, -32, 32, -32, 32);
  auto mob = createMob(world, "minecraft:zombie");
  auto *zombie = dynamic_cast<PathfinderMob *>(mob.get());
  N1_CHECK(zombie);
  mob->setPos({0.5, 65.0, 0.5});
  const Pos egg{0, 64, 0};
  const auto canFind = [&] {
    ZombieAttackTurtleEggGoal fresh(*zombie);
    return fresh.canUse(world);
  };
  world.setBlock(egg, Blocks::TURTLE_EGG.defaultState(), 18);
  world.rules.mobGriefing = false;
  N1_CHECK(!canFind());
  world.rules.mobGriefing = true;
  N1_CHECK(canFind());
  for (int height : {1, 2}) {
    const Pos above = egg.offset(0, height, 0);
    // Even non-solid, non-air blocks invalidate the two-block clearance.
    world.setBlock(above, Blocks::WATER.defaultState(), 18);
    N1_CHECK(!canFind());
    world.setBlock(above, Blocks::AIR.defaultState(), 18);
  }
  mob->setHomeTo({10, 64, 0}, 2);
  N1_CHECK(!canFind());
  mob->clearHome();
  ZombieAttackTurtleEggGoal cooldown(*zombie);
  N1_CHECK(cooldown.canUse(world));
  for (int i = 0; i < 10; ++i)
    N1_CHECK(!cooldown.canUse(world));
  N1_CHECK(cooldown.canUse(world));
  world.setBlock(egg, Blocks::AIR.defaultState(), 18);
  // Horizontal ring 23 is included, ring 24 excluded.
  for (int x : {23, 24}) {
    const Pos candidate{x, 64, 0};
    world.setBlock(candidate, Blocks::TURTLE_EGG.defaultState(), 18);
    N1_CHECK(canFind() == (x == 23));
    world.setBlock(candidate, Blocks::AIR.defaultState(), 18);
  }
  // Alternating Y scan is -1,0,-2,1,-3,2,-4 relative to the mob's block Y.
  for (int dy : {-5, -4, -3, -2, -1, 0, 1, 2, 3}) {
    const Pos candidate{0, 65 + dy, 0};
    world.setBlock(candidate, Blocks::TURTLE_EGG.defaultState(), 18);
    N1_CHECK(canFind() == (dy >= -4 && dy <= 2));
    world.setBlock(candidate, Blocks::AIR.defaultState(), 18);
  }
  // Failed searches use reducedTickDelay(200+nextInt(200)), not a scan per tick.
  ZombieAttackTurtleEggGoal missing(*zombie);
  N1_CHECK(!missing.canUse(world));
  world.setBlock(egg, Blocks::TURTLE_EGG.defaultState(), 18);
  for (int i = 0; i < 100; ++i)
    N1_CHECK(!missing.canUse(world));
  bool found = false;
  for (int i = 0; i <= 100 && !found; ++i)
    found = missing.canUse(world);
  N1_CHECK(found);

  // Y layers precede horizontal distance: an egg 23 blocks away in the
  // initial layer wins over a nearby egg in the next layer.
  world.setBlock(egg, Blocks::AIR.defaultState(), 18);
  world.setBlock({23, 64, 0}, Blocks::TURTLE_EGG.defaultState(), 18);
  world.setBlock({0, 65, 0}, Blocks::TURTLE_EGG.defaultState(), 18);
  ZombieAttackTurtleEggGoal ordered(*zombie);
  N1_CHECK(ordered.canUse(world));
  ordered.start(world);
  world.setBlock({23, 64, 0}, Blocks::AIR.defaultState(), 18);
  N1_CHECK(!ordered.canContinueToUse(world));
  world.setBlock({0, 65, 0}, Blocks::AIR.defaultState(), 18);

  // No chunk loads from a failed search near a residency boundary.
  World unloaded;
  unloaded.loadChunk(0, 0);
  mob->setPos({15.5, 65.0, 0.5});
  ZombieAttackTurtleEggGoal noLoad(*zombie);
  N1_CHECK(!noLoad.canUse(unloaded));
  N1_CHECK(!unloaded.isChunkLoaded(1, 0));

  // Unreachable goals time out on the 1201st goal tick, rather than using a
  // wall clock or assuming that finding an egg implies a successful path.
  mob->setPos({0.5, 65.0, 0.5});
  world.setBlock({4, 64, 0}, Blocks::TURTLE_EGG.defaultState(), 18);
  ZombieAttackTurtleEggGoal timeout(*zombie);
  N1_CHECK(timeout.canUse(world));
  timeout.start(world);
  for (int i = 0; i < 1200; ++i)
    timeout.tick(world);
  N1_CHECK(timeout.canContinueToUse(world));
  timeout.tick(world);
  N1_CHECK(!timeout.canContinueToUse(world));
}

void testHostileAuditRegressions() {
  testZombieTurtleEggRegistrationAndNavigation();
  testZombieTurtleEggStompTimingAndEffects();
  testZombieTurtleEggSearchAndCooldown();
  testHostileConversions();
  testCreeperCloudAndSlimeSplit();
  testOffhandBowAndSlimeContact();
  testSpiderPackSharesInfiniteEffect();
  testPiglinAngerAndLootRules();
  testPiglinEquipmentDrops();
  testZoglinRetainsNearbyTarget();
  testPiglinBarterAndNetherConversions();
  testWallShulkerAndDragonWings();
  testPillagerChargedProjectiles();
  testDelayedZombifiedPiglinAlert();
  testEndermanCleanWaterDamage();
  testEndermanCarriedBlockDeathLoot();
  testWardenTargetingAngerAndSonicBoom();
}

} // namespace
