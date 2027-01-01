#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"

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
    std::fprintf(stderr, "end_mobs_tests failed at line %d: %s\n", line, expr);
    std::abort();
  }
}

#define E1_CHECK(cond) require((cond), #cond, __LINE__)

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

const nbt::Tag *findTag(const nbt::Tag &compound, std::string_view key) {
  return compound.get(key);
}

// ===========================================================================
// 1. ShulkerBullet
// ===========================================================================
void testShulkerBulletHomingHitAndNbt() {
  // 1a. Manhattan homing (selectNextMoveDirection) + axisOf mapping.
  {
    E1_CHECK(ShulkerBullet::axisOf(Direction::West) == ShulkerBullet::Axis::X);
    E1_CHECK(ShulkerBullet::axisOf(Direction::East) == ShulkerBullet::Axis::X);
    E1_CHECK(ShulkerBullet::axisOf(Direction::Down) == ShulkerBullet::Axis::Y);
    E1_CHECK(ShulkerBullet::axisOf(Direction::Up) == ShulkerBullet::Axis::Y);
    E1_CHECK(ShulkerBullet::axisOf(Direction::North) == ShulkerBullet::Axis::Z);
    E1_CHECK(ShulkerBullet::axisOf(Direction::South) == ShulkerBullet::Axis::Z);

    World world;
    world.setSeed(101);
    world.setDifficulty(Difficulty::Normal);
    loadArea(world, -16, 16, -16, 16);

    auto owner = createMob(world, "minecraft:shulker");
    E1_CHECK(owner != nullptr);
    owner->setPos({0.5, 64.0, 0.5});
    world.addEntity(owner);

    auto target = spawnPlayer(world, {10.5, 68.0, 10.5});
    // Block East of bullet so X-axis is blocked; avoid Y-axis -> must pick South (+Z).
    world.setBlock(Pos{1, 64, 0}, Blocks::END_STONE.defaultState(), 18);

    ShulkerBullet bullet(world, *owner, *target, ShulkerBullet::Axis::Y);
    E1_CHECK(bullet.currentMoveDirection().has_value());
    E1_CHECK(*bullet.currentMoveDirection() == Direction::South);
    E1_CHECK(bullet.flightSteps() >= 10 && bullet.flightSteps() <= 50);
    E1_CHECK(bullet.targetDeltaZ() > 0.0);

    // Close-range (< 2.0 blocks to target center) clears discrete move direction.
    auto closeTarget = spawnPlayer(world, {0.5, 64.5, 1.5}, false, "Close");
    ShulkerBullet closeBullet(world, *owner, *closeTarget,
                              ShulkerBullet::Axis::Y);
    E1_CHECK(!closeBullet.currentMoveDirection().has_value());
    E1_CHECK(closeBullet.targetDeltaZ() > 0.0);
  }

  // 1b. Hits LivingEntity for 4.0f damage + Levitation (200 ticks, amp 0).
  {
    World world;
    world.setSeed(102);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::END_STONE.defaultState(), -16, 16, 63, -16, 16);

    auto owner = createMob(world, "minecraft:shulker");
    E1_CHECK(owner != nullptr);
    owner->setPos({0.5, 64.0, 0.5});
    owner->setNoAi(true);
    world.addEntity(owner);

    auto victim = spawnPlayer(world, {4.5, 64.0, 0.5});
    const float initialHp = victim->health();

    auto bullet = std::make_shared<ShulkerBullet>(
        world, *owner, *victim, ShulkerBullet::Axis::Y);
    bullet->setPos({2.5, 65.0, 0.5});
    bullet->setDeltaMovement({0.6, 0.0, 0.0});
    world.addEntity(bullet);

    for (int t = 0; t < 30 && !bullet->isRemoved(); ++t) {
      world.tick();
    }
    E1_CHECK(bullet->isRemoved());
    E1_CHECK(std::abs(victim->health() - (initialHp - 4.0f)) < 1.0e-4f);
    const MobEffectInstance *lev = victim->getEffect(MobEffectId::Levitation);
    E1_CHECK(lev != nullptr);
    E1_CHECK(lev->amplifier == 0);
    E1_CHECK(lev->duration >= 180 && lev->duration <= 200);
  }

  // 1c. Destroyed on any attack (hurtServer & hurt) and despawns on Peaceful.
  {
    World world;
    world.setDifficulty(Difficulty::Normal);
    loadArea(world, -16, 16, -16, 16);

    auto attacker = spawnPlayer(world, {0.5, 64.0, 0.5});
    auto b1 = std::make_shared<ShulkerBullet>();
    b1->setPos({2.5, 65.0, 0.5});
    world.addEntity(b1);
    E1_CHECK(b1->isPickable());
    E1_CHECK(!b1->isOnFire());
    E1_CHECK(b1->hurtServer(
        world, DamageSource::fromKind(DamageKind::PlayerAttack, attacker.get(),
                                      attacker.get()),
        1.0f));
    E1_CHECK(b1->isRemoved());

    auto b2 = std::make_shared<ShulkerBullet>();
    b2->setPos({3.5, 65.0, 0.5});
    world.addEntity(b2);
    E1_CHECK(b2->hurt(world, DamageKind::Generic, 0.5f));
    E1_CHECK(b2->isRemoved());

    world.setDifficulty(Difficulty::Peaceful);
    auto b3 = std::make_shared<ShulkerBullet>();
    b3->setPos({4.5, 65.0, 0.5});
    world.addEntity(b3);
    world.tick();
    E1_CHECK(b3->isRemoved());
  }

  // 1d. NBT roundtrip (Steps, TXD, TYD, TZD, Dir, Target) & factory wiring.
  {
    E1_CHECK(canCreateEntityById("minecraft:shulker_bullet"));

    World world;
    world.setSeed(104);
    world.setDifficulty(Difficulty::Normal);
    loadArea(world, -16, 16, -16, 16);

    auto owner = createMob(world, "minecraft:shulker");
    owner->setPos({0.5, 64.0, 0.5});
    owner->setNoAi(true);
    world.addEntity(owner);

    auto target = spawnPlayer(world, {12.5, 66.0, 0.5});
    E1_CHECK(EntitySectionManager::setUuid(*target, {11, 22, 33, 44}));

    auto bullet = std::make_shared<ShulkerBullet>(
        world, *owner, *target, ShulkerBullet::Axis::Y);
    bullet->uuid = {55, 66, 77, 88};
    const auto expectedDir = bullet->currentMoveDirection();
    const int expectedSteps = bullet->flightSteps();
    const double expectedTxd = bullet->targetDeltaX();
    const double expectedTyd = bullet->targetDeltaY();
    const double expectedTzd = bullet->targetDeltaZ();

    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(*bullet, err);
    E1_CHECK(tag.isCompound());
    E1_CHECK(findTag(tag, "Steps") != nullptr);
    E1_CHECK(findTag(tag, "TXD") != nullptr);
    E1_CHECK(findTag(tag, "TYD") != nullptr);
    E1_CHECK(findTag(tag, "TZD") != nullptr);
    E1_CHECK(findTag(tag, "Target") != nullptr);
    if (expectedDir.has_value()) {
      E1_CHECK(findTag(tag, "Dir") != nullptr);
    }

    const auto decoded = entity_codec::decodeEntityNbt(world, tag);
    E1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto restored = std::dynamic_pointer_cast<ShulkerBullet>(decoded.entity);
    E1_CHECK(restored != nullptr);
    E1_CHECK(restored->flightSteps() == expectedSteps);
    E1_CHECK(std::abs(restored->targetDeltaX() - expectedTxd) < 1.0e-9);
    E1_CHECK(std::abs(restored->targetDeltaY() - expectedTyd) < 1.0e-9);
    E1_CHECK(std::abs(restored->targetDeltaZ() - expectedTzd) < 1.0e-9);
    E1_CHECK(restored->currentMoveDirection() == expectedDir);
    E1_CHECK(restored->targetUuid().has_value());
    E1_CHECK(*restored->targetUuid() == target->uuid);

    world.addEntity(restored);
    world.tick();
    E1_CHECK(restored->finalTarget().get() == target.get());
  }

  std::cout << "end_mobs shulker_bullet=1" << std::endl;
}

