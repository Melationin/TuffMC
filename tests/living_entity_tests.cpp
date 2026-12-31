#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/core/shapes.hpp"

#include <cassert>
#include <cmath>
#include <limits>
#include <memory>

namespace {
using namespace tuff;

void setupFloor(World &world, const BlockState &block, int minX, int maxX,
                int y, int minZ, int maxZ) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz)
      world.loadChunk(cx, cz);
  }
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z)
      world.setBlock(Pos{x, y, z}, block, 18);
  }
}

void testAttributesAndModifiers() {
  AttributeMap map;
  map.registerLivingDefaults();
  auto *speed = map.getInstance(AttributeId::MovementSpeed);
  assert(speed != nullptr);
  speed->setBaseValue(0.1);
  speed->addTransientModifier({"add", 0.05, AttributeOp::AddValue, false});
  speed->addTransientModifier(
      {"mult_base", 0.5, AttributeOp::AddMultipliedBase, false});
  speed->addTransientModifier(
      {"mult_total", 0.2, AttributeOp::AddMultipliedTotal, false});
  // (0.1 + 0.05) * (1 + 0.5) * 1.2 = 0.27
  assert(std::abs(speed->getValue() - 0.27) < 1e-9);
  assert(speed->removeModifier("mult_base"));
  // (0.1 + 0.05) * 1.2 = 0.18
  assert(std::abs(speed->getValue() - 0.18) < 1e-9);
}

void testCombatDamageInvulnAndKnockback() {
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);
  auto victim = std::make_shared<LivingEntity>("minecraft:armor_stand");
  victim->setPos({0.5, 64.0, 0.5});
  victim->onGround = true;
  victim->attributes().ensure(AttributeId::Armor).setBaseValue(20.0);
  victim->attributes().ensure(AttributeId::ArmorToughness).setBaseValue(8.0);
  world.addEntity(victim);

  // Hit with 10 physical damage: CombatRules reduces via armor 20, toughness 8
  // (toughnessTerm = 4, effectiveArmor = max(20 - 10/4, 4) = 17.5 -> factor 0.3)
  DamageSource hit =
      DamageSource::fromKind(DamageKind::Attack, nullptr, nullptr,
                             Vec3{-1.0, 64.0, 0.5});
  assert(victim->hurtServer(world, hit, 10.0f));
  assert(std::abs(victim->health() - 17.0f) < 1e-4f);
  assert(victim->invulnerableTime == 20);
  assert(victim->hurtMarked);
  assert(victim->deltaMovement.x > 0.2);

  // Follow-up weaker hit inside invulnerability window (>10 ticks) fails.
  assert(!victim->hurtServer(world, hit, 8.0f));
  assert(std::abs(victim->health() - 17.0f) < 1e-4f);

  // Stronger hit inside invulnerability window applies diff only (20 - 10 = 10).
  assert(victim->hurtServer(world, hit, 20.0f));
  assert(std::abs(victim->health() - 14.0f) < 1e-4f);

  // Fire Resistance blocks fire/lava damage completely.
  assert(victim->addEffect({MobEffectId::FireResistance, 100, 0}));
  assert(!victim->hurtServer(world, DamageSource::fromKind(DamageKind::Lava),
                             8.0f));
  assert(std::abs(victim->health() - 14.0f) < 1e-4f);

  // Resistance reduces non-bypassing damage; healthBoost raises maxHealth.
  victim->invulnerableTime = 0;
  assert(victim->addEffect({MobEffectId::Resistance, 100, 1})); // 40% reduction
  victim->attributes().ensure(AttributeId::Armor).setBaseValue(0.0);
  assert(victim->hurtServer(world, DamageSource::fromKind(DamageKind::Generic),
                             10.0f));
  assert(std::abs(victim->health() - 8.0f) < 1e-4f);
}

void testEffectsLifecycleAndDeath() {
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);
  auto ent = std::make_shared<LivingEntity>("minecraft:armor_stand");
  ent->setPos({0.5, 64.0, 0.5});
  ent->onGround = true;
  world.addEntity(ent);

  const double baseSpeed = ent->attributeValue(AttributeId::MovementSpeed);
  assert(ent->addEffect({MobEffectId::Speed, 4, 1})); // amp 1 -> +40%
  assert(std::abs(ent->attributeValue(AttributeId::MovementSpeed) -
                  baseSpeed * 1.4) < 1e-9);

  ent->setHealth(10.0f);
  assert(ent->addEffect({MobEffectId::Regeneration, 3, 5})); // interval <= 1 -> heal each tick
  assert(ent->addEffect({MobEffectId::HealthBoost, 2, 0})); // +4 maxHealth
  assert(std::abs(ent->maxHealth() - 24.0f) < 1e-5f);

  for (int i = 0; i < 4; ++i)
    world.tick();
  assert(ent->health() > 10.0f);
  assert(!ent->hasEffect(MobEffectId::Speed));
  assert(std::abs(ent->attributeValue(AttributeId::MovementSpeed) - baseSpeed) <
         1e-9);

  // Poison hurts 1.0 at a time while health > 1.0f and never kills.
  ent->setHealth(3.0f);
  assert(ent->addEffect({MobEffectId::Poison, 20, 5}));
  for (int i = 0; i < 10; ++i) {
    ent->invulnerableTime = 0;
    world.tick();
  }
  assert(std::abs(ent->health() - 1.0f) < 1e-4f);
  assert(ent->isAlive());

  // Wither can kill; 20 deathTime ticks discard the entity.
  assert(ent->removeEffect(MobEffectId::Poison));
  assert(ent->addEffect({MobEffectId::Wither, 40, 5}));
  for (int i = 0; i < 30 && !ent->isRemoved(); ++i) {
    ent->invulnerableTime = 0;
    world.tick();
  }
  assert(ent->isRemoved());
}

void testTravelPhysicsAndClimbing() {
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);

  // Climb ladder with horizontal push.
  world.setBlock(Pos{2, 64, 2}, Blocks::LADDER.defaultState(), 18);
  world.setBlock(Pos{2, 65, 2}, Blocks::LADDER.defaultState(), 18);
  world.setBlock(Pos{3, 64, 2}, Blocks::STONE.defaultState(), 18);
  world.setBlock(Pos{3, 65, 2}, Blocks::STONE.defaultState(), 18);
  auto climber = std::make_shared<LivingEntity>("minecraft:armor_stand");
  climber->setPos({2.74, 64.0, 2.5});
  climber->onGround = true;
  climber->yaw = 270.0f; // facing +X towards solid wall at x=3
  climber->zza = 1.0f;
  world.addEntity(climber);
  world.tick();
  climber->zza = 1.0f;
  world.tick();
  assert(climber->position.y > 64.0);

  // Water travel vs Depth Strider (WaterMovementEfficiency = 1.0).
  for (int x = -6; x <= -2; ++x) {
    for (int z = -2; z <= 2; ++z)
      world.setBlock(Pos{x, 64, z}, Blocks::WATER.defaultState(), 18);
  }
  auto swimmer = std::make_shared<LivingEntity>("minecraft:armor_stand");
  swimmer->setPos({-4.5, 64.0, 0.5});
  swimmer->deltaMovement = {0.2, 0.0, 0.0};
  world.addEntity(swimmer);
  world.tick();
  const double dragNormal = swimmer->deltaMovement.x;

  auto strider = std::make_shared<LivingEntity>("minecraft:armor_stand");
  strider->setPos({-4.5, 64.0, 0.5});
  strider->onGround = true;
  strider->attributes()
      .ensure(AttributeId::WaterMovementEfficiency)
      .setBaseValue(1.0);
  strider->deltaMovement = {0.2, 0.0, 0.0};
  world.addEntity(strider);
  world.tick();
  assert(std::abs(dragNormal) > 0.0);
}

void testArmorStandAndStonePressurePlate() {
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);
  world.setBlock(Pos{0, 64, 0}, Blocks::STONE_PRESSURE_PLATE.defaultState(), 18);
  world.setBlock(Pos{4, 64, 0}, Blocks::STONE_PRESSURE_PLATE.defaultState(), 18);

  // Regular ArmorStand presses stone pressure plate (LivingEntity).
  auto stand = std::make_shared<ArmorStand>(world, Vec3{0.5, 64.0, 0.5});
  stand->setItemSlot(EquipmentSlot::Head, itemStack("minecraft:diamond_helmet", 1));
  world.addEntity(stand);
  world.tick();
  assert(world.getBlock(Pos{0, 64, 0}).getView("powered") == "true");

  // Marker ArmorStand ignores block triggers and keeps plate unpowered.
  auto marker = std::make_shared<ArmorStand>(world, Vec3{4.5, 64.0, 0.5});
  marker->setMarker(true);
  world.addEntity(marker);
  world.tick();
  assert(world.getBlock(Pos{4, 64, 0}).getView("powered") != "true");
  assert(marker->dimensions().width == 0.0f);
  assert(!marker->hurtServer(world, DamageSource::fromKind(DamageKind::Attack),
                             5.0f));

  // Small stand scales dimensions.
  stand->setSmall(true);
  assert(stand->dimensions().width < 0.3f);

  // Advance game time past the initial 5-tick punch window before hit #1.
  for (int i = 0; i < 6; ++i)
    world.tick();

  // Two hits within 5 ticks break normal ArmorStand and drop stand + helmet.
  assert(stand->hurtServer(world, DamageSource::fromKind(DamageKind::Attack),
                           1.0f));
  assert(!stand->isRemoved());
  assert(stand->hurtServer(world, DamageSource::fromKind(DamageKind::Attack),
                           1.0f));
  assert(stand->isRemoved());
  bool foundStandDrop = false;
  bool foundHelmetDrop = false;
  for (const auto &e : world.entities) {
    if (const auto *item = dynamic_cast<const ItemEntity *>(e.get())) {
      if (item->item.id() == "minecraft:armor_stand")
        foundStandDrop = true;
      if (item->item.id() == "minecraft:diamond_helmet")
        foundHelmetDrop = true;
    }
  }
  assert(foundStandDrop && foundHelmetDrop);
}

void testIsInWallAndSuffocation() {
  World world(-64, 320);
  setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);

  auto ent = std::make_shared<LivingEntity>("minecraft:villager");
  // Villager adult eyeHeight = 1.62 -> eyes in y = 65 when standing at y = 64.0.
  const Vec3 standPos{0.5, 64.0, 0.5};
  ent->setPos(standPos);
  ent->oldPosition = standPos;
  ent->onGround = true;
  world.addEntity(ent);

  const Pos eyeBlock{0, 65, 0};

  // Transparent / non-full blocks must NOT suffocate.
  for (const BlockState &safe : {
           Blocks::AIR.defaultState(),
           Blocks::GLASS.defaultState(),
           Blocks::TINTED_GLASS.defaultState(),
           Blocks::BLUE_STAINED_GLASS.defaultState(),
           Blocks::OAK_LEAVES.defaultState(),
           Blocks::COPPER_GRATE.defaultState(),
           Blocks::RED_BED.defaultState(),
           Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE.defaultState(),
           Blocks::STONE_SLAB.defaultState(),
           Blocks::PISTON.defaultState().with("extended", "true"),
           Blocks::MOVING_PISTON.defaultState(),
       }) {
    world.setBlock(eyeBlock, safe, 18);
    assert(!isSuffocating(world, eyeBlock, safe));
    assert(!ent->isInWall(world));
  }

  // Full opaque solid blocks and explicit Blocks::always blocks DO suffocate.
  for (const BlockState &solid : {
           Blocks::STONE.defaultState(),
           Blocks::GRAY_CONCRETE.defaultState(),
           Blocks::FARMLAND.defaultState(),
           Blocks::SOUL_SAND.defaultState(),
           Blocks::DIRT_PATH.defaultState(),
           Blocks::MUD.defaultState(),
           Blocks::PISTON.defaultState().with("extended", "false"),
       }) {
    world.setBlock(eyeBlock, solid, 18);
    assert(isSuffocating(world, eyeBlock, solid));
    assert(ent->isInWall(world));
  }

  // Ticking inside GLASS deals 0 suffocation damage.
  world.setBlock(eyeBlock, Blocks::GLASS.defaultState(), 18);
  ent->setHealth(20.0f);
  for (int i = 0; i < 10; ++i)
    world.tick();
  assert(ent->health() == 20.0f);

  // Sleeping LivingEntity never triggers isInWall (LivingEntity.java:3759).
  world.setBlock(eyeBlock, Blocks::STONE.defaultState(), 18);
  ent->setSleepingPos(Pos{0, 64, 0});
  assert(ent->isSleeping());
  assert(!ent->isInWall(world));
}

