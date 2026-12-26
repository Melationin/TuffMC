#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/paletted_container.hpp"
#include "tuff/world/entity/ai/navigation/wall_climber_navigation.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "overworld_mobs_o1_tests failed at line %d: %s\n",
                 line, expr);
    std::abort();
  }
}

#define O1_CHECK(cond) require((cond), #cond, __LINE__)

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

void enableAndSyncLight(World &world) {
  world.enableLighting();
  O1_CHECK(world.lightService() != nullptr);
  O1_CHECK(world.lightService()->waitIdleForTesting());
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

void testSkeletonRangedMeleeVariantsWolfAvoidAndSunburn() {
  // Part A: Skeleton equips bow on finalizeSpawn, fires Arrow via RangedBowAttackGoal,
  // and switches to MeleeAttackGoal when unarmed.
  {
    World world;
    world.setSeed(101);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto player = spawnPlayer(world, {8.5, 64.0, 0.5});
    auto mob = createMob(world, "minecraft:skeleton");
    auto *skel = dynamic_cast<Skeleton *>(mob.get());
    O1_CHECK(skel != nullptr);
    skel->setPos({0.5, 64.0, 0.5});
    skel->onGround = true;
    skel->setPersistenceRequired();
    skel->finalizeSpawn(world, EntitySpawnReason::Natural);
    O1_CHECK(skel->getItemBySlot(EquipmentSlot::MainHand).id() == "minecraft:bow");
    world.addEntity(mob);

    bool sawArrow = false;
    bool playerHit = false;
    for (int i = 0; i < 120; ++i) {
      world.tick();
      for (const auto &e : world.entities) {
        if (dynamic_cast<Arrow *>(e.get()) != nullptr) {
          sawArrow = true;
        }
      }
      if (player->health() < player->maxHealth()) {
        playerHit = true;
        break;
      }
    }
    O1_CHECK(sawArrow);
    O1_CHECK(playerHit);

    // Disarm skeleton: must switch to MeleeAttackGoal and deal melee damage.
    skel->setItemSlot(EquipmentSlot::MainHand, ItemStack{});
    skel->setPos({6.5, 64.0, 0.5});
    world.synchronizeEntityAfterMove(*skel, {0.5, 64.0, 0.5});
    const float hpBeforeMelee = player->health();
    bool meleeHit = false;
    for (int i = 0; i < 80; ++i) {
      world.tick();
      if (player->health() < hpBeforeMelee) {
        meleeHit = true;
        break;
      }
    }
    O1_CHECK(meleeHit);
  }

  // Part B: Stray (Slowness), Bogged (Poison), Parched (Weakness + Weakness immunity).
  {
    World world;
    world.setSeed(202);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto target = spawnPlayer(world, {6.5, 64.0, 0.5});

    auto strayMob = createMob(world, "minecraft:stray");
    auto *stray = dynamic_cast<Stray *>(strayMob.get());
    O1_CHECK(stray != nullptr);
    stray->setPos({0.5, 64.0, 0.5});
    stray->onGround = true;
    stray->setPersistenceRequired();
    stray->finalizeSpawn(world, EntitySpawnReason::Natural);
    world.addEntity(strayMob);

    for (int i = 0; i < 120 && !target->hasEffect(MobEffectId::Slowness); ++i) {
      world.tick();
    }
    O1_CHECK(target->hasEffect(MobEffectId::Slowness));
    stray->discard();

    target->removeAllEffects();
    target->setHealth(target->maxHealth());
    auto boggedMob = createMob(world, "minecraft:bogged");
    auto *bogged = dynamic_cast<Bogged *>(boggedMob.get());
    O1_CHECK(bogged != nullptr);
    bogged->setPos({0.5, 64.0, 0.5});
    bogged->onGround = true;
    bogged->setPersistenceRequired();
    bogged->finalizeSpawn(world, EntitySpawnReason::Natural);
    world.addEntity(boggedMob);

    for (int i = 0; i < 140 && !target->hasEffect(MobEffectId::Poison); ++i) {
      world.tick();
    }
    O1_CHECK(target->hasEffect(MobEffectId::Poison));
    bogged->discard();

    target->removeAllEffects();
    target->setHealth(target->maxHealth());
    auto parchedMob = createMob(world, "minecraft:parched");
    auto *parched = dynamic_cast<Parched *>(parchedMob.get());
    O1_CHECK(parched != nullptr);
    O1_CHECK(!parched->isSunSensitive());
    O1_CHECK(!parched->addEffect(MobEffectInstance{MobEffectId::Weakness, 100, 0}));
    O1_CHECK(!parched->hasEffect(MobEffectId::Weakness));
    parched->setPos({0.5, 64.0, 0.5});
    parched->onGround = true;
    parched->setPersistenceRequired();
    parched->finalizeSpawn(world, EntitySpawnReason::Natural);
    world.addEntity(parchedMob);

    for (int i = 0; i < 140 && !target->hasEffect(MobEffectId::Weakness); ++i) {
      world.tick();
    }
    O1_CHECK(target->hasEffect(MobEffectId::Weakness));
  }

  // Part C: AvoidEntityGoal flees Wolf.
  {
    World world;
    world.setSeed(303);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -20, 20, 63, -20, 20);

    auto skel = createMob(world, "minecraft:skeleton");
    auto wolf = createMob(world, "minecraft:wolf");
    O1_CHECK(skel != nullptr && wolf != nullptr);
    skel->setPos({0.5, 64.0, 0.5});
    skel->onGround = true;
    skel->setPersistenceRequired();
    wolf->setPos({-2.5, 64.0, 0.5});
    wolf->onGround = true;
    wolf->setNoAi(true);
    wolf->setPersistenceRequired();
    world.addEntity(skel);
    world.addEntity(wolf);

    const double startDistSqr = skel->distanceToSqr(*wolf);
    bool fled = false;
    for (int i = 0; i < 80; ++i) {
      world.tick();
      if (skel->distanceToSqr(*wolf) > startDistSqr + 4.0) {
        fled = true;
        break;
      }
    }
    O1_CHECK(fled);
  }

  // Part D: Sunlight burn, helmet protection, FleeSunGoal, Husk/Parched immunity.
  {
    World world;
    world.setSeed(404);
    world.setSkyDarken(0);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);
    enableAndSyncLight(world);

    auto skelBare = createMob(world, "minecraft:skeleton");
    skelBare->setPos({0.5, 64.0, 0.5});
    skelBare->onGround = true;
    skelBare->setPersistenceRequired();
    world.addEntity(skelBare);

    auto skelHelmet = createMob(world, "minecraft:skeleton");
    skelHelmet->setPos({-4.5, 64.0, 0.5});
    skelHelmet->onGround = true;
    skelHelmet->setPersistenceRequired();
    skelHelmet->setItemSlot(EquipmentSlot::Head,
                            itemStack("minecraft:iron_helmet", 1));
    world.addEntity(skelHelmet);

    auto husk = createMob(world, "minecraft:husk");
    husk->setPos({-4.5, 64.0, -4.5});
    husk->onGround = true;
    husk->setPersistenceRequired();
    world.addEntity(husk);

    auto parched = createMob(world, "minecraft:parched");
    parched->setPos({0.5, 64.0, -4.5});
    parched->onGround = true;
    parched->setPersistenceRequired();
    world.addEntity(parched);

    bool bareIgnited = false;
    bool helmetDamaged = false;
    for (int i = 0; i < 200; ++i) {
      world.tick();
      if (skelBare->remainingFireTicks > 0)
        bareIgnited = true;
      if (skelHelmet->getItemBySlot(EquipmentSlot::Head).damageValue() > 0)
        helmetDamaged = true;
      if (bareIgnited && helmetDamaged)
        break;
    }
    O1_CHECK(bareIgnited);
    O1_CHECK(helmetDamaged);
    O1_CHECK(skelHelmet->remainingFireTicks <= 0);
    O1_CHECK(husk->remainingFireTicks <= 0);
    O1_CHECK(parched->remainingFireTicks <= 0);

    // FleeSunGoal moves burning skeleton toward shade when open sky is bright.
    World shadeWorld;
    shadeWorld.setSeed(405);
    shadeWorld.setSkyDarken(0);
    fillFloor(shadeWorld, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);
    for (int x = 2; x <= 12; ++x) {
      for (int z = -10; z <= 10; ++z) {
        shadeWorld.setBlock(Pos{x, 66, z}, Blocks::STONE.defaultState(), 18);
      }
    }
    enableAndSyncLight(shadeWorld);

    auto fleeSkel = createMob(shadeWorld, "minecraft:skeleton");
    fleeSkel->setPos({1.5, 64.0, 0.5});
    fleeSkel->onGround = true;
    fleeSkel->setPersistenceRequired();
    fleeSkel->igniteForSeconds(20.0f);
    shadeWorld.addEntity(fleeSkel);

    bool movedTowardShade = false;
    for (int i = 0; i < 300; ++i) {
      shadeWorld.tick();
      if (!shadeWorld.canSeeSky(fleeSkel->blockPosition())) {
        movedTowardShade = true;
        break;
      }
    }
    O1_CHECK(movedTowardShade);
  }
}

