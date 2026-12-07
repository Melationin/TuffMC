#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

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
    std::fprintf(stderr, "wave1b_mobs_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define W1B_CHECK(cond) require((cond), #cond, __LINE__)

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

std::vector<std::shared_ptr<Entity>> findByType(World &world,
                                                std::string_view typeId) {
  std::vector<std::shared_ptr<Entity>> out;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && e->typeName() == typeId)
      out.push_back(e);
  }
  return out;
}

// ===========================================================================
// 1. Breeze + BreezeWindCharge + ProjectileDeflection
// ===========================================================================
void testBreezeAndWindCharge() {
  World world;
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);

  auto mob = createMob(world, "minecraft:breeze");
  auto breeze = std::dynamic_pointer_cast<Breeze>(mob);
  W1B_CHECK(breeze != nullptr);
  W1B_CHECK(breeze->typeName() == "minecraft:breeze");
  W1B_CHECK(breeze->maxHealth() == 30.0f);
  W1B_CHECK(breeze->health() == 30.0f);
  W1B_CHECK(std::abs(breeze->attributeValue(AttributeId::MovementSpeed) -
                     0.63) < 1e-6);
  W1B_CHECK(std::abs(breeze->attributeValue(AttributeId::FollowRange) -
                     24.0) < 1e-6);
  W1B_CHECK(std::abs(breeze->attributeValue(AttributeId::AttackDamage) -
                     3.0) < 1e-6);

  breeze->setPos(0.5, 64.0, 0.5);
  breeze->onGround = true;
  breeze->setPersistenceRequired();
  breeze->setNoAi(true);
  world.addEntity(breeze);

  // Deflects normal projectiles in REVERSE and does NOT deflect wind charges.
  auto shooter = std::make_shared<ServerPlayer>(world);
  shooter->creative = false;
  shooter->setPos(0.5, 64.0, 6.5);
  shooter->onGround = true;
  world.addEntity(shooter);

  auto arrow = std::make_shared<Arrow>();
  W1B_CHECK(breeze->deflection(*arrow) == ProjectileDeflection::Reverse);
  {
    WindCharge playerCharge;
    BreezeWindCharge breezeCharge;
    W1B_CHECK(breeze->deflection(playerCharge) == ProjectileDeflection::None);
    W1B_CHECK(breeze->deflection(breezeCharge) == ProjectileDeflection::None);
  }

  arrow->setOwner(shooter.get());
  arrow->setPos(0.5, 65.0, 2.5);
  arrow->shoot(world, 0.0, 0.0, -1.0, 1.5f, 0.0f);
  world.addEntity(arrow);

  bool sawDeflected = false;
  for (int i = 0; i < 10; ++i) {
    world.tick();
    // Passive deflection (Breeze) reverses velocity while preserving original
    // owner per Projectile.deflect (Projectile.java:250).
    if (arrow->getOwner(world) == shooter.get() && arrow->deltaMovement.z > 0.0) {
      sawDeflected = true;
      break;
    }
  }
  W1B_CHECK(sawDeflected);
  W1B_CHECK(breeze->health() == 30.0f);
  arrow->discard();

  // Immune to damage caused by another Breeze.
  auto otherBreeze = std::make_shared<Breeze>();
  otherBreeze->setPos(10.5, 64.0, 10.5);
  otherBreeze->setNoAi(true);
  world.addEntity(otherBreeze);
  W1B_CHECK(!breeze->hurtServer(
      world, DamageSource::fromKind(DamageKind::MobAttack, otherBreeze.get()),
      6.0f));
  W1B_CHECK(breeze->health() == 30.0f);
  otherBreeze->discard();

  // Re-enable AI -> fires BreezeWindCharge at nearby survival player.
  breeze->setNoAi(false);
  shooter->setPos(0.5, 64.0, 7.5);
  shooter->onGround = true;
  bool spawnedCharge = false;
  for (int i = 0; i < 90; ++i) {
    world.tick();
    if (!findByType(world, "minecraft:breeze_wind_charge").empty()) {
      spawnedCharge = true;
      break;
    }
  }
  W1B_CHECK(spawnedCharge);

  // Direct hit + radius 3.0 burst knockback + wind-triggerable redstone toggle
  // without breaking blocks.
  for (auto &c : findByType(world, "minecraft:breeze_wind_charge"))
    c->discard();
  breeze->discard();
  shooter->discard();

  world.setBlock(Pos{-8, 63, 0}, Blocks::STONE.defaultState(), 3);
  world.setBlock(Pos{-8, 63, -2}, Blocks::STONE.defaultState(), 3);
  world.setBlock(Pos{-9, 64, 0}, Blocks::STONE.defaultState(), 3);
  world.setBlock(Pos{-7, 64, 0},
                 Blocks::OAK_TRAPDOOR.defaultState().with("open", "false"), 3);
  world.setBlock(
      Pos{-8, 64, -2},
      Blocks::LEVER.defaultState().with("face", "floor").with("powered", "false"),
      18);

  auto targetMob =
      std::dynamic_pointer_cast<Mob>(createMob(world, "minecraft:cow"));
  W1B_CHECK(targetMob != nullptr);
  targetMob->setNoAi(true);
  targetMob->setPos(-7.5, 64.0, 0.5);
  targetMob->onGround = true;
  world.addEntity(targetMob);
  const float targetHpBefore = targetMob->health();

  auto burstCharge = std::make_shared<BreezeWindCharge>();
  burstCharge->setPos(-7.5, 64.2, -1.5);
  burstCharge->shoot(world, 0.0, 0.0, 1.0, 1.5f, 0.0f);
  world.addEntity(burstCharge);

  double maxTargetSpeedSqr = 0.0;
  for (int i = 0; i < 6 && !burstCharge->isRemoved(); ++i) {
    world.tick();
    maxTargetSpeedSqr =
        std::max(maxTargetSpeedSqr, targetMob->deltaMovement.lengthSqr());
  }
  W1B_CHECK(burstCharge->isRemoved());
  W1B_CHECK(std::abs((targetHpBefore - targetMob->health()) - 1.0f) < 0.01f);
  W1B_CHECK(maxTargetSpeedSqr > 0.1);
  targetMob->discard();
  W1B_CHECK(world.getBlock(Pos{-7, 64, 0}).getView("open") == "true");
  W1B_CHECK(world.getBlock(Pos{-8, 64, -2}).getView("powered") == "true");
  W1B_CHECK(world.getBlock(Pos{-9, 64, 0}).is(Blocks::STONE));
  W1B_CHECK(world.getBlock(Pos{-8, 63, 0}).is(Blocks::STONE));

  // NBT round-trip for BreezeWindCharge and Breeze.
  {
    BreezeWindCharge srcCharge;
    srcCharge.setPos(1.5, 70.0, -2.5);
    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(srcCharge, err);
    W1B_CHECK(err.empty());
    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    W1B_CHECK(decoded.status == entity_codec::DecodeStatus::Ok &&
              std::dynamic_pointer_cast<BreezeWindCharge>(decoded.entity) !=
                  nullptr);

    Breeze srcBreeze;
    srcBreeze.setPos(2.5, 64.0, 2.5);
    srcBreeze.setHealth(19.0f);
    const nbt::Tag bTag = entity_codec::encodeEntityNbt(srcBreeze, err);
    W1B_CHECK(err.empty());
    auto decodedB = entity_codec::decodeEntityNbt(world, bTag);
    auto b2 = std::dynamic_pointer_cast<Breeze>(decodedB.entity);
    W1B_CHECK(decodedB.status == entity_codec::DecodeStatus::Ok && b2 != nullptr);
    W1B_CHECK(std::abs(b2->health() - 19.0f) < 0.01f);
  }
}

