#include "tuff/world/entity/entity.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/paletted_container.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/navigation/water_bound_path_navigation.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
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
    std::fprintf(stderr, "overworld_mobs_o2_tests failed at line %d: %s\n",
                 line, expr);
    std::abort();
  }
}

#define O2_CHECK(cond) require((cond), #cond, __LINE__)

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

void buildWaterPool(World &world, int minX, int maxX, int floorY, int topWaterY,
                    int minZ, int maxZ) {
  fillBox(world, Blocks::STONE.defaultState(), minX - 1, maxX + 1, floorY,
          topWaterY + 1, minZ - 1, maxZ + 1);
  fillBox(world, Blocks::WATER.defaultState(), minX, maxX, floorY + 1,
          topWaterY, minZ, maxZ);
}

void enableAndSyncLight(World &world) {
  world.enableLighting();
  O2_CHECK(world.lightService() != nullptr);
  O2_CHECK(world.lightService()->waitIdleForTesting());
  world.drainLightPublications();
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

void testFishSchoolingFlopSuffocationAndNbt() {
  // Part A: Underwater WaterBoundPathNavigation, swimming, and direct + goal schooling.
  {
    World world;
    world.setSeed(2001);
    buildWaterPool(world, -10, 10, 59, 66, -10, 10);

    auto codMob = createMob(world, "minecraft:cod");
    auto salmonMob = createMob(world, "minecraft:salmon");
    auto tropMob = createMob(world, "minecraft:tropical_fish");
    auto *cod = dynamic_cast<Cod *>(codMob.get());
    auto *salmon = dynamic_cast<Salmon *>(salmonMob.get());
    auto *trop = dynamic_cast<TropicalFish *>(tropMob.get());
    O2_CHECK(cod != nullptr && salmon != nullptr && trop != nullptr);
    O2_CHECK(dynamic_cast<WaterBoundPathNavigation *>(&cod->navigation()) !=
             nullptr);
    O2_CHECK(dynamic_cast<WaterBoundPathNavigation *>(&salmon->navigation()) !=
             nullptr);
    O2_CHECK(dynamic_cast<WaterBoundPathNavigation *>(&trop->navigation()) !=
             nullptr);

    const Vec3 startPos{0.5, 62.5, 0.5};
    cod->setPos(startPos);
    cod->setPersistenceRequired();
    world.addEntity(codMob);

    bool swam = false;
    for (int i = 0; i < 80; ++i) {
      world.tick();
      if (cod->isInWater() && cod->distanceToSqr(startPos) > 0.01) {
        swam = true;
        break;
      }
    }
    O2_CHECK(cod->isInWater());
    O2_CHECK(swam);

    // Direct AbstractSchoolingFish::startFollowing & pathToLeader API.
    auto leaderMob = createMob(world, "minecraft:cod");
    auto followerMob = createMob(world, "minecraft:cod");
    auto leader = std::dynamic_pointer_cast<Cod>(leaderMob);
    auto follower = std::dynamic_pointer_cast<Cod>(followerMob);
    O2_CHECK(leader != nullptr && follower != nullptr);
    leader->setPos({-3.5, 62.5, -3.5});
    leader->setPersistenceRequired();
    follower->setPos({3.5, 62.5, 3.5});
    follower->setPersistenceRequired();
    world.addEntity(leader);
    world.addEntity(follower);

    follower->startFollowing(leader);
    O2_CHECK(follower->isFollower());
    O2_CHECK(leader->hasFollowers());
    O2_CHECK(leader->schoolSize() == 2);
    O2_CHECK(follower->inRangeOfLeader());
    follower->pathToLeader(world);
    follower->stopFollowing();
    O2_CHECK(!follower->isFollower());
    O2_CHECK(leader->schoolSize() == 1);

    // Goal-driven FollowFlockLeaderGoal in water pool.
    World schoolWorld;
    schoolWorld.setSeed(2002);
    buildWaterPool(schoolWorld, -10, 10, 59, 66, -10, 10);
    std::vector<std::shared_ptr<Cod>> flock;
    for (int i = 0; i < 4; ++i) {
      auto f = std::dynamic_pointer_cast<Cod>(
          createMob(schoolWorld, "minecraft:cod"));
      O2_CHECK(f != nullptr);
      f->setPos({static_cast<double>(i) * 1.2 - 1.5, 62.5, 0.5});
      f->setPersistenceRequired();
      schoolWorld.addEntity(f);
      flock.push_back(std::move(f));
    }

    bool schooledViaGoal = false;
    for (int t = 0; t < 260; ++t) {
      schoolWorld.tick();
      for (const auto &f : flock) {
        if (f->isFollower() || f->hasFollowers()) {
          schooledViaGoal = true;
          break;
        }
      }
      if (schooledViaGoal)
        break;
    }
    O2_CHECK(schooledViaGoal);
  }

  // Part B: Out-of-water land flop & air-supply suffocation.
  {
    World world;
    world.setSeed(2003);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);

    auto codMob = createMob(world, "minecraft:cod");
    auto *cod = dynamic_cast<Cod *>(codMob.get());
    O2_CHECK(cod != nullptr);
    cod->setPos({0.5, 64.0, 0.5});
    cod->onGround = true;
    cod->setPersistenceRequired();
    world.addEntity(codMob);

    const float initialHp = cod->health();
    bool flopped = false;
    bool suffocated = false;
    for (int i = 0; i < 360; ++i) {
      world.tick();
      if (cod->deltaMovement.y > 0.15)
        flopped = true;
      if (cod->health() < initialHp) {
        suffocated = true;
        break;
      }
    }
    O2_CHECK(flopped);
    O2_CHECK(suffocated);
    O2_CHECK(cod->airSupply() <= 0);
  }

  // Part C: FromBucket / Salmon type / TropicalFish Variant NBT roundtrip.
  {
    World world;
    world.setSeed(2004);

    auto codMob = createMob(world, "minecraft:cod");
    auto *cod = dynamic_cast<Cod *>(codMob.get());
    O2_CHECK(cod != nullptr);
    cod->setFromBucket(true);
    O2_CHECK(cod->requiresCustomPersistence());
    O2_CHECK(!cod->removeWhenFarAway(10000.0));
    std::string err;
    nbt::Tag codTag = entity_codec::encodeEntityNbt(*cod, err);
    O2_CHECK(err.empty() && codTag.type() == 10);
    auto codDecoded = entity_codec::decodeEntityNbt(world, codTag);
    O2_CHECK(codDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *codRestored = dynamic_cast<Cod *>(codDecoded.entity.get());
    O2_CHECK(codRestored != nullptr && codRestored->fromBucket());

    auto smallSalmonMob = createMob(world, "minecraft:salmon");
    auto largeSalmonMob = createMob(world, "minecraft:salmon");
    auto *smallSalmon = dynamic_cast<Salmon *>(smallSalmonMob.get());
    auto *largeSalmon = dynamic_cast<Salmon *>(largeSalmonMob.get());
    O2_CHECK(smallSalmon != nullptr && largeSalmon != nullptr);
    smallSalmon->setVariantId(0);
    smallSalmon->refreshDimensions();
    largeSalmon->setVariantId(2);
    largeSalmon->refreshDimensions();
    O2_CHECK(largeSalmon->dimensions().width >
             smallSalmon->dimensions().width);

    nbt::Tag salTag = entity_codec::encodeEntityNbt(*largeSalmon, err);
    O2_CHECK(err.empty() && salTag.type() == 10);
    O2_CHECK(salTag.get("type") != nullptr &&
             salTag.get("type")->asStringView() == "large");
    auto salDecoded = entity_codec::decodeEntityNbt(world, salTag);
    O2_CHECK(salDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *salRestored = dynamic_cast<Salmon *>(salDecoded.entity.get());
    O2_CHECK(salRestored != nullptr && salRestored->variantId() == 2);

    auto tropMob = createMob(world, "minecraft:tropical_fish");
    auto *trop = dynamic_cast<TropicalFish *>(tropMob.get());
    O2_CHECK(trop != nullptr);
    constexpr int kTestVariant = 0x03050101;
    trop->setPackedVariant(kTestVariant);
    nbt::Tag tropTag = entity_codec::encodeEntityNbt(*trop, err);
    O2_CHECK(err.empty() && tropTag.type() == 10);
    auto tropDecoded = entity_codec::decodeEntityNbt(world, tropTag);
    O2_CHECK(tropDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *tropRestored = dynamic_cast<TropicalFish *>(tropDecoded.entity.get());
    O2_CHECK(tropRestored != nullptr &&
             tropRestored->getPackedVariant() == kTestVariant);
  }
}

void testPufferfishPuffScalePoisonAndNbt() {
  World world;
  world.setSeed(2010);
  buildWaterPool(world, -12, 12, 59, 66, -12, 12);

  auto puffMob = createMob(world, "minecraft:pufferfish");
  auto *puff = dynamic_cast<Pufferfish *>(puffMob.get());
  O2_CHECK(puff != nullptr);
  puff->setPos({0.5, 62.5, 0.5});
  puff->setPersistenceRequired();
  world.addEntity(puffMob);

  const float smallWidth = puff->dimensions().width;
  O2_CHECK(puff->getPuffState() == Pufferfish::kStateSmall);

  // Survival player nearby triggers PufferfishPuffGoal: 0 -> 1 -> 2 + contact Poison.
  auto player = spawnPlayer(world, {1.2, 62.5, 0.5});
  bool sawMid = false;
  bool sawFull = false;
  float midWidth = 0.0f;
  for (int i = 0; i < 65; ++i) {
    world.tick();
    // Keep player close if pufferfish swims slightly.
    player->setPos(puff->position + Vec3{0.4, 0.0, 0.0});
    if (puff->getPuffState() == Pufferfish::kStateMid) {
      sawMid = true;
      midWidth = puff->dimensions().width;
    }
    if (puff->getPuffState() == Pufferfish::kStateFull) {
      sawFull = true;
      break;
    }
  }
  O2_CHECK(sawMid);
  O2_CHECK(sawFull);
  O2_CHECK(midWidth > smallWidth);
  O2_CHECK(puff->dimensions().width > midWidth);
  O2_CHECK(player->health() < player->maxHealth());
  O2_CHECK(player->hasEffect(MobEffectId::Poison));

  // Move player away (into creative / far away) -> deflates 2 -> 1 -> 0.
  player->creative = true;
  player->setPos({40.0, 62.5, 40.0});
  bool deflatedToMid = false;
  bool deflatedToSmall = false;
  for (int i = 0; i < 140; ++i) {
    world.tick();
    if (puff->getPuffState() == Pufferfish::kStateMid)
      deflatedToMid = true;
    if (puff->getPuffState() == Pufferfish::kStateSmall) {
      deflatedToSmall = true;
      break;
    }
  }
  O2_CHECK(deflatedToMid);
  O2_CHECK(deflatedToSmall);

  // PuffState NBT roundtrip.
  puff->setPuffState(Pufferfish::kStateFull);
  std::string err;
  nbt::Tag tag = entity_codec::encodeEntityNbt(*puff, err);
  O2_CHECK(err.empty() && tag.type() == 10);
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  O2_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
  auto *restored = dynamic_cast<Pufferfish *>(decoded.entity.get());
  O2_CHECK(restored != nullptr &&
           restored->getPuffState() == Pufferfish::kStateFull);
  O2_CHECK(restored->dimensions().width > smallWidth);
}

void testSquidAndGlowSquid() {
  World world;
  world.setSeed(2020);
  buildWaterPool(world, -14, 14, 59, 67, -14, 14);

  auto squidMob = createMob(world, "minecraft:squid");
  auto glowMob = createMob(world, "minecraft:glow_squid");
  auto *squid = dynamic_cast<Squid *>(squidMob.get());
  auto *glow = dynamic_cast<GlowSquid *>(glowMob.get());
  O2_CHECK(squid != nullptr && glow != nullptr);

  squid->setPos({0.5, 63.0, 0.5});
  squid->setPersistenceRequired();
  glow->setPos({-4.5, 63.0, -4.5});
  glow->setPersistenceRequired();
  world.addEntity(squidMob);
  world.addEntity(glowMob);

  // SquidRandomMovementGoal sets movementVector & moves squid in water.
  const Vec3 startSquidPos = squid->position;
  bool setMoveVec = false;
  for (int i = 0; i < 40; ++i) {
    world.tick();
    if (squid->hasMovementVector())
      setMoveVec = true;
  }
  O2_CHECK(setMoveVec);
  O2_CHECK(squid->distanceToSqr(startSquidPos) > 1.0e-4);

  // SquidFleeGoal: hurt squid by nearby player -> movementVector points away.
  auto attacker = spawnPlayer(world, squid->position + Vec3{3.0, 0.0, 0.0});
  O2_CHECK(squid->hurtServer(
      world,
      DamageSource::fromKind(DamageKind::PlayerAttack, attacker.get(),
                             attacker.get()),
      1.0f));
  for (int i = 0; i < 4; ++i) {
    world.tick();
  }
  const Vec3 away = squid->position - attacker->position;
  const Vec3 mv = squid->movementVector();
  O2_CHECK(away.x * mv.x + away.y * mv.y + away.z * mv.z > 0.0);

  // GlowSquid sets darkTicksRemaining = 100 on hurt and counts down + NBT roundtrip.
  O2_CHECK(glow->getDarkTicksRemaining() == 0);
  O2_CHECK(glow->hurtServer(
      world,
      DamageSource::fromKind(DamageKind::PlayerAttack, attacker.get(),
                             attacker.get()),
      1.0f));
  O2_CHECK(glow->getDarkTicksRemaining() == 100);
  for (int i = 0; i < 10; ++i) {
    world.tick();
  }
  O2_CHECK(glow->getDarkTicksRemaining() == 90);

  std::string err;
  nbt::Tag glowTag = entity_codec::encodeEntityNbt(*glow, err);
  O2_CHECK(err.empty() && glowTag.isCompound());
  auto decoded = entity_codec::decodeEntityNbt(world, glowTag);
  O2_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
  auto *glowRestored = dynamic_cast<GlowSquid *>(decoded.entity.get());
  O2_CHECK(glowRestored != nullptr &&
           glowRestored->getDarkTicksRemaining() == 90);
}

void testGuardianBeamThornsAndNavigation() {
  static_assert(std::is_base_of_v<Monster, Guardian>);
  static_assert(!std::is_base_of_v<WaterAnimal, Guardian>);
  static_assert(std::is_base_of_v<Guardian, ElderGuardian>);
  for (auto type : {"minecraft:guardian", "minecraft:elder_guardian"}) {
    World world;
    fillFloor(world, Blocks::STONE.defaultState(), -8, 12, 63, -8, 8);
    auto mob = createMob(world, type);
    auto *g = dynamic_cast<Guardian *>(mob.get());
    O2_CHECK(g && g->canBreatheUnderwater() && g->isPushedByFluid());
    O2_CHECK(dynamic_cast<WaterBoundPathNavigation *>(&g->navigation()));
    g->setPos({0.5, 64.0, 0.5});
    g->setPersistenceRequired();
    g->setNoAi(true);
    world.addEntity(mob);
    const auto hp = g->health();
    for (int i = 0; i < 400; ++i)
      world.tick();
    O2_CHECK(g->health() == hp && g->airSupply() == 300);

    // Source at x=-2, a level-2 stream at the guardian's feet.
    for (int x = -2; x <= 5; ++x)
      for (int z = -3; z <= 3; ++z)
        world.rawSetBlock({x, 64, z}, Blocks::WATER.defaultState().with(
                                          "level", std::to_string(x + 2)));
    g->setPos({0.5, 64.0, 0.5});
    g->setNoAi(false);
    g->setDeltaMovement({});
    g->attributes().setBaseValue(AttributeId::MovementSpeed, 0.0);
    O2_CHECK(g->checkSpawnObstruction(world));
    for (int i = 0; i < 10; ++i)
      world.tick();
    O2_CHECK(g->isInWater() && g->position.x > 0.9);
    O2_CHECK(g->health() == hp && g->airSupply() == 300);
  }

  // Reproduce the Java flow fixture without equating zero speed with idle.
  {
    World world;
    world.rules.randomTickSpeed = 0;
    world.setDayTime(18000);
    fillFloor(world, Blocks::STONE.defaultState(), 0, 74, 63, 0, 39);
    fillBox(world, Blocks::STONE.defaultState(), 5, 18, 64, 66, 17, 23);
    fillBox(world, Blocks::AIR.defaultState(), 6, 17, 64, 66, 18, 22);
    fillBox(world, Blocks::WATER.defaultState(), 6, 6, 64, 64, 18, 22);
    for (int i = 0; i < 61; ++i)
      world.tick();
    enableAndSyncLight(world);
    auto g = std::dynamic_pointer_cast<Guardian>(
        createMob(world, "minecraft:guardian"));
    g->setPos({8.5, 64, 20.5});
    g->setPersistenceRequired();
    g->attributes().setBaseValue(AttributeId::MovementSpeed, 0);
    world.addEntityWithId(g, 1);
    g->ensureAiInitialized();
    g->goalSelector().clear(world);
    O2_CHECK(std::abs(g->getWalkTargetValue(world, {15, 64, 21}) -
                      0.41666666f) < 1.e-7f);
    O2_CHECK(g->getWalkTargetValue(world, {10, 60, 25}) == 0.5f);
    RandomStrollGoal stroll(*g, 1.0);
    Random untouched = world.random;
    stroll.trigger();
    (void)stroll.canUse(world);
    O2_CHECK(world.random.nextInt() == untouched.nextInt());
    for (int gt = 1; gt <= 32; ++gt) {
      if (gt == 27)
        O2_CHECK(g->navigation().moveTo(world, 10.5, 60, 25.5, 1.0));
      world.tick();
    }
    O2_CHECK(std::abs(g->position.x - 12.233418342573797) < 1.e-9);
    O2_CHECK(std::abs(g->position.z - 20.675985975955584) < 1.e-9);
  }

  // Part A: WaterBoundPathNavigation + Thorns when !isMoving() vs moving/magic.
  {
    World world;
    world.setSeed(2030);
    buildWaterPool(world, -12, 12, 59, 66, -12, 12);

    auto gMob = createMob(world, "minecraft:guardian");
    auto *guardian = dynamic_cast<Guardian *>(gMob.get());
    O2_CHECK(guardian != nullptr);
    O2_CHECK(
        dynamic_cast<WaterBoundPathNavigation *>(&guardian->navigation()) !=
        nullptr);
    guardian->setPos({0.5, 62.5, 0.5});
    guardian->setNoAi(true);
    guardian->setPersistenceRequired();
    world.addEntity(gMob);

    auto player = spawnPlayer(world, {3.5, 62.5, 0.5});
    const float hp0 = player->health();
    guardian->setMoving(false);
    O2_CHECK(guardian->hurtServer(
        world,
        DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                               player.get()),
        1.0f));
    O2_CHECK(std::abs((hp0 - player->health()) - 2.0f) < 1.0e-3f);

    // Clear hurt invulnerability and verify no thorns when moving or on magic.
    guardian->invulnerableTime = 0;
    player->invulnerableTime = 0;
    const float hp1 = player->health();
    guardian->setMoving(true);
    O2_CHECK(guardian->hurtServer(
        world,
        DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                               player.get()),
        1.0f));
    O2_CHECK(player->health() == hp1);

    guardian->invulnerableTime = 0;
    guardian->setMoving(false);
    O2_CHECK(guardian->hurtServer(
        world,
        DamageSource::fromKind(DamageKind::Magic, player.get(), player.get()),
        1.0f));
    O2_CHECK(player->health() == hp1);
  }

  // Part B: GuardianAttackGoal 80-tick beam charge deals magic + difficulty-scaled damage.
  for (Difficulty diff : {Difficulty::Normal, Difficulty::Hard}) {
    World world;
    world.setSeed(2031);
    world.setDifficulty(diff);
    buildWaterPool(world, -12, 12, 59, 66, -12, 12);

    auto gMob = createMob(world, "minecraft:guardian");
    auto *guardian = dynamic_cast<Guardian *>(gMob.get());
    O2_CHECK(guardian != nullptr);
    guardian->setPos({0.5, 62.5, 0.5});
    guardian->setPersistenceRequired();
    world.addEntity(gMob);

    auto player = spawnPlayer(world, {6.5, 62.5, 0.5});
    bool sawActiveBeam = false;
    bool tookBeamDamage = false;
    for (int t = 0; t < 150; ++t) {
      // Keep guardian and player at fixed ~6 block separation inside water.
      guardian->setPos({0.5, 62.5, 0.5});
      player->setPos({6.5, 62.5, 0.5});
      world.tick();
      if (guardian->hasActiveAttackTarget()) {
        sawActiveBeam = true;
      }
      if (player->health() < player->maxHealth()) {
        tookBeamDamage = true;
        break;
      }
    }
    O2_CHECK(sawActiveBeam);
    O2_CHECK(tookBeamDamage);
    // The second hit only deals the excess over the first hit during
    // invulnerability. Player difficulty scaling must happen exactly once.
    const float dealt = player->maxHealth() - player->health();
    O2_CHECK(std::abs(dealt - (diff == Difficulty::Hard ? 9.0f : 6.0f)) < 1e-5f);
  }
}

void testBatRoostingWakeSteeringAndNbt() {
  // Part A: Roosting, wake on player within 4 blocks, flight steering.
  {
    World world;
    world.setSeed(2040);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 68, -12, 12);

    auto batMob = createMob(world, "minecraft:bat");
    auto *bat = dynamic_cast<Bat *>(batMob.get());
    O2_CHECK(bat != nullptr);
    O2_CHECK(bat->isResting());
    bat->setPos({0.5, 67.0, 0.5});
    bat->setPersistenceRequired();
    world.addEntity(batMob);

    for (int i = 0; i < 10; ++i) {
      world.tick();
    }
    O2_CHECK(bat->isResting());

    // Survival player within 4 blocks wakes bat and triggers flight steering.
    auto player = spawnPlayer(world, {2.5, 66.0, 0.5});
    bool woke = false;
    bool steered = false;
    const Vec3 beforePos = bat->position;
    for (int i = 0; i < 30; ++i) {
      world.tick();
      if (!bat->isResting())
        woke = true;
      if (bat->distanceToSqr(beforePos) > 0.01 &&
          bat->deltaMovement.lengthSqr() > 1.0e-5) {
        steered = true;
      }
      if (woke && steered)
        break;
    }
    O2_CHECK(woke);
    O2_CHECK(steered);
  }

  // Part B: Wakes when ceiling block is broken, and wakes when hurt.
  {
    World world;
    world.setSeed(2041);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 68, -12, 12);

    auto batBreakMob = createMob(world, "minecraft:bat");
    auto *batBreak = dynamic_cast<Bat *>(batBreakMob.get());
    O2_CHECK(batBreak != nullptr);
    batBreak->setPos({0.5, 67.0, 0.5});
    batBreak->setPersistenceRequired();
    world.addEntity(batBreakMob);

    auto batHurtMob = createMob(world, "minecraft:bat");
    auto *batHurt = dynamic_cast<Bat *>(batHurtMob.get());
    O2_CHECK(batHurt != nullptr);
    batHurt->setPos({6.5, 67.0, 0.5});
    batHurt->setPersistenceRequired();
    world.addEntity(batHurtMob);

    world.tick();
    O2_CHECK(batBreak->isResting());
    O2_CHECK(batHurt->isResting());

    // Break ceiling directly above batBreak (pos.y = 67 -> above = 68).
    world.removeBlock(Pos{0, 68, 0}, false);
    world.tick();
    O2_CHECK(!batBreak->isResting());

    // Hurt batHurt -> wakes immediately.
    O2_CHECK(batHurt->hurtServer(
        world, DamageSource::fromKind(DamageKind::Generic), 1.0f));
    O2_CHECK(!batHurt->isResting());

    // BatFlags NBT roundtrip.
    std::string err;
    batHurt->setResting(false);
    nbt::Tag awakeTag = entity_codec::encodeEntityNbt(*batHurt, err);
    O2_CHECK(err.empty());
    auto awakeDecoded = entity_codec::decodeEntityNbt(world, awakeTag);
    O2_CHECK(awakeDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *awakeRestored = dynamic_cast<Bat *>(awakeDecoded.entity.get());
    O2_CHECK(awakeRestored != nullptr && !awakeRestored->isResting());

    batHurt->setResting(true);
    nbt::Tag restTag = entity_codec::encodeEntityNbt(*batHurt, err);
    O2_CHECK(err.empty());
    auto restDecoded = entity_codec::decodeEntityNbt(world, restTag);
    O2_CHECK(restDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *restRestored = dynamic_cast<Bat *>(restDecoded.entity.get());
    O2_CHECK(restRestored != nullptr && restRestored->isResting());
  }
}

void testPhantomPhasesSunburnAndNbt() {
  // Part A: Circle -> Swoop attack phase targeting player + size attribute/dimension scaling.
  {
    World world;
    world.setSeed(2050);
    world.setSkyDarken(15);
    fillFloor(world, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);

    auto player = spawnPlayer(world, {0.5, 64.0, 0.5});
    auto phantomMob = createMob(world, "minecraft:phantom");
    auto *phantom = dynamic_cast<Phantom *>(phantomMob.get());
    O2_CHECK(phantom != nullptr);
    phantom->setPos({0.5, 76.0, 0.5});
    phantom->setPersistenceRequired();
    phantom->finalizeSpawn(world, EntitySpawnReason::Natural);
    const float size0Width = phantom->dimensions().width;
    phantom->setPhantomSize(3);
    O2_CHECK(phantom->dimensions().width > size0Width);
    O2_CHECK(phantom->attributeValue(AttributeId::AttackDamage) == 9.0);
    world.addEntity(phantomMob);

    bool sawTarget = false;
    bool sawSwoop = false;
    bool hitPlayer = false;
    for (int t = 0; t < 240; ++t) {
      world.tick();
      if (phantom->getTarget() == player)
        sawTarget = true;
      if (phantom->attackPhase() == Phantom::AttackPhase::Swoop)
        sawSwoop = true;
      if (player->health() < player->maxHealth()) {
        hitPlayer = true;
        break;
      }
    }
    O2_CHECK(sawTarget);
    O2_CHECK(sawSwoop);
    O2_CHECK(hitPlayer);
  }

  // Part B: Sunlight burn (isSunBurnTick) + anchor_pos / size NBT roundtrip.
  {
    World world;
    world.setSeed(2051);
    world.setSkyDarken(0);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);
    enableAndSyncLight(world);

    auto phantomMob = createMob(world, "minecraft:phantom");
    auto *phantom = dynamic_cast<Phantom *>(phantomMob.get());
    O2_CHECK(phantom != nullptr);
    phantom->setPos({0.5, 70.0, 0.5});
    phantom->setPersistenceRequired();
    world.addEntity(phantomMob);

    bool ignited = false;
    for (int t = 0; t < 200; ++t) {
      world.tick();
      if (phantom->remainingFireTicks > 0) {
        ignited = true;
        break;
      }
    }
    O2_CHECK(ignited);

    phantom->setAnchorPoint(Pos{14, 88, -9});
    phantom->setPhantomSize(5);
    std::string err;
    nbt::Tag tag = entity_codec::encodeEntityNbt(*phantom, err);
    O2_CHECK(err.empty() && tag.type() == 10);
    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    O2_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *restored = dynamic_cast<Phantom *>(decoded.entity.get());
    O2_CHECK(restored != nullptr);
    O2_CHECK(restored->anchorPoint() == (Pos{14, 88, -9}));
    O2_CHECK(restored->getPhantomSize() == 5);
    O2_CHECK(restored->attributeValue(AttributeId::AttackDamage) == 11.0);
  }
}