// ===========================================================================
// 2. Shulker
// ===========================================================================
void testShulkerCollisionPeekArmorAndDeflection() {
  World world;
  world.setSeed(201);
  world.setDifficulty(Difficulty::Normal);
  fillFloor(world, Blocks::END_STONE.defaultState(), -16, 16, 63, -16, 16);

  auto mob = createMob(world, "minecraft:shulker");
  E1_CHECK(mob != nullptr);
  auto shulker = std::dynamic_pointer_cast<Shulker>(mob);
  E1_CHECK(shulker != nullptr);
  shulker->setPos(0.5, 64.0, 0.5);
  shulker->setNoAi(true);
  world.addEntity(shulker);

  // Hard collision & non-pushable.
  E1_CHECK(shulker->canBeCollidedWith());
  E1_CHECK(!shulker->isPushable());
  E1_CHECK(!shulker->removeWhenFarAway(100000.0));
  E1_CHECK(shulker->isClosed());
  E1_CHECK(std::abs((shulker->getPhysicalAabb().maxY -
                     shulker->getPhysicalAabb().minY) -
                    1.0) < 1.0e-5);
  E1_CHECK(std::abs(shulker->attributeValue(AttributeId::Armor) - 20.0) < 1.0e-5);

  // Hard collider appears in World::collectEntityCollisions.
  std::vector<ShapeBox> colliders;
  world.collectEntityCollisions(nullptr, Aabb{0.0, 63.5, 0.0, 1.0, 65.5, 1.0},
                                colliders);
  E1_CHECK(!colliders.empty());

  // Closed shell deflects Arrow.
  auto shooter = spawnPlayer(world, {6.5, 64.0, 0.5});
  auto arrow = std::make_shared<Arrow>();
  arrow->setPos({0.5, 64.5, 2.5});
  arrow->setDeltaMovement({0.0, 0.0, -1.0});
  arrow->setOwner(shooter.get());
  world.addEntity(arrow);
  E1_CHECK(!shulker->hurtServer(
      world, DamageSource::fromKind(DamageKind::Projectile, shooter.get(),
                                    arrow.get()),
      6.0f));
  E1_CHECK(shulker->health() == shulker->maxHealth());

  // Dynamic peek AABB expansion (0 -> 100 expands height 1.0 -> 1.5),
  // removes +20 Armor modifier, and pushes entity standing on top.
  auto riderBoxEntity = createMob(world, "minecraft:pig");
  E1_CHECK(riderBoxEntity != nullptr);
  riderBoxEntity->setPos({0.5, 65.0, 0.5});
  riderBoxEntity->setNoAi(true);
  riderBoxEntity->setNoGravity(true);
  world.addEntity(riderBoxEntity);
  const double startY = riderBoxEntity->position.y;

  shulker->setRawPeekAmount(100);
  E1_CHECK(!shulker->isClosed());
  E1_CHECK(std::abs(shulker->attributeValue(AttributeId::Armor)) < 1.0e-5);

  for (int t = 0; t < 25; ++t) {
    world.tick();
  }
  const Aabb openBox = shulker->getPhysicalAabb();
  E1_CHECK(std::abs((openBox.maxY - openBox.minY) - 2.0) < 1.0e-4);
  E1_CHECK(std::abs((shulker->boundingBox().maxY - shulker->boundingBox().minY) -
                    2.0) < 1.0e-4);
  E1_CHECK(riderBoxEntity->position.y >= startY + 0.99);

  // Half peek (50 -> physPeek = 0.5) gives height 1.5.
  shulker->setRawPeekAmount(50);
  for (int t = 0; t < 15; ++t) {
    world.tick();
  }
  const Aabb halfOpenBox = shulker->getPhysicalAabb();
  E1_CHECK(std::abs((halfOpenBox.maxY - halfOpenBox.minY) - 1.5) < 1.0e-4);

  // Open shell takes damage from Arrow.
  E1_CHECK(shulker->hurtServer(
      world, DamageSource::fromKind(DamageKind::Projectile, shooter.get(),
                                    arrow.get()),
      6.0f));
  E1_CHECK(shulker->health() < shulker->maxHealth());

  // Closing restores +20 Armor modifier.
  shulker->setRawPeekAmount(0);
  E1_CHECK(std::abs(shulker->attributeValue(AttributeId::Armor) - 20.0) < 1.0e-5);

  std::cout << "end_mobs shulker_peek_armor_arrow=1" << std::endl;
}

