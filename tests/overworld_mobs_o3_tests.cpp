#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/entity.hpp"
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
    std::fprintf(stderr, "overworld_mobs_o3_tests failed at line %d: %s\n",
                 line, expr);
    std::abort();
  }
}

#define O3_CHECK(cond) require((cond), #cond, __LINE__)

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

void testWolfTameHealBreedSitTeleportTargetAngerAndNbt() {
  // Part A: Bone taming, MaxHealth=40, heal to 40, sit toggle, dye collar, meat heal & breeding.
  {
    World world;
    world.setSeed(3001);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto wolfMob = createMob(world, "minecraft:wolf");
    auto *wolf = dynamic_cast<Wolf *>(wolfMob.get());
    O3_CHECK(wolf != nullptr);
    O3_CHECK(!wolf->isTame());
    O3_CHECK(std::abs(wolf->maxHealth() - 8.0f) < 1e-4f);
    wolf->setPos({0.5, 64.0, 0.5});
    wolf->onGround = true;
    world.addEntity(wolfMob);

    auto player = spawnPlayer(world, {2.5, 64.0, 0.5}, false, "WolfOwner");
    O3_CHECK(EntitySectionManager::setUuid(*player, {11, 22, 33, 44}));
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:bone", 64));

    // Damage wolf slightly before taming to verify taming heals to 40.
    wolf->setHealth(4.0f);
    for (int i = 0; i < 64 && !wolf->isTame(); ++i) {
      wolf->interact(world, *player);
    }
    O3_CHECK(wolf->isTame());
    O3_CHECK(wolf->ownerUuid().has_value() &&
             *wolf->ownerUuid() == player->uuid);
    O3_CHECK(std::abs(wolf->maxHealth() - 40.0f) < 1e-4f);
    O3_CHECK(std::abs(wolf->health() - 40.0f) < 1e-4f);
    O3_CHECK(wolf->isOrderedToSit());
    O3_CHECK(wolf->requiresCustomPersistence());

    world.tick();
    O3_CHECK(wolf->isInSittingPose());

    // Non-owner cannot toggle sit.
    auto stranger = spawnPlayer(world, {2.5, 64.0, 2.5}, false, "Stranger");
    O3_CHECK(EntitySectionManager::setUuid(*stranger, {99, 98, 97, 96}));
    O3_CHECK(!wolf->interact(world, *stranger));
    O3_CHECK(wolf->isOrderedToSit());

    // Owner empty-hand toggles sit off and back on.
    player->setItemSlot(EquipmentSlot::MainHand, {});
    O3_CHECK(wolf->interact(world, *player));
    O3_CHECK(!wolf->isOrderedToSit());
    world.tick();
    world.tick();
    O3_CHECK(!wolf->isInSittingPose());

    // Collar dye.
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:blue_dye", 4));
    O3_CHECK(wolf->interact(world, *player));
    O3_CHECK(wolf->collarColor() == 11);
    O3_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).count == 3);

    // Meat healing (cooked_beef nutrition=8 -> heals 2 * 8 = 16 HP).
    wolf->setHealth(20.0f);
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:cooked_beef", 4));
    O3_CHECK(wolf->isFood(player->getItemBySlot(EquipmentSlot::MainHand)));
    O3_CHECK(wolf->interact(world, *player));
    O3_CHECK(wolf->health() > 20.0f);
    O3_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).count == 3);

    // Breed two full-health tamed standing wolves.
    wolf->setHealth(40.0f);
    auto mateMob = createMob(world, "minecraft:wolf");
    auto *mate = dynamic_cast<Wolf *>(mateMob.get());
    O3_CHECK(mate != nullptr);
    mate->setPos({1.5, 64.0, 0.5});
    mate->onGround = true;
    mate->tame(*player);
    mate->setCollarColor(5); // lime
    world.addEntity(mateMob);

    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:cooked_beef", 4));
    O3_CHECK(wolf->interact(world, *player));
    O3_CHECK(mate->interact(world, *player));
    O3_CHECK(wolf->isInLove() && mate->isInLove());
    O3_CHECK(wolf->canMate(*mate));

    std::shared_ptr<Wolf> pup;
    for (int t = 0; t < 120 && !pup; ++t) {
      world.tick();
      for (const auto &e : world.entities) {
        if (e.get() != wolf && e.get() != mate) {
          if (auto w = std::dynamic_pointer_cast<Wolf>(e);
              w && w->isBaby()) {
            pup = std::move(w);
            break;
          }
        }
      }
    }
    O3_CHECK(pup != nullptr);
    O3_CHECK(pup->isTame());
    O3_CHECK(pup->ownerUuid() == player->uuid);
    O3_CHECK(pup->collarColor() == 11 || pup->collarColor() == 5);
  }

  // Part B: FollowOwnerGoal teleportation (> 12 blocks) & OwnerHurtByTargetGoal.
  {
    World world;
    world.setSeed(3002);
    fillFloor(world, Blocks::STONE.defaultState(), -8, 36, 63, -8, 8);

    auto player = spawnPlayer(world, {2.5, 64.0, 0.5}, false, "Owner");
    O3_CHECK(EntitySectionManager::setUuid(*player, {1, 2, 3, 4}));

    auto wolfMob = createMob(world, "minecraft:wolf");
    auto *wolf = dynamic_cast<Wolf *>(wolfMob.get());
    O3_CHECK(wolf != nullptr);
    wolf->setPos({0.5, 64.0, 0.5});
    wolf->onGround = true;
    wolf->tame(*player);
    wolf->setOrderedToSit(false);
    world.addEntity(wolfMob);

    // Move owner 24 blocks away -> FollowOwnerGoal teleports wolf within 12 blocks.
    const Vec3 oldPos = player->position;
    player->setPos({24.5, 64.0, 0.5});
    world.synchronizeEntityAfterMove(*player, oldPos);

    bool teleported = false;
    for (int t = 0; t < 40; ++t) {
      world.tick();
      if (wolf->distanceToSqr(*player) < 144.0) {
        teleported = true;
        break;
      }
    }
    O3_CHECK(teleported);

    // OwnerHurtByTargetGoal: zombie hurts owner -> wolf targets zombie.
    auto zombieMob = createMob(world, "minecraft:zombie");
    auto *zombie = dynamic_cast<Zombie *>(zombieMob.get());
    O3_CHECK(zombie != nullptr);
    zombie->setPos({player->position.x + 2.0, 64.0, 0.5});
    zombie->onGround = true;
    zombie->setPersistenceRequired();
    world.addEntity(zombieMob);

    O3_CHECK(player->hurtServer(
        world,
        DamageSource::fromKind(DamageKind::MobAttack, zombie, zombie), 1.0f));
    bool targetedAttacker = false;
    for (int t = 0; t < 20; ++t) {
      world.tick();
      if (wolf->getTarget().get() == zombie) {
        targetedAttacker = true;
        break;
      }
    }
    O3_CHECK(targetedAttacker);
  }

  // Part C: NeutralMobState anger & NBT roundtrip (Owner, Sitting, CollarColor, AngerTime, AngryAt).
  {
    World world;
    world.setSeed(3003);
    fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);

    auto tamedMob = createMob(world, "minecraft:wolf");
    auto *tamed = dynamic_cast<Wolf *>(tamedMob.get());
    O3_CHECK(tamed != nullptr);
    O3_CHECK(EntitySectionManager::setUuid(*tamed, {70, 71, 72, 73}));
    tamed->setOwnerUuid(EntityUuid{10, 20, 30, 40});
    tamed->setTame(true, true);
    tamed->setHealth(32.0f);
    tamed->setOrderedToSit(true);
    tamed->setInSittingPose(true);
    tamed->setCollarColor(3);

    std::string err;
    nbt::Tag tamedTag = entity_codec::encodeEntityNbt(*tamed, err);
    O3_CHECK(err.empty() && tamedTag.type() == 10);
    O3_CHECK(tamedTag.get("Owner") != nullptr);
    O3_CHECK(tamedTag.get("Sitting") != nullptr &&
             tamedTag.get("Sitting")->asNumber() == 1);
    O3_CHECK(tamedTag.get("CollarColor") != nullptr &&
             tamedTag.get("CollarColor")->asNumber() == 3);

    auto tamedDecoded = entity_codec::decodeEntityNbt(world, tamedTag);
    O3_CHECK(tamedDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *tamedRestored = dynamic_cast<Wolf *>(tamedDecoded.entity.get());
    O3_CHECK(tamedRestored != nullptr);
    O3_CHECK(tamedRestored->isTame());
    O3_CHECK(tamedRestored->ownerUuid() == (EntityUuid{10, 20, 30, 40}));
    O3_CHECK(tamedRestored->isOrderedToSit());
    O3_CHECK(tamedRestored->isInSittingPose());
    O3_CHECK(tamedRestored->collarColor() == 3);
    O3_CHECK(std::abs(tamedRestored->maxHealth() - 40.0f) < 1e-4f);
    O3_CHECK(std::abs(tamedRestored->health() - 32.0f) < 1e-4f);

    // Untamed wolf anger + NBT roundtrip.
    auto angryMob = createMob(world, "minecraft:wolf");
    auto *angry = dynamic_cast<Wolf *>(angryMob.get());
    O3_CHECK(angry != nullptr);
    O3_CHECK(EntitySectionManager::setUuid(*angry, {80, 81, 82, 83}));
    angry->setPos({0.5, 64.0, 0.5});
    angry->onGround = true;
    world.addEntity(angryMob);

    auto attacker = spawnPlayer(world, {2.5, 64.0, 0.5}, false, "Attacker");
    O3_CHECK(EntitySectionManager::setUuid(*attacker, {55, 56, 57, 58}));
    O3_CHECK(angry->hurtServer(
        world,
        DamageSource::fromKind(DamageKind::PlayerAttack, attacker.get(),
                               attacker.get()),
        1.0f));
    angry->angerState().startPersistentAngerTimer(world.random, 400, 780);
    angry->angerState().persistentAngerTarget = attacker->uuid;
    world.tick();
    O3_CHECK(angry->isAngry());
    O3_CHECK(angry->angerState().remainingPersistentAngerTime > 0);
    O3_CHECK(angry->angerState().persistentAngerTarget == attacker->uuid);

    nbt::Tag angryTag = entity_codec::encodeEntityNbt(*angry, err);
    O3_CHECK(err.empty() && angryTag.type() == 10);
    O3_CHECK(angryTag.get("AngerTime") != nullptr);
    O3_CHECK(angryTag.get("AngryAt") != nullptr);

    auto angryDecoded = entity_codec::decodeEntityNbt(world, angryTag);
    O3_CHECK(angryDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *angryRestored = dynamic_cast<Wolf *>(angryDecoded.entity.get());
    O3_CHECK(angryRestored != nullptr);
    O3_CHECK(angryRestored->isAngry());
    O3_CHECK(angryRestored->angerState().persistentAngerTarget == attacker->uuid);
  }
}

