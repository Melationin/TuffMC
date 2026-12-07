#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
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
    player->uuid = {1, 2, 3, 4};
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
    player->uuid = {10, 11, 12, 13};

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
  player->uuid = {21, 22, 23, 24};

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
  player->uuid = {31, 32, 33, 34};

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
  zp1->uuid = generateEntityUuid();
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
    hog->uuid = generateEntityUuid();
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

} // namespace

int main() {
  testSmallAndLargeFireballs();
  testBlazeBehavior();
  testGhastBehavior();
  testWitherSkeletonBehavior();
  testZombifiedPiglinBehavior();
  testStriderBehavior();
  testHoglinBehavior();
  std::cout << "nether_mobs_tests passed\n";
  return 0;
}