void testSpiderClimbLeapDaylightAndCaveSpiderPoison() {
  // Part A: WallClimberNavigation + isClimbing + onClimbable when target is elevated behind wall.
  {
    World world;
    world.setSeed(505);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);
    // 4-block tall stone wall at x=2, z=-2..2, y=64..67.
    for (int y = 64; y <= 67; ++y) {
      for (int z = -2; z <= 2; ++z) {
        world.setBlock(Pos{2, y, z}, Blocks::STONE.defaultState(), 18);
      }
    }

    auto player = spawnPlayer(world, {2.5, 68.0, 0.5});
    auto spiderMob = createMob(world, "minecraft:spider");
    auto *spider = dynamic_cast<Spider *>(spiderMob.get());
    O1_CHECK(spider != nullptr);
    spider->setPos({0.5, 64.0, 0.5});
    spider->onGround = true;
    spider->setPersistenceRequired();
    O1_CHECK(dynamic_cast<WallClimberNavigation *>(&spider->navigation()) !=
             nullptr);
    world.addEntity(spiderMob);

    spider->setTarget(player);
    bool climbed = false;
    for (int i = 0; i < 160; ++i) {
      world.tick();
      if (spider->isClimbing() && spider->onClimbable(world) &&
          spider->position.y > 65.0) {
        climbed = true;
        break;
      }
    }
    O1_CHECK(climbed);
  }

  // Part B: LeapAtTargetGoal pounce & daylight neutrality (SpiderTargetGoal).
  {
    World world;
    world.setSeed(606);
    world.setDifficulty(Difficulty::Normal);
    world.setSkyDarken(0);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);
    enableAndSyncLight(world);

    auto player = spawnPlayer(world, {3.5, 64.0, 0.5});
    auto spiderMob = createMob(world, "minecraft:spider");
    auto *spider = dynamic_cast<Spider *>(spiderMob.get());
    O1_CHECK(spider != nullptr);
    spider->setPos({0.5, 64.0, 0.5});
    spider->onGround = true;
    spider->setPersistenceRequired();
    world.addEntity(spiderMob);

    // Bright daylight: SpiderTargetGoal must NOT acquire player.
    for (int i = 0; i < 40; ++i) {
      world.tick();
    }
    O1_CHECK(spider->getTarget() == nullptr);

    // Darkness (skyDarken = 15): SpiderTargetGoal acquires player and LeapAtTargetGoal leaps!
    world.setSkyDarken(15);
    bool acquired = false;
    bool leaped = false;
    for (int i = 0; i < 120; ++i) {
      world.tick();
      if (spider->getTarget() == player)
        acquired = true;
      if (!spider->onGround && spider->deltaMovement.y > 0.2)
        leaped = true;
      if (acquired && leaped)
        break;
    }
    O1_CHECK(acquired);
    O1_CHECK(leaped);
  }

  // Part C: CaveSpider inflicts Poison on Normal/Hard, and Spider is immune to Poison.
  {
    World world;
    world.setSeed(707);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);

    auto player = spawnPlayer(world, {1.5, 64.0, 0.5});
    auto caveMob = createMob(world, "minecraft:cave_spider");
    auto *cave = dynamic_cast<CaveSpider *>(caveMob.get());
    O1_CHECK(cave != nullptr);
    O1_CHECK(!cave->canBeAffected(MobEffectId::Poison));
    O1_CHECK(!cave->addEffect(MobEffectInstance{MobEffectId::Poison, 100, 0}));

    cave->setPos({0.5, 64.0, 0.5});
    cave->onGround = true;
    cave->setPersistenceRequired();
    world.addEntity(caveMob);

    O1_CHECK(cave->doHurtTarget(world, *player));
    O1_CHECK(player->hasEffect(MobEffectId::Poison));
    const MobEffectInstance *poison = player->getEffect(MobEffectId::Poison);
    O1_CHECK(poison != nullptr && poison->duration == 140);

    world.setDifficulty(Difficulty::Hard);
    player->removeAllEffects();
    player->invulnerableTime = 0;
    O1_CHECK(cave->doHurtTarget(world, *player));
    poison = player->getEffect(MobEffectId::Poison);
    O1_CHECK(poison != nullptr && poison->duration == 300);

    world.setDifficulty(Difficulty::Easy);
    player->removeAllEffects();
    player->invulnerableTime = 0;
    O1_CHECK(cave->doHurtTarget(world, *player));
    O1_CHECK(!player->hasEffect(MobEffectId::Poison));
  }
}