// ===========================================================================
// 2. Creaking
// ===========================================================================
void testCreaking() {
  World world;
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);

  auto mob = createMob(world, "minecraft:creaking");
  auto creaking = std::dynamic_pointer_cast<Creaking>(mob);
  W1B_CHECK(creaking != nullptr);
  W1B_CHECK(creaking->maxHealth() == 1.0f);
  W1B_CHECK(creaking->health() == 1.0f);
  W1B_CHECK(std::abs(creaking->attributeValue(AttributeId::MovementSpeed) -
                     0.4) < 1e-6);
  W1B_CHECK(std::abs(creaking->attributeValue(AttributeId::FollowRange) -
                     32.0) < 1e-6);
  W1B_CHECK(std::abs(creaking->attributeValue(AttributeId::AttackDamage) -
                     3.0) < 1e-6);
  W1B_CHECK(std::abs(creaking->attributeValue(AttributeId::StepHeight) -
                     1.0625) < 1e-6);

  const Pos heartPos{0, 65, -4};
  // 26.1 `CreakingHeartBlock.hasRequiredLogs` 要求 axis 两端都是苍白橡木原木；
  // 夜间（dayTime=18000）才满足 `CREAKING_ACTIVE`，避免心被 tick 成 dormant。
  world.setBlock(heartPos.relative(Direction::Down),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  world.setBlock(heartPos.relative(Direction::Up),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  world.setDayTime(18000);
  world.setBlock(
      heartPos,
      Blocks::CREAKING_HEART.defaultState().with("creaking_heart_state",
                                               "awake"),
      18);

  creaking->setPos(0.5, 64.0, 0.5);
  creaking->onGround = true;
  creaking->setTransient(heartPos);
  world.addEntity(creaking);
  if (auto heartBe = creakingHeartEntityAt(world, heartPos)) {
    heartBe->creakingUuid = creaking->uuid;
  }

  // Survival player looking at Creaking within 12 blocks -> freezes + activates.
  auto player = std::make_shared<ServerPlayer>(world);
  player->creative = false;
  player->setPos(0.5, 64.0, 6.5);
  player->onGround = true;
  player->yaw = 180.0f; // Looking -Z towards (0.5, 64.0, 0.5).
  player->pitch = 0.0f;
  world.addEntity(player);

  for (int i = 0; i < 25; ++i)
    world.tick();
  W1B_CHECK(creaking->isActive());
  W1B_CHECK(!creaking->canMove());
  W1B_CHECK(!creaking->isPushable());

  // Looking away -> can move again.
  player->yaw = 0.0f; // Looking +Z away.
  world.tick();
  W1B_CHECK(creaking->canMove());

  // While active, wearing Carved Pumpkin allows looking at Creaking without
  // freezing it.
  player->yaw = 180.0f;
  player->setItemSlot(EquipmentSlot::Head, ItemStack(Items::CARVED_PUMPKIN, 1));
  world.tick();
  W1B_CHECK(creaking->canMove());

  // Heart-bound Creaking resists lethal damage and fires event 66 + sway ticks.
  int event66Count = 0;
  world.observers().entityEventObserver = [&](int entityId,
                                              std::uint8_t eventId) {
    if (entityId == creaking->id && eventId == 66)
      ++event66Count;
  };
  const bool hurtRes = creaking->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()),
      20.0f);
  W1B_CHECK(hurtRes);
  W1B_CHECK(creaking->health() == 1.0f);
  W1B_CHECK(creaking->invulnerabilityAnimationRemainingTicks() ==
            Creaking::kInvulnerabilityAnimationDuration);
  W1B_CHECK(event66Count >= 1);

  // NBT round-trip preserves home_pos.
  {
    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(*creaking, err);
    W1B_CHECK(err.empty());
    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    auto c2 = std::dynamic_pointer_cast<Creaking>(decoded.entity);
    W1B_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && c2 != nullptr);
    W1B_CHECK(c2->getHomePos().has_value() && *c2->getHomePos() == heartPos);
  }

  // Vanilla 26.1 CreakingHeartBlockEntity.updateCreakingState (S3D-P1-24):
  // removing log support while a bound Creaking is alive retains the protector;
  // breaking the heart block itself triggers immediate tearDown -> removed.
  world.setBlock(heartPos.relative(Direction::Up), BlockState{}, 18);
  for (int i = 0; i < 30; ++i)
    world.tick();
  W1B_CHECK(!creaking->isRemoved());

  world.setBlock(heartPos, Blocks::AIR.defaultState(), 3);
  for (int i = 0; i < 60 && !creaking->isRemoved(); ++i) {
    world.tick();
  }
  W1B_CHECK(creaking->isRemoved());

  // Heart-bound Creaking killed via setTearingDown() + setHealth(0) runs 45-tick
  // twitch death before tearDown (Creaking.tickDeath / removeProtector(source)).
  {
    auto dying = std::make_shared<Creaking>();
    dying->setPos(0.5, 64.0, 0.5);
    dying->onGround = true;
    dying->setTransient(heartPos);
    world.addEntity(dying);
    dying->setTearingDown();
    dying->setHealth(0.0f);
    bool sawTearingDown = false;
    for (int i = 0; i < 60 && !dying->isRemoved(); ++i) {
      world.tick();
      if (dying->isTearingDown())
        sawTearingDown = true;
    }
    W1B_CHECK(sawTearingDown);
    W1B_CHECK(dying->isRemoved());
  }

  // Non-heart-bound Creaking dies normally on 1 damage.
  auto unbound = std::make_shared<Creaking>();
  unbound->setPos(5.5, 64.0, 5.5);
  unbound->onGround = true;
  world.addEntity(unbound);
  W1B_CHECK(!unbound->isHeartBound());
  W1B_CHECK(unbound->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()),
      2.0f));
  W1B_CHECK(unbound->isDeadOrDying());
}

