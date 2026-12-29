#ifdef TUFF_CARPET
#include "mods/carpet/extra_rules.hpp"
#endif
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/simulation/simple_entity_kernels.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/block/block.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/block/rail.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

namespace tuff {

namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;
} // namespace

LivingEntity *explosionBlockIndirectSource(World &world,
                                           const ExplosionHitContext &ctx);
void buttonEntityInside(World &world, Pos pos, const BlockState &state,
                        Entity &entity);
void eyeblossomEntityInside(World &world, Pos pos, const BlockState &state,
                            Entity &entity);

namespace {

// ---- entityInside ----
// 对应 `BaseFireBlock.entityInside`（`BaseFireBlock.java:132-139`）：
// 清除冰冻、点火、随后在 `FireIgnite` 之后结算火焰伤害；岩浆方块本身不挂
// `entityInside`，统一由 `LavaFluid.entityInside` 按真实流体高度触发。
template <int Damage>
void fireEntityInside(World &, Pos, const BlockState &, Entity &,
                      InsideBlockEffectApplier &collector, bool) {
  collector.apply(InsideBlockEffectType::ClearFreeze);
  collector.apply(InsideBlockEffectType::FireIgnite);
  collector.runAfter(InsideBlockEffectType::FireIgnite, [](Entity &e, World &w) {
    e.hurt(w, DamageKind::Fire, static_cast<float>(Damage));
  });
}

template <int Damage>
void campfireEntityInside(World &world, Pos, const BlockState &state,
                          Entity &entity, InsideBlockEffectApplier &, bool) {
  // CampfireBlock.java:119-121: only damages LivingEntity.
  if (litOf(state) && entity.isLiving()) {
    auto source = DamageSource::fromKind(DamageKind::Fire);
    source.explicitType = "campfire";
    entity.hurtServer(world, source, static_cast<float>(Damage));
  }
}

void layeredCauldronEntityInside(World &, Pos pos, const BlockState &state,
                                 Entity &, InsideBlockEffectApplier &collector,
                                 bool isPrecise) {
  const int level = propertyValue(state, PropertyKind::Level, 0);
  if (!isPrecise || level <= 0)
    return;
  const bool isPowderSnow = state.is(Blocks::POWDER_SNOW_CAULDRON);
  collector.runBefore(
      InsideBlockEffectType::Extinguish,
      [pos, state, isPowderSnow](Entity &e, World &w) {
        if (!e.isOnFire())
          return;
        const int curLevel =
            static_cast<int>(propertyValue(state, PropertyKind::Level, 1));
        const int newLevel = curLevel - 1;
        BlockState next;
        if (newLevel <= 0) {
          next = Blocks::CAULDRON.defaultState();
        } else {
          const BlockState &base =
              isPowderSnow ? Blocks::WATER_CAULDRON.defaultState() : state;
          next = base.with(PropertyKind::Level,
                           static_cast<std::uint8_t>(newLevel));
        }
        w.setBlock(pos, next, 3);
        w.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(next));
      });
  collector.apply(InsideBlockEffectType::Extinguish);
}

void lavaCauldronEntityInside(World &, Pos, const BlockState &, Entity &,
                              InsideBlockEffectApplier &collector, bool) {
  collector.apply(InsideBlockEffectType::ClearFreeze);
  collector.apply(InsideBlockEffectType::LavaIgnite);
  collector.runAfter(InsideBlockEffectType::LavaIgnite,
                     [](Entity &e, World &w) { e.lavaHurt(w); });
}

void powderSnowEntityInside(World &world, Pos pos, const BlockState &state,
                            Entity &entity, InsideBlockEffectApplier &collector,
                            bool) {
  if (!entity.isLiving() ||
      entity.getInBlockState(world).is(Blocks::POWDER_SNOW)) {
    entity.makeStuckInBlock(state, {0.9, 1.5, 0.9});
  }
  collector.runBefore(
      InsideBlockEffectType::Extinguish, [pos](Entity &e, World &w) {
        if (e.isOnFire() && (w.rules.mobGriefing || e.isPlayer()))
          detail::destroyBlockWithFluidFallback(w, pos, false);
      });
  collector.apply(InsideBlockEffectType::Freeze);
  collector.apply(InsideBlockEffectType::Extinguish);
}