void testCatAndOcelotTameTrustFallDespawnAndCreeperAvoidance() {
  // Part A: Cat fish taming, breeding, fall damage immunity, despawn rule, NBT.
  {
    World world;
    world.setSeed(3010);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto catMob = createMob(world, "minecraft:cat");
    auto *cat = dynamic_cast<Cat *>(catMob.get());
    O3_CHECK(cat != nullptr);
    cat->setPos({0.5, 64.0, 0.5});
    cat->onGround = true;
    world.addEntity(catMob);

    // Untamed despawn threshold: 2400 ticks.
    cat->tickCount = 2400;
    O3_CHECK(!cat->removeWhenFarAway(100000.0));
    cat->tickCount = 2401;
    O3_CHECK(cat->removeWhenFarAway(100000.0));

    // Fall damage immunity.
    const float catHp0 = cat->health();
    O3_CHECK(!cat->causeFallDamage(world, 50.0, 1.0f, DamageKind::Fall));
    O3_CHECK(cat->health() == catHp0);

    // Fish taming.
    auto player = spawnPlayer(world, {2.0, 64.0, 0.5}, false, "CatOwner");
    O3_CHECK(EntitySectionManager::setUuid(*player, {21, 22, 23, 24}));
    player->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:cod", 64));
    for (int i = 0; i < 64 && !cat->isTame(); ++i) {
      cat->interact(world, *player);
    }
    O3_CHECK(cat->isTame());
    O3_CHECK(cat->ownerUuid() == player->uuid);
    O3_CHECK(cat->isOrderedToSit());
    O3_CHECK(!cat->removeWhenFarAway(100000.0));

    // Tamed collar dye & standing sit toggle.
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:yellow_dye", 2));
    O3_CHECK(cat->interact(world, *player));
    O3_CHECK(cat->collarColor() == 4);
    player->setItemSlot(EquipmentSlot::MainHand, {});
    O3_CHECK(cat->interact(world, *player));
    O3_CHECK(!cat->isOrderedToSit());

    // Cat NBT roundtrip.
    O3_CHECK(EntitySectionManager::setUuid(*cat, {31, 32, 33, 34}));
    std::string err;
    nbt::Tag catTag = entity_codec::encodeEntityNbt(*cat, err);
    O3_CHECK(err.empty() && catTag.type() == 10);
    auto catDecoded = entity_codec::decodeEntityNbt(world, catTag);
    O3_CHECK(catDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *catRestored = dynamic_cast<Cat *>(catDecoded.entity.get());
    O3_CHECK(catRestored != nullptr && catRestored->isTame() &&
             catRestored->collarColor() == 4 &&
             catRestored->ownerUuid() == player->uuid);
  }

  // Part B: Ocelot fish trusting, fall immunity, despawn rule, Trusting NBT.
  {
    World world;
    world.setSeed(3011);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto ocelotMob = createMob(world, "minecraft:ocelot");
    auto *ocelot = dynamic_cast<Ocelot *>(ocelotMob.get());
    O3_CHECK(ocelot != nullptr);
    ocelot->setPos({0.5, 64.0, 0.5});
    ocelot->onGround = true;
    world.addEntity(ocelotMob);

    ocelot->tickCount = 2400;
    O3_CHECK(!ocelot->removeWhenFarAway(100000.0));
    ocelot->tickCount = 2401;
    O3_CHECK(ocelot->removeWhenFarAway(100000.0));

    const float ocHp0 = ocelot->health();
    O3_CHECK(!ocelot->causeFallDamage(world, 40.0, 1.0f, DamageKind::Fall));
    O3_CHECK(ocelot->health() == ocHp0);

    auto player = spawnPlayer(world, {2.0, 64.0, 0.5}, false, "OcelotFriend");
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:salmon", 64));
    // 26.1 Ocelot.mobInteract requires active TemptGoal and distanceToSqr < 9.
    world.tick();
    world.tick();
    for (int i = 0; i < 64 && !ocelot->isTrusting(); ++i) {
      ocelot->interact(world, *player);
    }
    O3_CHECK(ocelot->isTrusting());
    O3_CHECK(!ocelot->removeWhenFarAway(100000.0));

    O3_CHECK(EntitySectionManager::setUuid(*ocelot, {41, 42, 43, 44}));
    std::string err;
    nbt::Tag ocTag = entity_codec::encodeEntityNbt(*ocelot, err);
    O3_CHECK(err.empty() && ocTag.type() == 10);
    O3_CHECK(ocTag.get("Trusting") != nullptr &&
             ocTag.get("Trusting")->asNumber() == 1);
    auto ocDecoded = entity_codec::decodeEntityNbt(world, ocTag);
    O3_CHECK(ocDecoded.status == entity_codec::DecodeStatus::Ok);
    auto *ocRestored = dynamic_cast<Ocelot *>(ocDecoded.entity.get());
    O3_CHECK(ocRestored != nullptr && ocRestored->isTrusting());
  }

  // Part C: Creeper avoids both Cat and Ocelot via AvoidEntityGoal.
  for (const char *felineId : {"minecraft:cat", "minecraft:ocelot"}) {
    World world;
    world.setSeed(3012);
    fillFloor(world, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);

    auto feline = createMob(world, felineId);
    O3_CHECK(feline != nullptr);
    feline->setPos({0.5, 64.0, 0.5});
    feline->onGround = true;
    feline->setNoAi(true);
    feline->setPersistenceRequired();
    world.addEntity(feline);

    auto creeper = createMob(world, "minecraft:creeper");
    O3_CHECK(creeper != nullptr);
    creeper->setPos({3.0, 64.0, 0.5});
    creeper->onGround = true;
    creeper->setPersistenceRequired();
    world.addEntity(creeper);

    const double startDistSqr = creeper->distanceToSqr(*feline);
    bool fled = false;
    for (int t = 0; t < 100; ++t) {
      world.tick();
      if (creeper->distanceToSqr(*feline) > startDistSqr + 4.0) {
        fled = true;
        break;
      }
    }
    O3_CHECK(fled);
  }
}

void testRabbitHoppingBreedingAvoidanceAndNbt() {
  // Part A: RabbitJumpControl / RabbitMoveControl hopping & AvoidEntityGoal fleeing wolf/player.
  {
    World world;
    world.setSeed(3020);
    fillFloor(world, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);

    auto rabbitMob = createMob(world, "minecraft:rabbit");
    auto *rabbit = dynamic_cast<Rabbit *>(rabbitMob.get());
    O3_CHECK(rabbit != nullptr);
    O3_CHECK(dynamic_cast<RabbitJumpControl *>(&rabbit->jumpControl()) !=
             nullptr);
    O3_CHECK(dynamic_cast<RabbitMoveControl *>(&rabbit->moveControl()) !=
             nullptr);

    rabbit->setPos({0.5, 64.0, 0.5});
    rabbit->onGround = true;
    rabbit->setPersistenceRequired();
    world.addEntity(rabbitMob);

    // Nearby survival player triggers AvoidEntityGoal + hopping.
    auto player = spawnPlayer(world, {3.0, 64.0, 0.5}, false, "ScaryPlayer");
    const double startPlayerDistSqr = rabbit->distanceToSqr(*player);
    bool hopped = false;
    bool fledPlayer = false;
    for (int t = 0; t < 80; ++t) {
      world.tick();
      if (rabbit->deltaMovement.y > 0.1 || !rabbit->onGround) {
        hopped = true;
      }
      if (rabbit->distanceToSqr(*player) > startPlayerDistSqr + 4.0) {
        fledPlayer = true;
      }
      if (hopped && fledPlayer) {
        break;
      }
    }
    O3_CHECK(hopped);
    O3_CHECK(fledPlayer);

    // Also verify fleeing Wolf.
    World wolfWorld;
    wolfWorld.setSeed(3021);
    fillFloor(wolfWorld, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);
    auto rMob = createMob(wolfWorld, "minecraft:rabbit");
    auto wMob = createMob(wolfWorld, "minecraft:wolf");
    O3_CHECK(rMob != nullptr && wMob != nullptr);
    rMob->setPos({3.5, 64.0, 0.5});
    rMob->onGround = true;
    rMob->setPersistenceRequired();
    wMob->setPos({0.5, 64.0, 0.5});
    wMob->onGround = true;
    wMob->setNoAi(true);
    wMob->setPersistenceRequired();
    wolfWorld.addEntity(rMob);
    wolfWorld.addEntity(wMob);

    const double startWolfDistSqr = rMob->distanceToSqr(*wMob);
    bool fledWolf = false;
    for (int t = 0; t < 80; ++t) {
      wolfWorld.tick();
      if (rMob->distanceToSqr(*wMob) > startWolfDistSqr + 4.0) {
        fledWolf = true;
        break;
      }
    }
    O3_CHECK(fledWolf);
  }

  // Part B: Carrot breeding & RabbitType/MoreCarrotTicks NBT roundtrip.
  {
    World world;
    world.setSeed(3022);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto r1Mob = createMob(world, "minecraft:rabbit");
    auto r2Mob = createMob(world, "minecraft:rabbit");
    auto *r1 = dynamic_cast<Rabbit *>(r1Mob.get());
    auto *r2 = dynamic_cast<Rabbit *>(r2Mob.get());
    O3_CHECK(r1 != nullptr && r2 != nullptr);
    r1->setRabbitVariant(Rabbit::kVariantGold);
    r2->setRabbitVariant(Rabbit::kVariantGold);
    r1->setPos({0.5, 64.0, 0.5});
    r2->setPos({1.5, 64.0, 0.5});
    r1->onGround = true;
    r2->onGround = true;
    world.addEntity(r1Mob);
    world.addEntity(r2Mob);

    auto player = spawnPlayer(world, {12.0, 64.0, 12.0}, false, "Breeder");
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:carrot", 16));
    O3_CHECK(r1->isFood(player->getItemBySlot(EquipmentSlot::MainHand)));
    O3_CHECK(r1->interact(world, *player));
    O3_CHECK(r2->interact(world, *player));
    O3_CHECK(r1->isInLove() && r2->isInLove());

    std::shared_ptr<Rabbit> kit;
    for (int t = 0; t < 120 && !kit; ++t) {
      world.tick();
      for (const auto &e : world.entities) {
        if (e.get() != r1 && e.get() != r2) {
          if (auto rb = std::dynamic_pointer_cast<Rabbit>(e);
              rb && rb->isBaby()) {
            kit = std::move(rb);
            break;
          }
        }
      }
    }
    O3_CHECK(kit != nullptr);

    O3_CHECK(EntitySectionManager::setUuid(*r1, {51, 52, 53, 54}));
    r1->setRabbitVariant(Rabbit::kVariantSalt);
    r1->setMoreCarrotTicks(42);
    std::string err;
    nbt::Tag tag = entity_codec::encodeEntityNbt(*r1, err);
    O3_CHECK(err.empty() && tag.isCompound());
    O3_CHECK(tag.get("RabbitType") != nullptr &&
             tag.get("RabbitType")->asNumber() == Rabbit::kVariantSalt);
    O3_CHECK(tag.get("MoreCarrotTicks") != nullptr &&
             tag.get("MoreCarrotTicks")->asNumber() == 42);

    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    O3_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *restored = dynamic_cast<Rabbit *>(decoded.entity.get());
    O3_CHECK(restored != nullptr);
    O3_CHECK(restored->rabbitVariant() == Rabbit::kVariantSalt);
    O3_CHECK(restored->moreCarrotTicks() == 42);
  }
}

void testIronGolemCombatTargetingRepairImmunityAndNbt() {
  for (auto type : {"minecraft:slime", "minecraft:magma_cube",
                    "minecraft:creeper"}) {
    World arena;
    arena.setSeed(3030);
    fillFloor(arena, Blocks::STONE.defaultState(), -8, 12, 63, -8, 8);
    auto guard = createMob(arena, "minecraft:iron_golem");
    auto target = createMob(arena, type);
    target->setNoAi(true);
    target->setPersistenceRequired();
    target->setPos({4.5, 64.0, 0.5});
    guard->setPos({0.5, 64.0, 0.5});
    guard->attributes().setBaseValue(AttributeId::MovementSpeed, 0.0);
    arena.addEntity(guard);
    arena.addEntity(target);
    for (int i = 0; i < 200 && !guard->getTarget(); ++i)
      arena.tick();
    O3_CHECK((guard->getTarget() == target) ==
             (target->typeName() != "minecraft:creeper"));
  }

  World world;
  world.setSeed(3030);
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  auto golemMob = createMob(world, "minecraft:iron_golem");
  auto *golem = dynamic_cast<IronGolem *>(golemMob.get());
  O3_CHECK(golem != nullptr);
  O3_CHECK(golem->canBreatheUnderwater());
  O3_CHECK(!golem->removeWhenFarAway(100000.0));
  O3_CHECK(std::abs(golem->attributeValue(AttributeId::KnockbackResistance) -
                    1.0) < 1e-6);
  golem->setPos({0.5, 64.0, 0.5});
  golem->onGround = true;
  world.addEntity(golemMob);

  // Fall damage immunity.
  const float golemHp0 = golem->health();
  O3_CHECK(!golem->causeFallDamage(world, 80.0, 1.0f, DamageKind::Fall));
  O3_CHECK(golem->health() == golemHp0);

  // Player-created ignores player & creeper, attacks zombie, launches upward.
  auto player = spawnPlayer(world, {2.5, 64.0, 0.5}, false, "Creator");
  O3_CHECK(EntitySectionManager::setUuid(*player, {61, 62, 63, 64}));
  auto creeper = createMob(world, "minecraft:creeper");
  auto zombie = createMob(world, "minecraft:zombie");
  O3_CHECK(creeper != nullptr && zombie != nullptr);
  zombie->setPos({1.5, 64.0, 0.5});
  zombie->onGround = true;
  world.addEntity(creeper);
  world.addEntity(zombie);

  O3_CHECK(golem->canAttack(world, *player));
  golem->setPlayerCreated(true);
  O3_CHECK(!golem->canAttack(world, *player));
  O3_CHECK(!golem->canAttack(world, *creeper));
  O3_CHECK(golem->canAttack(world, *zombie));

  const float zombieHp0 = zombie->health();
  O3_CHECK(golem->doHurtTarget(world, *zombie));
  O3_CHECK(zombie->health() < zombieHp0);
  O3_CHECK(zombie->deltaMovement.y > 0.0);
  O3_CHECK(golem->attackAnimationTick() == 10);

  // Iron ingot repairs +25 HP; full health returns false without consuming ingot.
  golem->setHealth(50.0f);
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:iron_ingot", 4));
  O3_CHECK(golem->interact(world, *player));
  O3_CHECK(std::abs(golem->health() - 75.0f) < 1e-4f);
  O3_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).count == 3);
  golem->setHealth(100.0f);
  O3_CHECK(!golem->interact(world, *player));
  O3_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).count == 3);

  // PlayerCreated / AngerTime / AngryAt NBT roundtrip.
  O3_CHECK(EntitySectionManager::setUuid(*golem, {65, 66, 67, 68}));
  golem->angerState().startPersistentAngerTimer(world.random, 400, 780);
  golem->angerState().persistentAngerTarget = player->uuid;
  std::string err;
  nbt::Tag tag = entity_codec::encodeEntityNbt(*golem, err);
  O3_CHECK(err.empty() && tag.isCompound());
  O3_CHECK(tag.get("PlayerCreated") != nullptr &&
           tag.get("PlayerCreated")->asNumber() == 1);
  O3_CHECK(tag.get("AngerTime") != nullptr);
  O3_CHECK(tag.get("AngryAt") != nullptr);

  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  O3_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
  auto *restored = dynamic_cast<IronGolem *>(decoded.entity.get());
  O3_CHECK(restored != nullptr);
  O3_CHECK(restored->isPlayerCreated());
  O3_CHECK(restored->angerState().isAngry());
  O3_CHECK(restored->angerState().persistentAngerTarget == player->uuid);
}