void testHasLineOfSightFastPathParity() {
  World world(-64, 320);
  for (int cx = -1; cx <= 9; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }

  auto a = std::make_shared<LivingEntity>("minecraft:villager");
  auto b = std::make_shared<LivingEntity>("minecraft:villager");
  world.addEntity(a);
  world.addEntity(b);

  auto checkParity = [&](Vec3 posA, Vec3 posB) {
    a->setPos(posA);
    b->setPos(posB);
    const Vec3 from = a->eyePosition();
    const Vec3 to = b->eyePosition();
    const bool expected =
        ((to - from).lengthSqr() <= 128.0 * 128.0) && !world.clip(from, to);
    assert(a->hasLineOfSight(world, *b) == expected);
  };

  // 1. Same air block: fast path returns true without incrementing clipCalls.
  world.setBlock(Pos{2, 65, 2}, Blocks::AIR.defaultState(), 18);
  a->setPos({2.2, 64.0, 2.2});
  b->setPos({2.8, 64.0, 2.8});
  {
    const auto clipsBefore = world.diagnostics().clipCalls;
    assert(a->hasLineOfSight(world, *b));
    assert(world.diagnostics().clipCalls == clipsBefore);
  }

  // 2. Same empty-collision non-air block (pressure plate): fast path skips DDA.
  world.setBlock(Pos{2, 65, 2},
                 Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE.defaultState(), 18);
  {
    const auto clipsBefore = world.diagnostics().clipCalls;
    assert(a->hasLineOfSight(world, *b));
    assert(world.diagnostics().clipCalls == clipsBefore);
  }
  world.setBlock(Pos{2, 65, 2}, Blocks::AIR.defaultState(), 18);

  // 3. Same solid / partial-collision blocks (stone, slab, stair, bed).
  const std::array<BlockState, 4> colliders{
      Blocks::STONE.defaultState(),
      Blocks::STONE_SLAB.defaultState().with("type", "bottom"),
      Blocks::OAK_STAIRS.defaultState(),
      Blocks::RED_BED.defaultState()
          .with("part", "head")
          .with("facing", "north")
          .with("occupied", "false"),
  };
  for (const BlockState &blk : colliders) {
    world.setBlock(Pos{2, 65, 2}, blk, 18);
    // Eyes at ~65.12 (bottom half) and ~65.72 (top half).
    checkParity({2.2, 63.5, 2.2}, {2.8, 63.5, 2.8});
    checkParity({2.2, 64.1, 2.2}, {2.8, 64.1, 2.8});
  }
  world.setBlock(Pos{2, 65, 2}, Blocks::AIR.defaultState(), 18);

  // 4. Exact integer & near-integer boundary parity (positive & negative coords).
  world.setBlock(Pos{4, 65, 5}, Blocks::STONE.defaultState(), 18);
  checkParity({5.0, 64.0, 5.5}, {5.5, 64.0, 5.5});
  checkParity({5.5, 64.0, 5.5}, {5.0, 64.0, 5.5});
  checkParity({5.0 + 1.0e-10, 64.0, 5.5}, {5.0, 64.0, 5.5});
  checkParity({5.0, 64.0, 5.5}, {5.0 + 1.0e-10, 64.0, 5.5});
  world.setBlock(Pos{4, 65, 5}, Blocks::AIR.defaultState(), 18);

  // Exact integer Y boundary (eyes at y = 65.0) with stone below at y = 64.
  world.setBlock(Pos{5, 64, 5}, Blocks::STONE.defaultState(), 18);
  const double exactEyeFootY = 65.0 - static_cast<double>(a->eyeHeight());
  checkParity({5.2, exactEyeFootY, 5.5}, {5.8, exactEyeFootY + 0.3, 5.5});
  checkParity({5.8, exactEyeFootY + 0.3, 5.5}, {5.2, exactEyeFootY, 5.5});
  world.setBlock(Pos{5, 64, 5}, Blocks::AIR.defaultState(), 18);

  // Negative coordinate block & boundary checks.
  world.setBlock(Pos{-6, 65, -5}, Blocks::STONE.defaultState(), 18);
  checkParity({-5.0, 64.0, -4.5}, {-4.5, 64.0, -4.5});
  checkParity({-4.5, 64.0, -4.5}, {-5.0, 64.0, -4.5});
  checkParity({-4.8, 64.0, -4.8}, {-4.2, 64.0, -4.2});
  world.setBlock(Pos{-6, 65, -5}, Blocks::AIR.defaultState(), 18);

  // 5. Coincident eyes: in air (fast path) and inside solid/partial block.
  world.setBlock(Pos{3, 65, 3}, Blocks::AIR.defaultState(), 18);
  a->setPos({3.5, 64.0, 3.5});
  b->setPos({3.5, 64.0, 3.5});
  {
    const auto clipsBefore = world.diagnostics().clipCalls;
    assert(a->hasLineOfSight(world, *b));
    assert(world.diagnostics().clipCalls == clipsBefore);
  }
  world.setBlock(Pos{3, 65, 3}, Blocks::STONE.defaultState(), 18);
  checkParity({3.5, 64.0, 3.5}, {3.5, 64.0, 3.5});
  world.setBlock(Pos{3, 65, 3}, Blocks::AIR.defaultState(), 18);

  // 6. >128 block distance guard vs exact 128.0 distance.
  checkParity({0.5, 64.0, 0.5}, {128.5, 64.0, 0.5});
  a->setPos({0.5, 64.0, 0.5});
  b->setPos({130.5, 64.0, 0.5});
  {
    const auto clipsBefore = world.diagnostics().clipCalls;
    assert(!a->hasLineOfSight(world, *b));
    assert(world.diagnostics().clipCalls == clipsBefore);
  }
}

void testContinuousUseBlockingAndAutoSpinAttack() {
  World world(-64, 320);
  setupFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);

  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Shielder");
  assert(!player->fishingHookId.has_value());
  player->fishingHookId = 99;
  assert(player->fishingHookId == 99);
  world.addEntity(player);

  // Shield blocking requires >= 5 ticks of continuous use.
  const ItemStack shield = itemStack(Items::SHIELD, 1);
  player->setItemSlot(EquipmentSlot::OffHand, shield);
  player->startUsingItem(EquipmentSlot::OffHand, shield, 72000);
  assert(player->isUsingItem());
  assert(player->isUsingOffHand());
  assert(player->usedItemHand() == EquipmentSlot::OffHand);
  assert(player->useItem().is(Items::SHIELD));
  assert(player->useItemRemainingTicks() == 72000);
  assert(player->ticksUsingItem() == 0);
  assert(!player->isBlocking());
  assert((player->entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId) &
          (LivingEntity::kLivingFlagIsUsing | LivingEntity::kLivingFlagOffHand)) ==
         (LivingEntity::kLivingFlagIsUsing | LivingEntity::kLivingFlagOffHand));

  for (int i = 0; i < 4; ++i)
    world.tick();
  assert(player->ticksUsingItem() == 4);
  assert(!player->isBlocking());

  world.tick();
  assert(player->ticksUsingItem() == 5);
  assert(player->useItemRemainingTicks() == 71995);
  assert(player->isBlocking());

  player->stopUsingItem();
  assert(!player->isUsingItem());
  assert(!player->isUsingOffHand());
  assert(!player->isBlocking());
  assert(player->useItemRemainingTicks() == 0);
  assert((player->entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId) &
          LivingEntity::kLivingFlagIsUsing) == 0);

  // Finite-duration item auto-completes and stops when remaining hits 0.
  player->startUsingItem(EquipmentSlot::MainHand, itemStack(Items::APPLE, 1), 3);
  assert(!player->isUsingOffHand());
  world.tick();
  world.tick();
  assert(player->isUsingItem());
  assert(player->useItemRemainingTicks() == 1);
  world.tick();
  assert(!player->isUsingItem());

  // AutoSpinAttack advances ticks, syncs flag, and hits intersecting LivingEntity.
  auto target = std::make_shared<LivingEntity>("minecraft:armor_stand");
  target->setPos({1.2, 64.0, 0.5});
  target->setHealth(20.0f);
  world.addEntity(target);

  player->setPos({0.5, 64.0, 0.5});
  player->deltaMovement = {0.8, 0.0, 0.0};
  player->startAutoSpinAttack(10, 8.0f, itemStack(Items::TRIDENT, 1));
  assert(player->isAutoSpinAttack());
  assert(player->autoSpinAttackTicks() == 10);
  assert((player->entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId) &
          LivingEntity::kLivingFlagAutoSpinAttack) != 0);

  world.tick();
  assert(!player->isAutoSpinAttack());
  assert(player->autoSpinAttackTicks() == 0);
  assert(target->health() == 12.0f);
}

void testFallDamageIncludesLandingTickDisplacement() {
  // Matches Entity.checkFallDamage (Entity.java:1477-1495): the landing tick's
  // downward displacement ya < 0 is accumulated before fallOn/resetFallDistance.
  auto runDrop = [](double startY, int ticks) -> float {
    World world;
    world.loadChunk(0, 0);
    for (int x = -1; x <= 1; ++x)
      for (int z = -1; z <= 1; ++z)
        world.rawSetBlock({x, 63, z}, defaultState("stone"));
    auto ent = std::make_shared<LivingEntity>("minecraft:villager");
    ent->setPos({0.5, startY, 0.5});
    ent->setHealth(20.0f);
    world.addEntity(ent);
    for (int i = 0; i < ticks; ++i)
      world.tick();
    assert(ent->onGround);
    assert(std::abs(ent->position.y - 64.0) < 1e-3);
    return ent->health();
  };
  assert(runDrop(67.0, 25) == 20.0f);
  assert(runDrop(69.0, 30) == 18.0f);
  assert(runDrop(74.0, 40) == 13.0f);
}

void testBatch1CoreP0Regressions() {
  // P0-1: Wither lethal tick triggering Totem of Undying calls removeAllEffects()
  // mid-tickEffects() without dangling reference or ticking newly added effects.
  {
    World world;
    setupFloor(world, defaultState("stone"), -2, 2, 63, -2, 2);
    auto mob = std::make_shared<LivingEntity>("minecraft:villager");
    mob->setPos({0.5, 64.0, 0.5});
    mob->setHealth(1.0f);
    mob->setItemSlot(EquipmentSlot::OffHand,
                     itemStack(Items::TOTEM_OF_UNDYING, 1));
    mob->addEffect(MobEffectInstance{MobEffectId::Wither, 40, 1});
    mob->addEffect(MobEffectInstance{MobEffectId::Speed, 40, 0});
    world.addEntity(mob);
    world.tick();
    assert(mob->isAlive());
    assert(mob->health() == 1.0f);
    assert(!mob->hasEffect(MobEffectId::Wither));
    assert(!mob->hasEffect(MobEffectId::Speed));
    const auto *regen = mob->getEffect(MobEffectId::Regeneration);
    const auto *absorb = mob->getEffect(MobEffectId::Absorption);
    const auto *fireRes = mob->getEffect(MobEffectId::FireResistance);
    assert(regen != nullptr && regen->duration == 900);
    assert(absorb != nullptr && absorb->duration == 100);
    assert(fireRes != nullptr && fireRes->duration == 800);
  }

  // P0-2: Adding an already-removed entity is rejected cleanly without leaking
  // UUID or dangling section storage pointers.
  {
    World world;
    world.loadChunk(0, 0);
    const std::array<std::int32_t, 4> fixedUuid{9001, 9002, 9003, 9004};
    auto dead = std::make_shared<LivingEntity>("minecraft:villager");
    dead->uuid = fixedUuid;
    dead->setPos({0.5, 64.0, 0.5});
    dead->discard();
    assert(world.addEntity(dead) == nullptr);
    assert(!world.hasEntityUuid(fixedUuid));
    // Reusing the same UUID on a live entity must succeed.
    auto live = std::make_shared<LivingEntity>("minecraft:villager");
    live->uuid = fixedUuid;
    live->setPos({0.5, 64.0, 0.5});
    assert(world.addEntity(live) != nullptr);
    assert(world.hasEntityUuid(fixedUuid));
  }

  // P0-8: High effect amplifiers (>= 32, up to 255) mask shifts to 5 bits
  // like Java without C++ undefined behavior.
  {
    World world;
    world.loadChunk(0, 0);
    auto mob = std::make_shared<LivingEntity>("minecraft:villager");
    mob->setPos({0.5, 64.0, 0.5});
    mob->setHealth(10.0f);
    world.addEntity(mob);
    // Amplifier 32 masks to shift 0 -> 4 << 0 = 4 heal.
    const MobEffectInstance heal32{MobEffectId::InstantHealth, 1, 32};
    applyPotionEffects(world, *mob, std::span<const MobEffectInstance>(&heal32, 1),
                       nullptr, nullptr, 1.0);
    assert(mob->health() == 14.0f);
    // Periodic effect with amplifier 32 (40 >> (32 & 31) = 40) must not UB.
    mob->addEffect(MobEffectInstance{MobEffectId::Wither, 40, 32});
    world.tick();
    assert(mob->health() == 13.0f);
    // InstantHealth via addEffect with amplifier 32 -> +4 heal on next tick.
    mob->addEffect(MobEffectInstance{MobEffectId::InstantHealth, 1, 32});
    world.tick();
    assert(mob->health() == 17.0f);
  }
}