void testChickenSlowFallEggLayingAndBreeding() {
  // Part A: Slow fall & zero fall damage.
  {
    World world;
    world.setSeed(808);
    fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);

    auto mob = createMob(world, "minecraft:chicken");
    auto *chicken = dynamic_cast<Chicken *>(mob.get());
    O1_CHECK(chicken != nullptr);
    chicken->setPos({0.5, 80.0, 0.5});
    chicken->onGround = false;
    chicken->deltaMovement = {0.0, -0.5, 0.0};
    chicken->setPersistenceRequired();
    world.addEntity(mob);

    world.tick();
    // Chicken::aiStep applies *= 0.6 before travel, so downward velocity is damped and fall damage is 0.
    O1_CHECK(chicken->deltaMovement.y > -0.45);
    for (int i = 0; i < 220 && !chicken->onGround; ++i) {
      world.tick();
    }
    O1_CHECK(chicken->onGround);
    O1_CHECK(std::abs(chicken->health() - chicken->maxHealth()) < 1.0e-6f);
    O1_CHECK(!chicken->causeFallDamage(world, 50.0, 1.0f, DamageKind::Fall));
  }

  // Part B: Egg laying + EggLayTime / IsChickenJockey NBT roundtrip.
  {
    World world;
    world.setSeed(909);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -8, 8, 63, -8, 8);

    auto mob = createMob(world, "minecraft:chicken");
    auto *chicken = dynamic_cast<Chicken *>(mob.get());
    O1_CHECK(chicken != nullptr);
    chicken->setPos({0.5, 64.0, 0.5});
    chicken->onGround = true;
    chicken->setEggTime(5);
    chicken->setPersistenceRequired();
    world.addEntity(mob);

    for (int i = 0; i < 6; ++i) {
      world.tick();
    }
    bool foundEgg = false;
    for (const auto &e : world.entities) {
      if (const auto *item = dynamic_cast<const ItemEntity *>(e.get())) {
        if (item->item.id() == "minecraft:egg") {
          foundEgg = true;
          break;
        }
      }
    }
    O1_CHECK(foundEgg);
    O1_CHECK(chicken->eggTime() >= 6000);

    // NBT roundtrip for EggLayTime & IsChickenJockey
    chicken->setEggTime(1234);
    chicken->setChickenJockey(true);
    std::string error;
    nbt::Tag tag = entity_codec::encodeEntityNbt(*chicken, error);
    O1_CHECK(error.empty() && tag.type() == 10);
    entity_codec::DecodedGeneralEntity decoded =
        entity_codec::decodeEntityNbt(world, tag);
    O1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *restored = dynamic_cast<Chicken *>(decoded.entity.get());
    O1_CHECK(restored != nullptr);
    O1_CHECK(restored->eggTime() == 1234);
    O1_CHECK(restored->isChickenJockey());
  }

  // Part C: Seed isFood & breeding spawns baby Chicken.
  {
    World world;
    world.setSeed(1010);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -8, 8, 63, -8, 8);

    auto aMob = createMob(world, "minecraft:chicken");
    auto bMob = createMob(world, "minecraft:chicken");
    auto *a = dynamic_cast<Chicken *>(aMob.get());
    auto *b = dynamic_cast<Chicken *>(bMob.get());
    O1_CHECK(a != nullptr && b != nullptr);
    for (const char *seedId :
         {"minecraft:wheat_seeds", "minecraft:melon_seeds",
          "minecraft:pumpkin_seeds", "minecraft:beetroot_seeds",
          "minecraft:torchflower_seeds", "minecraft:pitcher_pod"}) {
      O1_CHECK(a->isFood(itemStack(seedId, 1)));
    }
    O1_CHECK(!a->isFood(itemStack("minecraft:wheat", 1)));

    a->setPos({0.5, 64.0, 0.5});
    b->setPos({1.5, 64.0, 0.5});
    a->onGround = true;
    b->onGround = true;
    a->setPersistenceRequired();
    b->setPersistenceRequired();
    world.addEntity(aMob);
    world.addEntity(bMob);

    auto player = spawnPlayer(world, {1.0, 64.0, 2.5}, false, "Breeder");
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:wheat_seeds", 2));
    O1_CHECK(a->interact(world, *player));
    O1_CHECK(b->interact(world, *player));

    bool babySpawned = false;
    for (int i = 0; i < 60; ++i) {
      world.tick();
      for (const auto &e : world.entities) {
        if (const auto *c = dynamic_cast<const Chicken *>(e.get())) {
          if (c->isBaby()) {
            babySpawned = true;
            break;
          }
        }
      }
      if (babySpawned)
        break;
    }
    O1_CHECK(babySpawned);
  }
}