void bubbleColumnEntityInside(World &world, Pos pos, const BlockState &state,
                              Entity &entity, InsideBlockEffectApplier &,
                              bool isPrecise) {
  if (!isPrecise)
    return;
  const BlockState above = world.getBlock(pos.relative(Direction::Up));
  const bool nothingAbove = collisionShape(above).empty() &&
                            fluidStateOf(above).isEmpty() &&
                            !isWaterloggedHost(above);
  const bool dragDown = state.getView("drag") != "false";
  if (nothingAbove)
    entity.onAboveBubbleColumn(world, dragDown, pos);
  else
    entity.onInsideBubbleColumn(world, dragDown);
}

void endPortalEntityInside(World &, Pos pos, const BlockState &, Entity &entity,
                           InsideBlockEffectApplier &, bool) {
  if (entity.canUsePortal(false)) {
    entity.setAsInsidePortal(pos, PortalKind::EndPortal);
  }
}

void endGatewayEntityInside(World &world, Pos pos, const BlockState &state,
                            Entity &entity, InsideBlockEffectApplier &, bool) {
  if (!entity.canUsePortal(false))
    return;
  auto gw = world.getBlockEntity<EndGatewayBlockEntity>(pos);
  if (!gw || gw->isCoolingDown())
    return;
  entity.setAsInsidePortal(pos, PortalKind::EndGateway);
  EndGatewayBlockEntity::triggerCooldown(world, pos, state, *gw);
}

template <void (*Fn)(World &, Pos, const BlockState &, Entity &)>
void forwardEntityInside(World &world, Pos pos, const BlockState &state,
                         Entity &entity, InsideBlockEffectApplier &, bool) {
  Fn(world, pos, state, entity);
}

// ---- stepOn ----
void slimeBlockStepOn(World &, Pos, const BlockState &, Entity &entity) {
  if (!entity.isSteppingCarefully() && std::abs(entity.deltaMovement.y) < 0.1) {
    const double scale = 0.4 + std::abs(entity.deltaMovement.y) * 0.2;
    entity.deltaMovement.x *= scale;
    entity.deltaMovement.z *= scale;
  }
}

void magmaBlockStepOn(World &world, Pos, const BlockState &, Entity &entity) {
  if (!entity.isSteppingCarefully() && entity.isLiving()) {
    entity.hurt(world, DamageKind::HotFloor, 1.0f);
  }
}

// ---- fallOn ----
void powderSnowFallOn(World &world, Pos, const BlockState &, Entity &entity,
                      double fallDistance) {
  if (fallDistance < 4.0 || !entity.isLiving())
    return;
  const std::string_view soundId =
      entity.isPlayer()
          ? (fallDistance < 7.0 ? "minecraft:entity.player.small_fall"
                                : "minecraft:entity.player.big_fall")
          : (fallDistance < 7.0 ? "minecraft:entity.generic.small_fall"
                                : "minecraft:entity.generic.big_fall");
  world.playSound(soundId,
                  entity.isPlayer() ? SoundSource::Players : SoundSource::Hostile,
                  entity.position, 1.0f, 1.0f);
}

void pointedDripstoneFallOn(World &world, Pos, const BlockState &state,
                            Entity &entity, double fallDistance) {
  if (state.getView("vertical_direction") == "up" &&
      state.getView("thickness") == "tip") {
    // PointedDripstoneBlock.java:156-157 uses damageSources().stalagmite()
    // (IS_FALL, BYPASSES_ARMOR, NO_KNOCKBACK, !DAMAGES_HELMET).
    // TODO: switch to dedicated DamageKind::Stalagmite once added to entity.hpp;
    // DamageKind::Fall carries the exact stalagmite flags and tag matches.
    entity.causeFallDamage(world, fallDistance + 2.5, 2.0f, DamageKind::Fall);
    return;
  }
  entity.causeFallDamage(world, fallDistance, 1.0f, DamageKind::Fall);
}

// ---- onProjectileHit ----
int computeTargetRedstoneStrength(Direction face, Vec3 hitLocation) {
  const auto frac = [](double v) { return v - std::floor(v); };
  const double dx = std::abs(frac(hitLocation.x) - 0.5);
  const double dy = std::abs(frac(hitLocation.y) - 0.5);
  const double dz = std::abs(frac(hitLocation.z) - 0.5);
  double dist = 0.0;
  if (face == Direction::Up || face == Direction::Down)
    dist = std::max(dx, dz);
  else if (face == Direction::North || face == Direction::South)
    dist = std::max(dx, dy);
  else
    dist = std::max(dy, dz);
  const double scaled = std::clamp((0.5 - dist) / 0.5, 0.0, 1.0);
  return std::max(1, static_cast<int>(std::ceil(15.0 * scaled)));
}

