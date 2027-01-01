#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/projectile.hpp"
#endif
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item_combat_use.hpp"

#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>

namespace tuff {
namespace {

EquipmentSlot resolveUsedHand(const ServerPlayer &player,
                              const ItemStack &stack) {
  if (player.getItemBySlot(EquipmentSlot::MainHand)
          .isSameItemSameComponents(stack)) {
    return EquipmentSlot::MainHand;
  }
  if (player.getItemBySlot(EquipmentSlot::OffHand)
          .isSameItemSameComponents(stack)) {
    return EquipmentSlot::OffHand;
  }
  return EquipmentSlot::MainHand;
}

bool isPlayerInWaterOrRain(World &world, const ServerPlayer &player) {
  if (player.isInWater(world) || player.isInWater())
    return true;
  if (world.isRainingAt(player.blockPosition()))
    return true;
  const Pos topPos{
      static_cast<int>(std::floor(player.position.x)),
      static_cast<int>(std::floor(player.boundingBox().maxY)),
      static_cast<int>(std::floor(player.position.z)),
  };
  return world.isRainingAt(topPos);
}

void shrinkOne(ItemStack &stack, bool creative) {
  if (creative || stack.empty())
    return;
  --stack.count;
  if (stack.count <= 0)
    stack = {};
}

} // namespace

ItemUseResult shieldUse(World &, const Item &, ItemStack &stack,
                        const ItemUseParams &params) {
  if (!itemHasComponent(stack, "minecraft:blocks_attacks"))
    return {};
  if (params.player) {
    const EquipmentSlot hand =
        params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand;
    params.player->startUsingItem(hand, stack, 72000);
  }
  return {InteractionOutcome::Consume, {}, {}, 72000};
}

ItemUseResult tridentUseWithRiptide(World &world, const Item &,
                                    ItemStack &stack,
                                    const ItemUseParams &params) {
  ItemUseResult result;
  if (stack.isDamageableItem() && stack.damageValue() >= stack.maxDamage() - 1) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const int riptide = stack.enchantmentLevel("minecraft:riptide");
  if (riptide > 0) {
    bool wet = false;
    if (params.player) {
      wet = isPlayerInWaterOrRain(world, *params.player);
    } else {
      const Pos p{
          static_cast<int>(std::floor(params.eyePos.x)),
          static_cast<int>(std::floor(params.eyePos.y)),
          static_cast<int>(std::floor(params.eyePos.z)),
      };
      wet = world.isRainingAt(p) ||
            fluidHasTag(fluidStateOf(world.getBlock(p)).getType(),
                        FluidTag::Water);
    }
    if (!wet) {
      result.outcome = InteractionOutcome::Fail;
      return result;
    }
  }
  if (params.player) {
    const EquipmentSlot hand = resolveUsedHand(*params.player, stack);
    params.player->startUsingItem(hand, stack, 72000);
  }
  result.outcome = InteractionOutcome::Consume;
  return result;
}

ItemUseResult tridentReleaseUsingFull(World &world, const Item &,
                                      ItemStack &stack,
                                      const ItemUseParams &params,
                                      int useTicks) {
  ItemUseResult result;
  if (useTicks < 10)
    return result;
  if (stack.isDamageableItem() && stack.damageValue() >= stack.maxDamage() - 1)
    return result;

  const int riptide = stack.enchantmentLevel("minecraft:riptide");
  if (riptide > 0) {
    if (!params.player || params.player->isPassenger() ||
        !isPlayerInWaterOrRain(world, *params.player)) {
      return result;
    }

    if (stack.hurtAndBreak(1, params.creative, &world.random) && params.player) {
      params.player->broadcastBreakEvent(
          world,
          params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand);
    }

    const float riptideStrength =
        3.0f * static_cast<float>(1 + riptide) / 4.0f;
    const float yRot = params.player->yaw;
    const float xRot = params.player->pitch;
    constexpr double degToRad = std::numbers::pi / 180.0;
    double xd = -std::sin(static_cast<double>(yRot) * degToRad) *
                std::cos(static_cast<double>(xRot) * degToRad);
    double yd = -std::sin(static_cast<double>(xRot) * degToRad);
    double zd = std::cos(static_cast<double>(yRot) * degToRad) *
                std::cos(static_cast<double>(xRot) * degToRad);
    const double dist = std::sqrt(xd * xd + yd * yd + zd * zd);
    if (dist > 1.0e-7) {
      xd *= static_cast<double>(riptideStrength) / dist;
      yd *= static_cast<double>(riptideStrength) / dist;
      zd *= static_cast<double>(riptideStrength) / dist;
    }
    params.player->push(xd, yd, zd);
    params.player->startAutoSpinAttack(20, 8.0f, stack);
    if (params.player->onGround) {
      params.player->move(world, MoverType::Self, {0.0, 1.1999999, 0.0});
    }

    std::string_view soundId = "minecraft:item.trident.riptide_1";
    if (riptide >= 3)
      soundId = "minecraft:item.trident.riptide_3";
    else if (riptide == 2)
      soundId = "minecraft:item.trident.riptide_2";
    world.playSound(soundId, SoundSource::Players, params.player->position,
                    1.0f, 1.0f);
    result.outcome = InteractionOutcome::Success;
    return result;
  }

  auto trident = std::make_shared<ThrownTrident>();
  if (params.player)
    trident->setOwner(params.player);
  trident->setPos(params.projectileOrigin());
  trident->shootFromRotation(world, params.pitch, params.yaw, 0.0f, 2.5f, 1.0f);
#ifdef TUFF_PLUGIN_LOADER
  plugin::ProjectileLaunch launch(world, params.player, *trident, stack.id(), params.mainHand);
  if (!launch.allow())
    return result;
#endif
  if (stack.hurtAndBreak(1, params.creative, &world.random) && params.player) {
    params.player->broadcastBreakEvent(
        world,
        params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand);
  }
  ItemStack thrownWeapon = stack;
  thrownWeapon.count = 1;
  trident->setPickupItemStack(thrownWeapon);
  trident->setFiredFromWeapon(std::move(thrownWeapon));
  trident->pickup = params.creative ? AbstractArrow::Pickup::CreativeOnly
                                    : AbstractArrow::Pickup::Allowed;
  trident->loyalty = static_cast<std::uint8_t>(
      std::clamp(stack.enchantmentLevel("minecraft:loyalty"), 0, 127));
  const auto *tridentEnch =
      stack.components ? stack.components->get<ComponentId::Enchantments>() : nullptr;
  trident->foil = tridentEnch && !tridentEnch->empty();
  trident->syncDataFields();
  auto added = world.addEntity(std::move(trident));
#ifdef TUFF_PLUGIN_LOADER
  launch.finish(added.get());
#endif
  if (!added)
    return result;
  world.playSound("minecraft:item.trident.throw", SoundSource::Players,
                  params.eyePos, 1.0f, 1.0f);
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult fishingRodUse(World &world, const Item &, ItemStack &stack,
                            const ItemUseParams &params) {
  ItemUseResult result;
  if (!params.player)
    return result;

  if (params.player->fishingHookId.has_value()) {
    auto hook = world.entitySectionManager().findById(*params.player->fishingHookId);
    auto *existing = dynamic_cast<FishingHook *>(hook.get());
    if (existing) {
      const int dmg = existing->retrieve(world, stack);
      if (dmg > 0) {
        if (stack.hurtAndBreak(dmg, params.creative, &world.random)) {
          params.player->broadcastBreakEvent(
              world,
              params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand);
        }
      }
      world.playSound(
          "minecraft:entity.fishing_bobber.retrieve", SoundSource::Neutral,
          params.player->position, 1.0f,
          0.4f / (world.random.nextFloat() * 0.4f + 0.8f));
      world.gameEvent(GameEventId::ItemInteractFinish, params.player->position,
                      GameEventContext::of(params.player));
      result.outcome = InteractionOutcome::Success;
      return result;
    }
    params.player->fishingHookId.reset();
  }

  const float throwPitch = 0.4f / (world.random.nextFloat() * 0.4f + 0.8f);
  const int lureSpeed =
      std::max(0, stack.enchantmentLevel("minecraft:lure") * 5 * 20);
  const int luck =
      std::max(0, stack.enchantmentLevel("minecraft:luck_of_the_sea"));
  auto hook =
      std::make_shared<FishingHook>(world, *params.player, luck, lureSpeed);
#ifdef TUFF_PLUGIN_LOADER
  plugin::ProjectileLaunch launch(world, params.player, *hook, stack.id(), params.mainHand);
  if (!launch.allow())
    return result;
#endif
  world.playSound("minecraft:entity.fishing_bobber.throw", SoundSource::Neutral,
                  params.player->position, 0.5f, throwPitch);
  auto added = world.addEntity(std::move(hook));
#ifdef TUFF_PLUGIN_LOADER
  launch.finish(added.get());
#endif
  if (!added)
    return result;
  params.player->fishingHookId = added->id;
  world.gameEvent(GameEventId::ItemInteractStart, params.player->position,
                  GameEventContext::of(params.player));
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult fireworkRocketUse(World &world, const Item &, ItemStack &stack,
                                const ItemUseParams &params) {
  ItemUseResult result;
  if (!params.player || !params.player->isFallFlying())
    return result;

  bool droppedLeash = false;
  for (Entity *entity : world.entitiesIn(Aabb::ofSize(params.player->boundingBox().getCenter(),
                                     32.0, 32.0, 32.0))) {
    if (!entity->isRemoved() && entity->getLeashHolder().get() == params.player) {
      entity->dropLeash(world);
      droppedLeash = true;
    }
  }
  if (droppedLeash) {
    world.gameEvent(GameEventId::Shear, params.player->position);
    world.playSound("minecraft:item.lead.break", SoundSource::Neutral,
                    params.player->position, 1.0f, 1.0f);
  }
  auto rocket =
      std::make_shared<FireworkRocketEntity>(world, stack, *params.player);
  rocket->markLaunchSoundPlayed();
  world.addEntity(std::move(rocket));
  world.playSound("minecraft:entity.firework_rocket.launch",
                  SoundSource::Ambient, params.player->position, 3.0f, 1.0f);
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult fireworkRocketUseOn(World &world, const Item &, ItemStack &stack,
                                  const ItemUseOnParams &params) {
  ItemUseResult result;
  if (params.player && params.player->isFallFlying())
    return result;

  Vec3 base = params.clickLocation;
  if (base.x == 0.0 && base.y == 0.0 && base.z == 0.0 &&
      (params.clickedPos.x != 0 || params.clickedPos.y != 0 ||
       params.clickedPos.z != 0)) {
    base = {static_cast<double>(params.clickedPos.x) + 0.5,
            static_cast<double>(params.clickedPos.y) + 0.5,
            static_cast<double>(params.clickedPos.z) + 0.5};
  }
  const Pos step = Pos{}.relative(params.clickedFace);
  const Vec3 spawnPos{
      base.x + static_cast<double>(step.x) * 0.15,
      base.y + static_cast<double>(step.y) * 0.15,
      base.z + static_cast<double>(step.z) * 0.15,
  };
  auto rocket = std::make_shared<FireworkRocketEntity>(world, spawnPos, stack,
                                                       params.player, false);
  rocket->markLaunchSoundPlayed();
#ifdef TUFF_PLUGIN_LOADER
  plugin::ProjectileLaunch launch(world, params.player, *rocket, stack.id(), params.mainHand);
  if (!launch.allow())
    return result;
#endif
  auto added = world.addEntity(std::move(rocket));
#ifdef TUFF_PLUGIN_LOADER
  launch.finish(added.get());
#endif
  if (!added)
    return result;
  world.playSound("minecraft:entity.firework_rocket.launch",
                  SoundSource::Ambient, spawnPos, 3.0f, 1.0f);
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

namespace {

inline double dotProduct(const Vec3 &a, const Vec3 &b) noexcept {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

struct KineticConditionSpec {
  bool present = false;
  int maxDurationTicks = 0;
  float minSpeed = 0.0f;
  float minRelativeSpeed = 0.0f;

  bool test(int ticksUsed, double attackerSpeed, double relativeSpeed,
            double entityFactor) const noexcept {
    if (!present)
      return false;
    return ticksUsed <= maxDurationTicks &&
           attackerSpeed >= static_cast<double>(minSpeed) * entityFactor &&
           relativeSpeed >=
               static_cast<double>(minRelativeSpeed) * entityFactor;
  }
};

struct KineticWeaponSpec {
  int contactCooldownTicks = 10;
  int delayTicks = 0;
  KineticConditionSpec dismount;
  KineticConditionSpec knockback;
  KineticConditionSpec damage;
  float forwardMovement = 0.38f;
  float damageMultiplier = 1.0f;
  std::string sound;
  std::string hitSound;
};

struct SpearAttackRangeSpec {
  float minReach = 2.0f;
  float maxReach = 4.5f;
  float minCreativeReach = 2.0f;
  float maxCreativeReach = 6.5f;
  float hitboxMargin = 0.125f;
};

std::optional<float> readKineticFloat(const nbt::Tag &tag,
                                      std::string_view key) {
  const nbt::Tag *f = nbt_util::getField(tag, key);
  if (!f || !f->isNumeric())
    return std::nullopt;
  return f->isInteger() ? static_cast<float>(f->asNumber())
                        : static_cast<float>(f->asReal());
}

KineticConditionSpec readKineticCondition(const nbt::Tag &tag,
                                          std::string_view key) {
  KineticConditionSpec out;
  const nbt::Tag *c = nbt_util::getField(tag, key);
  if (!c || !c->isCompound())
    return out;
  out.present = true;
  out.maxDurationTicks =
      static_cast<int>(nbt_util::getInt(*c, "max_duration_ticks").value_or(0));
  out.minSpeed = readKineticFloat(*c, "min_speed").value_or(0.0f);
  out.minRelativeSpeed =
      readKineticFloat(*c, "min_relative_speed").value_or(0.0f);
  return out;
}

std::string readKineticSoundId(const nbt::Tag &tag, std::string_view key) {
  const nbt::Tag *f = nbt_util::getField(tag, key);
  if (!f)
    return {};
  if (f->isString())
    return f->asString();
  if (f->isCompound()) {
    if (auto s = nbt_util::getString(*f, "sound_id"))
      return std::string(*s);
  }
  return {};
}

KineticWeaponSpec resolveKineticWeaponSpec(const Item &item,
                                           const ItemStack &stack) {
  KineticWeaponSpec spec;
  if (stack.components) {
    if (const nbt::Tag *kw = stack.components->getExtra(ComponentId::KineticWeapon);
        kw && kw->isCompound()) {
      spec.contactCooldownTicks = static_cast<int>(
          nbt_util::getInt(*kw, "contact_cooldown_ticks").value_or(10));
      spec.delayTicks = static_cast<int>(
          nbt_util::getInt(*kw, "delay_ticks").value_or(0));
      spec.dismount = readKineticCondition(*kw, "dismount_conditions");
      spec.knockback = readKineticCondition(*kw, "knockback_conditions");
      spec.damage = readKineticCondition(*kw, "damage_conditions");
      spec.forwardMovement =
          readKineticFloat(*kw, "forward_movement").value_or(0.0f);
      spec.damageMultiplier =
          readKineticFloat(*kw, "damage_multiplier").value_or(1.0f);
      spec.sound = readKineticSoundId(*kw, "sound");
      spec.hitSound = readKineticSoundId(*kw, "hit_sound");
      return spec;
    }
  }

  const bool isWood = (&item == &Items::WOODEN_SPEAR);
  spec.sound =
      isWood ? "minecraft:item.spear_wood.use" : "minecraft:item.spear.use";
  spec.hitSound =
      isWood ? "minecraft:item.spear_wood.hit" : "minecraft:item.spear.hit";
  spec.contactCooldownTicks = 10;
  spec.forwardMovement = 0.38f;

  if (&item == &Items::WOODEN_SPEAR) {
    spec.delayTicks = 15;
    spec.damageMultiplier = 0.7f;
    spec.dismount = {true, 100, 14.0f, 0.0f};
    spec.knockback = {true, 200, 5.1f, 0.0f};
    spec.damage = {true, 300, 0.0f, 4.6f};
  } else if (&item == &Items::STONE_SPEAR) {
    spec.delayTicks = 14;
    spec.damageMultiplier = 0.82f;
    spec.dismount = {true, 90, 13.0f, 0.0f};
    spec.knockback = {true, 180, 5.1f, 0.0f};
    spec.damage = {true, 275, 0.0f, 4.6f};
  } else if (&item == &Items::COPPER_SPEAR) {
    spec.delayTicks = 13;
    spec.damageMultiplier = 0.82f;
    spec.dismount = {true, 80, 12.0f, 0.0f};
    spec.knockback = {true, 165, 5.1f, 0.0f};
    spec.damage = {true, 250, 0.0f, 4.6f};
  } else if (&item == &Items::IRON_SPEAR) {
    spec.delayTicks = 12;
    spec.damageMultiplier = 0.95f;
    spec.dismount = {true, 50, 11.0f, 0.0f};
    spec.knockback = {true, 135, 5.1f, 0.0f};
    spec.damage = {true, 225, 0.0f, 4.6f};
  } else if (&item == &Items::GOLDEN_SPEAR) {
    spec.delayTicks = 14;
    spec.damageMultiplier = 0.7f;
    spec.dismount = {true, 70, 13.0f, 0.0f};
    spec.knockback = {true, 170, 5.1f, 0.0f};
    spec.damage = {true, 275, 0.0f, 4.6f};
  } else if (&item == &Items::DIAMOND_SPEAR) {
    spec.delayTicks = 10;
    spec.damageMultiplier = 1.075f;
    spec.dismount = {true, 60, 10.0f, 0.0f};
    spec.knockback = {true, 130, 5.1f, 0.0f};
    spec.damage = {true, 200, 0.0f, 4.6f};
  } else if (&item == &Items::NETHERITE_SPEAR) {
    spec.delayTicks = 8;
    spec.damageMultiplier = 1.2f;
    spec.dismount = {true, 50, 9.0f, 0.0f};
    spec.knockback = {true, 110, 5.1f, 0.0f};
    spec.damage = {true, 175, 0.0f, 4.6f};
  } else {
    spec.delayTicks = 10;
    spec.damageMultiplier = 1.0f;
    spec.damage = {true, 200, 0.0f, 4.6f};
  }
  return spec;
}

SpearAttackRangeSpec resolveSpearAttackRange(const ItemStack &stack) {
  SpearAttackRangeSpec r;
  if (stack.components) {
    if (const nbt::Tag *ar = stack.components->getExtra(ComponentId::AttackRange);
        ar && ar->isCompound()) {
      r.minReach = readKineticFloat(*ar, "min_reach").value_or(0.0f);
      r.maxReach = readKineticFloat(*ar, "max_reach").value_or(3.0f);
      r.minCreativeReach =
          readKineticFloat(*ar, "min_creative_reach").value_or(0.0f);
      r.maxCreativeReach =
          readKineticFloat(*ar, "max_creative_reach").value_or(5.0f);
      r.hitboxMargin =
          readKineticFloat(*ar, "hitbox_margin").value_or(0.3f);
    }
  }
  return r;
}

bool spearRayIntersectsAabb(Vec3 from, Vec3 to, const Aabb &box,
                            double &outT) {
  if (box.contains(from)) {
    outT = 0.0;
    return true;
  }
  const Vec3 dir = to - from;
  double tMin = 0.0;
  double tMax = 1.0;
  auto testAxis = [&](double start, double delta, double minB, double maxB) {
    if (std::abs(delta) < 1.0e-12)
      return start >= minB && start <= maxB;
    const double inv = 1.0 / delta;
    double t1 = (minB - start) * inv;
    double t2 = (maxB - start) * inv;
    if (t1 > t2)
      std::swap(t1, t2);
    tMin = std::max(tMin, t1);
    tMax = std::min(tMax, t2);
    return tMin <= tMax;
  };
  if (!testAxis(from.x, dir.x, box.minX, box.maxX) ||
      !testAxis(from.y, dir.y, box.minY, box.maxY) ||
      !testAxis(from.z, dir.z, box.minZ, box.maxZ)) {
    return false;
  }
  outT = tMin;
  return true;
}

Vec3 entityKnownSpeedPerSec(const Entity &e) {
  Vec3 perTick = e.deltaMovement;
  if (const auto *living = dynamic_cast<const LivingEntity *>(&e)) {
    perTick = living->knownSpeed();
  }
  return perTick * 20.0;
}

} // namespace

ItemUseResult spearUse(World &world, const Item &item, ItemStack &stack,
                       const ItemUseParams &params) {
  ItemUseResult result;
  if (params.player) {
    params.player->clearStabbedEntities();
    const EquipmentSlot hand = resolveUsedHand(*params.player, stack);
    params.player->startUsingItem(hand, stack, 72000);
    const KineticWeaponSpec spec = resolveKineticWeaponSpec(item, stack);
    if (!spec.sound.empty()) {
      world.playSound(spec.sound, SoundSource::Players, params.player->position,
                      1.0f, 1.0f);
    }
  }
  result.outcome = InteractionOutcome::Consume;
  return result;
}

void spearOnUseTick(World &world, const Item &item, ItemStack &stack,
                    const ItemUseParams &params, int remainingUseTicks) {
  if (!params.player)
    return;
  ServerPlayer &player = *params.player;
  const KineticWeaponSpec spec = resolveKineticWeaponSpec(item, stack);
  int ticksUsed = 72000 - remainingUseTicks;
  if (ticksUsed < spec.delayTicks)
    return;
  ticksUsed -= spec.delayTicks;

  const Vec3 look = player.getLookAngle();
  const Vec3 attackerSpeed = entityKnownSpeedPerSec(player);
  const double attackerSpeedProj = dotProduct(look, attackerSpeed);

  const SpearAttackRangeSpec range = resolveSpearAttackRange(stack);
  const double minR =
      static_cast<double>(player.creative ? range.minCreativeReach : range.minReach);
  const double maxR =
      static_cast<double>(player.creative ? range.maxCreativeReach : range.maxReach);
  const double moveComp = std::max(0.0, dotProduct(player.knownSpeed(), look));
  const Vec3 eye = player.eyePosition();
  const Vec3 from = eye + look * minR;
  Vec3 to = eye + look * (maxR + moveComp);
  const BlockHitResult blockHit = world.clipBlock(eye, to, false);
  if (blockHit.hit &&
      (blockHit.location - eye).lengthSqr() < (to - eye).lengthSqr()) {
    to = blockHit.location;
    if ((to - eye).lengthSqr() < (from - eye).lengthSqr())
      return;
  }

  const double margin = static_cast<double>(range.hitboxMargin);
  const Aabb searchBox =
      Aabb::ofSize(from, margin, margin, margin)
          .expandTowards(to - from)
          .inflate(1.0);
  struct Candidate {
    Entity *entity = nullptr;
    double t = 0.0;
  };
  std::vector<Candidate> hits;
  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e == &player || e->isRemoved() || !e->isAlive() ||
        e->isInvulnerable() || e->isSpectator() ||
        player.isPassengerOfSameVehicle(*e)) {
      continue;
    }
    if (const auto *otherPlayer = dynamic_cast<const ServerPlayer *>(e)) {
      if (!otherPlayer->canHarmPlayer(world, player))
        continue;
    }
    double t = 0.0;
    if (spearRayIntersectsAabb(from, to, e->boundingBox().inflate(margin), t))
      hits.push_back({e, t});
  }
  std::sort(hits.begin(), hits.end(),
            [](const Candidate &a, const Candidate &b) { return a.t < b.t; });

  const EquipmentSlot hand = player.usedItemHand();
  double baseDamage = player.attributeValue(AttributeId::AttackDamage);
  baseDamage += static_cast<double>(item.attackDamageBonus());

  bool affected = false;
  const std::int64_t gameTime = world.gameTime();
  for (const Candidate &cand : hits) {
    Entity *other = cand.entity;
    if (player.wasRecentlyStabbed(*other, spec.contactCooldownTicks, gameTime))
      continue;
    player.rememberStabbedEntity(*other, gameTime);
    const double targetSpeedProj =
        dotProduct(look, entityKnownSpeedPerSec(*other));
    const double relativeSpeed =
        std::max(0.0, attackerSpeedProj - targetSpeedProj);
    const bool dealsDismount =
        spec.dismount.test(ticksUsed, attackerSpeedProj, relativeSpeed, 1.0);
    const bool dealsKnockback =
        spec.knockback.test(ticksUsed, attackerSpeedProj, relativeSpeed, 1.0);
    const bool dealsDamage =
        spec.damage.test(ticksUsed, attackerSpeedProj, relativeSpeed, 1.0);
    if (dealsDismount || dealsKnockback || dealsDamage) {
      const float damageDealt =
          static_cast<float>(baseDamage) +
          std::floor(static_cast<float>(relativeSpeed) * spec.damageMultiplier);
      affected |= player.stabAttack(world, hand, *other, damageDealt,
                                    dealsDamage, dealsKnockback, dealsDismount);
    }
  }
  if (affected && !spec.hitSound.empty()) {
    world.playSound(spec.hitSound, SoundSource::Players, player.position, 1.0f,
                    1.0f);
  }
}

ItemUseResult spearReleaseUsing(World &, const Item &, ItemStack &,
                                const ItemUseParams &params, int) {
  if (params.player)
    params.player->clearStabbedEntities();
  ItemUseResult result;
  result.outcome = InteractionOutcome::Pass;
  return result;
}

} // namespace tuff