void testEndermanStarePumpkinWaterProjectileAndCarryNbt() {
  // Part A: Stare aggro vs carved_pumpkin helmet + EndermanFreezeWhenLookedAt.
  {
    World world;
    world.setSeed(1111);
    world.setDifficulty(Difficulty::Normal);
    world.setSkyDarken(15);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto player = spawnPlayer(world, {0.5, 64.0, 0.5});
    // Player at (0.5, 64, 0.5) looking along +Z (yaw = 0, pitch = 0) at Enderman at (0.5, 64, 10.5).
    // Wait: player eyeY = 64 + 1.62 = 65.62, Enderman eyeY = 64 + 2.55 = 66.55 -> slight upward pitch.
    const double dy = (64.0 + 2.55) - player->eyePosition().y;
    const float lookPitch =
        static_cast<float>(-std::atan2(dy, 10.0) * 180.0 / 3.14159265358979323846);
    player->yaw = 0.0f;
    player->pitch = lookPitch;

    auto emMob = createMob(world, "minecraft:enderman");
    auto *em = dynamic_cast<Enderman *>(emMob.get());
    O1_CHECK(em != nullptr);
    em->setPos({0.5, 64.0, 10.5});
    em->onGround = true;
    em->setPersistenceRequired();
    world.addEntity(emMob);

    // Carved pumpkin blocks stare aggro!
    player->setItemSlot(EquipmentSlot::Head,
                        itemStack("minecraft:carved_pumpkin", 1));
    O1_CHECK(!em->isLookingAtMe(world, *player));
    for (int i = 0; i < 20; ++i) {
      world.tick();
    }
    O1_CHECK(em->getTarget() == nullptr);

    // Remove pumpkin: stare triggers aggro!
    player->setItemSlot(EquipmentSlot::Head, ItemStack{});
    O1_CHECK(em->isLookingAtMe(world, *player));
    bool aggroed = false;
    for (int i = 0; i < 20; ++i) {
      world.tick();
      if (em->getTarget() == player) {
        aggroed = true;
        break;
      }
    }
    O1_CHECK(aggroed);
    O1_CHECK(em->isCreepy());
    O1_CHECK(em->hasBeenStaredAt());
    O1_CHECK(em->angerState().isAngryAt(*player, world));
  }

  // Part B: Water damage + teleport AND projectile hurt triggers teleport.
  {
    World world;
    world.setSeed(1212);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::STONE.defaultState(), -48, 48, 63, -48, 48);
    // Water pool at (-1..1, 64, -1..1).
    for (int x = -1; x <= 1; ++x) {
      for (int z = -1; z <= 1; ++z) {
        world.setBlock(Pos{x, 64, z}, Blocks::WATER.defaultState(), 18);
      }
    }

    auto emMob = createMob(world, "minecraft:enderman");
    auto *em = dynamic_cast<Enderman *>(emMob.get());
    O1_CHECK(em != nullptr);
    O1_CHECK(em->isSensitiveToWater());
    em->setPos({0.5, 64.0, 0.5});
    em->setPersistenceRequired();
    world.addEntity(emMob);

    const Vec3 waterStart = em->position;
    bool hurtAndTeleportedFromWater = false;
    for (int i = 0; i < 20; ++i) {
      world.tick();
      if (em->health() < em->maxHealth() &&
          (em->position - waterStart).lengthSqr() > 4.0) {
        hurtAndTeleportedFromWater = true;
        break;
      }
    }
    O1_CHECK(hurtAndTeleportedFromWater);

    // Projectile hurt triggers teleport without losing health.
    World projWorld;
    projWorld.setSeed(1213);
    projWorld.setDifficulty(Difficulty::Normal);
    fillFloor(projWorld, Blocks::STONE.defaultState(), -48, 48, 63, -48, 48);

    auto emProjMob = createMob(projWorld, "minecraft:enderman");
    auto *emProj = dynamic_cast<Enderman *>(emProjMob.get());
    O1_CHECK(emProj != nullptr);
    emProj->setPos({0.5, 64.0, 20.5});
    emProj->onGround = true;
    emProj->setPersistenceRequired();
    projWorld.addEntity(emProjMob);

    const Vec3 beforeProj = emProj->position;
    const float hpBeforeProj = emProj->health();
    auto arrow = std::make_shared<Arrow>();
    arrow->setPos(0.5, 65.5, 19.8);
    arrow->setDeltaMovement(0.0, 0.0, 1.5);
    projWorld.addEntity(arrow);
    for (int i = 0; i < 5; ++i) {
      projWorld.tick();
    }
    O1_CHECK((emProj->position - beforeProj).lengthSqr() > 4.0);
    O1_CHECK(std::abs(emProj->health() - hpBeforeProj) < 1.0e-6f);
  }

  // Part C: carriedBlockState, AngerTime, AngryAt NBT roundtrip + take/leave block.
  {
    World world;
    world.setSeed(1313);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto emMob = createMob(world, "minecraft:enderman");
    auto *em = dynamic_cast<Enderman *>(emMob.get());
    O1_CHECK(em != nullptr);
    em->setPos({0.5, 64.0, 0.5});
    em->setCarriedBlock(Blocks::GRASS_BLOCK.defaultState());
    em->angerState().remainingPersistentAngerTime = 350;
    em->angerState().persistentAngerTarget =
        std::array<std::int32_t, 4>{11, 22, 33, 44};
    O1_CHECK(em->requiresCustomPersistence());

    std::string error;
    nbt::Tag tag = entity_codec::encodeEntityNbt(*em, error);
    O1_CHECK(error.empty() && tag.type() == 10);
    entity_codec::DecodedGeneralEntity decoded =
        entity_codec::decodeEntityNbt(world, tag);
    O1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *restored = dynamic_cast<Enderman *>(decoded.entity.get());
    O1_CHECK(restored != nullptr);
    O1_CHECK(restored->getCarriedBlock().has_value());
    O1_CHECK(restored->getCarriedBlock()->is(Blocks::GRASS_BLOCK));
    O1_CHECK(restored->angerState().remainingPersistentAngerTime == 350);
    O1_CHECK(restored->angerState().persistentAngerTarget ==
             (std::array<std::int32_t, 4>{11, 22, 33, 44}));

    // EndermanTakeBlockGoal picks up a holdable block (e.g., grass_block) nearby.
    World takeWorld;
    takeWorld.setSeed(1314);
    fillFloor(takeWorld, Blocks::GRASS_BLOCK.defaultState(), -8, 8, 63, -8, 8);
    // Place extra grass blocks at y=64 around the Enderman so it can take one.
    for (int x = -1; x <= 1; ++x) {
      for (int z = -1; z <= 1; ++z) {
        if (x != 0 || z != 0)
          takeWorld.setBlock(Pos{x, 64, z}, Blocks::GRASS_BLOCK.defaultState(),
                             18);
      }
    }
    auto takerMob = createMob(takeWorld, "minecraft:enderman");
    auto *taker = dynamic_cast<Enderman *>(takerMob.get());
    O1_CHECK(taker != nullptr);
    taker->setPos({0.5, 64.0, 0.5});
    taker->onGround = true;
    taker->setPersistenceRequired();
    takeWorld.addEntity(takerMob);
    // Keep the candidate ring in range while testing the actual take goal.
    taker->goalSelector().removeAllGoals([](Goal &goal) {
      return dynamic_cast<RandomStrollGoal *>(&goal) != nullptr;
    });
    bool tookBlock = false;
    for (int i = 0; i < 160; ++i) {
      takeWorld.tick();
      if (taker->getCarriedBlock().has_value()) {
        tookBlock = true;
        break;
      }
    }
    O1_CHECK(tookBlock);
    O1_CHECK(taker->getCarriedBlock()->is(Blocks::GRASS_BLOCK));
  }
}