void targetProjectileHit(World &world, const BlockState &state,
                         const BlockHitResult &hit, Projectile &projectile) {
  const int power = computeTargetRedstoneStrength(hit.direction, hit.location);
  if (!world.hasScheduledTick(hit.pos, state.block()))
    targetHit(world, hit.pos, state, power, projectile.targetBlockPulseTicks());
}

bool projectileMayInteract(World &world, Pos, Projectile &projectile) {
  Entity *owner = projectile.getOwner(world);
  if (const auto *player = dynamic_cast<const ServerPlayer *>(owner))
    return player->mayBuild;
  return owner == nullptr || world.rules.mobGriefing;
}

bool projectileMayBreak(World &world, const Projectile &projectile) {
  return world.rules.projectilesCanBreakBlocks &&
         world.hasTag(projectile.typeName(), EntityTypeTag::ImpactProjectiles);
}

void decoratedPotProjectileHit(World &world, const BlockState &state,
                               const BlockHitResult &hit,
                               Projectile &projectile) {
  if (!projectileMayInteract(world, hit.pos, projectile) ||
      !projectileMayBreak(world, projectile))
    return;
  const BlockState crackedState =
      state.with(PropertyKind::Cracked, std::uint8_t{1});
  world.setBlock(hit.pos, crackedState, 260);
  const auto pot = world.getBlockEntity<DecoratedPotBlockEntity>(hit.pos);
  BlockLootOptions opts;
  opts.breaker = &projectile;
  opts.blockEntity = pot.get();
  world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, hit.pos,
                             crackedState);
  world.dropBlockLoot(hit.pos, crackedState, opts);
  if (world.removeBlock(hit.pos, false)) {
    world.gameEvent(GameEventId::BlockDestroy, hit.pos,
                    GameEventContext::of(&projectile, crackedState));
  }
  world.log.push_back(
      {"decorated_pot_shattered", hit.pos, projectile.typeName()});
}

void chorusFlowerProjectileHit(World &world, const BlockState &state,
                               const BlockHitResult &hit,
                               Projectile &projectile) {
  if (!projectileMayInteract(world, hit.pos, projectile) ||
      !projectileMayBreak(world, projectile))
    return;
  BlockLootOptions opts;
  opts.breaker = &projectile;
  world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, hit.pos,
                             state);
  world.dropBlockLoot(hit.pos, state, opts);
  if (world.removeBlock(hit.pos, false)) {
    world.gameEvent(GameEventId::BlockDestroy, hit.pos,
                    GameEventContext::of(&projectile, state));
  }
  world.log.push_back({"chorus_flower_broken", hit.pos, projectile.typeName()});
}

void campfireProjectileHit(World &world, const BlockState &state,
                           const BlockHitResult &hit,
                           Projectile &projectile) {
  if (projectile.isOnFire() &&
      projectileMayInteract(world, hit.pos, projectile) && !litOf(state) &&
      state.getView("waterlogged", "false") != "true") {
    world.setBlock(hit.pos, state.with(PropertyKind::Lit, std::uint8_t{1}), 11);
  }
}

void candleProjectileHit(World &world, const BlockState &state,
                         const BlockHitResult &hit, Projectile &projectile) {
  if (projectile.isOnFire() && !litOf(state) &&
      state.getView("waterlogged", "false") != "true") {
    world.setBlock(hit.pos, state.with(PropertyKind::Lit, std::uint8_t{1}), 11);
  }
}

void pointedDripstoneProjectileHit(World &world, const BlockState &state,
                                   const BlockHitResult &hit,
                                   Projectile &projectile) {
  if (projectileMayInteract(world, hit.pos, projectile) &&
      projectileMayBreak(world, projectile) &&
      dynamic_cast<ThrownTrident *>(&projectile) &&
      projectile.deltaMovement.length() > 0.6) {
    BlockLootOptions opts;
    opts.breaker = &projectile;
    world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, hit.pos,
                               state);
    world.dropBlockLoot(hit.pos, state, opts);
    if (world.removeBlock(hit.pos, false)) {
      world.gameEvent(GameEventId::BlockDestroy, hit.pos,
                      GameEventContext::of(state));
    }
  }
}

} // namespace