void testWitchAndThrownPotion() {
  // Part A: Witch 85% magic damage reduction & self-damage immunity.
  {
    World world;
    world.setSeed(2060);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);

    auto witchMob = createMob(world, "minecraft:witch");
    auto *witch = dynamic_cast<Witch *>(witchMob.get());
    O2_CHECK(witch != nullptr);
    witch->setPos({0.5, 64.0, 0.5});
    witch->onGround = true;
    witch->setPersistenceRequired();
    world.addEntity(witchMob);

    const float hp0 = witch->health();
    O2_CHECK(witch->hurtServer(
        world, DamageSource::fromKind(DamageKind::Magic), 10.0f));
    O2_CHECK(std::abs((hp0 - witch->health()) - 1.5f) < 1.0e-3f);

    witch->invulnerableTime = 0;
    const float hp1 = witch->health();
    witch->hurtServer(
        world, DamageSource::fromKind(DamageKind::Magic, witch, witch), 10.0f);
    O2_CHECK(witch->health() == hp1);
  }

  // Part B: Self-drinking (FireResistance & Healing) with usingTime & speed modifier.
  {
    World world;
    world.setSeed(2061);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);

    auto witchMob = createMob(world, "minecraft:witch");
    auto *witch = dynamic_cast<Witch *>(witchMob.get());
    O2_CHECK(witch != nullptr);
    witch->setPos({0.5, 64.0, 0.5});
    witch->onGround = true;
    witch->setPersistenceRequired();
    witch->igniteForSeconds(10.0f);
    world.addEntity(witchMob);

    bool startedDrinking = false;
    bool hadSpeedPenalty = false;
    bool finishedDrinking = false;
    for (int t = 0; t < 120; ++t) {
      world.tick();
      if (witch->isUsingItem()) {
        startedDrinking = true;
        const auto *speedAttr =
            witch->attributes().getInstance(AttributeId::MovementSpeed);
        if (speedAttr &&
            speedAttr->hasModifier(Witch::kSpeedModifierDrinkingId)) {
          hadSpeedPenalty = true;
        }
      } else if (startedDrinking &&
                 witch->hasEffect(MobEffectId::FireResistance)) {
        // Fire damage may cause an earlier healing drink.
        finishedDrinking = true;
        break;
      }
    }
    O2_CHECK(startedDrinking);
    O2_CHECK(hadSpeedPenalty);
    O2_CHECK(finishedDrinking);
    O2_CHECK(witch->hasEffect(MobEffectId::FireResistance));
    const auto *speedAttr =
        witch->attributes().getInstance(AttributeId::MovementSpeed);
    O2_CHECK(speedAttr == nullptr ||
             !speedAttr->hasModifier(Witch::kSpeedModifierDrinkingId));

    // Also verify Healing self-drink when injured.
    witch->clearFire();
    witch->setHealth(10.0f);
    bool drankHealing = false;
    for (int t = 0; t < 240; ++t) {
      world.tick();
      if (witch->health() > 10.0f && !witch->isUsingItem()) {
        drankHealing = true;
        break;
      }
    }
    O2_CHECK(drankHealing);

    // Also verify WaterBreathing self-drink when eye is in water.
    World waterWitchWorld;
    waterWitchWorld.setSeed(2064);
    buildWaterPool(waterWitchWorld, -6, 6, 59, 66, -6, 6);
    auto waterWitchMob = createMob(waterWitchWorld, "minecraft:witch");
    auto *waterWitch = dynamic_cast<Witch *>(waterWitchMob.get());
    O2_CHECK(waterWitch != nullptr);
    waterWitch->setPos({0.5, 62.0, 0.5});
    waterWitch->setPersistenceRequired();
    waterWitchWorld.addEntity(waterWitchMob);
    bool drankWaterBreathing = false;
    for (int t = 0; t < 160; ++t) {
      waterWitch->setPos({0.5, 62.0, 0.5});
      waterWitchWorld.tick();
      if (waterWitch->hasEffect(MobEffectId::WaterBreathing)) {
        drankWaterBreathing = true;
        break;
      }
    }
    O2_CHECK(drankWaterBreathing);
  }

  // Part C: Witch throws real ThrownPotion (Slowness / Poison / Harming) with AOE falloff.
  {
    World world;
    world.setSeed(2062);
    fillFloor(world, Blocks::STONE.defaultState(), -20, 20, 63, -20, 20);

    // 1) Slowness at >= 8 blocks.
    auto witchMob = createMob(world, "minecraft:witch");
    auto *witch = dynamic_cast<Witch *>(witchMob.get());
    O2_CHECK(witch != nullptr);
    witch->setPos({0.5, 64.0, 0.5});
    witch->onGround = true;
    witch->setPersistenceRequired();
    world.addEntity(witchMob);

    auto target = spawnPlayer(world, {9.0, 64.0, 0.5});
    bool sawPotion = false;
    for (int t = 0; t < 180 && !target->hasEffect(MobEffectId::Slowness); ++t) {
      // Keep witch at 8.5m distance so Slowness branch triggers when goal fires.
      witch->setPos({0.5, 64.0, 0.5});
      target->setPos({9.0, 64.0, 0.5});
      world.tick();
      for (const auto &e : world.entities) {
        if (dynamic_cast<ThrownPotion *>(e.get()) != nullptr) {
          sawPotion = true;
        }
      }
    }
    O2_CHECK(sawPotion);
    O2_CHECK(target->hasEffect(MobEffectId::Slowness));

    // 2) Poison at < 8 blocks (6.5m) when health >= 8, then Harming once poisoned.
    bool sawHarmingHit = false;
    const float hpBeforePoisonAndHarm = target->health();
    for (int t = 0; t < 240; ++t) {
      witch->setPos({0.5, 64.0, 0.5});
      target->setPos({7.0, 64.0, 0.5});
      world.tick();
      if (target->hasEffect(MobEffectId::Poison) &&
          target->health() < hpBeforePoisonAndHarm - 3.0f) {
        sawHarmingHit = true;
        break;
      }
    }
    O2_CHECK(target->hasEffect(MobEffectId::Poison));
    O2_CHECK(sawHarmingHit);
  }

  // Part D: ThrownPotion AOE falloff + water potion + splash_potion NBT roundtrip.
  {
    World world;
    world.setSeed(2063);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);

    auto directMob = createMob(world, "minecraft:pig");
    auto nearMob = createMob(world, "minecraft:pig");
    auto farMob = createMob(world, "minecraft:pig");
    O2_CHECK(directMob && nearMob && farMob);
    directMob->setPos({0.5, 64.0, 0.5});
    nearMob->setPos({2.5, 64.0, 0.5}); // 2.0 blocks away -> scale = 0.5
    farMob->setPos({6.0, 64.0, 0.5});  // 5.5 blocks away -> outside 4.0 radius
    for (auto &m : {directMob, nearMob, farMob}) {
      m->onGround = true;
      m->setNoAi(true);
      m->setPersistenceRequired();
      world.addEntity(m);
    }

    auto potion = std::make_shared<ThrownPotion>();
    potion->setPos({0.5, 65.5, 0.5});
    potion->setDeltaMovement(0.0, -1.0, 0.0);
    potion->addEffect(MobEffectInstance{MobEffectId::Slowness, 200, 0});
    world.addEntity(potion);

    for (int t = 0; t < 10 && !potion->isRemoved(); ++t) {
      world.tick();
    }
    O2_CHECK(potion->isRemoved());
    const auto *directEff = directMob->getEffect(MobEffectId::Slowness);
    const auto *nearEff = nearMob->getEffect(MobEffectId::Slowness);
    const auto *farEff = farMob->getEffect(MobEffectId::Slowness);
    O2_CHECK(directEff != nullptr && directEff->duration >= 190);
    O2_CHECK(nearEff != nullptr && nearEff->duration > 20 &&
             nearEff->duration < directEff->duration);
    O2_CHECK(farEff == nullptr);

    // Water splash potion extinguishes fire & damages Enderman.
    auto enderman = createMob(world, "minecraft:enderman");
    O2_CHECK(enderman != nullptr);
    enderman->setPos({-4.5, 64.0, 0.5});
    enderman->onGround = true;
    enderman->setNoAi(true);
    enderman->setPersistenceRequired();
    enderman->igniteForSeconds(10.0f);
    world.addEntity(enderman);

    const float emHp0 = enderman->health();
    ItemComponentData waterComp;
    waterComp.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:water";
    auto waterPotion = std::make_shared<ThrownPotion>(withItemComponents(
        itemStack("minecraft:splash_potion", 1), waterComp));
    waterPotion->setPos({-4.5, 64.5, 0.5});
    waterPotion->setDeltaMovement(0.0, -0.8, 0.0);
    world.addEntity(waterPotion);
    for (int t = 0; t < 5 && !waterPotion->isRemoved(); ++t) {
      world.tick();
    }
    O2_CHECK(waterPotion->isRemoved());
    O2_CHECK(enderman->health() < emHp0);
    O2_CHECK(enderman->remainingFireTicks <= 0);
    world.tick();
    O2_CHECK(!enderman->isOnFire());

    // minecraft:splash_potion codec registration & NBT save/load roundtrip.
    O2_CHECK(canCreateEntityById("minecraft:splash_potion"));
    auto savePotion = std::make_shared<ThrownPotion>(withItemComponents(
        itemStack("minecraft:splash_potion", 1), waterComp));
    savePotion->setPos({1.5, 70.0, 2.5});
    std::string err;
    nbt::Tag tag = entity_codec::encodeEntityNbt(*savePotion, err);
    O2_CHECK(err.empty() && tag.type() == 10);
    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    O2_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *restored = dynamic_cast<ThrownPotion *>(decoded.entity.get());
    O2_CHECK(restored != nullptr);
    O2_CHECK(restored->isWater());
    O2_CHECK(restored->item.components != nullptr &&
             restored->item.components->get<ComponentId::PotionContents>() &&
             restored->item.components->get<ComponentId::PotionContents>()->potionId == "minecraft:water");
  }
}

} // namespace