void testZombieSinksAndConverts() {
  World world;
  world.setSeed(310);
  world.setDifficulty(Difficulty::Normal);
  loadArea(world, 0, 15, 0, 15);
  for (int y = 63; y <= 67; ++y) {
    for (int x = 7; x <= 9; ++x) {
      for (int z = 7; z <= 9; ++z) {
        const bool water = y > 63 && x == 8 && z == 8;
        world.setBlock({x, y, z}, water ? Blocks::WATER.defaultState()
                                        : Blocks::STONE.defaultState(), 18);
      }
    }
  }
  auto zombie = createMob(world, "minecraft:zombie");
  zombie->setPos(8.5, 66.0, 8.5);
  zombie->setPersistenceRequired();
  world.addEntity(zombie);
  O1_CHECK(!zombie->navigation().canFloat());
  for (int i = 0; i < 100; ++i)
    world.tick();
  O1_CHECK(zombie->position.y < 64.1 && zombie->isEyeInWater());
  O1_CHECK(zombie->airSupply() == 300 && zombie->canBreatheUnderwater());
  for (int i = 100; i < 930 && !zombie->isRemoved(); ++i)
    world.tick();
  O1_CHECK(zombie->isRemoved());
  int converted = 0;
  for (const auto &entity : world.entities) {
    if (entity->typeName() == "minecraft:drowned" && !entity->isRemoved())
      ++converted;
  }
  O1_CHECK(converted == 1);
}

