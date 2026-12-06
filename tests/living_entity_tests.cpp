#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/core/shapes.hpp"

#include <cassert>
#include <cmath>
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
    // InstantHealth via addEffect shortcut with amplifier 32 -> +4 heal.
    mob->addEffect(MobEffectInstance{MobEffectId::InstantHealth, 1, 32});
    assert(mob->health() == 17.0f);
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
  return 0;
}