namespace {
void testAuditRegressions();
}

int main() {
  testFishSchoolingFlopSuffocationAndNbt();
  testPufferfishPuffScalePoisonAndNbt();
  testSquidAndGlowSquid();
  testGuardianBeamThornsAndNavigation();
  testBatRoostingWakeSteeringAndNbt();
  testPhantomPhasesSunburnAndNbt();
  testWitchAndThrownPotion();
  testAuditRegressions();
  std::cout << "All overworld_mobs_o2_tests passed!\n";
  return 0;
}

namespace {

void testAgeLockAndAngerDeadline() {
  World world;
  ServerPlayer player(world);
  Pig pig;
  pig.setBaby(true);
  pig.setNoAi(true);
  const auto hand = EquipmentSlot::MainHand;
  player.setItemSlot(hand, ItemStack(Items::GOLDEN_DANDELION, 2));
  O2_CHECK(pig.interact(world, player));
  O2_CHECK(pig.isAgeLocked() && pig.isPersistenceRequired());
  O2_CHECK(!pig.interact(world, player));
  const int lockedAge = pig.getAge();
  for (int tick = 0; tick < 40; ++tick)
    pig.aiStep(world);
  O2_CHECK(pig.getAge() == lockedAge);
  auto saved = nbt::Tag::makeCompound();
  pig.addAdditionalSaveData(saved);
  O2_CHECK(saved.get("ForcedAge") && saved.get("AgeLocked")->asNumber() == 1);
  Pig restored;
  restored.readAdditionalSaveData(saved);
  O2_CHECK(restored.isAgeLocked() && restored.getAge() == lockedAge);
  O2_CHECK(pig.interact(world, player) && !pig.isAgeLocked());

  world.setGameTime(4'000'000'000LL);
  NeutralMobState anger;
  anger.setRemainingTime(&world, 60);
  saved = nbt::Tag::makeCompound();
  anger.addPersistentAngerSaveData(saved);
  O2_CHECK(saved.get("anger_end_time")->asNumber() == 4'000'000'060LL);
  world.setGameTime(4'000'000'061LL);
  NeutralMobState reloaded;
  reloaded.readPersistentAngerSaveData(&world, saved);
  O2_CHECK(!reloaded.isAngry(world));
}

void testVillagerSensorMemoriesAndTradeCost() {
  World world;
  fillFloor(world, Blocks::FARMLAND.defaultState(), 0, 1, 63, 0, 0);
  Villager villager;
  villager.setPos({0.5, 64.0, 0.5});
  villager.setProfession(VillagerProfessionId::Farmer);
  Brain brain;
  auto secondary = std::make_unique<SecondaryPoiSensor>();
  auto *sensor = secondary.get();
  brain.addSensor(std::move(secondary));
  sensor->doTick(world, villager);
  const auto sites = brain.getMemoryAs<std::vector<BrainGlobalPos>>(
      MemoryModuleType::SecondaryJobSite);
  O2_CHECK(sites && sites->size() == 2 &&
           sites->front().dimension == world.dimensionId());
  villager.setProfession(VillagerProfessionId::Librarian);
  sensor->doTick(world, villager);
  O2_CHECK(!brain.hasMemoryValue(MemoryModuleType::SecondaryJobSite));

  auto golem = std::make_shared<IronGolem>();
  brain.registerMemory(MemoryModuleType::GolemDetectedRecently);
  brain.registerMemory(MemoryModuleType::NearestLivingEntities);
  world.addEntity(golem);
  GolemSensor::checkForNearbyGolem(brain);
  O2_CHECK(!brain.hasMemoryValue(MemoryModuleType::GolemDetectedRecently));
  brain.setMemory(MemoryModuleType::NearestLivingEntities,
                  std::vector<std::weak_ptr<Entity>>{golem});
  GolemSensor::checkForNearbyGolem(brain);
  O2_CHECK(brain.hasMemoryValue(MemoryModuleType::GolemDetectedRecently));

  const Pos home{2, 64, 0};
  const PoiPos poi{home.x, home.y, home.z};
  O2_CHECK(world.pois().add(poi, PoiTypeId::Home));
  O2_CHECK(world.pois().acquireTicket(poi));
  villager.brain().registerMemory(MemoryModuleType::Home);
  villager.brain().setMemory(MemoryModuleType::Home,
                             BrainGlobalPos{"minecraft:the_nether", home});
  villager.releasePoi(world, MemoryModuleType::Home);
  O2_CHECK(!world.pois().acquireTicket(poi));
  villager.brain().setMemory(MemoryModuleType::Home,
                             BrainGlobalPos{world.dimensionId(), home});
  villager.releasePoi(world, MemoryModuleType::Home);
  O2_CHECK(world.pois().acquireTicket(poi));

  Allay allay;
  allay.setPos({0.5, 64.0, 0.5});
  const Pos firstNote{0, 64, 1};
  const Pos secondNote{0, 64, 2};
  world.setBlock(firstNote, Blocks::NOTE_BLOCK.defaultState(), 18);
  world.setBlock(secondNote, Blocks::NOTE_BLOCK.defaultState(), 18);
  allay.hearNoteblock(world, firstNote);
  world.setBlock(firstNote, Blocks::AIR.defaultState(), 18);
  allay.hearNoteblock(world, secondNote);
  O2_CHECK(allay.brain().getMemoryAs<Pos>(MemoryModuleType::LikedNoteblockPosition) ==
           secondNote);

  ItemComponentData water;
  water.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:water";
  const ItemStack cost =
      withItemComponents(itemStack("minecraft:potion"), water);
  water.setCustomName("Named bottle");
  O2_CHECK(itemMatchesCost(
      cost, withItemComponents(itemStack("minecraft:potion"), water)));
  water.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:awkward";
  O2_CHECK(!itemMatchesCost(
      cost, withItemComponents(itemStack("minecraft:potion"), water)));
}

void testFoodArmorAndAquaticBuckets() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  ServerPlayer player(world);
  player.creative = false;
  const auto hand = EquipmentSlot::MainHand;

  Horse horse;
  horse.setTamed(true);
  horse.setHealth(horse.maxHealth());
  player.setItemSlot(hand, ItemStack(Items::WHEAT, 1));
  O2_CHECK(!horse.interact(world, player));
  O2_CHECK(player.getItemBySlot(hand).is(Items::WHEAT));
  player.setItemSlot(hand, ItemStack(Items::GOLDEN_CARROT, 1));
  O2_CHECK(horse.interact(world, player) && horse.isInLove());

  Mooshroom cow;
  cow.setVariant(Mooshroom::Variant::Brown);
  player.setItemSlot(hand, ItemStack(Items::POPPY, 1));
  O2_CHECK(cow.interact(world, player));
  auto saved = nbt::Tag::makeCompound();
  cow.addAdditionalSaveData(saved);
  Mooshroom restored;
  restored.readAdditionalSaveData(saved);
  player.setItemSlot(hand, ItemStack(Items::BOWL, 1));
  O2_CHECK(restored.interact(world, player));
  const auto &stew = player.getItemBySlot(hand);
  O2_CHECK(stew.is(Items::SUSPICIOUS_STEW) && stew.components &&
           stew.components->hasExtra(
               "minecraft:suspicious_stew_effects"));
  player.setItemSlot(hand, ItemStack(Items::BOWL, 1));
  O2_CHECK(restored.interact(world, player));
  O2_CHECK(player.getItemBySlot(hand).is(Items::MUSHROOM_STEW));

  Wolf wolf;
  wolf.tame(player);
  player.setItemSlot(hand, ItemStack(Items::WOLF_ARMOR, 1));
  O2_CHECK(wolf.interact(world, player));
  const float health = wolf.health();
  O2_CHECK(wolf.hurtServer(world, DamageSource::fromKind(DamageKind::MobAttack),
                           5.0f));
  O2_CHECK(wolf.health() == health);
  O2_CHECK(wolf.getItemBySlot(EquipmentSlot::Body).damageValue() == 5);

  Salmon salmon;
  salmon.setVariantId(2);
  salmon.setHealth(1.0f);
  salmon.setCustomName("Big fish");
  player.setItemSlot(hand, ItemStack(Items::WATER_BUCKET, 1));
  O2_CHECK(salmon.interact(world, player) && salmon.isRemoved());
  ItemStack bucket = player.getItemBySlot(hand);
  O2_CHECK(
      bucket.is(Items::SALMON_BUCKET) && bucket.components &&
      bucket.components->hasExtra("minecraft:salmon/size"));
  ItemUseParams params;
  params.eyePos = {0.5, 66.0, 0.5};
  params.pitch = 90.0f;
  O2_CHECK(Items::SALMON_BUCKET.use(world, bucket, params).consumesAction());
  const auto *released = dynamic_cast<Salmon *>(world.entities.back().get());
  O2_CHECK(released && released->variantId() == 2 &&
           released->health() == 1.0f);
  O2_CHECK(released->customName() == std::optional<std::string>{"Big fish"});

  Axolotl axolotl;
  player.setItemSlot(hand, ItemStack(Items::TROPICAL_FISH_BUCKET, 1));
  O2_CHECK(axolotl.interact(world, player) && axolotl.isInLove());
  O2_CHECK(player.getItemBySlot(hand).is(Items::WATER_BUCKET));
}

void testEggBreedingAndStatueFailure() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  Sniffer sniffer;
  Sniffer mate;
  Animal &parent = sniffer;
  parent.spawnChildFromBreeding(world, mate);
  O2_CHECK(world.entities.size() == 2);
  O2_CHECK(world.entities.front()->typeName() == "minecraft:experience_orb");
  const auto *egg = dynamic_cast<ItemEntity *>(world.entities.back().get());
  O2_CHECK(egg && egg->item.is(Items::SNIFFER_EGG));
  O2_CHECK(parent.getAge() == 6000 && mate.getAge() == 6000);

  Frog frog;
  Frog frogMate;
  frog.spawnChildFromBreeding(world, frogMate);
  O2_CHECK(frog.isPregnant() && world.entities.size() == 3);
  O2_CHECK(world.entities.back()->typeName() == "minecraft:experience_orb");
  Turtle turtle;
  Turtle turtleMate;
  turtle.spawnChildFromBreeding(world, turtleMate);
  O2_CHECK(turtle.hasEgg() && !turtle.canFallInLove() &&
           world.entities.size() == 4);
  O2_CHECK(world.entities.back()->typeName() == "minecraft:experience_orb");

  const Pos obstruction{0, 64, 0};
  world.setBlock(obstruction, Blocks::STONE.defaultState(), 18);
  CopperGolem copper;
  copper.setPos({0.5, 64.0, 0.5});
  O2_CHECK(!copper.turnToStatue(world) && copper.isAlive());
  O2_CHECK(world.getBlock(obstruction).is(Blocks::STONE));
}

void testAnimalBreedingPersistenceAndBoatGrowth() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  auto player = spawnPlayer(world, {0.5, 64.0, 0.5});
  auto cow = std::make_shared<Cow>();
  world.addEntity(cow);
  cow->setInLove(world, player.get());
  std::string error;
  const auto saved = entity_codec::encodeEntityNbt(*cow, error);
  const auto *loveCause = saved.get("LoveCause");
  O2_CHECK(loveCause && loveCause->isIntArray() &&
           loveCause->asInts() == std::vector<std::int32_t>(
                                      player->uuid.begin(), player->uuid.end()));
  const auto loaded = entity_codec::decodeEntityNbt(world, saved);
  const auto *restored = dynamic_cast<const Cow *>(loaded.entity.get());
  O2_CHECK(restored && restored->isInLove());
  const auto resaved = entity_codec::encodeEntityNbt(*restored, error);
  const auto *restoredCause = resaved.get("LoveCause");
  O2_CHECK(restoredCause && restoredCause->isIntArray() &&
           restoredCause->asInts() == loveCause->asInts());

  auto boat = std::make_shared<Boat>(world, Vec3{0.5, 64.0, 0.5});
  world.addEntity(boat);
  auto camel = std::make_shared<Camel>();
  world.addEntity(camel);
  camel->setAge(-1);
  O2_CHECK(boat->hasEnoughSpaceFor(*camel) && camel->startRiding(*boat, true));
  camel->setAge(0);
  O2_CHECK(!boat->hasEnoughSpaceFor(*camel) && !camel->isPassenger());
  cow->setAge(-1);
  O2_CHECK(cow->startRiding(*boat, true));
  cow->setAge(0);
  O2_CHECK(cow->isPassenger());
}

void testFarmAnimalVariants() {
  World world;
  const auto checkSheepColor = [&](std::string_view biome, int expected) {
    world.setSectionBiomes(0, 4, 0, makeUniformSectionBiomes(biome));
    world.random.setSeed(0); // Select the common color without the pink roll.
    Sheep sheep;
    sheep.setPos({8.5, 72.0, 8.5});
    sheep.finalizeSpawn(world, EntitySpawnReason::Natural);
    O2_CHECK(sheep.color() == expected);
  };
  checkSheepColor("minecraft:plains", 0);
  checkSheepColor("minecraft:desert", 12);
  checkSheepColor("minecraft:snowy_plains", 15);

  Chicken first;
  Chicken second;
  O2_CHECK(first.eggTime() >= 6000 && first.eggTime() < 12000);
  O2_CHECK(second.eggTime() >= 6000 && second.eggTime() < 12000);
  O2_CHECK(first.eggTime() != 6000 || second.eggTime() != 6000);
  first.setVariant(Chicken::Variant::Warm);
  second.setVariant(Chicken::Variant::Warm);
  auto child = std::dynamic_pointer_cast<Chicken>(
      first.getBreedOffspring(world, second));
  O2_CHECK(child && child->variant() == Chicken::Variant::Warm);
  world.addEntity(child);
  child->setPos({8.5, 72.0, 8.5});
  auto saved = nbt::Tag::makeCompound();
  child->addAdditionalSaveData(saved);
  Chicken restored;
  restored.readAdditionalSaveData(saved);
  O2_CHECK(restored.variant() == Chicken::Variant::Warm);

  const auto checkEgg = [&](Chicken::Variant variant, const Item &item) {
    child->setVariant(variant);
    child->setEggTime(1);
    child->setNoAi(true);
    child->aiStep(world);
    const auto *egg = dynamic_cast<const ItemEntity *>(world.entities.back().get());
    O2_CHECK(egg && egg->item.is(item));
  };
  checkEgg(Chicken::Variant::Warm, Items::BROWN_EGG);
  checkEgg(Chicken::Variant::Cold, Items::BLUE_EGG);
  checkEgg(Chicken::Variant::Temperate, Items::EGG);
}

void testCamelFeedingAndLlamaCapacity() {
  World world;
  auto player = spawnPlayer(world, {0.5, 64.0, 0.5});
  const auto hand = EquipmentSlot::MainHand;
  player->setItemSlot(hand, ItemStack(Items::CACTUS, 3));
  Camel camel;
  camel.setHealth(camel.maxHealth() - 4.0f);
  O2_CHECK(camel.interact(world, *player) && camel.isInLove());
  O2_CHECK(camel.health() == camel.maxHealth() - 2.0f &&
           player->getItemBySlot(hand).count == 2);
  Camel baby;
  baby.setAge(-1000);
  baby.setHealth(baby.maxHealth() - 4.0f);
  O2_CHECK(baby.interact(world, *player) && baby.getAge() == -800);
  O2_CHECK(baby.health() == baby.maxHealth() - 2.0f &&
           player->getItemBySlot(hand).count == 1);
  camel.setHealth(camel.maxHealth());
  O2_CHECK(!camel.interact(world, *player) && player->getItemBySlot(hand).count == 1);

  Llama llama;
  llama.setStrength(10);
  llama.setChest(true);
  O2_CHECK(llama.strength() == 5 && llama.chestInventory().size() == 15);
  llama.chestInventory()[2] = ItemStack(Items::APPLE, 2);
  llama.chestInventory()[3] = ItemStack(Items::CARROT, 1);
  auto saved = nbt::Tag::makeCompound();
  llama.addAdditionalSaveData(saved);
  saved.put("Strength", nbt::Tag::makeInt(0));
  Llama restored;
  restored.readAdditionalSaveData(saved);
  O2_CHECK(restored.strength() == 1 && restored.chestInventory().size() == 3);
  O2_CHECK(restored.chestInventory()[2].is(Items::APPLE));
  restored.setStrength(2);
  O2_CHECK(restored.chestInventory().size() == 6 &&
           restored.chestInventory()[3].empty());
}

void testOcelotTrustAndEvilRabbitGoals() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
  auto player = spawnPlayer(world, {3.5, 64.0, 0.5});
  const auto hand = EquipmentSlot::MainHand;
  player->setItemSlot(hand, ItemStack(Items::COD, 2));
  auto ocelot = std::make_shared<Ocelot>();
  ocelot->setPos({0.5, 64.0, 0.5});
  ocelot->setAge(6000); // Block breeding while testing the trust interaction.
  world.addEntity(ocelot);
  player->setPos({2.5, 64.0, 0.5});
  O2_CHECK(!ocelot->interact(world, *player));
  O2_CHECK(player->getItemBySlot(hand).count == 2);
  player->setPos({3.5, 64.0, 0.5});
  ocelot->goalSelector().tick(world);
  O2_CHECK(!ocelot->interact(world, *player));
  player->setPos({2.5, 64.0, 0.5});
  O2_CHECK(ocelot->interact(world, *player));
  O2_CHECK(player->getItemBySlot(hand).count == 1);