void testDrownedEquipmentAndMount() {
  World world;
  world.setSeed(510);
  loadArea(world, 0, 15, 0, 15);
  const auto run = [&](EntitySpawnReason reason, bool baby, bool trident,
                       bool occupied, const char *biome) {
    world.setSectionBiomes(0, 3, 0, makeUniformSectionBiomes(biome));
    O1_CHECK(world.getBiome({8, 56, 8}) == biome);
    int mounts = 0;
    int shells = 0;
    for (int i = 0; i < 256; ++i) {
      auto drowned = createMob(world, "minecraft:drowned");
      drowned->setPos(8.5, 56, 8.5);
      const auto &weapon = trident ? Items::TRIDENT : Items::FISHING_ROD;
      drowned->setItemSlot(EquipmentSlot::MainHand, ItemStack(weapon, 1));
      if (occupied)
        drowned->setItemSlot(EquipmentSlot::OffHand, ItemStack(Items::STICK, 1));
      SpawnGroupData group;
      group.provided = group.isZombieGroup = true;
      group.isBaby = baby;
      group.canSpawnJockey = false;
      drowned->finalizeSpawn(world, group, reason);
      const auto &off = drowned->getItemBySlot(EquipmentSlot::OffHand);
      if (occupied) {
        O1_CHECK(off.is(Items::STICK));
      } else if (!off.empty()) {
        O1_CHECK(off.is(Items::NAUTILUS_SHELL));
        O1_CHECK(drowned->dropChance(EquipmentSlot::OffHand) == 2.0f);
        ++shells;
      }
      if (auto mount = drowned->getVehicle()) {
        ++mounts;
        O1_CHECK(mount->typeName() == "minecraft:zombie_nautilus");
        O1_CHECK(mount->getFirstPassenger() == drowned);
        O1_CHECK(world.hasEntityUuid(mount->uuid));
        if (reason == EntitySpawnReason::Structure) {
          auto mob = std::dynamic_pointer_cast<Mob>(mount);
          O1_CHECK(mob && mob->isPersistenceRequired());
        }
        drowned->stopRiding();
      }
    }
    if (!occupied)
      O1_CHECK(shells > 0 && shells < 32);
    return mounts;
  };
  constexpr auto natural = EntitySpawnReason::Natural;
  const int n = run(natural, false, true, false, "minecraft:ocean");
  O1_CHECK(n > 80 && n < 180);
  O1_CHECK(run(EntitySpawnReason::Structure, false, true, true, "minecraft:ocean") > 0);
  O1_CHECK(run(natural, true, true, true, "minecraft:ocean") == 0);
  O1_CHECK(run(natural, false, false, true, "minecraft:ocean") == 0);
  O1_CHECK(run(natural, false, true, true, "minecraft:river") == 0);
  O1_CHECK(run(EntitySpawnReason::Reinforcement, false, true, true, "minecraft:ocean") == 0);
}