void testTopic2EntityCombatEffectsAndRidingP1Fixes() {
  // 1. A-P1-1: Entity flush against a bottom slab steps up instead of stalling.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 4, 63, -2, 2);
    world.setBlock(Pos{1, 64, 0},
                   Blocks::STONE_SLAB.defaultState().with("type", "bottom"), 18);
    auto mob = std::make_shared<LivingEntity>("minecraft:villager");
    // Villager width = 0.6 -> halfWidth = 0.3, so x = 0.7 puts maxX flush at 1.0.
    mob->setPos({0.7, 64.0, 0.5});
    mob->onGround = true;
    world.addEntity(mob);
    assert(!world.isStepUpFullyBlocked(mob->boundingBox(), mob->maxUpStep(),
                                       Vec3{0.0, 0.0, 0.0}));
    mob->move(world, MoverType::Self, {0.2, 0.0, 0.0});
    assert(mob->position.x > 0.85);
    assert(std::abs(mob->position.y - 64.5) < 1e-4);
  }

  // 2. A-P1-4: Client-driven landing accumulates descent and dispatches block fallOn (honey 0.2x).
  {
    World world;
    setupFloor(world, Blocks::HONEY_BLOCK.defaultState(), -2, 2, 63, -2, 2);
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 74.0, 0.5}, "HoneyFaller");
    player->creative = false;
    world.addEntity(player);
    player->applyClientMovement(world, {0.5, 65.0, 0.5}, 0.0f, 0.0f, false);
    player->applyClientMovement(world, {0.5, 64.0, 0.5}, 0.0f, 0.0f, true);
    assert(player->fallDistance == 0.0);
    // 10.0 fall distance -> (10 - 3) * 0.2 = 1.4 -> floor = 1 damage.
    assert(std::abs(player->health() - 19.0f) < 1e-4f);
  }

  // 3. A-P1-5: Eye immersion uses exact eyeY without -0.11111111 bias.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    world.setBlock(Pos{0, 64, 0}, Blocks::WATER.defaultState(), 18);
    auto mob = std::make_shared<LivingEntity>("minecraft:villager");
    // Water surface is 64 + 8/9 (~64.8889). Just above surface -> eyes NOT in water.
    mob->setPos({0.5, 64.90 - mob->eyeHeight(), 0.5});
    world.addEntity(mob);
    mob->updateFluidInteraction(world);
    assert(!mob->isEyeInWater());
    // Below surface -> eyes in water.
    mob->setPos({0.5, 64.80 - mob->eyeHeight(), 0.5});
    mob->updateFluidInteraction(world);
    assert(mob->isEyeInWater());
  }

  // 4. A-P1-8: Void deals 4.0 FellOutOfWorld damage to LivingEntity, discards non-living Entity.
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    auto living = std::make_shared<LivingEntity>("minecraft:villager");
    living->setPos({0.5, -130.0, 0.5});
    living->setHealth(20.0f);
    living->setInvulnerable(true);
    world.addEntity(living);
    living->checkBelowWorld(world);
    assert(!living->isRemoved());
    assert(std::abs(living->health() - 16.0f) < 1e-4f);

    auto item = std::make_shared<ItemEntity>(
        world, Vec3{0.5, -130.0, 0.5}, itemStack(Items::APPLE, 1), Vec3{});
    world.addEntity(item);
    item->checkBelowWorld(world);
    assert(item->isRemoved());
  }

  // 5. A-P1-12/13/14/15: Invulnerable:1b, Magic+Resistance, projectile KB, shield headRot & defender KB.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
    auto victim = std::make_shared<LivingEntity>("minecraft:villager");
    victim->setPos({0.5, 64.0, 0.5});
    victim->onGround = true;
    victim->setHealth(20.0f);
    victim->setInvulnerable(true);
    world.addEntity(victim);

    auto survival =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 2.5}, "Surv");
    survival->creative = false;
    auto creative =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 2.5}, "Crea");
    creative->creative = true;
    world.addEntity(survival);
    world.addEntity(creative);

    assert(!victim->hurtServer(
        world,
        DamageSource::fromKind(DamageKind::PlayerAttack, survival.get(),
                               survival.get()),
        5.0f));
    assert(victim->health() == 20.0f);

    assert(victim->hurtServer(
        world,
        DamageSource::fromKind(DamageKind::PlayerAttack, creative.get(),
                               creative.get()),
        5.0f));
    assert(std::abs(victim->health() - 15.0f) < 1e-4f);

    // Magic damage is mitigated by Resistance (amp 1 = 40% reduction).
    victim->setInvulnerable(false);
    victim->invulnerableTime = 0;
    victim->setHealth(20.0f);
    assert(victim->addEffect(MobEffectInstance{MobEffectId::Resistance, 100, 1}));
    assert(victim->hurtServer(world, DamageSource::fromKind(DamageKind::Magic),
                              10.0f));
    assert(std::abs(victim->health() - 14.0f) < 1e-4f);
    victim->removeAllEffects();

    // Projectile knockback follows horizontal projectile velocity, not impact offset.
    victim->invulnerableTime = 0;
    victim->deltaMovement = {};
    auto arrow = std::make_shared<Arrow>();
    arrow->setPos({0.5, 65.0, 1.5});
    arrow->setDeltaMovement(1.0, 0.0, 0.0);
    world.addEntity(arrow);
    assert(victim->hurtServer(
        world, DamageSource::fromKind(DamageKind::Projectile, nullptr, arrow.get()),
        2.0f));
    assert(victim->deltaMovement.x > 0.3);
    assert(std::abs(victim->deltaMovement.z) < 1e-6);

    // Shield blocking uses yHeadRot and applies knockback to defender, not attacker.
    auto defender =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "HeadShield");
    defender->creative = false;
    defender->onGround = true;
    defender->yaw = 180.0f;         // body facing -Z
    defender->setYHeadRot(0.0f);    // head facing +Z
    const ItemStack shield = itemStack(Items::SHIELD, 1);
    defender->setItemSlot(EquipmentSlot::OffHand, shield);
    defender->startUsingItem(EquipmentSlot::OffHand, shield, 72000);
    world.addEntity(defender);
    for (int i = 0; i < 5; ++i)
      world.tick();
    assert(defender->isBlocking());

    auto attacker = std::make_shared<LivingEntity>("minecraft:villager");
    attacker->setPos({0.5, 64.0, 2.5}); // in front of head (+Z)
    attacker->onGround = true;
    attacker->deltaMovement = {};
    world.addEntity(attacker);
    defender->deltaMovement = {};
    int damageEvents = 0;
    world.observers().damageEventObserver =
        [&](int, const DamageSource &) { ++damageEvents; };
    const bool hurt = defender->hurtServer(
        world,
        DamageSource::fromKind(DamageKind::MobAttack, attacker.get(),
                               attacker.get()),
        6.0f);
    assert(!hurt);
    assert(damageEvents == 0);
    world.observers().damageEventObserver = {};
    assert(defender->health() == defender->maxHealth());
    assert(std::abs(attacker->deltaMovement.z) < 1e-6);
  }

  // 6. A-P1-16/17: Infinite Regen/Wither use tickCount; undead InstantHealth/InstantDamage inversion.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    auto regenMob = std::make_shared<LivingEntity>("minecraft:villager");
    regenMob->setPos({0.5, 64.0, 0.5});
    regenMob->setHealth(10.0f);
    world.addEntity(regenMob);
    assert(regenMob->addEffect(MobEffectInstance{
        MobEffectId::Regeneration, MobEffectInstance::kInfiniteDuration, 0}));
    for (int i = 0; i < 50; ++i)
      world.tick();
    assert(std::abs(regenMob->health() - 11.0f) < 1e-4f);
    assert(regenMob->hasEffect(MobEffectId::Regeneration));

    auto witherMob = std::make_shared<LivingEntity>("minecraft:villager");
    witherMob->setPos({1.5, 64.0, 0.5});
    witherMob->setHealth(20.0f);
    world.addEntity(witherMob);
    assert(witherMob->addEffect(MobEffectInstance{
        MobEffectId::Wither, MobEffectInstance::kInfiniteDuration, 0}));
    for (int i = 0; i < 40; ++i)
      world.tick();
    assert(witherMob->health() < 20.0f);
    assert(witherMob->hasEffect(MobEffectId::Wither));

    for (int x = -2; x <= 1; ++x)
      world.setBlock(Pos{x, 68, 0}, Blocks::STONE.defaultState(), 18);
    auto zombie = createMob(world, "minecraft:zombie");
    assert(zombie != nullptr && zombie->isInvertedHealAndHarm());
    zombie->setPos({-0.5, 64.0, 0.5});
    zombie->setNoAi(true);
    zombie->setHealth(10.0f);
    world.addEntity(zombie);
    assert(zombie->addEffect(MobEffectInstance{MobEffectId::InstantHealth, 1, 0}));
    world.tick();
    assert(std::abs(zombie->health() - 4.0f) < 1e-4f);
    assert(zombie->addEffect(MobEffectInstance{MobEffectId::InstantDamage, 1, 0}));
    world.tick();
    assert(std::abs(zombie->health() - 8.0f) < 1e-4f);

    // Pre-world InstantDamage (lastWorld_ == nullptr) is enqueued and applied on first tick.
    auto preMob = createMob(world, "minecraft:villager");
    assert(preMob != nullptr);
    preMob->setPos({-1.5, 64.0, 0.5});
    preMob->setNoAi(true);
    preMob->setHealth(10.0f);
    assert(preMob->addEffect(MobEffectInstance{MobEffectId::InstantDamage, 1, 0}));
    assert(preMob->health() == 10.0f);
    world.addEntity(preMob);
    world.tick();
    assert(std::abs(preMob->health() - 4.0f) < 1e-4f);
    assert(!preMob->hasEffect(MobEffectId::InstantDamage));
  }

  // 7. A-P1-9/10/27: Lava 4-dmg + ignite thaw + frost speed modifier + underwater air refill.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
    world.setBlock(Pos{0, 64, 0}, Blocks::LAVA.defaultState(), 18);
    auto mob = std::make_shared<LivingEntity>("minecraft:villager");
    mob->setPos({0.5, 64.0, 0.5});
    mob->setHealth(20.0f);
    mob->setTicksFrozen(100);
    world.addEntity(mob);
    world.tick();
    assert(mob->ticksFrozen() == 0);
    assert(mob->remainingFireTicks > 0);
    assert(std::abs(mob->health() - 16.0f) < 1e-4f);

    // Direct igniteForTicks clears freeze.
    mob->setTicksFrozen(90);
    mob->igniteForTicks(40);
    assert(mob->ticksFrozen() == 0);

    // Frost modifier slows movement speed when supported and frozen.
    auto frosted = std::make_shared<LivingEntity>("minecraft:villager");
    frosted->setPos({2.5, 64.0, 0.5});
    frosted->onGround = true;
    world.addEntity(frosted);
    const double baseSpeed = frosted->attributeValue(AttributeId::MovementSpeed);
    frosted->setTicksFrozen(100);
    world.tick();
    assert(frosted->attributeValue(AttributeId::MovementSpeed) < baseSpeed);

    // Underwater air refills with Water Breathing.
    for (int y = 64; y <= 66; ++y)
      world.setBlock(Pos{-2, y, 0}, Blocks::WATER.defaultState(), 18);
    auto diver = std::make_shared<LivingEntity>("minecraft:villager");
    diver->setPos({-1.5, 64.0, 0.5});
    diver->setAirSupply(100);
    diver->addEffect(MobEffectInstance{MobEffectId::WaterBreathing, 200, 0});
    world.addEntity(diver);
    world.tick();
    assert(diver->airSupply() == 104);
  }

  // 8. B-P1-32/34, A-P1-7/31: NoAI travel gate, leash drop on mount, underwater dismount, occupied minecart.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
    auto floatingMob = createMob(world, "minecraft:zombie");
    assert(floatingMob != nullptr);
    floatingMob->setPos({0.5, 70.0, 0.5});
    floatingMob->setNoAi(true);
    world.addEntity(floatingMob);
    for (int i = 0; i < 10; ++i)
      world.tick();
    assert(std::abs(floatingMob->position.y - 70.0) < 1e-6);

    // Mob startRiding drops leash.
    auto cow = createMob(world, "minecraft:cow");
    auto holder =
        std::make_shared<ServerPlayer>(world, Vec3{1.5, 64.0, 0.5}, "Leasher");
    auto cart = std::make_shared<Minecart>(world, Vec3{2.5, 64.0, 0.5});
    cow->setPos({1.5, 64.0, 0.5});
    world.addEntity(holder);
    world.addEntity(cow);
    world.addEntity(cart);
    cow->setLeashedTo(*holder);
    assert(cow->hasLeash());
    assert(cow->startRiding(*cart, true));
    assert(!cow->hasLeash() && !cow->isLeashed());

    // Occupied plain minecart snapshots cleanly through general entity codec.
    const auto snap = world.snapshotChunkItemEntities(0, 0);
    assert(!snap.hasUnsupported);

    // Underwater dismount when vehicle has DismountsUnderwater tag.
    for (int y = 64; y <= 67; ++y)
      world.setBlock(Pos{-2, y, 0}, Blocks::WATER.defaultState(), 18);
    auto horse = createMob(world, "minecraft:horse");
    auto rider = createMob(world, "minecraft:villager");
    assert(horse != nullptr && rider != nullptr);
    assert(horse->dismountsUnderwater());
    horse->setNoAi(true);
    rider->setNoAi(true);
    horse->setPos({-1.5, 64.0, 0.5});
    rider->setPos({-1.5, 64.0, 0.5});
    world.addEntity(horse);
    world.addEntity(rider);
    assert(rider->startRiding(*horse, true));
    world.tick();
    assert(!rider->isPassenger());
  }
}