// ---- onExplosionHit ----
void defaultExplosionDestroy(World &world, Pos pos, const BlockState &state,
                             const ExplosionHitContext &ctx) {
  if (state.isAir() || ctx.interaction != ExplosionBlockInteraction::Destroy)
    return;
  BlockLootOptions opts;
  const auto blockEntity =
      state.block().hasBlockEntity() ? world.getBlockEntity(pos) : nullptr;
  opts.blockEntity = blockEntity.get();
  opts.breaker = ctx.sourceEntity;
  opts.explosionRadius = ctx.explosionRadius;
  const auto *indirectSource = explosionBlockIndirectSource(world, ctx);
  bool dropXp = dynamic_cast<const ServerPlayer *>(indirectSource) != nullptr;
#ifdef TUFF_CARPET
  dropXp |= carpet::xpFromExplosions;
#endif
  world.spawnAfterBreak(pos, state, nullptr, dropXp);
  for (const auto &drop : world.getBlockDrops(pos, state, opts)) {
    if (ctx.onDrop)
      ctx.onDrop(ctx.dropUserData, pos, drop);
  }
  world.setBlock(pos, airState(), 3);
}

namespace {

template <auto TriggerFn>
void triggerOrDestroyExplosionHit(World &world, Pos pos, const BlockState &state,
                                  const ExplosionHitContext &ctx) {
  if (ctx.interaction == ExplosionBlockInteraction::Destroy) {
    defaultExplosionDestroy(world, pos, state, ctx);
    return;
  }
  TriggerFn(world, pos, state);
}

void tntExplosionHit(World &world, Pos pos, const BlockState &,
                     const ExplosionHitContext &ctx) {
  if (ctx.interaction != ExplosionBlockInteraction::Destroy)
    return;
  world.setBlock(pos, airState(), 3);
  if (world.rules.tntExplodes) {
    const auto *owner = explosionBlockIndirectSource(world, ctx);
    auto primed = std::make_shared<PrimedTnt>(
        world, Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5});
    primed->setOwner(owner);
    primed->fuse = chainedTntFuse(world.random, primed->fuse);
    world.addEntity(std::move(primed));
    world.log.push_back({"entity_spawn", pos, "minecraft:tnt"});
  }
}

void leverExplosionTrigger(World &world, Pos pos, const BlockState &state) {
  (void)leverUse(world, pos, state, nullptr);
}

void buttonExplosionTrigger(World &world, Pos pos, const BlockState &state) {
  (void)buttonUse(world, pos, state, nullptr);
}

std::string_view fenceGateExplosionSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::CHERRY_FENCE_GATE)) {
    return open ? "minecraft:block.cherry_wood_fence_gate.open"
                : "minecraft:block.cherry_wood_fence_gate.close";
  }
  if (state.is(Blocks::CRIMSON_FENCE_GATE) ||
      state.is(Blocks::WARPED_FENCE_GATE)) {
    return open ? "minecraft:block.nether_wood_fence_gate.open"
                : "minecraft:block.nether_wood_fence_gate.close";
  }
  if (state.is(Blocks::BAMBOO_FENCE_GATE)) {
    return open ? "minecraft:block.bamboo_wood_fence_gate.open"
                : "minecraft:block.bamboo_wood_fence_gate.close";
  }
  return open ? "minecraft:block.fence_gate.open"
              : "minecraft:block.fence_gate.close";
}

void fenceGateExplosionTrigger(World &world, Pos pos, const BlockState &state) {
  if (poweredOf(state))
    return;
  const bool wasOpen = openOf(state);
  world.setBlock(
      pos,
      state.with(PropertyKind::Open, wasOpen ? std::uint8_t{0} : std::uint8_t{1}),
      3);
  const float pitch = world.random.nextFloat() * 0.1f + 0.9f;
  world.playSound(fenceGateExplosionSoundId(state, !wasOpen),
                  SoundSource::Blocks, pos, 1.0f, pitch);
  world.gameEvent(wasOpen ? GameEventId::BlockClose : GameEventId::BlockOpen,
                  pos, GameEventContext::of(state));
}

void trapdoorExplosionTrigger(World &world, Pos pos, const BlockState &state) {
  if (state.is(Blocks::IRON_TRAPDOOR) || poweredOf(state))
    return;
  BlockUseContext ctx;
  (void)state.block().useWithoutItem(world, pos, state, ctx);
}