// ===========================================================================
// 3. Silverfish + InfestedBlock drops
// ===========================================================================
void testSilverfishAndInfestedBlocks() {
  World world;
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = false;
  world.rules.mobDrops = true;
  world.rules.mobGriefing = true;
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  auto mob = createMob(world, "minecraft:silverfish");
  auto sf = std::dynamic_pointer_cast<Silverfish>(mob);
  W1B_CHECK(sf != nullptr);
  W1B_CHECK(sf->maxHealth() == 8.0f);
  W1B_CHECK(sf->health() == 8.0f);
  W1B_CHECK(std::abs(sf->attributeValue(AttributeId::MovementSpeed) - 0.25) <
            1e-6);
  W1B_CHECK(std::abs(sf->attributeValue(AttributeId::AttackDamage) - 1.0) <
            1e-6);
  W1B_CHECK(!sf->canBeAffected(MobEffectId::Infested));
  W1B_CHECK(
      !sf->addEffect(MobEffectInstance(MobEffectId::Infested, 200, 0)));

  sf->setPos(0.5, 64.0, 0.5);
  sf->onGround = true;
  world.addEntity(sf);

  // WakeUpFriendsGoal: hurting silverfish triggers infested block hatch after 20t.
  world.setBlock(Pos{2, 64, 0}, Blocks::INFESTED_STONE.defaultState(), 3);
  world.setBlock(Pos{3, 64, 0}, Blocks::INFESTED_DEEPSLATE.defaultState(), 3);
  auto player = std::make_shared<ServerPlayer>(world);
  player->creative = false;
  player->setPos(0.5, 64.0, 8.5);
  player->onGround = true;
  world.addEntity(player);

  W1B_CHECK(sf->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()),
      1.0f));
  for (int i = 0; i < 25; ++i)
    world.tick();
  W1B_CHECK(world.getBlock(Pos{2, 64, 0}).isAir());
  W1B_CHECK(findByType(world, "minecraft:silverfish").size() >= 2);

  // Cleanup friends, test MergeWithStoneGoal in a 100% STONE enclosure.
  for (auto &e : findByType(world, "minecraft:silverfish"))
    e->discard();
  player->discard();

  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 2; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        if (dx == 0 && dz == 0 && (dy == 0 || dy == 1)) {
          world.setBlock(Pos{10 + dx, 64 + dy, 10 + dz},
                         Blocks::AIR.defaultState(), 18);
        } else {
          world.setBlock(Pos{10 + dx, 64 + dy, 10 + dz},
                         Blocks::STONE.defaultState(), 18);
        }
      }
    }
  }
  auto merger = std::make_shared<Silverfish>();
  merger->setPos(10.5, 64.0, 10.5);
  merger->onGround = true;
  world.addEntity(merger);

  bool merged = false;
  for (int i = 0; i < 250; ++i) {
    world.tick();
    if (merger->isRemoved()) {
      merged = true;
      break;
    }
  }
  W1B_CHECK(merged);
  bool foundInfestedBlock = false;
  for (int dx = -1; dx <= 1 && !foundInfestedBlock; ++dx) {
    for (int dy = -1; dy <= 2 && !foundInfestedBlock; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        if (world.getBlock(Pos{10 + dx, 64 + dy, 10 + dz})
                .is(Blocks::INFESTED_STONE)) {
          foundInfestedBlock = true;
          break;
        }
      }
    }
  }
  W1B_CHECK(foundInfestedBlock);

  // Breaking INFESTED_STONE without Silk Touch spawns Silverfish; with Silk
  // Touch it does not.
  for (auto &e : findByType(world, "minecraft:silverfish"))
    e->discard();
  const Pos dropPos{-5, 64, -5};
  world.setBlock(dropPos, Blocks::INFESTED_STONE.defaultState(), 3);
  ItemStack plainPick(Items::DIAMOND_PICKAXE, 1);
  BlockLootOptions plainOpts;
  plainOpts.tool = &plainPick;
  world.dropBlockLoot(dropPos, Blocks::INFESTED_STONE.defaultState(), plainOpts);
  W1B_CHECK(findByType(world, "minecraft:silverfish").size() == 1);

  for (auto &e : findByType(world, "minecraft:silverfish"))
    e->discard();
  ItemStack silkPick = withItemEnchantment(ItemStack(Items::DIAMOND_PICKAXE, 1),
                                           "minecraft:silk_touch", 1);
  BlockLootOptions silkOpts;
  silkOpts.tool = &silkPick;
  world.dropBlockLoot(dropPos, Blocks::INFESTED_STONE.defaultState(), silkOpts);
  W1B_CHECK(findByType(world, "minecraft:silverfish").empty());
}