  Rabbit rabbit;
  rabbit.setRabbitVariant(Rabbit::kVariantEvil);
  O2_CHECK(rabbit.customName() && *rabbit.customName() == "The Killer Bunny");
  int meleeGoals = 0;
  for (const auto &goal : rabbit.goalSelector().availableGoals()) {
    if (dynamic_cast<const MeleeAttackGoal *>(goal->getGoal())) {
      O2_CHECK(goal->getPriority() == 4);
      ++meleeGoals;
    }
  }
  O2_CHECK(meleeGoals == 1);
  int targetGoals = 0;
  rabbit.setCustomName(std::string("Lucky"));
  rabbit.setRabbitVariant(Rabbit::kVariantEvil);
  for (const auto &goal : rabbit.targetSelector().availableGoals()) {
    if (dynamic_cast<const NearestAttackableTargetGoal *>(goal->getGoal()))
      ++targetGoals;
  }
  O2_CHECK(targetGoals == 2 && *rabbit.customName() == "Lucky");
}

void testTraderDrinksAndStriderLavaGoal() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);
  auto trader = std::make_shared<WanderingTrader>();
  trader->setPos({0.5, 64.0, 0.5});
  world.addEntity(trader);
  world.setSkyDarken(3);
  trader->tick(world);
  O2_CHECK(!trader->isUsingItem());
  world.setSkyDarken(4);
  for (int i = 0; i < 4; ++i)
    trader->tick(world);
  O2_CHECK(trader->useItem().is(Items::POTION) && !trader->isInvisible());
  for (int i = 0; i < 36; ++i)
    trader->tick(world);
  O2_CHECK(trader->isInvisible() && !trader->isUsingItem());
  trader->addEffect(MobEffectInstance{MobEffectId::Regeneration, 100, 0});
  world.setSkyDarken(3);
  for (int i = 0; i < 4; ++i)
    trader->tick(world);
  O2_CHECK(trader->useItem().is(Items::MILK_BUCKET));
  for (int i = 0; i < 36; ++i)
    trader->tick(world);
  O2_CHECK(!trader->isInvisible() && !trader->hasEffect(MobEffectId::Regeneration));
  O2_CHECK(trader->getItemBySlot(EquipmentSlot::MainHand).empty());

  Strider strider;
  strider.setPos({0.5, 64.0, 0.5});
  strider.onGround = true;
  const Pos lava{3, 64, 0};
  world.setBlock(lava, Blocks::LAVA.defaultState(), 18);
  Goal *seekLava = nullptr;
  for (const auto &goal : strider.goalSelector().availableGoals()) {
    if (goal->getPriority() == 4)
      seekLava = goal->getGoal();
  }
  O2_CHECK(seekLava && seekLava->canUse(world));
  seekLava->start(world);
  O2_CHECK(strider.navigation().getTargetPos() == lava &&
           seekLava->canContinueToUse(world));
  world.setBlock(lava.relative(Direction::Up), Blocks::STONE.defaultState(), 18);
  O2_CHECK(!seekLava->canContinueToUse(world));
}

void testAuditRegressions() {
  testAgeLockAndAngerDeadline();
  testVillagerSensorMemoriesAndTradeCost();
  testFoodArmorAndAquaticBuckets();
  testEggBreedingAndStatueFailure();
  testAnimalBreedingPersistenceAndBoatGrowth();
  testFarmAnimalVariants();
  testCamelFeedingAndLlamaCapacity();
  testOcelotTrustAndEvilRabbitGoals();
  testTraderDrinksAndStriderLavaGoal();
}

} // namespace