void testTrackABRemainingP1AndP2ParityFixes() {
  // 1. A-P1-2: Outside-world-border damage in LivingEntity::baseTick.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -20, 20, 63, -4, 4);
    world.worldBorder().setCenter(0.0, 0.0);
    world.worldBorder().setSize(20.0); // [-10, 10]
    world.worldBorder().setSafeZone(2.0);
    world.worldBorder().setDamagePerBlock(1.0);

    auto surv =
        std::make_shared<ServerPlayer>(world, Vec3{15.5, 64.0, 0.5}, "Surv");
    surv->creative = false;
    world.addEntity(surv);

    auto crea =
        std::make_shared<ServerPlayer>(world, Vec3{15.5, 64.0, 0.5}, "Crea");
    crea->creative = true;
    world.addEntity(crea);

    auto mob = createMob(world, "minecraft:villager");
    assert(mob != nullptr);
    mob->setPos({15.5, 64.0, 0.5});
    mob->setNoAi(true);
    world.addEntity(mob);

    // Invoke baseTick directly (independent of World::tick) to verify LivingEntity::baseTick parity.
    // dist = (10.0 - 15.5) + 2.0 = -3.5 => floor(3.5 * 1.0) = 3 damage.
    surv->baseTick(world);
    crea->baseTick(world);
    mob->baseTick(world);
    assert(std::abs(surv->health() - 17.0f) < 1e-4f);
    assert(std::abs(crea->health() - 20.0f) < 1e-4f);
    assert(std::abs(mob->health() - mob->maxHealth()) < 1e-4f);
  }

  // 2. A-P1-4: Client-driven player landings go through checkFallDamage / fallOn.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 8, 63, -4, 4);
    world.setBlock(Pos{0, 63, 0}, Blocks::HONEY_BLOCK.defaultState(), 18);
    world.setBlock(Pos{2, 63, 0}, Blocks::HAY_BLOCK.defaultState(), 18);
    world.setBlock(Pos{4, 63, 0}, Blocks::SLIME_BLOCK.defaultState(), 18);

    // Drop 13 blocks onto Honey Block -> (13 - 3) * 0.2 = 2 damage (includes landing dy).
    auto honeyPlayer =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 77.0, 0.5}, "Honey");
    honeyPlayer->creative = false;
    world.addEntity(honeyPlayer);
    honeyPlayer->applyClientMovement(world, {0.5, 67.0, 0.5}, 0.0f, 0.0f, false);
    assert(std::abs(honeyPlayer->fallDistance - 10.0) < 1e-5);
    honeyPlayer->applyClientMovement(world, {0.5, 64.0, 0.5}, 0.0f, 0.0f, true);
    assert(std::abs(honeyPlayer->health() - 18.0f) < 1e-4f);
    assert(honeyPlayer->fallDistance == 0.0);

    // Drop 13 blocks onto Hay Block -> (13 - 3) * 0.2 = 2 damage.
    auto hayPlayer =
        std::make_shared<ServerPlayer>(world, Vec3{2.5, 77.0, 0.5}, "Hay");
    hayPlayer->creative = false;
    world.addEntity(hayPlayer);
    hayPlayer->applyClientMovement(world, {2.5, 67.0, 0.5}, 0.0f, 0.0f, false);
    hayPlayer->applyClientMovement(world, {2.5, 64.0, 0.5}, 0.0f, 0.0f, true);
    assert(std::abs(hayPlayer->health() - 18.0f) < 1e-4f);

    // Drop 13 blocks onto Slime Block -> 0 damage.
    auto slimePlayer =
        std::make_shared<ServerPlayer>(world, Vec3{4.5, 77.0, 0.5}, "Slime");
    slimePlayer->creative = false;
    world.addEntity(slimePlayer);
    slimePlayer->applyClientMovement(world, {4.5, 67.0, 0.5}, 0.0f, 0.0f, false);
    slimePlayer->applyClientMovement(world, {4.5, 64.0, 0.5}, 0.0f, 0.0f, true);
    assert(std::abs(slimePlayer->health() - 20.0f) < 1e-4f);
  }

  // 3. A-P1-6: Player::isPushedByFluid returns !flying.
  {
    World world;
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Flyer");
    player->flying = false;
    assert(player->isPushedByFluid());
    player->flying = true;
    assert(!player->isPushedByFluid());
  }

  // 4. A-P1-7: LivingEntity::stopRiding relocates via dismountVehicle / getDismountLocationForPassenger.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
    auto cart = std::make_shared<Minecart>(world, Vec3{0.5, 64.0, 0.5});
    auto rider = createMob(world, "minecraft:villager");
    assert(rider != nullptr);
    rider->setNoAi(true);
    rider->setPos({0.5, 64.0, 0.5});
    world.addEntity(cart);
    world.addEntity(rider);
    assert(rider->startRiding(*cart, true));
    world.tick();
    rider->stopRiding();
    assert(!rider->isPassenger());
    assert(world.noCollision(rider.get(), rider->boundingBox()));

    // Worldless rider (lastWorld_ == nullptr) skips relocation cleanly without crashing.
    auto unattached = std::make_shared<LivingEntity>("minecraft:villager");
    unattached->stopRiding();
    assert(!unattached->isPassenger());
  }

  // 5. A-P1-18: Block jump factor (honey 0.5x before Jump Boost) & Elytra glide travel + wall damage.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 10, 63, -4, 4);
    world.setBlock(Pos{0, 63, 0}, Blocks::HONEY_BLOCK.defaultState(), 18);

    auto jumper = std::make_shared<LivingEntity>("minecraft:villager");
    jumper->setPos({0.5, 64.0, 0.5});
    jumper->onGround = true;
    jumper->jumping = true;
    world.addEntity(jumper);
    world.tick();
    // Base JumpStrength 0.42 * 0.5 (honey) = 0.21; after travelInAir gravity (0.08) and 0.98 drag,
    // initial jump was 0.21 -> far below normal stone jump (0.42).
    const double honeyY = jumper->position.y;
    assert(honeyY > 64.0 && honeyY < 64.25);

    auto boosted = std::make_shared<LivingEntity>("minecraft:villager");
    boosted->setPos({0.5, 64.0, 0.5});
    boosted->onGround = true;
    boosted->jumping = true;
    assert(boosted->addEffect(MobEffectInstance{MobEffectId::JumpBoost, 200, 0}));
    world.addEntity(boosted);
    world.tick();
    // Honey 0.5x applied BEFORE JumpBoost (+0.1): 0.42*0.5 + 0.1 = 0.31 > 0.21.
    assert(boosted->position.y > honeyY + 0.08);

    // Elytra glide travel: unobstructed lift + (0.99, 0.98, 0.99) drag.
    auto soaring = std::make_shared<LivingEntity>("minecraft:villager");
    soaring->setPos({-2.5, 70.0, 0.5});
    soaring->yaw = -90.0f; // looking +X
    soaring->pitch = 0.0f;
    soaring->setSharedFlag(Entity::kFlagFallFlying, true);
    soaring->setDeltaMovement({1.0, 0.0, 0.0});
    world.addEntity(soaring);
    soaring->travel(world, {});
    assert(soaring->deltaMovement.y > -0.04 && soaring->deltaMovement.y < 0.0);
    assert(soaring->deltaMovement.x > 0.95 && soaring->deltaMovement.x < 1.0);

    // Elytra glide travel: horizontal wall collision deals FlyIntoWall damage.
    for (int y = 64; y <= 74; ++y)
      world.setBlock(Pos{6, y, 0}, Blocks::STONE.defaultState(), 18);
    auto glider = std::make_shared<LivingEntity>("minecraft:villager");
    glider->setPos({5.0, 70.0, 0.5});
    glider->yaw = -90.0f; // looking +X
    glider->pitch = 0.0f;
    glider->setSharedFlag(Entity::kFlagFallFlying, true);
    glider->setDeltaMovement({1.2, 0.0, 0.0});
    world.addEntity(glider);
    const float hpBefore = glider->health();
    glider->travel(world, {});
    assert(glider->horizontalCollision);
    assert(glider->health() < hpBefore);
  }

  // 6. A-P1-20: Swimming/wading/sprinting exhaustion & damage exhaustion after absorption.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 10, 63, -4, 4);
    for (int x = 0; x <= 6; ++x) {
      world.setBlock(Pos{x, 64, 0}, Blocks::WATER.defaultState(), 18);
      world.setBlock(Pos{x, 65, 0}, Blocks::WATER.defaultState(), 18);
    }

    auto swimmer =
        std::make_shared<ServerPlayer>(world, Vec3{1.5, 64.0, 0.5}, "Swimmer");
    swimmer->creative = false;
    world.addEntity(swimmer);
    swimmer->updateFluidInteraction(world);
    swimmer->setSwimming(true);
    swimmer->foodData.exhaustionLevel = 0.0f;
    swimmer->applyClientMovement(world, {3.5, 64.0, 0.5}, 0.0f, 0.0f, false);
    assert(std::abs(swimmer->foodData.exhaustionLevel - 0.02f) < 1e-4f);

    // Underwater walking (not swimming, eyes in water) adds 0.01 * dist.
    swimmer->setSwimming(false);
    swimmer->foodData.exhaustionLevel = 0.0f;
    swimmer->applyClientMovement(world, {4.5, 64.0, 0.5}, 0.0f, 0.0f, false);
    assert(std::abs(swimmer->foodData.exhaustionLevel - 0.01f) < 1e-4f);

    // Shallow wading (in water, eyes above water) adds 0.01 * horizDist.
    for (int x = 0; x <= 6; ++x)
      world.setBlock(Pos{x, 64, 2}, Blocks::WATER.defaultState(), 18);
    auto wader =
        std::make_shared<ServerPlayer>(world, Vec3{1.5, 64.0, 2.5}, "Wader");
    wader->creative = false;
    world.addEntity(wader);
    wader->updateFluidInteraction(world);
    assert(wader->isInWater() && !wader->isEyeInWater());
    wader->foodData.exhaustionLevel = 0.0f;
    wader->applyClientMovement(world, {3.5, 64.0, 2.5}, 0.0f, 0.0f, false);
    assert(std::abs(wader->foodData.exhaustionLevel - 0.02f) < 1e-4f);

    // Health damage exhaustion: absorbed -> 0; MobAttack health loss -> 0.1f; Starve -> 0.0f.
    auto victim =
        std::make_shared<ServerPlayer>(world, Vec3{-2.5, 64.0, 0.5}, "Victim");
    victim->creative = false;
    world.addEntity(victim);
    victim->attributes().ensure(AttributeId::MaxAbsorption).setBaseValue(10.0);
    victim->setAbsorptionAmount(10.0f);
    victim->foodData.exhaustionLevel = 0.0f;
    assert(victim->hurtServer(world, DamageSource::fromKind(DamageKind::MobAttack),
                              4.0f));
    assert(victim->foodData.exhaustionLevel == 0.0f);

    victim->invulnerableTime = 0;
    victim->setAbsorptionAmount(0.0f);
    assert(victim->hurtServer(world, DamageSource::fromKind(DamageKind::MobAttack),
                              4.0f));
    assert(std::abs(victim->foodData.exhaustionLevel - 0.1f) < 1e-5f);

    victim->invulnerableTime = 0;
    victim->foodData.exhaustionLevel = 0.0f;
    assert(victim->hurtServer(world, DamageSource::fromKind(DamageKind::Starve),
                              1.0f));
    assert(victim->foodData.exhaustionLevel == 0.0f);
  }

  // 7. A-P1-21: Main-hand item type swap resets attackStrengthTicker.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Swapper");
    world.addEntity(player);
    player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::IRON_SWORD, 1));
    player->tick(world);
    player->attackStrengthTicker = 30;
    // Same item type (even with damage changed) does NOT reset ticker.
    ItemStack damagedSword = itemStack(Items::IRON_SWORD, 1);
    damagedSword.hurtAndBreak(1, false);
    player->setItemSlot(EquipmentSlot::MainHand, damagedSword);
    player->tick(world);
    assert(player->attackStrengthTicker == 31);
    // Different item type resets ticker to 0.
    player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::IRON_AXE, 1));
    player->tick(world);
    assert(player->attackStrengthTicker == 0);
  }

  // 8. A-P1-22: Sword sweep speed gate, per-target enchanted damage, and 0.6x attacker knockback.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 6, 63, -4, 4);
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Sweeper");
    player->creative = false;
    player->onGround = true;
    ItemStack smiteSword =
        withItemEnchantment(itemStack(Items::IRON_SWORD, 1), "minecraft:smite", 5);
    player->setItemSlot(EquipmentSlot::MainHand, smiteSword);
    world.addEntity(player);
    player->tick(world);

    auto primary = createMob(world, "minecraft:pig");
    auto sideZombie = createMob(world, "minecraft:zombie");
    auto sideCow = createMob(world, "minecraft:cow");
    assert(primary && sideZombie && sideCow);
    primary->setNoAi(true);
    sideZombie->setNoAi(true);
    sideCow->setNoAi(true);
    sideZombie->attributes().ensure(AttributeId::Armor).setBaseValue(0.0);
    primary->setPos({1.8, 64.0, 0.5});
    sideZombie->setPos({2.2, 64.0, 1.0});
    sideCow->setPos({2.2, 64.0, 0.0});
    world.addEntity(primary);
    world.addEntity(sideZombie);
    world.addEntity(sideCow);

    // Moving faster than speed * 2.5 via client movement gates off sweep attack.
    player->applyClientMovement(world, {1.0, 64.0, 0.5}, 0.0f, 0.0f, true);
    player->attackStrengthTicker = 100;
    assert(player->attack(world, *primary));
    assert(sideZombie->health() == sideZombie->maxHealth());
    assert(sideCow->health() == sideCow->maxHealth());

    // Stationary client movement allows sweep (even if server deltaMovement is
    // non-zero), and Smite V applies to undead sideZombie but not sideCow.
    primary->invulnerableTime = 0;
    primary->setHealth(primary->maxHealth());
    player->applyClientMovement(world, {1.0, 64.0, 0.5}, 0.0f, 0.0f, true);
    player->setDeltaMovement({0.5, 0.0, 0.0});
    player->attackStrengthTicker = 100;
    assert(player->attack(world, *primary));
    const float zombieLost = sideZombie->maxHealth() - sideZombie->health();
    const float cowLost = sideCow->maxHealth() - sideCow->health();
    assert(cowLost > 0.5f);
    assert(zombieLost > cowLost + 5.0f);

    // Sprint knockback scales attacker horizontal deltaMovement by 0.6x and clears sprint.
    primary->invulnerableTime = 0;
    primary->setHealth(primary->maxHealth());
    player->setSprinting(true);
    player->setDeltaMovement({1.0, 0.0, -0.5});
    player->attackStrengthTicker = 100;
    assert(player->attack(world, *primary));
    assert(!player->isSprinting());
    assert(std::abs(player->deltaMovement.x - 0.6) < 1e-6);
    assert(std::abs(player->deltaMovement.z - (-0.3)) < 1e-6);
  }

  // 9. A-P1-23: Sleeper bed validity & dimension sleep rule.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 6, 63, -2, 6);
    world.setDayTime(14000);
    const Pos bedPos{2, 64, 2};
    world.setBlock(bedPos, Blocks::RED_BED.defaultState().with("part", "head"),
                   18);

    auto sleeper =
        std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 2.5}, "Sleeper");
    world.addEntity(sleeper);
    assert(sleeper->sleepInBedAt(world, bedPos));
    assert(sleeper->isSleeping());
    // Break the bed -> next tick wakes player without advancing sleepCounter.
    world.setBlock(bedPos, Blocks::AIR.defaultState(), 18);
    sleeper->tick(world);
    assert(!sleeper->isSleeping());
    assert(sleeper->sleepCounter == 0);

    // LivingEntity (villager) also wakes when its bed is broken.
    world.setBlock(bedPos, Blocks::RED_BED.defaultState().with("part", "head"),
                   18);
    auto villager = createMob(world, "minecraft:villager");
    assert(villager != nullptr);
    villager->setNoAi(true);
    villager->setPos({2.5, 64.0, 2.5});
    world.addEntity(villager);
    villager->startSleeping(world, bedPos);
    assert(villager->isSleeping());
    world.setBlock(bedPos, Blocks::AIR.defaultState(), 18);
    villager->tick(world);
    assert(!villager->isSleeping());

    // Dimension forbidding sleep (Nether) wakes sleeping player before sleepCounter advances.
    World nether(netherDimensionType(), 1000000, "minecraft:the_nether");
    setupFloor(nether, Blocks::NETHERRACK.defaultState(), -2, 6, 63, -2, 6);
    nether.setBlock(bedPos, Blocks::RED_BED.defaultState().with("part", "head"),
                    18);
    auto netherSleeper = std::make_shared<ServerPlayer>(
        nether, Vec3{2.5, 64.0, 2.5}, "NetherSleeper");
    nether.addEntity(netherSleeper);
    netherSleeper->startSleeping(nether, bedPos);
    assert(netherSleeper->isSleeping());
    netherSleeper->tick(nether);
    assert(!netherSleeper->isSleeping());
    assert(netherSleeper->sleepCounter == 0);
  }

  // 10. A-P2-6: Fluid exit hop uses Entity::isFree (blocked by liquid above wall).
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
    world.setBlock(Pos{0, 64, 0}, Blocks::WATER.defaultState(), 18);
    world.setBlock(Pos{1, 64, 0}, Blocks::STONE.defaultState(), 18);
    // Case A: near water surface (y=64.5) with air at y=65 -> isFree is true -> hops to y=0.3f.
    auto hopper = std::make_shared<LivingEntity>("minecraft:villager");
    hopper->setPos({0.65, 64.5, 0.5});
    hopper->yaw = -90.0f; // +X
    world.addEntity(hopper);
    hopper->updateFluidInteraction(world);
    assert(hopper->isInWater());
    hopper->setDeltaMovement({0.2, 0.0, 0.0});
    hopper->travel(world, {});
    assert(hopper->horizontalCollision);
    assert(std::abs(hopper->deltaMovement.y - static_cast<double>(0.3f)) < 1e-5);

    // Case B: water at y=65 above wall -> isFree is false (liquid in target AABB) -> no 0.3f hop.
    world.setBlock(Pos{0, 65, 0}, Blocks::WATER.defaultState(), 18);
    world.setBlock(Pos{1, 65, 0}, Blocks::WATER.defaultState(), 18);
    auto submerged = std::make_shared<LivingEntity>("minecraft:villager");
    submerged->setPos({0.65, 64.5, 0.5});
    submerged->yaw = -90.0f;
    world.addEntity(submerged);
    submerged->updateFluidInteraction(world);
    assert(submerged->isInWater());
    submerged->setDeltaMovement({0.2, 0.0, 0.0});
    submerged->travel(world, {});
    assert(submerged->horizontalCollision);
    assert(submerged->deltaMovement.y < 0.25);
  }

  // 11. A-P2-8: Missing Health in NBT defaults to post-load maxHealth().
  {
    auto mob = createMob("minecraft:villager");
    assert(mob != nullptr);
    mob->setHealth(5.0f);
    nbt::Tag root = nbt::Tag::makeCompound();
    nbt::Tag attrs = nbt::Tag::makeList(10);
    nbt::Tag maxHp = nbt::Tag::makeCompound();
    maxHp.put("id", nbt::Tag::makeString("minecraft:max_health"));
    maxHp.put("base", nbt::Tag::makeDouble(44.0));
    attrs.asList().push_back(std::move(maxHp));
    root.put("attributes", std::move(attrs));
    mob->readAdditionalSaveData(root);
    assert(std::abs(mob->maxHealth() - 44.0f) < 1e-4f);
    assert(std::abs(mob->health() - 44.0f) < 1e-4f);
  }

  // 12. B-P2-7: Mob checked loader accepts compound (and list) CustomName while preserving PersistenceRequired.
  {
    World world;
    nbt::Tag zombieTag = nbt::Tag::makeCompound();
    zombieTag.put("id", nbt::Tag::makeString("minecraft:zombie"));
    zombieTag.put("UUID", nbt::Tag::makeIntArray({1, 2, 3, 4}));
    nbt::Tag posList = nbt::Tag::makeList(6);
    posList.asList().push_back(nbt::Tag::makeDouble(0.5));
    posList.asList().push_back(nbt::Tag::makeDouble(64.0));
    posList.asList().push_back(nbt::Tag::makeDouble(0.5));
    zombieTag.put("Pos", std::move(posList));
    nbt::Tag customNameComp = nbt::Tag::makeCompound();
    customNameComp.put("text", nbt::Tag::makeString("Captain"));
    zombieTag.put("CustomName", std::move(customNameComp));
    zombieTag.put("PersistenceRequired", nbt::Tag::makeByte(0));

    const auto decoded = entity_codec::decodeEntityNbt(world, zombieTag);
    assert(decoded.status == entity_codec::DecodeStatus::Ok);
    assert(decoded.entity != nullptr);
    assert(decoded.entity->customName().has_value());
    assert(*decoded.entity->customName() == "Captain");
    auto *mob = dynamic_cast<Mob *>(decoded.entity.get());
    assert(mob != nullptr && !mob->isPersistenceRequired());

    // Direct checked loader accepts TAG_List CustomName and rejects non-component TAG_Int.
    auto directMob = createMob(world, "minecraft:zombie");
    assert(directMob != nullptr);
    bool unsupported = false;
    std::string err;
    nbt::Tag listNameTag = nbt::Tag::makeCompound();
    listNameTag.put("CustomName", nbt::Tag::makeList(8));
    listNameTag.put("PersistenceRequired", nbt::Tag::makeByte(1));
    assert(directMob->readAdditionalSaveDataChecked(world, listNameTag,
                                                    unsupported, err));
    assert(directMob->isPersistenceRequired());

    nbt::Tag badNameTag = nbt::Tag::makeCompound();
    badNameTag.put("CustomName", nbt::Tag::makeInt(42));
    assert(!directMob->readAdditionalSaveDataChecked(world, badNameTag,
                                                     unsupported, err));
    assert(!unsupported);
  }
}