void testShulkerAttackTeleportDuplicateAndNbt() {
  // 2a. ShulkerAttackGoal opens shell and fires a real ShulkerBullet at player.
  {
    World world;
    world.setSeed(202);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::END_STONE.defaultState(), -16, 16, 63, -16, 16);

    auto shulker = std::dynamic_pointer_cast<Shulker>(
        createMob(world, "minecraft:shulker"));
    E1_CHECK(shulker != nullptr);
    shulker->setPos(0.5, 64.0, 0.5);
    world.addEntity(shulker);

    auto player = spawnPlayer(world, {6.5, 64.0, 0.5}, false, "TargetPlayer");

    bool bulletFired = false;
    for (int t = 0; t < 60; ++t) {
      world.tick();
      for (const auto &e : world.entities) {
        if (auto *b = dynamic_cast<ShulkerBullet *>(e.get())) {
          if (b->getOwner(world) == shulker.get()) {
            bulletFired = true;
            E1_CHECK(b->finalTarget().get() == player.get());
            break;
          }
        }
      }
      if (bulletFired)
        break;
    }
    E1_CHECK(shulker->getTarget().get() == player.get());
    E1_CHECK(shulker->getRawPeekAmount() == 100);
    E1_CHECK(bulletFired);
  }

  // 2b. Supporting block broken -> teleportSomewhere moves to valid attachable surface.
  {
    World world;
    world.setSeed(203);
    world.setDifficulty(Difficulty::Normal);
    loadArea(world, -16, 16, -16, 16);

    // Dense platform grid around (0,64,0) so teleportSomewhere reliably finds a
    // valid attachable surface, while breaking (0,63,0) leaves (0,64,0) unsupported.
    for (int x = -8; x <= 8; ++x) {
      for (int z = -8; z <= 8; ++z) {
        if (x == 0 && z == 0)
          continue;
        world.setBlock(Pos{x, 63, z}, Blocks::END_STONE.defaultState(), 18);
        world.setBlock(Pos{x, 66, z}, Blocks::END_STONE.defaultState(), 18);
      }
    }
    world.setBlock(Pos{0, 63, 0}, Blocks::END_STONE.defaultState(), 18);

    auto shulker = std::dynamic_pointer_cast<Shulker>(
        createMob(world, "minecraft:shulker"));
    E1_CHECK(shulker != nullptr);
    shulker->setPos(0.5, 64.0, 0.5);
    world.addEntity(shulker);
    E1_CHECK(shulker->canStayAt(world, Pos{0, 64, 0}, Direction::Down));

    // Break supporting block -> !canStayAt -> tick triggers findNewAttachment/teleportSomewhere.
    world.setBlock(Pos{0, 63, 0}, Blocks::AIR.defaultState(), 18);
    E1_CHECK(!shulker->canStayAt(world, Pos{0, 64, 0}, Direction::Down));

    for (int t = 0; t < 10 && shulker->blockPosition() == (Pos{0, 64, 0}); ++t) {
      world.tick();
    }
    E1_CHECK(shulker->blockPosition() != (Pos{0, 64, 0}));
    E1_CHECK(shulker->canStayAt(world, shulker->blockPosition(),
                                shulker->getAttachFace()));
  }

  // 2c. hitByShulkerBullet duplication while open (spawns same-color Shulker).
  {
    World world;
    world.setSeed(204);
    world.setDifficulty(Difficulty::Normal);
    loadArea(world, -16, 16, -16, 16);
    for (int y : {57, 60, 63, 66, 69}) {
      for (int x = -8; x <= 8; ++x) {
        for (int z = -8; z <= 8; ++z) {
          world.setBlock(Pos{x, y, z}, Blocks::END_STONE.defaultState(), 18);
        }
      }
    }

    auto shulker = std::dynamic_pointer_cast<Shulker>(
        createMob(world, "minecraft:shulker"));
    E1_CHECK(shulker != nullptr);
    shulker->setPos(0.5, 64.0, 0.5);
    shulker->setColor(11);
    shulker->setRawPeekAmount(100);
    world.addEntity(shulker);
    const Vec3 oldPos = shulker->position;

    auto bullet = std::make_shared<ShulkerBullet>();
    bullet->setPos({0.5, 64.5, 0.5});
    world.addEntity(bullet);

    const bool hurtOk = shulker->hurtServer(
        world, DamageSource::fromKind(DamageKind::Projectile, nullptr,
                                      bullet.get()),
        4.0f);
    E1_CHECK(hurtOk);
    E1_CHECK((shulker->position - oldPos).lengthSqr() > 1.0e-6);
    E1_CHECK(shulker->isClosed());

    std::vector<std::shared_ptr<Shulker>> shulkers;
    for (const auto &e : world.entities) {
      if (auto s = std::dynamic_pointer_cast<Shulker>(e)) {
        shulkers.push_back(std::move(s));
      }
    }
    E1_CHECK(shulkers.size() == 2);
    std::shared_ptr<Shulker> baby;
    for (const auto &s : shulkers) {
      if (s.get() != shulker.get()) {
        baby = s;
      }
    }
    E1_CHECK(baby != nullptr);
    E1_CHECK(baby->getColor() == 11);
    E1_CHECK(baby->blockPosition() == (Pos{0, 64, 0}));

    // Closed shulker hit by ShulkerBullet does NOT duplicate.
    E1_CHECK(baby->isClosed());
    E1_CHECK(baby->hurtServer(
        world, DamageSource::fromKind(DamageKind::Projectile, nullptr,
                                      bullet.get()),
        4.0f));
    int countAfterClosedHit = 0;
    for (const auto &e : world.entities) {
      if (dynamic_cast<const Shulker *>(e.get()) != nullptr) {
        ++countAfterClosedHit;
      }
    }
    E1_CHECK(countAfterClosedHit == 2);
  }

  // 2d. AttachFace, Peek, Color NBT roundtrip.
  {
    World world;
    auto shulker = std::dynamic_pointer_cast<Shulker>(
        createMob(world, "minecraft:shulker"));
    E1_CHECK(shulker != nullptr);
    E1_CHECK(EntitySectionManager::setUuid(*shulker, {91, 92, 93, 94}));
    shulker->setPos(2.5, 64.0, 3.5);
    shulker->setAttachFace(Direction::North);
    shulker->setRawPeekAmount(50);
    shulker->setColor(10);

    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(*shulker, err);
    E1_CHECK(tag.isCompound());
    E1_CHECK(findTag(tag, "AttachFace") != nullptr);
    E1_CHECK(findTag(tag, "Peek") != nullptr);
    E1_CHECK(findTag(tag, "Color") != nullptr);

    const auto decoded = entity_codec::decodeEntityNbt(world, tag);
    E1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto restored = std::dynamic_pointer_cast<Shulker>(decoded.entity);
    E1_CHECK(restored != nullptr);
    E1_CHECK(restored->getAttachFace() == Direction::North);
    E1_CHECK(restored->getRawPeekAmount() == 50);
    E1_CHECK(restored->getColor() == 10);
    E1_CHECK(std::abs(restored->attributeValue(AttributeId::Armor)) < 1.0e-5);
  }

  std::cout << "end_mobs shulker_ai_tp_dup_nbt=1" << std::endl;
}