void testZombieReinforcement() {
  World world;
  world.setSeed(610);
  world.setDifficulty(Difficulty::Hard);
  loadArea(world, -41, 41, -41, 41);
  auto player = spawnPlayer(world, {6.0, 64.0, 0.0});
  auto zombie = createMob(world, "minecraft:zombie");
  zombie->setPos(0.5, 64, 0.5);
  world.addEntity(zombie);
  constexpr auto chance = AttributeId::SpawnReinforcements;
  zombie->attributes().setBaseValue(chance, 1.0);
  const auto hit = [&] {
    // Seed 30 gives (+13, 0, 0) on the first attempt after the chance roll.
    zombie->getRandom().setSeed(30);
    zombie->invulnerableTime = 0;
    O1_CHECK(zombie->hurtServer(
        world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                                      player.get()), 1.0f));
  };
  hit(); // No valid support. No caller charge on failure.
  O1_CHECK(zombie->attributeValue(chance) == 1.0);
  world.setBlock({13, 63, 0}, Blocks::STONE.defaultState(), 18);
  world.setSkyDarken(15);
  world.rules.spawnMobs = false;
  hit();
  world.rules.spawnMobs = true;
  world.rules.spawnMonsters = false;
  hit();
  world.rules.spawnMonsters = true;
  world.setDifficulty(Difficulty::Normal);
  hit();
  world.setDifficulty(Difficulty::Hard);
  O1_CHECK(world.entities.size() == 2 && zombie->attributeValue(chance) == 1.0);
  // The attacker is exactly seven blocks away. Only a strictly closer
  // non-spectator blocks the spawn.
  player->setPos(6.5, 64, 0);
  hit();
  O1_CHECK(world.entities.size() == 2 && zombie->attributeValue(chance) == 1.0);
  player->setPos(6, 64, 0);
  hit();
  O1_CHECK(std::abs(zombie->attributeValue(chance) - 0.95) < 1e-6);
  int count = 0;
  for (const auto &e : world.entities) {
    auto ally = std::dynamic_pointer_cast<Zombie>(e);
    if (!ally || ally == zombie)
      continue;
    ++count;
    O1_CHECK(ally->spawnReason() == EntitySpawnReason::Reinforcement);
    O1_CHECK(ally->distanceToSqr(13, 64, 0) == 0.0);
    O1_CHECK(ally->getTarget() == player);
    const auto modifier = ally->attributes().ensure(chance).getModifier(
        "minecraft:reinforcement_callee_charge");
    O1_CHECK(modifier && modifier->persistent && modifier->amount == -0.05f);
  }
  O1_CHECK(count == 1);
}