void doorExplosionTrigger(World &world, Pos pos, const BlockState &state) {
  if (state.is(Blocks::IRON_DOOR) || poweredOf(state) ||
      state.getView("half", "lower") != "lower")
    return;
  BlockUseContext ctx;
  (void)state.block().useWithoutItem(world, pos, state, ctx);
}

// ---- handlePrecipitation ----
bool shouldFillCauldron(World &world, Precipitation precipitation) {
  if (precipitation == Precipitation::Rain)
    return world.random.nextFloat() < 0.05f;
  if (precipitation == Precipitation::Snow)
    return world.random.nextFloat() < 0.1f;
  return false;
}

void emptyCauldronHandlePrecipitation(World &world, Pos pos, const BlockState &,
                                      Precipitation precipitation) {
  if (!shouldFillCauldron(world, precipitation))
    return;
  if (precipitation == Precipitation::Rain) {
    world.setBlock(pos, Blocks::WATER_CAULDRON.defaultState(), 3);
    world.gameEvent(GameEventId::BlockChange, pos);
  } else if (precipitation == Precipitation::Snow) {
    world.setBlock(pos, Blocks::POWDER_SNOW_CAULDRON.defaultState(), 3);
    world.gameEvent(GameEventId::BlockChange, pos);
  }
}

template <Precipitation Expected>
void layeredCauldronHandlePrecipitation(World &world, Pos pos,
                                        const BlockState &state,
                                        Precipitation precipitation) {
  if (shouldFillCauldron(world, precipitation) &&
      static_cast<int>(propertyValue(state, PropertyKind::Level, 1)) != 3 &&
      precipitation == Expected) {
    const int level =
        static_cast<int>(propertyValue(state, PropertyKind::Level, 1));
    const BlockState next =
        state.with(PropertyKind::Level, static_cast<std::uint8_t>(level + 1));
    world.setBlock(pos, next, 3);
    world.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(next));
  }
}

} // namespace