void testBatch1Worker2AuditParityFixes() {
  // 1. N-P0-3: Shield durability wear saturates cleanly on 2^31f damage (no UB).
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
    for (int initialDmg : {0, 25}) {
      auto defender = std::make_shared<ServerPlayer>(
          world, Vec3{0.5, 64.0, 0.5}, "ShieldSat");
      defender->creative = false;
      defender->setYHeadRot(0.0f); // facing +Z
      ItemStack shield = itemStack(Items::SHIELD, 1);
      if (initialDmg > 0)
        shield = withItemDamage(std::move(shield), initialDmg);
      defender->setItemSlot(EquipmentSlot::OffHand, shield);
      defender->startUsingItem(EquipmentSlot::OffHand, shield, 72000);
      world.addEntity(defender);
      for (int i = 0; i < 5; ++i)
        world.tick();
      assert(defender->isBlocking());

      DamageSource huge = DamageSource::fromKind(DamageKind::MobAttack);
      huge.sourcePosition = Vec3{0.5, 64.0, 2.5};
      const bool hurt = defender->hurtServer(world, huge, 2147483648.0f);
      assert(!hurt);
      assert(defender->health() == defender->maxHealth());
      assert(defender->getItemBySlot(EquipmentSlot::OffHand).empty());
      assert(!defender->isUsingItem());
    }
  }

  // 2. A-P1-13 PARTIAL: Vertical 90-degree shield boundary & custom BlocksAttacks component.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);

    // 2a. Purely vertical hit (dx = 0, dz = 0 -> angle = 90 deg) IS blocked by default 90 deg shield.
    auto defender = std::make_shared<ServerPlayer>(
        world, Vec3{0.5, 64.0, 0.5}, "VerticalShield");
    defender->creative = false;
    defender->setYHeadRot(0.0f);
    ItemStack shield = itemStack(Items::SHIELD, 1);
    defender->setItemSlot(EquipmentSlot::OffHand, shield);
    defender->startUsingItem(EquipmentSlot::OffHand, shield, 72000);
    world.addEntity(defender);
    for (int i = 0; i < 5; ++i)
      world.tick();
    DamageSource overhead = DamageSource::fromKind(DamageKind::MobAttack);
    overhead.sourcePosition = Vec3{0.5, 68.0, 0.5};
    assert(!defender->hurtServer(world, overhead, 6.0f));
    assert(defender->health() == defender->maxHealth());

    // 2b. Custom minecraft:blocks_attacks: 0s delay, 60-deg angle, partial MobAttack reduction,
    //     bypassed_by PlayerAttack, custom item_damage (threshold 5, base 2, factor 0.5).
    ItemStack customShield = itemStack(Items::SHIELD, 1);
    auto comps = std::make_shared<ItemComponentData>();
    nbt::Tag ba = nbt::Tag::makeCompound();
    ba.put("block_delay_seconds", nbt::Tag::makeFloat(0.0f));
    ba.put("bypassed_by", nbt::Tag::makeString("minecraft:player_attack"));
    nbt::Tag reds = nbt::Tag::makeList(10);
    nbt::Tag r0 = nbt::Tag::makeCompound();
    r0.put("horizontal_blocking_angle", nbt::Tag::makeFloat(60.0f));
    r0.put("type", nbt::Tag::makeString("minecraft:mob_attack"));
    r0.put("base", nbt::Tag::makeFloat(2.0f));
    r0.put("factor", nbt::Tag::makeFloat(0.5f));
    reds.asList().push_back(std::move(r0));
    ba.put("damage_reductions", std::move(reds));
    nbt::Tag idf = nbt::Tag::makeCompound();
    idf.put("threshold", nbt::Tag::makeFloat(5.0f));
    idf.put("base", nbt::Tag::makeFloat(2.0f));
    idf.put("factor", nbt::Tag::makeFloat(0.5f));
    ba.put("item_damage", std::move(idf));
    comps->setExtra("minecraft:blocks_attacks", std::move(ba));
    customShield.components = std::move(comps);

    auto customDef = std::make_shared<ServerPlayer>(
        world, Vec3{2.5, 64.0, 0.5}, "CustomShield");
    customDef->creative = false;
    customDef->setYHeadRot(0.0f); // +Z
    customDef->setItemSlot(EquipmentSlot::OffHand, customShield);
    customDef->startUsingItem(EquipmentSlot::OffHand, customShield, 72000);
    world.addEntity(customDef);
    // 0s block delay -> blocking immediately without ticking 5 ticks!
    assert(customDef->isBlocking());

    // Vertical 90-deg hit exceeds 60-deg custom angle -> NOT blocked.
    DamageSource vertCustom = DamageSource::fromKind(DamageKind::MobAttack);
    vertCustom.sourcePosition = Vec3{2.5, 68.0, 0.5};
    assert(customDef->hurtServer(world, vertCustom, 4.0f));
    assert(std::abs(customDef->health() - 16.0f) < 1e-4f);

    // Front hit of 10 MobAttack -> blocks 2 + 0.5*10 = 7, takes 3 dmg; item wear = floor(2 + 0.5*7) = 5.
    customDef->invulnerableTime = 0;
    customDef->setHealth(20.0f);
    DamageSource frontMob = DamageSource::fromKind(DamageKind::MobAttack);
    frontMob.sourcePosition = Vec3{2.5, 64.0, 2.5};
    assert(customDef->hurtServer(world, frontMob, 10.0f));
    assert(std::abs(customDef->health() - 17.0f) < 1e-4f);
    assert(customDef->getItemBySlot(EquipmentSlot::OffHand).damageValue() == 5);

    // PlayerAttack is in bypassed_by -> takes full damage (0 blocked).
    customDef->invulnerableTime = 0;
    customDef->setHealth(20.0f);
    DamageSource frontPlayer = DamageSource::fromKind(DamageKind::PlayerAttack);
    frontPlayer.sourcePosition = Vec3{2.5, 64.0, 2.5};
    assert(customDef->hurtServer(world, frontPlayer, 6.0f));
    assert(std::abs(customDef->health() - 14.0f) < 1e-4f);
  }

  // 3. A-P1-19: Starvation Easy/Normal/Hard/Peaceful floors + bypassesEffects.
  {
    const auto runStarveStep = [](Difficulty diff, float startHp,
                                  bool withResistance) -> float {
      World world;
      setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
      world.setDifficulty(diff);
      world.rules.naturalHealthRegeneration = false;
      auto p = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5},
                                              "Starver");
      p->creative = false;
      p->setHealth(startHp);
      p->foodData.foodLevel = 0;
      p->foodData.saturationLevel = 0.0f;
      p->foodData.tickTimer = 79;
      if (withResistance) {
        p->addEffect(MobEffectInstance{MobEffectId::Resistance, 200, 4});
      }
      world.addEntity(p);
      p->tick(world);
      return p->health();
    };
    assert(std::abs(runStarveStep(Difficulty::Easy, 11.0f, true) - 10.0f) <
           1e-4f);
    assert(std::abs(runStarveStep(Difficulty::Easy, 10.0f, false) - 10.0f) <
           1e-4f);
    assert(std::abs(runStarveStep(Difficulty::Normal, 2.0f, true) - 1.0f) <
           1e-4f);
    assert(std::abs(runStarveStep(Difficulty::Normal, 1.0f, false) - 1.0f) <
           1e-4f);
    assert(std::abs(runStarveStep(Difficulty::Hard, 1.0f, true) - 0.0f) <
           1e-4f);
    assert(std::abs(runStarveStep(Difficulty::Peaceful, 15.0f, false) - 14.0f) <
           1e-4f);
    const DamageSource starveSrc = DamageSource::fromKind(DamageKind::Starve);
    assert(starveSrc.bypassesArmor && starveSrc.bypassesEffects &&
           starveSrc.noKnockback && starveSrc.foodExhaustion == 0.0f);
  }

  // 4. A-P1-24: Respawn sets invulnerableTime=0 and clears freeze on die & respawn.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    auto p = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Resp");
    p->creative = false;
    world.addEntity(p);
    p->setTicksFrozen(120);
    p->die(world, DamageSource::fromKind(DamageKind::Generic));
    assert(p->ticksFrozen() == 0);

    p->setTicksFrozen(95);
    p->invulnerableTime = 20;
    p->resetForRespawn({1.5, 64.0, 1.5}, 0.0f, 0.0f);
    assert(p->invulnerableTime == 0);
    assert(p->ticksFrozen() == 0);
  }

  // 5. Track A New P1: Magic has noKnockback=true while still mitigated by Resistance.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    auto mob = std::make_shared<LivingEntity>("minecraft:villager");
    mob->setPos({0.5, 64.0, 0.5});
    mob->onGround = true;
    mob->deltaMovement = {};
    world.addEntity(mob);
    DamageSource magic = DamageSource::fromKind(DamageKind::Magic);
    magic.sourcePosition = Vec3{0.5, 64.0, 2.5};
    assert(magic.noKnockback && magic.bypassesArmor && !magic.bypassesResistance);
    assert(mob->hurtServer(world, magic, 4.0f));
    assert(mob->deltaMovement.lengthSqr() < 1e-12);
    assert(std::abs(mob->health() - 16.0f) < 1e-4f);
  }

  // 6. A-P1-20 PARTIAL & Track A New P2: OnFire exhaustion=0 & jump exhaustion.
  {
    const DamageSource onFire = DamageSource::fromKind(DamageKind::OnFire);
    const DamageSource inFire = DamageSource::fromKind(DamageKind::Fire);
    assert(onFire.isFire && onFire.bypassesArmor && onFire.noKnockback &&
           onFire.foodExhaustion == 0.0f);
    assert(inFire.isFire && std::abs(inFire.foodExhaustion - 0.1f) < 1e-6f);

    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    auto p = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Jumper");
    p->creative = false;
    p->onGround = true;
    world.addEntity(p);
    p->foodData.exhaustionLevel = 0.0f;
    p->setSprinting(false);
    p->applyClientMovement(world, {0.5, 64.42, 0.5}, 0.0f, 0.0f, false);
    assert(std::abs(p->foodData.exhaustionLevel - 0.05f) < 1e-5f);
    assert(p->deltaMovement.lengthSqr() < 1e-12);

    p->applyClientMovement(world, {0.5, 64.0, 0.5}, 0.0f, 0.0f, true);
    p->foodData.exhaustionLevel = 0.0f;
    p->setSprinting(true);
    p->applyClientMovement(world, {0.5, 64.42, 0.5}, 0.0f, 0.0f, false);
    assert(std::abs(p->foodData.exhaustionLevel - 0.2f) < 1e-5f);
  }

  // 7. A-P1-3 PARTIAL & A-P1-4 PARTIAL: Unloaded-neighbor guard & fast-fall probe.
  {
    // 7a. Unloaded neighbor chunk suppresses landing checkFallDamage.
    World unloadedW;
    unloadedW.loadChunk(0, 0); // (-1, 0) is unloaded!
    for (int lx = 0; lx < 16; ++lx)
      for (int lz = 0; lz < 16; ++lz)
        unloadedW.setBlock(Pos{lx, 63, lz}, Blocks::STONE.defaultState(), 18);
    auto edgePlayer = std::make_shared<ServerPlayer>(
        unloadedW, Vec3{0.5, 75.0, 8.5}, "EdgeFall");
    edgePlayer->creative = false;
    unloadedW.addEntity(edgePlayer);
    edgePlayer->fallDistance = 12.0;
    edgePlayer->applyClientMovement(unloadedW, {0.5, 64.0, 8.5}, 0.0f, 0.0f,
                                    true);
    assert(edgePlayer->health() == edgePlayer->maxHealth());

    // 7b. Fast-fall probe through cobweb resets fallDistance before landing check.
    World probeW;
    setupFloor(probeW, Blocks::STONE.defaultState(), -2, 6, 63, -2, 6);
    probeW.setBlock(Pos{2, 64, 2}, Blocks::STONE.defaultState(), 18);
    probeW.setBlock(Pos{2, 66, 2}, Blocks::COBWEB.defaultState(), 18);
    auto fastFaller = std::make_shared<ServerPlayer>(
        probeW, Vec3{2.5, 67.5, 2.5}, "FastFall");
    fastFaller->creative = false;
    probeW.addEntity(fastFaller);
    fastFaller->fallDistance = 14.0;
    // Drop 2.5 blocks through cobweb at y=66 onto stone at y=64: probe resets
    // 14.0 -> 0.0, landing adds 2.5 <= 3 -> 0 damage.
    fastFaller->applyClientMovement(probeW, {2.5, 65.0, 2.5}, 0.0f, 0.0f, true);
    assert(fastFaller->health() == fastFaller->maxHealth());
  }

  // 8. A-P1-14 PARTIAL: Virtual calculateHorizontalHurtKnockbackDirection (including (0, 0)).
  {
    class CustomKbEntity : public Entity {
    public:
      std::pair<double, double> dir;
      explicit CustomKbEntity(std::pair<double, double> d)
          : Entity("minecraft:arrow"), dir(d) {}
      void tick(World &) override {}
      std::optional<std::pair<double, double>>
      calculateHorizontalHurtKnockbackDirection(
          const LivingEntity &, const DamageSource &) const override {
        return dir;
      }
    };

    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
    auto victim = std::make_shared<LivingEntity>("minecraft:villager");
    victim->setPos({0.5, 64.0, 0.5});
    victim->onGround = true;
    world.addEntity(victim);

    // Non-zero custom push vector (+1, 0) pushes victim +X regardless of entity position.
    auto pushEast = std::make_shared<CustomKbEntity>(std::pair<double, double>{1.0, 0.0});
    pushEast->setPos({0.5, 65.0, 10.5});
    victim->deltaMovement = {};
    assert(victim->hurtServer(
        world, DamageSource::fromKind(DamageKind::Projectile, nullptr, pushEast.get()),
        1.0f));
    assert(victim->deltaMovement.x > 0.3 && std::abs(victim->deltaMovement.z) < 1e-6);

    // Zero horizontal vector (0, 0) honors random-direction branch rather than +Z impact offset.
    auto verticalHit = std::make_shared<CustomKbEntity>(std::pair<double, double>{0.0, 0.0});
    verticalHit->setPos({0.5, 68.0, 10.5}); // Pure +Z offset if fallback were wrongly used.
    bool sawNonZeroX = false;
    for (int i = 0; i < 8; ++i) {
      victim->invulnerableTime = 0;
      victim->setHealth(20.0f);
      victim->deltaMovement = {};
      assert(victim->hurtServer(
          world,
          DamageSource::fromKind(DamageKind::Projectile, nullptr, verticalHit.get()),
          1.0f));
      if (std::abs(victim->deltaMovement.x) > 1e-4)
        sawNonZeroX = true;
    }
    assert(sawNonZeroX);
  }

  // 9. A-P1-17 PARTIAL, A-P2-5 PARTIAL & Track A New P2:
  //    Expired duration-0 Wither, deferred instant effect merging, negative wrapped harm.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);

    // 9a. Duration-0 Wither expires without dealing a spurious damage tick.
    auto mob = std::make_shared<LivingEntity>("minecraft:villager");
    mob->setPos({0.5, 64.0, 0.5});
    mob->setHealth(20.0f);
    world.addEntity(mob);
    assert(mob->addEffect(MobEffectInstance{MobEffectId::Wither, 0, 0}));
    world.tick();
    assert(mob->health() == 20.0f);
    assert(!mob->hasEffect(MobEffectId::Wither));

    // 9b. InstantHealth via addEffect defers to tickEffects and merges higher amplifier.
    mob->setHealth(5.0f);
    assert(mob->addEffect(MobEffectInstance{MobEffectId::InstantHealth, 1, 0}));
    assert(mob->health() == 5.0f);
    assert(mob->hasEffect(MobEffectId::InstantHealth));
    assert(mob->addEffect(MobEffectInstance{MobEffectId::InstantHealth, 1, 1}));
    assert(mob->health() == 5.0f);
    world.tick();
    assert(std::abs(mob->health() - 13.0f) < 1e-4f); // 4 << 1 = 8 heal
    assert(!mob->hasEffect(MobEffectId::InstantHealth));

    // 9c. Wrapped negative InstantDamage (amp 29: 6 << 29 == -1073741824) still
    //     enters ServerPlayer::hurtServer (amount != 0.0f) and sets hurt feedback.
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{2.5, 64.0, 0.5}, "WrapHarm");
    player->creative = false;
    player->setHealth(20.0f);
    player->invulnerableTime = 0;
    player->hurtTime = 0;
    world.addEntity(player);
    assert(player->addEffect(MobEffectInstance{MobEffectId::InstantDamage, 1, 29}));
    world.tick();
    assert(player->health() == 20.0f);
    assert(player->invulnerableTime > 0);
    assert(player->hurtTime > 0);
  }

  // 10. A-P1-18 PARTIAL: FlyIntoWall damage kind & ServerPlayer::travel ability flight.
  {
    const DamageSource wall = DamageSource::fromKind(DamageKind::FlyIntoWall);
    assert(wall.bypassesArmor && wall.noKnockback && wall.foodExhaustion == 0.0f);

    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    world.setBlock(Pos{0, 64, 0}, Blocks::WATER.defaultState(), 18);
    world.setBlock(Pos{0, 65, 0}, Blocks::WATER.defaultState(), 18);
    auto flyer = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.5, 0.5}, "Flyer");
    flyer->flying = true;
    world.addEntity(flyer);
    flyer->updateFluidInteraction(world);
    assert(flyer->isInWater());
    assert(!flyer->isAffectedByFluids());
    flyer->setDeltaMovement({0.0, 0.5, 0.0});
    flyer->travel(world, {});
    // Player.travel restores deltaMovement.y = oldY * 0.6 (0.3) without fluid/gravity drag.
    assert(std::abs(flyer->deltaMovement.y - 0.3) < 1e-6);
  }

  // 11. A-P1-21 PARTIAL: Main-hand item-use completion resets attackStrengthTicker on same tick.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    auto eater = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Eater");
    eater->creative = false;
    eater->foodData.foodLevel = 10;
    ItemStack apple = itemStack(Items::APPLE, 1);
    eater->setItemSlot(EquipmentSlot::MainHand, apple);
    world.addEntity(eater);
    eater->tick(world);
    eater->attackStrengthTicker = 40;
    eater->startUsingItem(EquipmentSlot::MainHand, apple, 1);
    eater->tick(world);
    // Eating the last apple empties MainHand inside updatingUsingItem -> reset on same tick!
    assert(eater->getItemBySlot(EquipmentSlot::MainHand).empty());
    assert(eater->attackStrengthTicker == 0);
  }

  // 12. A-P1-23 PARTIAL: Daylight WHEN_DARK sleep validation.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 6, 63, -2, 6);
    const Pos bedPos{2, 64, 2};
    world.setBlock(bedPos, Blocks::RED_BED.defaultState().with("part", "head"), 18);

    auto sleeper = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 2.5}, "DaySleep");
    world.addEntity(sleeper);

    // Clear noon (dayTime=6000, skyDarken=0) rejects sleepInBedAt and wakes sleeper on tick.
    world.setDayTime(6000);
    assert(!sleeper->sleepInBedAt(world, bedPos));
    sleeper->startSleeping(world, bedPos);
    assert(sleeper->isSleeping());
    sleeper->tick(world);
    assert(!sleeper->isSleeping());

    // Night (dayTime=14000) allows sleeping and stays sleeping across tick.
    world.setDayTime(14000);
    assert(sleeper->sleepInBedAt(world, bedPos));
    sleeper->tick(world);
    assert(sleeper->isSleeping());
    sleeper->stopSleeping(world);

    // Daytime thunderstorm also allows sleeping.
    world.setDayTime(6000);
    world.setWeatherParameters(0, 6000, true, true);
    world.prepareWeather();
    assert(world.isThundering());
    assert(sleeper->sleepInBedAt(world, bedPos));
    sleeper->tick(world);
    assert(sleeper->isSleeping());
  }

  // 13. Track A New P1: ServerPlayer::onExplosionHit wind charge & WindCharged on KILLED (20 ticks).
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "WindJump");
    player->creative = false;
    world.addEntity(player);

    auto wc = createEntityById(world, "minecraft:wind_charge", {0.5, 64.0, 0.5});
    assert(wc != nullptr);
    player->onExplosionHit(world, wc.get());
    assert(player->isIgnoringFallDamageFromCurrentImpulse());
    assert(std::abs(player->currentImpulseImpactPos().y - 64.0) < 1e-6);
    // Landing back at y=64.0 negates fall damage.
    assert(!player->causeFallDamage(world, 10.0, 1.0f, DamageKind::Fall));
    assert(player->health() == player->maxHealth());

    // Non-wind-charge explosion clears ignoreFallDamageFromCurrentImpulse.
    player->onExplosionHit(world, wc.get());
    assert(player->isIgnoringFallDamageFromCurrentImpulse());
    auto tnt = createEntityById(world, "minecraft:tnt", {0.5, 64.0, 0.5});
    player->onExplosionHit(world, tnt.get());
    assert(!player->isIgnoringFallDamageFromCurrentImpulse());

    // WindCharged burst triggers at deathTime == 20 (KILLED removal), NOT immediately in die().
    auto bystander = createMob(world, "minecraft:zombie");
    auto winded = createMob(world, "minecraft:zombie");
    assert(bystander && winded);
    bystander->setNoAi(true);
    winded->setNoAi(true);
    bystander->setPos({2.5, 64.0, 0.5});
    winded->setPos({0.5, 64.0, 0.5});
    bystander->deltaMovement = {};
    world.addEntity(bystander);
    world.addEntity(winded);
    assert(winded->addEffect(MobEffectInstance{MobEffectId::WindCharged, 100, 0}));
    assert(winded->hurtServer(world, DamageSource::fromKind(DamageKind::GenericKill),
                              100.0f));
    assert(winded->isDeadOrDying());
    assert(bystander->deltaMovement.lengthSqr() < 1e-12); // Not immediately in die()!
    for (int t = 0; t < 20; ++t)
      world.tick();
    assert(winded->isRemoved());
    assert(bystander->deltaMovement.x > 0.0 || bystander->deltaMovement.y > 0.0);
  }
}