// ===========================================================================
// 3. Endermite + Enderman vs Endermite cross-mob interaction
// ===========================================================================
void testEndermiteLifetimeAttackAndEndermanInteraction() {
  // 3a. Lifetime increment, >= 2400 discard, NBT roundtrip, persistenceRequired.
  {
    World world;
    world.setSeed(301);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::END_STONE.defaultState(), -16, 16, 63, -16, 16);

    auto mite = std::dynamic_pointer_cast<Endermite>(
        createMob(world, "minecraft:endermite"));
    E1_CHECK(mite != nullptr);
    E1_CHECK(EntitySectionManager::setUuid(*mite, {31, 32, 33, 34}));
    mite->setPos({0.5, 64.0, 0.5});
    mite->setNoAi(true);
    world.addEntity(mite);

    for (int t = 0; t < 10; ++t) {
      world.tick();
    }
    E1_CHECK(mite->life() == 10);
    E1_CHECK(!mite->isRemoved());

    mite->setLife(2395);
    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(*mite, err);
    E1_CHECK(tag.isCompound());
    const nbt::Tag *ltTag = findTag(tag, "Lifetime");
    E1_CHECK(ltTag != nullptr && ltTag->asNumber() == 2395);

    const auto decoded = entity_codec::decodeEntityNbt(world, tag);
    E1_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto restored = std::dynamic_pointer_cast<Endermite>(decoded.entity);
    E1_CHECK(restored != nullptr);
    E1_CHECK(restored->life() == 2395);

    mite->discard();
    world.addEntity(restored);
    for (int t = 0; t < 4; ++t) {
      world.tick();
    }
    E1_CHECK(restored->life() == 2399);
    E1_CHECK(!restored->isRemoved());
    world.tick();
    E1_CHECK(restored->isRemoved());

    // persistenceRequired freezes life_ and keeps Endermite alive indefinitely.
    auto persistentMite = std::dynamic_pointer_cast<Endermite>(
        createMob(world, "minecraft:endermite"));
    E1_CHECK(persistentMite != nullptr);
    persistentMite->setPos({2.5, 64.0, 2.5});
    persistentMite->setPersistenceRequired();
    persistentMite->setLife(2399);
    world.addEntity(persistentMite);
    for (int t = 0; t < 50; ++t) {
      world.tick();
    }
    E1_CHECK(!persistentMite->isRemoved());
    E1_CHECK(persistentMite->life() == 2399);
  }

  // 3b. Endermite attacks survival player via MeleeAttackGoal.
  {
    World world;
    world.setSeed(302);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::END_STONE.defaultState(), -16, 16, 63, -16, 16);

    auto mite = std::dynamic_pointer_cast<Endermite>(
        createMob(world, "minecraft:endermite"));
    E1_CHECK(mite != nullptr);
    mite->setPos({0.5, 64.0, 0.5});
    world.addEntity(mite);

    auto player = spawnPlayer(world, {2.5, 64.0, 0.5}, false, "Victim");
    const float startHp = player->health();

    for (int t = 0; t < 80 && player->health() == startHp; ++t) {
      world.tick();
    }
    E1_CHECK(mite->getTarget().get() == player.get());
    E1_CHECK(player->health() < startHp);
  }

  // 3c. Cross-mob interaction: Enderman targets and attacks nearby Endermite.
  {
    World world;
    world.setSeed(303);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::END_STONE.defaultState(), -16, 16, 63, -16, 16);

    auto enderman = std::dynamic_pointer_cast<Enderman>(
        createMob(world, "minecraft:enderman"));
    auto mite = std::dynamic_pointer_cast<Endermite>(
        createMob(world, "minecraft:endermite"));
    E1_CHECK(enderman != nullptr && mite != nullptr);

    enderman->setPos({0.5, 64.0, 0.5});
    mite->setPos({3.5, 64.0, 0.5});
    mite->setNoAi(true);
    world.addEntity(enderman);
    world.addEntity(mite);
    const float miteStartHp = mite->health();

    for (int t = 0; t < 80 && !mite->isRemoved() && mite->health() == miteStartHp;
         ++t) {
      world.tick();
    }
    E1_CHECK(enderman->getTarget().get() == mite.get() ||
             mite->health() < miteStartHp || mite->isRemoved());
    for (int t = 0; t < 60 && !mite->isRemoved(); ++t) {
      world.tick();
    }
    E1_CHECK(mite->health() < miteStartHp || mite->isRemoved());
  }

  std::cout << "end_mobs endermite_and_enderman=1" << std::endl;
}

} // namespace

int main() {
  testShulkerBulletHomingHitAndNbt();
  testShulkerCollisionPeekArmorAndDeflection();
  testShulkerAttackTeleportDuplicateAndNbt();
  testEndermiteLifetimeAttackAndEndermanInteraction();
  std::cout << "end_mobs_tests: all tests passed" << std::endl;
  return 0;
}