namespace detail {
void bindEntityBlockBehaviours(Block &block) {
  auto &e = block.entityBehaviours_;

  // entityInside
  if (&block == &Blocks::FIRE) {
    e.entityInside = &fireEntityInside<1>;
  } else if (&block == &Blocks::SOUL_FIRE) {
    e.entityInside = &fireEntityInside<2>;
  } else if (&block == &Blocks::CAMPFIRE) {
    e.entityInside = &campfireEntityInside<1>;
  } else if (&block == &Blocks::SOUL_CAMPFIRE) {
    e.entityInside = &campfireEntityInside<2>;
  } else if (&block == &Blocks::WATER_CAULDRON ||
             &block == &Blocks::POWDER_SNOW_CAULDRON) {
    e.entityInside = &layeredCauldronEntityInside;
  } else if (&block == &Blocks::LAVA_CAULDRON) {
    e.entityInside = &lavaCauldronEntityInside;
  } else if (&block == &Blocks::POWDER_SNOW) {
    e.entityInside = &powderSnowEntityInside;
  } else if (&block == &Blocks::COBWEB) {
    e.entityInside = [](World &, Pos, const BlockState &s, Entity &ent,
                        InsideBlockEffectApplier &, bool) {
      if (ent.typeName() == "minecraft:spider" ||
          ent.typeName() == "minecraft:cave_spider")
        return;
      Vec3 speed{0.25, 0.05, 0.25};
      if (ent.isLiving() &&
          static_cast<const LivingEntity &>(ent).hasEffect(
              MobEffectId::Weaving)) {
        speed = {0.5, 0.25, 0.5};
      }
      ent.makeStuckInBlock(s, speed);
    };
  } else if (&block == &Blocks::SWEET_BERRY_BUSH) {
    e.entityInside = [](World &, Pos, const BlockState &s, Entity &ent,
                        InsideBlockEffectApplier &, bool) {
      if (ent.isLiving())
        ent.makeStuckInBlock(s, {0.8, 0.75, 0.8});
    };
  } else if (&block == &Blocks::CACTUS) {
    e.entityInside = [](World &w, Pos, const BlockState &, Entity &ent,
                        InsideBlockEffectApplier &, bool) {
      ent.hurt(w, DamageKind::Cactus, 1.0f);
    };
  } else if (&block == &Blocks::BUBBLE_COLUMN) {
    e.entityInside = &bubbleColumnEntityInside;
  } else if (&block == &Blocks::NETHER_PORTAL) {
    e.entityInside = [](World &, Pos p, const BlockState &, Entity &ent,
                        InsideBlockEffectApplier &, bool) {
      if (ent.canUsePortal(false))
        ent.setAsInsidePortal(p);
    };
  } else if (&block == &Blocks::END_PORTAL) {
    e.entityInside = &endPortalEntityInside;
  } else if (&block == &Blocks::END_GATEWAY) {
    e.entityInside = &endGatewayEntityInside;
  } else if (&block == &Blocks::DETECTOR_RAIL) {
    e.entityInside = &forwardEntityInside<railEntityInside>;
  } else if (&block == &Blocks::HOPPER) {
    e.entityInside = &forwardEntityInside<hopperEntityInside>;
  } else if (block.isPressurePlate()) {
    e.entityInside = &forwardEntityInside<pressurePlateEntityInside>;
  } else if (block.isButton()) {
    e.entityInside = &forwardEntityInside<buttonEntityInside>;
  } else if (&block == &Blocks::OPEN_EYEBLOSSOM ||
             &block == &Blocks::CLOSED_EYEBLOSSOM) {
    e.entityInside = &forwardEntityInside<eyeblossomEntityInside>;
  } else if (&block == &Blocks::TRIPWIRE) {
    e.entityInside = &forwardEntityInside<tripWireEntityInside>;
  } else if (&block == &Blocks::FROGSPAWN) {
    e.entityInside = &detail::frogspawnEntityInside;
  } else if (&block == &Blocks::BIG_DRIPLEAF) {
    e.entityInside = &forwardEntityInside<detail::bigDripleafEntityInside>;
  } else if (&block == &Blocks::HONEY_BLOCK) {
    // 26.1 HoneyBlock.entityInside (HoneyBlock.java:64-128)
    e.entityInside = [](World &w, Pos pos, const BlockState &, Entity &ent,
                        InsideBlockEffectApplier &, bool) {
      if (ent.onGround)
        return;
      if (ent.position.y > static_cast<double>(pos.y) + 0.9375 - 1.0e-7)
        return;
      const double oldDeltaY = ent.deltaMovement.y / 0.98 + 0.08;
      if (oldDeltaY >= -0.08)
        return;
      const double dx =
          std::abs(static_cast<double>(pos.x) + 0.5 - ent.position.x);
      const double dz =
          std::abs(static_cast<double>(pos.z) + 0.5 - ent.position.z);
      const double overlapDistance =
          0.4375 + static_cast<double>(ent.dimensions().width) / 2.0;
      if (!(dx + 1.0e-7 > overlapDistance || dz + 1.0e-7 > overlapDistance))
        return;

      if (oldDeltaY < -0.13) {
        const double factor = -0.05 / oldDeltaY;
        ent.deltaMovement.x *= factor;
        ent.deltaMovement.z *= factor;
      }
      ent.deltaMovement.y = (-0.05 - 0.08) * 0.98;
      ent.resetFallDistance();

      const std::string_view t = ent.typeName();
      const bool emitsSlide = ent.isLiving() || t == "minecraft:minecart" ||
                              t == "minecraft:tnt" ||
                              t.ends_with("_boat") ||
                              t.ends_with("_raft");
      if (emitsSlide) {
        if (w.random.nextInt(5) == 0) {
          w.playSound("minecraft:block.honey_block.slide", SoundSource::Blocks,
                      ent.position, 1.0f, 1.0f);
        }
        if (w.random.nextInt(5) == 0) {
          w.broadcastEntityEvent(ent, EntityEvent::HoneySlide);
        }
      }
    };
  }

  // stepOn
  if (&block == &Blocks::SLIME_BLOCK) {
    e.stepOn = &slimeBlockStepOn;
  } else if (&block == &Blocks::REDSTONE_ORE ||
             &block == &Blocks::DEEPSLATE_REDSTONE_ORE) {
    e.stepOn = &redstoneOreStepOn;
  } else if (&block == &Blocks::TURTLE_EGG) {
    e.stepOn = &detail::turtleEggStepOn;
  } else if (&block == &Blocks::MAGMA_BLOCK) {
    e.stepOn = &magmaBlockStepOn;
  }

  // fallOn & updateEntityMovementAfterFallOn
  if (&block == &Blocks::SLIME_BLOCK) {
    e.fallOn = [](World &w, Pos, const BlockState &, Entity &ent, double d) {
      if (!ent.isShiftKeyDown())
        ent.causeFallDamage(w, d, 0.0f, DamageKind::Fall);
    };
    e.updateEntityMovementAfterFallOn = [](World &, Entity &ent) {
      if (ent.isShiftKeyDown()) {
        ent.deltaMovement.y = 0.0;
      } else if (ent.deltaMovement.y < 0.0) {
        const double factor = ent.isLiving() ? 1.0 : 0.8;
        ent.deltaMovement.y = -ent.deltaMovement.y * factor;
      }
    };
  } else if (&block == &Blocks::HAY_BLOCK) {
    e.fallOn = [](World &w, Pos, const BlockState &, Entity &ent, double d) {
      ent.causeFallDamage(w, d, 0.2f, DamageKind::Fall);
    };
  } else if (&block == &Blocks::HONEY_BLOCK) {
    // 26.1 HoneyBlock.fallOn (HoneyBlock.java:52-61)
    e.fallOn = [](World &w, Pos, const BlockState &, Entity &ent, double d) {
      w.playSound("minecraft:block.honey_block.slide", SoundSource::Blocks,
                  ent.position, 1.0f, 1.0f);
      w.broadcastEntityEvent(ent, EntityEvent::HoneyJump);
      if (ent.causeFallDamage(w, d, 0.2f, DamageKind::Fall)) {
        w.playSound("minecraft:block.honey_block.fall", SoundSource::Blocks,
                    ent.position, 0.5f, 0.75f);
      }
    };
  } else if (block.isBed()) {
    e.fallOn = [](World &w, Pos, const BlockState &, Entity &ent, double d) {
      ent.causeFallDamage(w, d * 0.5, 1.0f, DamageKind::Fall);
    };
  } else if (&block == &Blocks::POINTED_DRIPSTONE) {
    e.fallOn = &pointedDripstoneFallOn;
  } else if (&block == &Blocks::TURTLE_EGG) {
    e.fallOn = &detail::turtleEggFallOn;
  } else if (&block == &Blocks::POWDER_SNOW) {
    e.fallOn = &powderSnowFallOn;
  }

  // onProjectileHit
  if (&block == &Blocks::TARGET) {
    e.onProjectileHit = &targetProjectileHit;
  } else if (&block == &Blocks::BELL) {
    e.onProjectileHit = [](World &w, const BlockState &s,
                           const BlockHitResult &hit, Projectile &proj) {
      if (bellOnProjectileHit(w, s, hit, proj))
        w.log.push_back({"bell_ring", hit.pos, proj.typeName()});
    };
  } else if (&block == &Blocks::CHORUS_FLOWER) {
    e.onProjectileHit = &chorusFlowerProjectileHit;
  } else if (&block == &Blocks::DECORATED_POT) {
    e.onProjectileHit = &decoratedPotProjectileHit;
  } else if (&block == &Blocks::TNT) {
    e.onProjectileHit = [](World &w, const BlockState &,
                           const BlockHitResult &hit, Projectile &proj) {
      if (proj.isOnFire() && projectileMayInteract(w, hit.pos, proj)) {
        Entity *owner = proj.getOwner(w);
        auto *livingOwner =
            (owner && owner->isLiving()) ? static_cast<LivingEntity *>(owner)
                                         : nullptr;
        w.primeTntBlock(hit.pos, livingOwner);
      }
    };
  } else if (&block == &Blocks::CAMPFIRE || &block == &Blocks::SOUL_CAMPFIRE) {
    e.onProjectileHit = &campfireProjectileHit;
  } else if (block.isCandle()) {
    e.onProjectileHit = &candleProjectileHit;
  } else if (&block == &Blocks::POINTED_DRIPSTONE) {
    e.onProjectileHit = &pointedDripstoneProjectileHit;
  } else if (&block == &Blocks::BIG_DRIPLEAF) {
    e.onProjectileHit = [](World &w, const BlockState &s,
                           const BlockHitResult &hit, Projectile &) {
      detail::bigDripleafOnProjectileHit(w, hit.pos, s);
    };
  }

  // onExplosionHit
  if (&block == &Blocks::TNT) {
    e.onExplosionHit = &tntExplosionHit;
  } else if (&block == &Blocks::LEVER) {
    e.onExplosionHit = &triggerOrDestroyExplosionHit<leverExplosionTrigger>;
  } else if (block.isButton()) {
    e.onExplosionHit = &triggerOrDestroyExplosionHit<buttonExplosionTrigger>;
  } else if (block.isFenceGate()) {
    e.onExplosionHit = &triggerOrDestroyExplosionHit<fenceGateExplosionTrigger>;
  } else if (block.isTrapdoor() && &block != &Blocks::IRON_TRAPDOOR) {
    e.onExplosionHit = &triggerOrDestroyExplosionHit<trapdoorExplosionTrigger>;
  } else if (block.isDoor() && &block != &Blocks::IRON_DOOR) {
    e.onExplosionHit = &triggerOrDestroyExplosionHit<doorExplosionTrigger>;
  } else if (&block == &Blocks::BELL) {
    e.onExplosionHit = &triggerOrDestroyExplosionHit<+[](World &w, Pos pos,
                                                          const BlockState &s) {
      (void)bellAttemptToRing(w, pos, s, std::nullopt);
      w.log.push_back({"bell_ring", pos, "wind_charge"});
    }>;
  } else if (block.isCandle()) {
    e.onExplosionHit = &triggerOrDestroyExplosionHit<+[](World &w, Pos pos,
                                                          const BlockState &s) {
      if (litOf(s)) {
        w.setBlock(pos, s.with(PropertyKind::Lit, std::uint8_t{0}), 11);
        w.playSound("minecraft:block.candle.extinguish", SoundSource::Blocks,
                    pos, 1.0f, 1.0f);
        w.gameEvent(GameEventId::BlockChange, pos);
      }
    }>;
  }

  // handlePrecipitation
  if (&block == &Blocks::CAULDRON) {
    e.handlePrecipitation = &emptyCauldronHandlePrecipitation;
  } else if (&block == &Blocks::WATER_CAULDRON) {
    e.handlePrecipitation = &layeredCauldronHandlePrecipitation<Precipitation::Rain>;
  } else if (&block == &Blocks::POWDER_SNOW_CAULDRON) {
    e.handlePrecipitation = &layeredCauldronHandlePrecipitation<Precipitation::Snow>;
  }

  bindSculkEntityBehaviours(block, e);
  bindDecorAndFurnitureEntityBehaviours(block, e);
  bindFloraEntityBehaviours(block, e);
}
} // namespace detail