void testMinecartTntRetainsOnlySharedCausers() {
  class ExplosionTarget final : public LivingEntity {
  public:
    ExplosionTarget() : LivingEntity("minecraft:zombie") {}
    bool hurtServer(World &, const DamageSource &source, float) override {
      sawExplosion = source.isExplosion;
      correctCauser = source.causingEntity == expectedCauser;
      return true;
    }
    const Entity *expectedCauser = nullptr;
    bool sawExplosion = false;
    bool correctCauser = false;
  };

  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -3, 3, 63, -3, 3);
  auto target = std::make_shared<ExplosionTarget>();
  target->setPos({2.5, 64.0, 0.5});
  world.addEntity(target);

  LivingEntity borrowed("minecraft:zombie");
  auto cart = std::make_shared<MinecartTNT>(world, Vec3{0.5, 64.0, 0.5});
  world.addEntity(cart);
  const auto borrowedSource =
      DamageSource::fromKind(DamageKind::MobAttack, &borrowed);
  cart->primeFuse(world, &borrowedSource);
  cart->fuse = 0;
  cart->tick(world);
  assert(target->sawExplosion && target->correctCauser);

  auto owned = std::make_shared<LivingEntity>("minecraft:zombie");
  std::weak_ptr<LivingEntity> weakCauser = owned;
  target->expectedCauser = owned.get();
  const auto ownedSource =
      DamageSource::fromKind(DamageKind::MobAttack, owned.get());
  cart = std::make_shared<MinecartTNT>(world, Vec3{0.5, 64.0, 0.5});
  world.addEntity(cart);
  cart->primeFuse(world, &ownedSource);
  owned.reset();
  assert(!weakCauser.expired());
  target->sawExplosion = false;
  cart->fuse = 0;
  cart->tick(world);
  assert(target->sawExplosion && target->correctCauser);
  assert(weakCauser.expired());
}