// ===========================================================================
// 4. Zoglin + Hoglin Overworld Zombification
// ===========================================================================
void testZoglinAndHoglinConversion() {
  World world;
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);

  auto mob = createMob(world, "minecraft:zoglin");
  auto zoglin = std::dynamic_pointer_cast<Zoglin>(mob);
  W1B_CHECK(zoglin != nullptr);
  W1B_CHECK(zoglin->maxHealth() == 40.0f);
  W1B_CHECK(zoglin->health() == 40.0f);
  W1B_CHECK(std::abs(zoglin->attributeValue(AttributeId::MovementSpeed) - 0.3) <
            1e-6);
  W1B_CHECK(std::abs(zoglin->attributeValue(AttributeId::AttackDamage) - 6.0) <
            1e-6);
  W1B_CHECK(
      std::abs(zoglin->attributeValue(AttributeId::KnockbackResistance) - 0.6) <
      1e-6);
  W1B_CHECK(zoglin->isInvertedHealAndHarm());

  zoglin->setPos(0.5, 64.0, 0.5);
  zoglin->onGround = true;
  world.addEntity(zoglin);

  // Ignores another Zoglin & Creeper, attacks Cow/other living mobs & flings up.
  auto friendZoglin = std::make_shared<Zoglin>();
  friendZoglin->setPos(2.5, 64.0, 0.5);
  friendZoglin->onGround = true;
  world.addEntity(friendZoglin);

  auto creeper = std::dynamic_pointer_cast<Mob>(createMob(world, "minecraft:creeper"));
  W1B_CHECK(creeper != nullptr);
  creeper->setPos(0.5, 64.0, 2.5);
  creeper->onGround = true;
  world.addEntity(creeper);

  for (int i = 0; i < 20; ++i)
    world.tick();
  W1B_CHECK(!zoglin->brain().hasMemoryValue(MemoryModuleType::AttackTarget));
  friendZoglin->discard();
  creeper->discard();

  auto cow = std::dynamic_pointer_cast<Mob>(createMob(world, "minecraft:cow"));
  W1B_CHECK(cow != nullptr);
  cow->setNoAi(true);
  cow->setPos(2.0, 64.0, 0.5);
  cow->onGround = true;
  world.addEntity(cow);
  const float cowHpBefore = cow->health();
  double maxCowUpVel = 0.0;
  for (int i = 0; i < 50; ++i) {
    world.tick();
    maxCowUpVel = std::max(maxCowUpVel, cow->deltaMovement.y);
  }
  W1B_CHECK(cow->health() < cowHpBefore || cow->isDeadOrDying());
  W1B_CHECK(maxCowUpVel > 0.05);
  cow->discard();
  zoglin->discard();

  // Baby Zoglin damage == 0.5 + IsBaby NBT round-trip.
  {
    Zoglin baby;
    baby.setBaby(true);
    W1B_CHECK(baby.isBaby());
    W1B_CHECK(std::abs(baby.attributeValue(AttributeId::AttackDamage) - 0.5) <
              1e-6);
    std::string err;
    const nbt::Tag tag = entity_codec::encodeEntityNbt(baby, err);
    W1B_CHECK(err.empty());
    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    auto z2 = std::dynamic_pointer_cast<Zoglin>(decoded.entity);
    W1B_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && z2 != nullptr);
    W1B_CHECK(z2->isBaby());
    W1B_CHECK(std::abs(z2->attributeValue(AttributeId::AttackDamage) - 0.5) <
              1e-6);
  }

  // Hoglin in overworld converts after 300 ticks into Zoglin with Nausea.
  auto hoglin = std::dynamic_pointer_cast<Hoglin>(createMob(world, "minecraft:hoglin"));
  W1B_CHECK(hoglin != nullptr);
  hoglin->setPos(-4.5, 64.0, -4.5);
  hoglin->onGround = true;
  hoglin->setTimeInOverworld(Hoglin::kConversionTime);
  world.addEntity(hoglin);
  world.tick();
  W1B_CHECK(hoglin->isRemoved());
  auto zoglins = findByType(world, "minecraft:zoglin");
  W1B_CHECK(zoglins.size() == 1);
  auto converted = std::dynamic_pointer_cast<Zoglin>(zoglins[0]);
  W1B_CHECK(converted != nullptr);
  W1B_CHECK(converted->hasEffect(MobEffectId::Nausea));
}