void Block::entityInside(World &world, Pos pos, const BlockState &state,
                         Entity &entity, InsideBlockEffectApplier &applier,
                         bool isPrecise) const {
  if (entityBehaviours_.entityInside)
    entityBehaviours_.entityInside(world, pos, state, entity, applier,
                                   isPrecise);
}

void Block::stepOn(World &world, Pos pos, const BlockState &state,
                   Entity &entity) const {
  if (entityBehaviours_.stepOn)
    entityBehaviours_.stepOn(world, pos, state, entity);
}

void Block::fallOn(World &world, Pos pos, const BlockState &state,
                   Entity &entity, double fallDistance) const {
  if (entityBehaviours_.fallOn) {
    entityBehaviours_.fallOn(world, pos, state, entity, fallDistance);
    return;
  }
  entity.causeFallDamage(world, fallDistance, 1.0f, DamageKind::Fall);
}

void Block::updateEntityMovementAfterFallOn(World &world,
                                            Entity &entity) const {
  if (entityBehaviours_.updateEntityMovementAfterFallOn) {
    entityBehaviours_.updateEntityMovementAfterFallOn(world, entity);
    return;
  }
  entity.deltaMovement.y = 0.0;
}

void Block::onProjectileHit(World &world, const BlockState &state,
                            const BlockHitResult &hit,
                            Projectile &projectile) const {
  if (entityBehaviours_.onProjectileHit)
    entityBehaviours_.onProjectileHit(world, state, hit, projectile);
}

void Block::onExplosionHit(World &world, Pos pos, const BlockState &state,
                           const ExplosionHitContext &ctx) const {
  if (entityBehaviours_.onExplosionHit) {
    entityBehaviours_.onExplosionHit(world, pos, state, ctx);
    return;
  }
  if (ctx.interaction == ExplosionBlockInteraction::Destroy)
    defaultExplosionDestroy(world, pos, state, ctx);
}

void Block::handlePrecipitation(World &world, Pos pos, const BlockState &state,
                                Precipitation precipitation) const {
  if (entityBehaviours_.handlePrecipitation)
    entityBehaviours_.handlePrecipitation(world, pos, state, precipitation);
}

} // namespace tuff