void testIndirectMagicPotionKnockback() {
  World world;
  auto potion = std::make_shared<ThrownPotion>();
  potion->setPos({0.5, 64.0, 0.5});
  potion->setDeltaMovement(0.0, 0.0, 1.0);
  LivingEntity victim("minecraft:villager");
  victim.setPos({2.5, 64.0, 1.5});
  victim.attributes().ensure(AttributeId::Armor).setBaseValue(20.0);

  const auto magic =
      DamageSource::fromKind(DamageKind::Magic, nullptr, potion.get());
  const auto indirect =
      DamageSource::fromKind(DamageKind::IndirectMagic, nullptr, potion.get());
  assert(magic.bypassesArmor && magic.noKnockback);
  assert(indirect.bypassesArmor && !indirect.noKnockback);
  assert(victim.hurtServer(world, magic, 2.0f));
  assert(victim.health() == 18.0f && victim.deltaMovement.lengthSqr() == 0.0);

  victim.invulnerableTime = 0;
  const MobEffectInstance harm{MobEffectId::InstantDamage, 1, 0};
  applyPotionEffects(world, victim, std::span{&harm, 1}, potion.get(), nullptr,
                     1.0);
  assert(victim.health() == 12.0f);
  assert(victim.deltaMovement.x > victim.deltaMovement.z);
  assert(victim.deltaMovement.z > 0.0);
}

void testGenericDamageHolder() {
  World world;
  LivingEntity victim("minecraft:villager");
  victim.attributes().ensure(AttributeId::Armor).setBaseValue(8);
  victim.attributes().ensure(AttributeId::ArmorToughness).setBaseValue(2);
  const auto generic = DamageSource::fromKind(DamageKind::Generic);
  assert(generic.bypassesArmor && generic.noKnockback);
  assert(victim.hurtServer(world, generic, 1.0f));
  assert(victim.health() == 19);
  const auto fallback = DamageSource::fromKind(
      DamageKind::Generic, nullptr, nullptr, std::nullopt, "example:impact");
  assert(!fallback.bypassesArmor && !fallback.noKnockback);
  victim.invulnerableTime = 0;
  assert(victim.hurtServer(world, fallback, 1.0f));
  assert(std::abs(victim.health() - 18.304f) < 1e-5f);
  const auto dry = DamageSource::fromKind(DamageKind::DryOut);
  assert(!dry.bypassesArmor && dry.noKnockback);
}

void testP1DamageMemoryAndRiding() {
  World w;
  w.loadChunk(0, 0);
  auto player = std::make_shared<ServerPlayer>(w, Vec3{2, 64, 2}, "Owner");
  auto wolf = std::dynamic_pointer_cast<Wolf>(createMob(w, "minecraft:wolf"));
  auto zombie = createMob(w, "minecraft:zombie");
  auto cow = createMob(w, "minecraft:cow");
  wolf->setPos(3,64,2);
  zombie->setPos(4,64,2);
  cow->setPos(6,64,2);
  w.addEntity(player);
  w.addEntity(wolf);
  w.addEntity(zombie);
  w.addEntity(cow);
  wolf->tame(*player);
  wolf->setOrderedToSit(false);
  auto src = DamageSource::fromKind(DamageKind::Projectile, player.get());
  src.explicitType = "minecraft:wind_charge";
  zombie->noActionTime = 601;
  assert(zombie->hurtServer(w, src, 1));
  assert(zombie->noActionTime == 0 && !zombie->lastHurtByMob());
  assert(zombie->lastHurtByPlayer() == player);
  zombie->noActionTime = 602;
  assert(!zombie->hurtServer(w, src, 1) && zombie->noActionTime == 0);
  assert(cow->hurtServer(w, src, 1) && cow->lastHurtByMob() == player);
  src.explicitType = "minecraft:mob_attack_no_aggro";
  assert(zombie->hurtServer(w, src, 3) && !zombie->lastHurtByMob());

  // This wolf follows the owner's attack, even though only the cow remembers
  // taking damage from that player. The timestamp is the attacker's clock.
  player->tickCount = 7;
  player->setLastHurtMob(*zombie);
  OwnerHurtTargetGoal assist(*wolf);
  assert(assist.canUse(w));
  assist.start(w);
  assert(wolf->getTarget() == zombie && !assist.canUse(w));
  auto cart = std::make_shared<Minecart>(w, Vec3{6,64,2});
  w.addEntity(cart);
  player->setLastHurtMob(*cart);
  assert(!player->lastHurtMob());
  assert(cow->startRiding(*cart, true));
  cow->fallDistance = 8;
  cow->rideTick(w);
  assert(cow->fallDistance == 0);
}

void testP1PlayerEquipment() {
  World w;
  w.loadChunk(0, 0);
  auto p = std::make_shared<ServerPlayer>(w, Vec3{5.5,64,5.5}, "Equipment");
  p->creative = false;
  w.addEntity(p);
  p->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:turtle_helmet", 1));
  p->tick(w);
  assert(!p->hasEffect(MobEffectId::WaterBreathing));
  p->setItemSlot(EquipmentSlot::Head, itemStack("minecraft:turtle_helmet", 1));
  p->tick(w);
  auto *breath = p->getEffect(MobEffectId::WaterBreathing);
  assert(breath && breath->duration == 200 && !breath->ambient &&
         !breath->visible && breath->showIcon);
  w.setBlock({5,65,5}, defaultState("water"));
  p->tick(w);
  p->tick(w);
  assert(p->isEyeInWater() && p->getEffect(MobEffectId::WaterBreathing)->duration < 200);
  w.setBlock({5,65,5}, Blocks::AIR.defaultState());
  p->tick(w);
  p->tick(w);

  auto data = std::make_shared<ItemComponentData>();
  auto eq = nbt::Tag::makeCompound();
  eq.put("slot", nbt::Tag::makeString("feet"));
  data->setExtra("minecraft:equippable", eq);
  data->setExtra("minecraft:glider", nbt::Tag::makeCompound());
  ItemStack custom(*itemStack("minecraft:diamond_boots", 1).item(), 1, data);
  p->setItemSlot(EquipmentSlot::Head, custom);
  p->onGround = false;
  assert(!p->tryToStartFallFlying(w));
  p->setItemSlot(EquipmentSlot::Feet, custom);
  auto cart = std::make_shared<Minecart>(w, p->position);
  w.addEntity(cart);
  assert(p->startRiding(*cart, true));
  assert(!p->tryToStartFallFlying(w));
  p->stopRiding();
  p->onGround = false;
  assert(p->tryToStartFallFlying(w));
  p->fallFlyTicks = 19;
  p->tick(w);
  assert(p->getItemBySlot(EquipmentSlot::Feet).damageValue() == 1);
  auto disabled = std::make_shared<ItemComponentData>(*data);
  disabled->markRemoved(ComponentId::Equippable);
  p->setItemSlot(EquipmentSlot::Feet, ItemStack(*custom.item(), 1, disabled));
  p->tick(w);
  assert(!p->isFallFlying());
}

void testPlayerCreditFromWolfAndReload() {
  World w;
  w.loadChunk(0, 0);
  const Vec3 p{1.5, 64, 1.5};
  auto owner = std::make_shared<ServerPlayer>(w, p, "Owner");
  auto wolf = std::dynamic_pointer_cast<Wolf>(createMob(w, "minecraft:wolf"));
  auto victim = createMob(w, "minecraft:zombie");
  assert(wolf && victim);
  w.addEntity(owner);
  w.addEntity(wolf);
  w.addEntity(victim);
  victim->setPos(p);
  wolf->tame(*owner);
  const auto attack =
      DamageSource::fromKind(DamageKind::MobAttack, wolf.get(), wolf.get());
  assert(victim->hurtServer(w, attack, 3));
  assert(victim->lastHurtByPlayerMemoryTime() == 100);
  assert(victim->lastHurtByPlayer() == owner);
  assert(victim->lastHurtByMob() == wolf);
  victim->baseTick(w);
  std::string error;
  auto tag = entity_codec::encodeEntityNbt(*victim, error);
  assert(error.empty() && tag.get("last_hurt_by_player"));
  const auto &uuid = tag.get("last_hurt_by_player")->asInts();
  assert(std::equal(uuid.begin(), uuid.end(), owner->uuid.begin(), owner->uuid.end()));

  World target;
  target.loadChunk(0, 0);
  auto loaded = entity_codec::decodeEntityNbt(target, tag);
  auto restored = std::dynamic_pointer_cast<LivingEntity>(loaded.entity);
  assert(restored && target.addEntity(restored));
  assert(restored->lastHurtByPlayerMemoryTime() == 99);
  assert(!restored->lastHurtByPlayer());
  target.observers().findEntityInOtherDimensions =
      [&](const EntityUuid &id) -> std::shared_ptr<Entity> {
    return id == owner->uuid ? owner : nullptr;
  };
  assert(restored->lastHurtByPlayer() == owner);
  // At time zero XP is no longer eligible. EntityReference itself clears
  // on the next baseTick, matching LivingEntity.java:477-481.
  for (int i = 0; i < 99; ++i)
    restored->baseTick(target);
  assert(restored->lastHurtByPlayerMemoryTime() == 0);
  assert(restored->lastHurtByPlayer() == owner);
  restored->baseTick(target);
  assert(!restored->lastHurtByPlayer());
  const auto expired = entity_codec::encodeEntityNbt(*restored, error);
  assert(error.empty() && !expired.get("last_hurt_by_player"));
  assert(!expired.get("last_hurt_by_player_memory_time"));

  // An unowned tamed wolf clears previous credit. An untamed wolf leaves
  // another player's existing credit alone.
  for (bool tame : {false, true}) {
    auto z = createMob(w, "minecraft:zombie");
    w.addEntity(z);
    z->setLastHurtByPlayer(owner, 37);
    wolf->setOwnerUuid(std::nullopt);
    wolf->setTame(tame, false);
    assert(z->hurtServer(w, attack, 3));
    assert(z->lastHurtByPlayerMemoryTime() == (tame ? 0 : 37));
    assert(z->lastHurtByPlayer() == (tame ? nullptr : owner));
  }
}

void testPlayerDeathEffectsFireOnce() {
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -3, 3, 63, -3, 3);
  const Vec3 spawn{0.5, 64.0, 0.5};
  auto player = std::make_shared<ServerPlayer>(world, spawn, "WindEffects");
  player->creative = false;
  world.addEntity(player);
  int bursts = 0;
  world.observers().explosionObserver = [&](Vec3, float, int) { ++bursts; };

  const auto killPlayer = [&] {
    assert(player->addEffect({MobEffectId::WindCharged, 100, 0}));
    assert(player->hurtServer(
        world, DamageSource::fromKind(DamageKind::GenericKill), 100.0f));
  };
  killPlayer();
  for (int i = 0; i < 19; ++i)
    player->tick(world);
  assert(player->deathTime == 19 && bursts == 0);
  player->tick(world);
  assert(player->deathTime == 20 && bursts == 1 && !player->isRemoved());
  player->tick(world);
  player->triggerOnDeathMobEffects(world);
  assert(bursts == 1);

  player->resetForRespawn(spawn, 0.0f, 0.0f);
  killPlayer();
  player->triggerOnDeathMobEffects(world);
  assert(player->deathTime < 20 && bursts == 2);
  for (int i = 0; i < 20; ++i)
    player->tick(world);
  assert(bursts == 2);
}

void testBlocksAttacksSaturationAndWear() {
  class Blocker final : public LivingEntity {
  public:
    Blocker() : LivingEntity("minecraft:zombie") {}
    void setRemainingUseTicks(int ticks) { useItemRemainingTicks_ = ticks; }
    float getSecondsToDisableBlocking() const override { return 5.0f; }
  };
  const auto makeShield = [](float delay, float cooldownScale) {
    ItemStack shield = itemStack(Items::SHIELD, 1);
    auto components = std::make_shared<ItemComponentData>();
    nbt::Tag blocking = nbt::Tag::makeCompound();
    blocking.put("block_delay_seconds", nbt::Tag::makeFloat(delay));
    blocking.put("disable_cooldown_scale", nbt::Tag::makeFloat(cooldownScale));
    components->setExtra("minecraft:blocks_attacks",
                         std::move(blocking));
    shield.components = std::move(components);
    return shield;
  };
  constexpr int maxTicks = std::numeric_limits<std::int32_t>::max();
  World world;
  Blocker mob;
  const ItemStack delayed = makeShield(150'000'000.0f, 1.0f);
  mob.setItemSlot(EquipmentSlot::OffHand, delayed);
  mob.startUsingItem(EquipmentSlot::OffHand, delayed, maxTicks);
  mob.setRemainingUseTicks(1);
  assert(!mob.isBlocking());
  mob.setRemainingUseTicks(0);
  assert(mob.isBlocking());

  const ItemStack shield = makeShield(0.0f, 150'000'000.0f);
  mob.setItemSlot(EquipmentSlot::OffHand, shield);
  mob.startUsingItem(EquipmentSlot::OffHand, shield, 72000);
  const auto front = DamageSource::fromKind(DamageKind::MobAttack, nullptr,
                                           nullptr, Vec3{0.0, 0.0, 1.0});
  assert(!mob.hurtServer(world, front, 6.0f));
  assert(mob.getItemBySlot(EquipmentSlot::OffHand).damageValue() == 0);

  ServerPlayer player(world, Vec3{0.0, 64.0, 0.0}, "Cooldown");
  player.creative = false;
  player.setItemSlot(EquipmentSlot::OffHand, shield);
  player.startUsingItem(EquipmentSlot::OffHand, shield, 72000);
  player.cooldowns.tick();
  mob.setPos({0.0, 64.0, 1.0});
  const auto attack = DamageSource::fromKind(DamageKind::MobAttack, &mob);
  assert(!player.hurtServer(world, attack, 6.0f));
  assert(player.cooldowns.remainingTicks("minecraft:shield") == maxTicks);
  player.cooldowns.tick();
  assert(player.cooldowns.remainingTicks("minecraft:shield") == maxTicks - 1);
}