// ===========================================================================
// 5. Giant
// ===========================================================================
void testGiant() {
  World world;
  world.difficulty = Difficulty::Normal;
  loadArea(world, -16, 16, -16, 16);

  auto mob = createMob(world, "minecraft:giant");
  auto giant = std::dynamic_pointer_cast<Giant>(mob);
  W1B_CHECK(giant != nullptr);
  W1B_CHECK(giant->typeName() == "minecraft:giant");
  W1B_CHECK(giant->maxHealth() == 100.0f);
  W1B_CHECK(giant->health() == 100.0f);
  W1B_CHECK(std::abs(giant->attributeValue(AttributeId::MovementSpeed) - 0.5) <
            1e-6);
  W1B_CHECK(std::abs(giant->attributeValue(AttributeId::FollowRange) - 16.0) <
            1e-6);
  W1B_CHECK(std::abs(giant->attributeValue(AttributeId::AttackDamage) - 50.0) <
            1e-6);
  W1B_CHECK(giant->isInvertedHealAndHarm());
  W1B_CHECK(std::abs(giant->dimensions().width - 3.6f) < 1e-4f);
  W1B_CHECK(std::abs(giant->dimensions().height - 12.0f) < 1e-4f);

  giant->setPos(0.5, 64.0, 0.5);
  giant->setHealth(77.0f);
  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*giant, err);
  W1B_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  auto g2 = std::dynamic_pointer_cast<Giant>(decoded.entity);
  W1B_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && g2 != nullptr);
  W1B_CHECK(std::abs(g2->health() - 77.0f) < 0.01f);
  W1B_CHECK(g2->maxHealth() == 100.0f);
}

} // namespace

int main() {
  testBreezeAndWindCharge();
  testCreaking();
  testSilverfishAndInfestedBlocks();
  testZoglinAndHoglinConversion();
  testGiant();
  std::cout << "wave1b_mobs_tests: all tests passed!\n";
  return 0;
}