void testCreeperAvoidsCatAndOcelot() {
  for (const char *felineId : {"minecraft:cat", "minecraft:ocelot"}) {
    World world;
    world.setSeed(1414);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -20, 20, 63, -20, 20);

    auto creeper = createMob(world, "minecraft:creeper");
    auto feline = createMob(world, felineId);
    O1_CHECK(creeper != nullptr && feline != nullptr);
    creeper->setPos({0.5, 64.0, 0.5});
    creeper->onGround = true;
    creeper->setPersistenceRequired();
    feline->setPos({-2.5, 64.0, 0.5});
    feline->onGround = true;
    feline->setNoAi(true);
    feline->setPersistenceRequired();
    world.addEntity(creeper);
    world.addEntity(feline);

    const double startDistSqr = creeper->distanceToSqr(*feline);
    bool fled = false;
    for (int i = 0; i < 80; ++i) {
      world.tick();
      if (creeper->distanceToSqr(*feline) > startDistSqr + 4.0) {
        fled = true;
        break;
      }
    }
    O1_CHECK(fled);
  }
}

} // namespace

int main() {
  testSkeletonRangedMeleeVariantsWolfAvoidAndSunburn();
  testSpiderClimbLeapDaylightAndCaveSpiderPoison();
  testChickenSlowFallEggLayingAndBreeding();
  testEndermanStarePumpkinWaterProjectileAndCarryNbt();
  testCreeperAvoidsCatAndOcelot();
  testZombieSinksAndConverts();
  testDrownedEquipmentAndMount();
  testZombieReinforcement();
  std::cout << "All overworld_mobs_o1_tests passed!\n";
  return 0;
}