void testSnowGolemRangedTrailWaterUltrawarmShearsAndNbt() {
  // Part A: RangedAttackGoal throws real Snowball at Monster + snow trail + mobGriefing + shears + NBT.
  {
    World world;
    world.setSeed(3040);
    fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

    auto sgMob = createMob(world, "minecraft:snow_golem");
    auto *sg = dynamic_cast<SnowGolem *>(sgMob.get());
    O3_CHECK(sg != nullptr);
    O3_CHECK(sg->hasPumpkin());
    O3_CHECK(sg->isSensitiveToWater());
    O3_CHECK(!sg->removeWhenFarAway(100000.0));
    sg->setPos({0.5, 64.0, 0.5});
    sg->onGround = true;
    world.addEntity(sgMob);

    // mobGriefing=false leaves no snow.
    world.rules.mobGriefing = false;
    world.tick();
    O3_CHECK(world.getBlock(Pos{0, 64, 0}).isAir());

    // mobGriefing=true places snow trail under feet.
    world.rules.mobGriefing = true;
    world.tick();
    O3_CHECK(world.getBlock(Pos{0, 64, 0}).is(Blocks::SNOW));

    // Spawn zombie within 10 blocks -> SnowGolem throws real Snowball.
    auto zombie = createMob(world, "minecraft:zombie");
    O3_CHECK(zombie != nullptr);
    zombie->setPos({6.5, 64.0, 0.5});
    zombie->onGround = true;
    zombie->setNoAi(true);
    zombie->setPersistenceRequired();
    world.addEntity(zombie);

    bool threwSnowball = false;
    for (int t = 0; t < 80; ++t) {
      world.tick();
      for (const auto &e : world.entities) {
        if (dynamic_cast<Snowball *>(e.get()) != nullptr) {
          threwSnowball = true;
          break;
        }
      }
      if (threwSnowball) {
        break;
      }
    }
    O3_CHECK(threwSnowball);

    // Shears remove pumpkin and drop minecraft:carved_pumpkin.
    auto player = spawnPlayer(world, {2.0, 64.0, 0.5}, false, "Shearer");
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:shears", 1));
    O3_CHECK(sg->interact(world, *player));
    O3_CHECK(!sg->hasPumpkin());

    bool droppedPumpkin = false;
    for (const auto &e : world.entities) {
      if (const auto *itemEnt = dynamic_cast<const ItemEntity *>(e.get())) {
        if (itemEnt->item.id() == "minecraft:carved_pumpkin") {
          droppedPumpkin = true;
          break;
        }
      }
    }
    O3_CHECK(droppedPumpkin);

    // Pumpkin NBT roundtrip.
    O3_CHECK(EntitySectionManager::setUuid(*sg, {75, 76, 77, 78}));
    std::string err;
    nbt::Tag tag = entity_codec::encodeEntityNbt(*sg, err);
    O3_CHECK(err.empty() && tag.isCompound());
    O3_CHECK(tag.get("Pumpkin") != nullptr &&
             tag.get("Pumpkin")->asNumber() == 0);
    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    O3_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *restored = dynamic_cast<SnowGolem *>(decoded.entity.get());
    O3_CHECK(restored != nullptr && !restored->hasPumpkin());
  }

  // Part B: Water damage (isSensitiveToWater).
  {
    World world;
    world.setSeed(3041);
    fillBox(world, Blocks::STONE.defaultState(), -4, 4, 59, 64, -4, 4);
    fillBox(world, Blocks::WATER.defaultState(), -2, 2, 60, 63, -2, 2);

    auto sgMob = createMob(world, "minecraft:snow_golem");
    auto *sg = dynamic_cast<SnowGolem *>(sgMob.get());
    O3_CHECK(sg != nullptr);
    sg->setPos({0.5, 61.0, 0.5});
    world.addEntity(sgMob);

    const float hp0 = sg->health();
    for (int t = 0; t < 15; ++t) {
      world.tick();
    }
    O3_CHECK(sg->health() < hp0);
  }

  // Part C: Ultrawarm dimension melt damage.
  {
    World netherWorld(netherDimensionType(), 1000000, "minecraft:the_nether");
    netherWorld.setSeed(3042);
    fillFloor(netherWorld, Blocks::NETHERRACK.defaultState(), -6, 6, 63, -6, 6);

    auto sgMob = createMob(netherWorld, "minecraft:snow_golem");
    auto *sg = dynamic_cast<SnowGolem *>(sgMob.get());
    O3_CHECK(sg != nullptr);
    sg->setPos({0.5, 64.0, 0.5});
    sg->onGround = true;
    netherWorld.addEntity(sgMob);

    const float hp0 = sg->health();
    for (int t = 0; t < 15; ++t) {
      netherWorld.tick();
    }
    O3_CHECK(sg->health() < hp0);
  }
}

} // namespace

int main() {
  testWolfTameHealBreedSitTeleportTargetAngerAndNbt();
  testCatAndOcelotTameTrustFallDespawnAndCreeperAvoidance();
  testRabbitHoppingBreedingAvoidanceAndNbt();
  testIronGolemCombatTargetingRepairImmunityAndNbt();
  testSnowGolemRangedTrailWaterUltrawarmShearsAndNbt();
  std::cout << "All overworld_mobs_o3_tests passed!\n";
  return 0;
}