void testPeacefulStarvationFloor() {
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  world.setDifficulty(Difficulty::Peaceful);
  world.rules.naturalHealthRegeneration = false;
  ServerPlayer player(world, Vec3{0.5, 64.0, 0.5}, "PeacefulFloor");
  player.creative = false;
  player.setHealth(11.0f);
  player.foodData.foodLevel = 0;
  player.foodData.saturationLevel = 0.0f;
  assert(player.addEffect({MobEffectId::Resistance, 200, 4}));
  player.foodData.tickTimer = 79;
  player.tick(world);
  assert(player.health() == 10.0f);
  for (int i = 0; i < 80; ++i)
    player.tick(world);
  assert(player.health() == 10.0f);
}

void testCrammingRollAndClimbablePushExclusion() {
  class PushTester final : public LivingEntity {
  public:
    PushTester() : LivingEntity("minecraft:zombie") {}
    using LivingEntity::pushEntities;
  };
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  world.rules.maxEntityCramming = 1;
  auto pusher = std::make_shared<PushTester>();
  auto candidate = std::make_shared<LivingEntity>("minecraft:zombie");
  pusher->setPos({0.9, 64.0, 0.5});
  candidate->setPos({1.1, 64.0, 0.5});
  world.addEntity(pusher);
  world.addEntity(candidate);

  world.setBlock({1, 64, 0}, Blocks::LADDER.defaultState(), 18);
  assert(!world.isEntityPushableBy(*pusher, *candidate));
  pusher->pushEntities(world);
  assert(candidate->deltaMovement.lengthSqr() == 0.0);
  world.setBlock({1, 64, 0}, Blocks::AIR.defaultState(), 18);
  assert(world.isEntityPushableBy(*pusher, *candidate));

  std::int64_t hitSeed = 0, missSeed = 0;
  while (Random(hitSeed).nextInt(4) != 0)
    ++hitSeed;
  while (Random(missSeed).nextInt(4) == 0)
    ++missSeed;
  world.random.setSeed(hitSeed);
  pusher->getRandom().setSeed(missSeed);
  const float health = pusher->health();
  pusher->pushEntities(world);
  assert(pusher->health() == health);
  assert(candidate->deltaMovement.lengthSqr() > 0.0);
  assert(world.random.nextInt(4) == 0);

  pusher->getRandom().setSeed(hitSeed);
  pusher->pushEntities(world);
  assert(pusher->health() == health - 6.0f);
}

void testOwnerlessTntCustomNbtChunkRoundTrip() {
  World world;
  world.loadChunk(0, 0);
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{0.5, 64.0, 0.5});
  tnt->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("value", nbt::Tag::makeInt(42));
  tnt->extraNbt->put("data", std::move(data));
  world.addEntity(tnt);

  const auto snapshot = world.snapshotChunkItemEntities(0, 0);
  assert(!snapshot.hasUnsupported && snapshot.records.size() == 1);
  std::string error;
  auto root = entity_codec::emptyEntityRoot(0, 0);
  assert(entity_codec::patchEntitySequence(root, snapshot.records, error));
  const auto decoded =
      entity_codec::decodeEntityChunk(entity_codec::encodeEntityChunk(root));
  assert(decoded.status == entity_codec::DecodeStatus::Ok);
  assert(decoded.records.size() == 1);
  const auto &record =
      std::get<entity_codec::GeneralEntityData>(decoded.records[0].payload);
  const auto *restored = record.tag.get("data");
  assert(restored && restored->get("value"));
  assert(restored->get("value")->asNumber() == 42);
}

void testArrowImpactAfterPortalWithoutDestination() {
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -2, 4, 63, -2, 2);
  world.setBlock({2, 65, 0}, Blocks::STONE.defaultState(), 18);
  Arrow arrow;
  arrow.setPos({0.5, 65.5, 0.5});
  arrow.setDeltaMovement(2.0, 0.0, 0.0);
  arrow.setAsInsidePortal({1, 65, 0}, PortalKind::NetherPortal);

  // This arrow has no world entity ID, so handling the portal can set a
  // cooldown but cannot enqueue a transfer.
  arrow.tick(world);
  assert(arrow.isOnPortalCooldown());
  assert(arrow.isInGround());
  assert(world.takePendingPortalTransfers().empty());
}

void testResolvedFallProbeAndImpulseDistance() {
  World world;
  setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  world.setBlock({0, 64, 0}, Blocks::STONE.defaultState(), 18);
  world.setBlock({0, 66, 0}, Blocks::COBWEB.defaultState(), 18);
  ServerPlayer player(world, Vec3{0.5, 67.5, 0.5}, "ResolvedFall");
  player.creative = false;
  player.fallDistance = 8.0;
  // The accepted endpoint lies beyond the cobweb, while the collision-resolved
  // movement stops just above it.
  player.applyClientMovement(world, {0.5, 65.0, 0.5}, 0.0f, 0.0f, true,
                             Vec3{0.0, -0.25, 0.0});
  assert(player.health() < player.maxHealth());

  player.invulnerableTime = 0;
  player.setHealth(player.maxHealth());
  player.setIgnoreFallDamageFromCurrentImpulse(true, {0.5, 70.5, 0.5});
  assert(player.causeFallDamage(world, 15.0, 1.0f, DamageKind::Fall));
  assert(player.health() == player.maxHealth() - 2.0f);
}

void testPushFastPathVanillaParity() {
  class PushTester final : public LivingEntity {
  public:
    PushTester() : LivingEntity("minecraft:zombie") {}
    using LivingEntity::pushEntities;
  };

  // Exercise a full word of ordinary targets between a self-masked word
  // and a partial tail. Both horizontal and vertical misses must be skipped.
  for (int limit : {0, 200}) {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), 7, 9, 71, 7, 9);
    world.rules.maxEntityCramming = limit;
    auto self = std::make_shared<PushTester>();
    self->setPos({8.0, 72.0, 8.0});
    world.addEntity(self);
    std::vector<std::shared_ptr<LivingEntity>> crowd;
    for (int i = 0; i < 130; ++i) {
      auto other = std::make_shared<LivingEntity>("minecraft:zombie");
      other->setPos({8.25, i == 82 ? 75.0 : 72.0, i == 93 ? 10.0 : 8.0});
      world.addEntity(other);
      crowd.push_back(other);
    }
    self->pushEntities(world);
    for (int i = 0; i < 130; ++i) {
      const double expected = i == 82 || i == 93 ? 0.0 : 0.025;
      assert(std::abs(crowd[i]->deltaMovement.x - expected) < 1.0e-12);
    }
    assert(std::abs(self->deltaMovement.x + 128 * 0.025) < 1.0e-12);
  }

  // 1. Streaming fast path (maxEntityCramming == 0): ladder placed after start
  //    flips anyClimbableBlockPossible_ and blocks push; removing resumes push.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    world.rules.maxEntityCramming = 0;
    assert(!world.anyClimbableBlockPossible());

    auto a = std::make_shared<PushTester>();
    auto b = std::make_shared<LivingEntity>("minecraft:zombie");
    a->setPos({0.9, 64.0, 0.5});
    b->setPos({1.1, 64.0, 0.5});
    world.addEntity(a);
    world.addEntity(b);

    a->pushEntities(world);
    assert(a->deltaMovement.x < 0.0);
    assert(b->deltaMovement.x > 0.0);

    a->deltaMovement = {};
    b->deltaMovement = {};
    world.setBlock({1, 64, 0}, Blocks::LADDER.defaultState(), 18);
    assert(world.anyClimbableBlockPossible());
    a->pushEntities(world);
    assert(a->deltaMovement.lengthSqr() == 0.0);
    assert(b->deltaMovement.lengthSqr() == 0.0);

    world.setBlock({1, 64, 0}, Blocks::AIR.defaultState(), 18);
    a->pushEntities(world);
    assert(a->deltaMovement.x < 0.0);
    assert(b->deltaMovement.x > 0.0);
  }

  // 2. Spider wall climbing without any climbable blocks in the world.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    world.rules.maxEntityCramming = 0;
    assert(!world.anyClimbableBlockPossible());

    auto pusher = std::make_shared<PushTester>();
    auto spider = std::make_shared<Spider>();
    pusher->setPos({0.9, 64.0, 0.5});
    spider->setPos({1.1, 64.0, 0.5});
    spider->setClimbing(true);
    world.addEntity(pusher);
    world.addEntity(spider);

    assert(!world.isEntityPushableBy(*pusher, *spider));
    pusher->pushEntities(world);
    assert(spider->deltaMovement.lengthSqr() == 0.0);

    spider->setClimbing(false);
    assert(world.isEntityPushableBy(*pusher, *spider));
    pusher->pushEntities(world);
    assert(spider->deltaMovement.x > 0.0);
  }

  // 3. Cramming damage-before-push with >32 entities (overflow scratch buffer).
  {
    class CramOrderTester final : public LivingEntity {
    public:
      CramOrderTester() : LivingEntity("minecraft:zombie") {}
      using LivingEntity::pushEntities;
      bool hurtServer(World &world, const DamageSource &source,
                      float amount) override {
        if (source.kind == DamageKind::Cramming) {
          hurtCalled = true;
          // At the moment hurtServer runs, no push impulse has been applied yet.
          assert(neighborForCheck != nullptr &&
                 neighborForCheck->deltaMovement.lengthSqr() == 0.0);
        }
        return LivingEntity::hurtServer(world, source, amount);
      }
      Entity *neighborForCheck = nullptr;
      bool hurtCalled = false;
    };

    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    world.rules.maxEntityCramming = 24;

    auto self = std::make_shared<CramOrderTester>();
    self->setPos({0.5, 64.0, 0.5});
    world.addEntity(self);
    std::vector<std::shared_ptr<LivingEntity>> crowd;
    for (int i = 0; i < 40; ++i) {
      auto m = std::make_shared<LivingEntity>("minecraft:zombie");
      m->setPos({0.55 + (i % 4) * 0.02, 64.0, 0.5 + (i / 4) * 0.01});
      world.addEntity(m);
      crowd.push_back(m);
    }
    self->neighborForCheck = crowd[0].get();

    std::int64_t hitSeed = 0;
    while (Random(hitSeed).nextInt(4) != 0)
      ++hitSeed;
    self->getRandom().setSeed(hitSeed);
    self->pushEntities(world);
    assert(self->hurtCalled);
    assert(crowd[0]->deltaMovement.lengthSqr() > 0.0);
  }

  // 4. Scoreboard team collision rules (Never / PushOwnTeam) even with cramming=0.
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    world.rules.maxEntityCramming = 0;

    auto a = std::make_shared<PushTester>();
    auto b = std::make_shared<LivingEntity>("minecraft:zombie");
    a->setPos({0.9, 64.0, 0.5});
    b->setPos({1.1, 64.0, 0.5});
    world.addEntity(a);
    world.addEntity(b);

    auto &sb = world.scoreboard();
    PlayerTeam *team = sb.addPlayerTeam("no_push");
    assert(team != nullptr);
    team->collisionRule = TeamCollisionRule::Never;
    sb.addPlayerToTeam(entityScoreboardName(*a), "no_push");
    sb.addPlayerToTeam(entityScoreboardName(*b), "no_push");

    a->pushEntities(world);
    assert(a->deltaMovement.lengthSqr() == 0.0);
    assert(b->deltaMovement.lengthSqr() == 0.0);

    team->collisionRule = TeamCollisionRule::Always;
    a->pushEntities(world);
    assert(a->deltaMovement.x < 0.0);
    assert(b->deltaMovement.x > 0.0);
  }

  // 5. Vehicle push dispatch (Minecart pushes climbing entity; Boat does not).
  {
    World world;
    setupFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    world.rules.maxEntityCramming = 0;
    world.setBlock({1, 64, 0}, Blocks::LADDER.defaultState(), 18);

    auto climber = std::make_shared<PushTester>();
    climber->setPos({1.1, 64.0, 0.5});
    world.addEntity(climber);

    auto boat = std::make_shared<Boat>(world, Vec3{0.9, 64.0, 0.5});
    world.addEntity(boat);
    climber->pushEntities(world);
    assert(climber->deltaMovement.lengthSqr() == 0.0);
    boat->discard();

    auto cart = std::make_shared<Minecart>(world, Vec3{0.9, 64.0, 0.5});
    world.addEntity(cart);
    climber->pushEntities(world);
    assert(climber->deltaMovement.lengthSqr() > 0.0 ||
           cart->deltaMovement.lengthSqr() > 0.0);
  }
}

} // namespace

int main() {
  testAttributesAndModifiers();
  testCombatDamageInvulnAndKnockback();
  testEffectsLifecycleAndDeath();
  testTravelPhysicsAndClimbing();
  testArmorStandAndStonePressurePlate();
  testIsInWallAndSuffocation();
  testHasLineOfSightFastPathParity();
  testContinuousUseBlockingAndAutoSpinAttack();
  testFallDamageIncludesLandingTickDisplacement();
  testBatch1CoreP0Regressions();
  testTopic2EntityCombatEffectsAndRidingP1Fixes();
  testTrackABRemainingP1AndP2ParityFixes();
  testBatch1Worker2AuditParityFixes();
  testMinecartTntRetainsOnlySharedCausers();
  testIndirectMagicPotionKnockback();
  testGenericDamageHolder();
  testP1DamageMemoryAndRiding();
  testP1PlayerEquipment();
  testPlayerCreditFromWolfAndReload();
  testPlayerDeathEffectsFireOnce();
  testBlocksAttacksSaturationAndWear();
  testPeacefulStarvationFloor();
  testCrammingRollAndClimbablePushExclusion();
  testOwnerlessTntCustomNbtChunkRoundTrip();
  testArrowImpactAfterPortalWithoutDestination();
  testResolvedFallProbeAndImpulseDistance();
  testPushFastPathVanillaParity();
  return 0;
}
