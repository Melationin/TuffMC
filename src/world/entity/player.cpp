#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/player_game_mode.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/decoration/display_entities.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace tuff {
#ifdef TUFF_CARPET
bool carpet::phases(const Entity &entity) noexcept {
  if (!creativeNoClip || !entity.isPlayer())
    return false;
  auto *player = dynamic_cast<const ServerPlayer *>(&entity);
  return player && player->creative && player->flying;
}

void carpet::syncPhysics(ServerPlayer &player) noexcept {
  // Mode changes separately clear spectator/creative abilities. Preserve
  // independent physics overrides on survival and adventure players.
  if (player.isSpectator() || player.creative)
    player.noPhysics = player.isSpectator() || phases(player);
  if (player.noPhysics || player.isPassenger())
    player.onGround = false;
}
#endif

Avatar::~Avatar() = default;
ServerPlayer::~ServerPlayer() = default;

namespace EnchantmentHelper {
void applyWindBurst(World &world, LivingEntity &attacker, const ItemStack &weapon);
}

namespace {

bool appliesMeleeWear(const Entity &target) {
  return target.isLiving() || dynamic_cast<const EnderDragonPart *>(&target);
}

void syncCreativeBlockRangeAttribute(AttributeMap &attributes, bool creative) {
  auto &blockAttr = attributes.ensure(AttributeId::BlockInteractionRange);
  auto &entityAttr = attributes.ensure(AttributeId::EntityInteractionRange);
  if (creative) {
    blockAttr.addOrUpdateTransientModifier(AttributeModifier{
        "minecraft:creative_mode_block_range", 0.5, AttributeOp::AddValue});
    entityAttr.addOrUpdateTransientModifier(AttributeModifier{
        "minecraft:creative_mode_entity_range", 2.0, AttributeOp::AddValue});
  } else {
    blockAttr.removeModifier("minecraft:creative_mode_block_range");
    entityAttr.removeModifier("minecraft:creative_mode_entity_range");
  }
}

struct ResolvedAttackRange {
  float minReach = 0.0f;
  float maxReach = 3.0f;
  float minCreativeReach = 0.0f;
  float maxCreativeReach = 5.0f;
  float hitboxMargin = 0.0f;
  float mobFactor = 1.0f;

  float effectiveMin(const ServerPlayer &p) const noexcept {
    return p.creative ? minCreativeReach : minReach;
  }
  float effectiveMax(const ServerPlayer &p) const noexcept {
    return p.creative ? maxCreativeReach : maxReach;
  }
};

struct ResolvedPiercingWeapon {
  bool present = false;
  bool dealsKnockback = true;
  bool dismounts = false;
  std::string sound;
  std::string hitSound;
};

std::optional<float> readFloatField(const nbt::Tag &tag, std::string_view key) {
  const nbt::Tag *f = nbt_util::getField(tag, key);
  if (!f || !f->isNumeric())
    return std::nullopt;
  return f->isInteger() ? static_cast<float>(f->asNumber())
                        : static_cast<float>(f->asReal());
}

std::string readSoundIdField(const nbt::Tag &tag, std::string_view key) {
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

ResolvedAttackRange resolveAttackRange(const ItemStack &weapon,
                                       const ServerPlayer &player) {
  if (weapon.components) {
    if (const nbt::Tag *tag = weapon.components->getExtra(ComponentId::AttackRange);
        tag && tag->isCompound()) {
      ResolvedAttackRange r;
      r.minReach = readFloatField(*tag, "min_reach").value_or(0.0f);
      r.maxReach = readFloatField(*tag, "max_reach").value_or(3.0f);
      r.minCreativeReach =
          readFloatField(*tag, "min_creative_reach").value_or(0.0f);
      r.maxCreativeReach =
          readFloatField(*tag, "max_creative_reach").value_or(5.0f);
      r.hitboxMargin =
          readFloatField(*tag, "hitbox_margin").value_or(0.3f);
      r.mobFactor = readFloatField(*tag, "mob_factor").value_or(1.0f);
      return r;
    }
  }
  if (weapon.item() && weapon.item()->behavior() == ItemBehaviorKind::Spear) {
    return {2.0f, 4.5f, 2.0f, 6.5f, 0.125f, 0.5f};
  }
  const float baseReach = static_cast<float>(player.entityInteractionRange());
  return {0.0f, baseReach, 0.0f, baseReach, 0.0f, 1.0f};
}

ResolvedPiercingWeapon resolvePiercingWeapon(const ItemStack &weapon) {
  ResolvedPiercingWeapon p;
  if (weapon.components) {
    if (const nbt::Tag *tag =
            weapon.components->getExtra(ComponentId::PiercingWeapon);
        tag && tag->isCompound()) {
      p.present = true;
      p.dealsKnockback =
          nbt_util::getBool(*tag, "deals_knockback").value_or(true);
      p.dismounts = nbt_util::getBool(*tag, "dismounts").value_or(false);
      p.sound = readSoundIdField(*tag, "sound");
      p.hitSound = readSoundIdField(*tag, "hit_sound");
      return p;
    }
  }
  if (weapon.item() && weapon.item()->behavior() == ItemBehaviorKind::Spear) {
    p.present = true;
    p.dealsKnockback = true;
    p.dismounts = false;
    const bool isWood = weapon.is(Items::WOODEN_SPEAR);
    p.sound = isWood ? "minecraft:item.spear_wood.attack"
                     : "minecraft:item.spear.attack";
    p.hitSound =
        isWood ? "minecraft:item.spear_wood.hit" : "minecraft:item.spear.hit";
  }
  return p;
}

bool raySegmentIntersectsAabb(Vec3 from, Vec3 to, const Aabb &box,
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
    double inv = 1.0 / delta;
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

std::vector<Entity *> collectPiercingHits(World &world,
                                          const ServerPlayer &attacker,
                                          const ResolvedAttackRange &range) {
  const Vec3 eye = attacker.eyePosition();
  const Vec3 look = attacker.getLookAngle();
  const double minR = static_cast<double>(range.effectiveMin(attacker));
  const double maxR = static_cast<double>(range.effectiveMax(attacker));
  const Vec3 kSpeed = attacker.knownSpeed();
  const double moveComp =
      std::max(0.0, kSpeed.x * look.x + kSpeed.y * look.y + kSpeed.z * look.z);
  const Vec3 from = eye + look * minR;
  Vec3 to = eye + look * (maxR + moveComp);
  const BlockHitResult blockHit = world.clipBlock(eye, to, false);
  if (blockHit.hit) {
    if ((blockHit.location - eye).lengthSqr() < (to - eye).lengthSqr()) {
      to = blockHit.location;
      if ((to - eye).lengthSqr() < (from - eye).lengthSqr())
        return {};
    }
  }
  const double margin = static_cast<double>(range.hitboxMargin);
  const Aabb sweepBox =
      Aabb::ofSize(from, margin, margin, margin)
          .expandTowards(to - from)
          .inflate(1.0);
  struct HitCandidate {
    Entity *entity = nullptr;
    double t = 0.0;
  };
  std::vector<HitCandidate> hits;
  for (Entity *e : world.entitiesIn(sweepBox)) {
    if (!e || e == &attacker || e->isRemoved() || !e->isAlive() ||
        e->isInvulnerable() || e->isSpectator() ||
        attacker.isPassengerOfSameVehicle(*e)) {
      continue;
    }
    if (const auto *otherPlayer = dynamic_cast<const ServerPlayer *>(e)) {
      if (!otherPlayer->canHarmPlayer(world, attacker))
        continue;
    }
    const Aabb box = e->boundingBox().inflate(margin);
    double t = 0.0;
    if (raySegmentIntersectsAabb(from, to, box, t))
      hits.push_back({e, t});
  }
  std::sort(hits.begin(), hits.end(),
            [](const HitCandidate &a, const HitCandidate &b) {
              return a.t < b.t;
            });
  std::vector<Entity *> out;
  out.reserve(hits.size());
  for (const auto &h : hits)
    out.push_back(h.entity);
  return out;
}

std::optional<DamageKind> damageKindFromItemComponent(const ItemStack &weapon,
                                       std::string &type) {
  if (weapon.empty() || !weapon.components ||
      itemIsComponentRemoved(weapon, "minecraft:damage_type")) {
    return std::nullopt;
  }
  const nbt::Tag *tag = weapon.components->getExtra(ComponentId::DamageType);
  if (!tag || !tag->isString())
    return std::nullopt;
  const std::string id = canonicalName(std::string(tag->asStringView()));
  type = id;
  if (id == "minecraft:in_fire" || id == "minecraft:campfire") {
    return DamageKind::Fire;
  }
  if (id == "minecraft:on_fire") {
    return DamageKind::OnFire;
  }
  if (id == "minecraft:lava")
    return DamageKind::Lava;
  if (id == "minecraft:hot_floor")
    return DamageKind::HotFloor;
  if (id == "minecraft:explosion" || id == "minecraft:player_explosion" ||
      id == "minecraft:bad_respawn_point" || id == "minecraft:fireworks") {
    return DamageKind::Explosion;
  }
  if (id == "minecraft:falling_block")
    return DamageKind::FallingBlock;
  if (id == "minecraft:falling_anvil")
    return DamageKind::Anvil;
  if (id == "minecraft:falling_stalactite")
    return DamageKind::FallingStalactite;
  if (id == "minecraft:arrow" || id == "minecraft:trident" ||
      id == "minecraft:mob_projectile" || id == "minecraft:spit" ||
      id == "minecraft:wind_charge" || id == "minecraft:fireball" ||
      id == "minecraft:unattributed_fireball" || id == "minecraft:wither_skull" ||
      id == "minecraft:thrown") {
    return DamageKind::Projectile;
  }
  if (id == "minecraft:indirect_magic")
    return DamageKind::IndirectMagic;
  if (id == "minecraft:magic" || id == "minecraft:dragon_breath" ||
      id == "minecraft:sonic_boom") {
    return DamageKind::Magic;
  }
  if (id == "minecraft:fall" || id == "minecraft:stalagmite") {
    return DamageKind::Fall;
  }
  if (id == "minecraft:fly_into_wall") {
    return DamageKind::FlyIntoWall;
  }
  if (id == "minecraft:ender_pearl")
    return DamageKind::EnderPearl;
  if (id == "minecraft:mace_smash")
    return DamageKind::MaceSmash;
  if (id == "minecraft:player_attack" || id == "minecraft:spear")
    return DamageKind::PlayerAttack;
  if (id == "minecraft:mob_attack" || id == "minecraft:mob_attack_no_aggro" ||
      id == "minecraft:sting") {
    return DamageKind::MobAttack;
  }
  if (id == "minecraft:cramming")
    return DamageKind::Cramming;
  if (id == "minecraft:drown" || id == "minecraft:dry_out")
    return DamageKind::Drown;
  if (id == "minecraft:freeze")
    return DamageKind::Freeze;
  if (id == "minecraft:starve")
    return DamageKind::Starve;
  if (id == "minecraft:cactus")
    return DamageKind::Cactus;
  if (id == "minecraft:sweet_berry_bush")
    return DamageKind::SweetBerryBush;
  if (id == "minecraft:in_wall")
    return DamageKind::InWall;
  if (id == "minecraft:outside_border")
    return DamageKind::OutOfBorder;
  if (id == "minecraft:out_of_world")
    return DamageKind::FellOutOfWorld;
  if (id == "minecraft:wither")
    return DamageKind::Wither;
  if (id == "minecraft:generic_kill")
    return DamageKind::GenericKill;
  if (id == "minecraft:lightning_bolt")
    return DamageKind::LightningBolt;
  if (id == "minecraft:thorns")
    return DamageKind::Thorns;
  return DamageKind::Generic;
}

void applyMaceSmashEffects(World &world, ServerPlayer &attacker, Entity &victim,
                           double smashFallDist) {
  attacker.deltaMovement.y = 0.01;
  attacker.hurtMarked = true;
  ++attacker.motionRevision;
  const Vec3 &oldImpactPos = attacker.currentImpulseImpactPos();
  const Vec3 impactPos = attacker.isIgnoringFallDamageFromCurrentImpulse() &&
                                 oldImpactPos.y <= attacker.position.y
                             ? oldImpactPos
                             : attacker.position;
  attacker.setIgnoreFallDamageFromCurrentImpulse(true, impactPos);

  if (victim.onGround) {
    std::string_view sound = smashFallDist > 5.0
                                 ? "minecraft:item.mace.smash_ground_heavy"
                                 : "minecraft:item.mace.smash_ground";
    world.playSound(sound, SoundSource::Players, attacker.position, 1.0f, 1.0f);
  } else {
    world.playSound("minecraft:item.mace.smash_air", SoundSource::Players,
                    attacker.position, 1.0f, 1.0f);
  }

  world.levelEvent(LevelEvents::PARTICLES_SMASH_ATTACK, victim.getOnPos(world),
                   750);

  const Aabb waveBox = victim.boundingBox().inflate(3.5, 3.5, 3.5);
  for (Entity *nearby : world.entitiesIn(waveBox)) {
    if (!nearby || nearby == &attacker || nearby == &victim ||
        nearby->isRemoved() || !nearby->isLiving() || !nearby->isAlive() ||
        nearby->isSpectator() || attacker.isAlliedTo(*nearby)) {
      continue;
    }
    if (const auto *as = dynamic_cast<const ArmorStand *>(nearby);
        as && as->isMarker()) {
      continue;
    }
    if (const auto *sp = dynamic_cast<const ServerPlayer *>(nearby);
        sp && sp->creative && sp->flying) {
      continue;
    }
    if (victim.distanceToSqr(*nearby) > 3.5 * 3.5)
      continue;
    auto *livingNearby = static_cast<LivingEntity *>(nearby);
    const Vec3 direction = livingNearby->position - victim.position;
    const double dirLen = direction.length();
    const double kbResist =
        livingNearby->attributeValue(AttributeId::KnockbackResistance);
    const double power = (3.5 - dirLen) * 0.7 *
                         (smashFallDist > 5.0 ? 2.0 : 1.0) * (1.0 - kbResist);
    if (power > 0.0) {
      const Vec3 unit =
          (dirLen > 1.0e-7) ? (direction * (1.0 / dirLen)) : Vec3{};
      livingNearby->push(unit.x * power, 0.7, unit.z * power);
      livingNearby->hurtMarked = true;
    }
  }
}

bool dimensionAllowsSleeping(const World &world) noexcept {
  const DimensionTypeSpec &dim = world.dimension();
  if (!dim.bedWorks || dim.bedRule.explodes ||
      dim.bedRule.canSleep == BedRuleCondition::Never) {
    return false;
  }
  if (dim.bedRule.canSleep == BedRuleCondition::WhenDark) {
    if (dim.hasFixedTime)
      return false;
    // Matches BedRule.Rule.WHEN_DARK -> Level.isDarkOutside()
    // (BedRule.java:51-56, Level.java:388-394), plus time-of-day check so
    // non-skylight dimensions with night dayTime also resolve accurately.
    if (world.skyDarken >= 4 || world.isThundering())
      return true;
    const std::int64_t tod = ((world.dayTime() % 24000) + 24000) % 24000;
    return world.isRaining() ? (tod >= 12010 && tod <= 23991)
                             : (tod >= 12542 && tod <= 23459);
  }
  return true;
}

bool touchingUnloadedChunk(const World &world, const Aabb &box) noexcept {
  // Matches Entity.touchingUnloadedChunk (Entity.java:3605-3612).
  const Aabb inflated = box.inflate(1.0);
  const int x0 = static_cast<int>(std::floor(inflated.minX));
  const int x1 = static_cast<int>(std::ceil(inflated.maxX));
  const int z0 = static_cast<int>(std::floor(inflated.minZ));
  const int z1 = static_cast<int>(std::ceil(inflated.maxZ));
  const int cx0 = x0 >> 4;
  const int cx1 = x1 >> 4;
  const int cz0 = z0 >> 4;
  const int cz1 = z1 >> 4;
  for (int cx = cx0; cx <= cx1; ++cx) {
    for (int cz = cz0; cz <= cz1; ++cz) {
      if (!world.isChunkLoaded(cx, cz))
        return true;
    }
  }
  return false;
}

} // namespace

bool isBedBlock(const BlockState &state) {
  return state.block().isBed();
}

void PlayerFoodData::add(int nutrition, float saturation) {
  foodLevel = std::clamp(foodLevel + nutrition, 0, 20);
  saturationLevel =
      std::clamp(saturationLevel + saturation, 0.0f, static_cast<float>(foodLevel));
}

void PlayerFoodData::addExhaustion(float amount) {
  exhaustionLevel = std::min(exhaustionLevel + amount, 40.0f);
}

void PlayerFoodData::tick(World &world, ServerPlayer &player, bool naturalRegen,
                          bool peaceful, bool hardDifficulty) {
  if (exhaustionLevel > 4.0f) {
    exhaustionLevel -= 4.0f;
    if (saturationLevel > 0.0f) {
      saturationLevel = std::max(saturationLevel - 1.0f, 0.0f);
    } else if (!peaceful) {
      foodLevel = std::max(foodLevel - 1, 0);
    }
  }
  const bool isHurt =
      player.health() > 0.0f && player.health() < player.maxHealth();
  if (naturalRegen && saturationLevel > 0.0f && isHurt && foodLevel >= 20) {
    ++tickTimer;
    if (tickTimer >= 10) {
      const float spent = std::min(saturationLevel, 6.0f);
      player.heal(spent / 6.0f);
      addExhaustion(spent);
      tickTimer = 0;
    }
  } else if (naturalRegen && foodLevel >= 18 && isHurt) {
    ++tickTimer;
    if (tickTimer >= 80) {
      player.heal(1.0f);
      addExhaustion(6.0f);
      tickTimer = 0;
    }
  } else if (foodLevel <= 0) {
    ++tickTimer;
    if (tickTimer >= 80) {
      const Difficulty difficulty =
          peaceful ? Difficulty::Peaceful
                   : (hardDifficulty ? Difficulty::Hard : world.difficulty);
      // Matches FoodData.tick (FoodData.java:60-67).
      const bool canStarve =
          player.health() > 10.0f || difficulty == Difficulty::Hard ||
          (player.health() > 1.0f && difficulty == Difficulty::Normal);
      if (canStarve) {
        player.hurtServer(world, DamageSource::fromKind(DamageKind::Starve),
                          1.0f);
      }
      tickTimer = 0;
    }
  } else {
    tickTimer = 0;
  }
}

void ItemCooldowns::tick() {
  ++tickCount_;
  if (endTicks_.empty())
    return;
  std::vector<std::string> expired;
  for (auto it = endTicks_.begin(); it != endTicks_.end();) {
    if (it->second <= tickCount_) {
      if (onCooldownChanged)
        expired.push_back(it->first);
      it = endTicks_.erase(it);
    } else {
      ++it;
    }
  }
  if (onCooldownChanged) {
    for (const std::string &itemId : expired)
      onCooldownChanged(itemId, 0);
  }
}

std::string ItemCooldowns::cooldownGroupFor(const ItemStack &stack) {
  if (stack.empty())
    return {};
  if (stack.components) {
    if (const auto *uc = stack.components->get<ComponentId::UseCooldown>();
        uc && uc->cooldownGroup && !uc->cooldownGroup->empty()) {
      return *uc->cooldownGroup;
    }
    if (const nbt::Tag *tag = stack.components->getExtra(ComponentId::UseCooldown);
        tag && tag->isCompound()) {
      if (auto grp = nbt_util::getString(*tag, "cooldown_group");
          grp && !grp->empty()) {
        if (grp->find(':') != std::string_view::npos)
          return std::string(*grp);
        return std::string("minecraft:") + std::string(*grp);
      }
    }
  }
  return std::string(stack.id());
}

bool ItemCooldowns::isOnCooldown(std::string_view itemId) const {
  return remainingTicks(itemId) > 0;
}

bool ItemCooldowns::isOnCooldown(const ItemStack &stack) const {
  if (stack.empty())
    return false;
  return isOnCooldown(cooldownGroupFor(stack));
}

int ItemCooldowns::remainingTicks(std::string_view itemId) const {
  const auto it = endTicks_.find(itemId);
  if (it == endTicks_.end() || it->second <= tickCount_)
    return 0;
  return static_cast<int>(it->second - tickCount_);
}

void ItemCooldowns::addCooldown(std::string itemId, int ticks) {
  if (itemId.empty() || ticks <= 0)
    return;
  auto [it, _] =
      endTicks_.insert_or_assign(std::move(itemId), tickCount_ + ticks);
  if (onCooldownChanged)
    onCooldownChanged(it->first, ticks);
}

void ItemCooldowns::addCooldown(const ItemStack &stack, int ticks) {
  if (stack.empty() || ticks <= 0)
    return;
  addCooldown(cooldownGroupFor(stack), ticks);
}

void ItemCooldowns::removeCooldown(std::string_view itemId) {
  const auto it = endTicks_.find(itemId);
  if (it != endTicks_.end()) {
    std::string removed = it->first;
    endTicks_.erase(it);
    if (onCooldownChanged)
      onCooldownChanged(removed, 0);
  }
}

Avatar::Avatar(std::string_view typeId) : LivingEntity(typeId) {
  entityData_.define(kDataPlayerMainHandId, EntityDataSerializer::HumanoidArm,
                     1);
  entityData_.define(kDataPlayerModeCustomisationId, EntityDataSerializer::Byte,
                     std::int8_t{0});
}

ServerPlayer::ServerPlayer(World &world, Vec3 pos, std::string name)
    : Player(world, pos, std::move(name)) {
  // World and command paths use isPlayer() to downcast to ServerPlayer.
  isPlayer_ = true;
}

Player::Player(World &world, Vec3 pos, std::string name)
    : Avatar("minecraft:player"), username(std::move(name)),
      enchantmentSeed(random_.nextInt()) {
  (void)world;
  entityData_.define(kDataPlayerAbsorptionId, EntityDataSerializer::Float,
                     0.0f);
  entityData_.define(kDataScoreId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataShoulderParrotLeftId,
                     EntityDataSerializer::OptionalUnsignedInt,
                     std::optional<std::uint32_t>{});
  entityData_.define(kDataShoulderParrotRightId,
                     EntityDataSerializer::OptionalUnsignedInt,
                     std::optional<std::uint32_t>{});

  attributes_.ensure(AttributeId::AttackDamage).setBaseValue(1.0);
  attributes_.ensure(AttributeId::AttackSpeed).setBaseValue(4.0);
  attributes_.ensure(AttributeId::MovementSpeed).setBaseValue(0.1);
  attributes_.ensure(AttributeId::BlockInteractionRange).setBaseValue(4.5);
  attributes_.ensure(AttributeId::Luck).setBaseValue(0.0);
  attributes_.ensure(AttributeId::BlockBreakSpeed).setBaseValue(1.0);
  attributes_.ensure(AttributeId::SubmergedMiningSpeed).setBaseValue(0.2);
  attributes_.ensure(AttributeId::SneakingSpeed).setBaseValue(0.3);
  attributes_.ensure(AttributeId::MiningEfficiency).setBaseValue(0.0);
  attributes_.ensure(AttributeId::SweepingDamageRatio).setBaseValue(0.0);
  attributes_.ensure(AttributeId::EntityInteractionRange).setBaseValue(3.0);
  attributes_.ensure(AttributeId::WaypointTransmitRange).setBaseValue(60000000.0);
  attributes_.ensure(AttributeId::WaypointReceiveRange).setBaseValue(60000000.0);
  syncCreativeBlockRangeAttribute(attributes_, creative);
  setSpeed(0.1f);
  refreshDimensions();
  setPos(pos);
}

EntityDimensions Avatar::getDimensions(Pose p) const {
  switch (p) {
  case Pose::Dying:
    return {0.2f, 0.2f, 1.62f, true};
  case Pose::Sleeping:
    return {0.2f, 0.2f, 0.2f, true};
  case Pose::Swimming:
  case Pose::FallFlying:
  case Pose::SpinAttack:
    return {0.6f, 0.6f, 0.4f, false};
  case Pose::Crouching:
    return {0.6f, 1.5f, 1.27f, false};
  default:
    return {0.6f, 1.8f, 1.62f, false};
  }
}

void Player::syncDataFields() {
  LivingEntity::syncDataFields();
  entityData_.set(kDataPlayerAbsorptionId, absorptionAmount_);
}

void ServerPlayer::completeUsingItem(World &world) {
  if (!useItem_.empty() && isUsingItem()) {
    world.sendEntityEventToSelf(*this, EntityEvent::UseItemComplete);
    LivingEntity::completeUsingItem(world);
  }
}

void Player::updateSwimming(World &world) {
  if (flying)
    setSwimming(false);
  else
    Entity::updateSwimming(world);
}

void Player::setSprinting(bool value) {
  Entity::setSprinting(value);
  auto &speedAttr = attributes_.ensure(AttributeId::MovementSpeed);
  if (value) {
    speedAttr.addOrUpdateTransientModifier(AttributeModifier{
        "minecraft:sprinting", 0.3, AttributeOp::AddMultipliedTotal});
  } else {
    speedAttr.removeModifier("minecraft:sprinting");
  }
  setSpeed(static_cast<float>(speedAttr.getValue()));
}

void Player::stopSleeping(World &world) {
  const bool wasSleeping = isSleeping();
  sleepCounter = 0;
  LivingEntity::stopSleeping(world);
  if (wasSleeping && world.observers().entityAnimateObserver)
    world.observers().entityAnimateObserver(id, 2);
  if (isShiftKeyDown()) {
    setPose(Pose::Crouching);
    refreshDimensions(world);
  }
  if (onStopSleeping)
    onStopSleeping();
}

void Player::stopSleeping() {
  sleepCounter = 0;
  LivingEntity::stopSleeping();
  if (isShiftKeyDown()) {
    setPose(Pose::Crouching);
    refreshDimensions();
  }
  if (onStopSleeping)
    onStopSleeping();
}

bool Player::sleepInBedAt(World &world, Pos bedPos) {
  if (!isAlive() || isSpectator() || !dimensionAllowsSleeping(world))
    return false;
  const BlockState state = world.getBlock(bedPos);
  if (!isBedBlock(state))
    return false;
  LivingEntity::startSleeping(world, bedPos);
  // 对应 ServerPlayer.startSleeping：resetStat(TIME_SINCE_REST)。
  timeSinceRest = 0;
  sleepCounter = 0;
  return true;
}

void Player::applyEquipmentSlotInternal(EquipmentSlot slot,
                                        const ItemStack &stack) {
  LivingEntity::setItemSlot(slot, stack);
  const ItemStack &stored = equipment_[static_cast<std::size_t>(slot)];
  if (slot == EquipmentSlot::MainHand) {
    auto &attackSpeed = attributes_.ensure(AttributeId::AttackSpeed);
    const float speedMod = itemAttackSpeedModifier(stored);
    if (speedMod != 0.0f) {
      attackSpeed.addOrUpdateTransientModifier(AttributeModifier{
          "minecraft:base_attack_speed", static_cast<double>(speedMod),
          AttributeOp::AddValue});
    } else {
      attackSpeed.removeModifier("minecraft:base_attack_speed");
    }
  }
}

void Player::setItemSlot(EquipmentSlot slot, ItemStack stack) {
  applyEquipmentSlotInternal(slot, stack);
  const ItemStack &stored = equipment_[static_cast<std::size_t>(slot)];
  int invSlot = -1;
  switch (slot) {
  case EquipmentSlot::MainHand:
    invSlot = std::clamp(selectedSlot, 0, 8);
    break;
  case EquipmentSlot::OffHand:
    invSlot = 40;
    break;
  case EquipmentSlot::Feet:
    invSlot = 36;
    break;
  case EquipmentSlot::Legs:
    invSlot = 37;
    break;
  case EquipmentSlot::Chest:
    invSlot = 38;
    break;
  case EquipmentSlot::Head:
    invSlot = 39;
    break;
  default:
    break;
  }
  if (invSlot >= 0 && invSlot < static_cast<int>(inventory.size())) {
    auto &item = inventory[static_cast<std::size_t>(invSlot)];
    // The connection may read this same inventory. Detect changes before
    // writing it, then publish the mapped slot through the normal packet hook.
    const bool notify = onInventorySlotChanged &&
        (item.count != stored.count || !item.isSameItemSameComponents(stored));
    item = stored;
    if (notify)
      onInventorySlotChanged(invSlot, item);
  }
  if (onEquipmentChanged)
    onEquipmentChanged(slot, stored);
}

const ItemStack &Player::getInventoryItem(int slot) const {
  static const ItemStack kEmpty;
  if (slot < 0 || slot >= static_cast<int>(inventory.size()))
    return kEmpty;
  return inventory[static_cast<std::size_t>(slot)];
}

void Player::setInventoryItem(int slot, ItemStack stack) {
  if (slot < 0 || slot >= static_cast<int>(inventory.size()))
    return;
  inventory[static_cast<std::size_t>(slot)] = std::move(stack);
  const ItemStack &stored = inventory[static_cast<std::size_t>(slot)];
  const int sel = std::clamp(selectedSlot, 0, 8);
  if (slot == sel)
    applyEquipmentSlotInternal(EquipmentSlot::MainHand, stored);
  else if (slot == 40)
    applyEquipmentSlotInternal(EquipmentSlot::OffHand, stored);
  else if (slot == 36)
    applyEquipmentSlotInternal(EquipmentSlot::Feet, stored);
  else if (slot == 37)
    applyEquipmentSlotInternal(EquipmentSlot::Legs, stored);
  else if (slot == 38)
    applyEquipmentSlotInternal(EquipmentSlot::Chest, stored);
  else if (slot == 39)
    applyEquipmentSlotInternal(EquipmentSlot::Head, stored);
  if (onInventorySlotChanged)
    onInventorySlotChanged(slot, stored);
}

void Player::setSelectedSlot(int slot) {
  selectedSlot = std::clamp(slot, 0, 8);
  applyEquipmentSlotInternal(
      EquipmentSlot::MainHand,
      inventory[static_cast<std::size_t>(selectedSlot)]);
}

const ItemStack &Player::getEnderChestItem(int slot) const {
  static const ItemStack kEmpty;
  if (slot < 0 || slot >= static_cast<int>(enderChest.size()))
    return kEmpty;
  return enderChest[static_cast<std::size_t>(slot)];
}

void Player::setEnderChestItem(int slot, ItemStack stack) {
  if (slot < 0 || slot >= static_cast<int>(enderChest.size()))
    return;
  enderChest[static_cast<std::size_t>(slot)] = std::move(stack);
}

void Player::syncInventoryFromSession(const std::array<ItemStack, 41> &inv,
                                      int selected) {
  if (&inv != &inventory)
    inventory = inv;
  selectedSlot = selected;
  refreshInventoryEquipment();
}

void Player::refreshInventoryEquipment() {
  selectedSlot = std::clamp(selectedSlot, 0, 8);
  applyEquipmentSlotInternal(
      EquipmentSlot::MainHand,
      inventory[static_cast<std::size_t>(selectedSlot)]);
  applyEquipmentSlotInternal(EquipmentSlot::OffHand, inventory[40]);
  applyEquipmentSlotInternal(EquipmentSlot::Feet, inventory[36]);
  applyEquipmentSlotInternal(EquipmentSlot::Legs, inventory[37]);
  applyEquipmentSlotInternal(EquipmentSlot::Chest, inventory[38]);
  applyEquipmentSlotInternal(EquipmentSlot::Head, inventory[39]);
}

float Player::getCurrentItemAttackStrengthDelay() const noexcept {
  const double speed = attributes_.getValue(AttributeId::AttackSpeed);
  if (speed <= 0.0)
    return 20.0f;
  return static_cast<float>(1.0 / speed * 20.0);
}

float Player::getAttackStrengthScale(float adjustTicks) const noexcept {
  const float delay = getCurrentItemAttackStrengthDelay();
  if (delay <= 0.0f)
    return 1.0f;
  return std::clamp(
      (static_cast<float>(attackStrengthTicker) + adjustTicks) / delay, 0.0f,
      1.0f);
}

bool Player::cannotAttackWithItem(const ItemStack &stack,
                                  int tolerance) const noexcept {
  float minCharge = 0.0f;
  if (stack.item() && stack.item()->behavior() == ItemBehaviorKind::Spear) {
    minCharge = 1.0f;
  }
  if (stack.components) {
    if (const nbt::Tag *tag =
            stack.components->getExtra(ComponentId::MinimumAttackCharge);
        tag && tag->isNumeric()) {
      minCharge = tag->isInteger()
                      ? static_cast<float>(tag->asNumber())
                      : static_cast<float>(tag->asReal());
    }
  }
  if (minCharge <= 0.0f)
    return false;
  const float delay = getCurrentItemAttackStrengthDelay();
  if (delay <= 0.0f)
    return false;
  const float optimistic =
      (static_cast<float>(attackStrengthTicker) + static_cast<float>(tolerance)) /
      delay;
  return optimistic < minCharge;
}

float Player::getDestroySpeed(const BlockState &state,
                              const WorldTagBundle *tags) const {
  float speed = getItemBySlot(EquipmentSlot::MainHand).destroySpeed(state, tags);
  if (speed > 1.0f) {
    speed += static_cast<float>(attributes_.getValue(AttributeId::MiningEfficiency));
  }
  int digAmp = -1;
  if (const auto *haste = getEffect(MobEffectId::Haste))
    digAmp = std::max(digAmp, haste->amplifier);
  if (const auto *conduit = getEffect(MobEffectId::ConduitPower))
    digAmp = std::max(digAmp, conduit->amplifier);
  if (digAmp >= 0)
    speed *= 1.0f + static_cast<float>(digAmp + 1) * 0.2f;

  if (const auto *fatigue = getEffect(MobEffectId::MiningFatigue)) {
    float scale = 8.1e-4f;
    if (fatigue->amplifier == 0)
      scale = 0.3f;
    else if (fatigue->amplifier == 1)
      scale = 0.09f;
    else if (fatigue->amplifier == 2)
      scale = 0.0027f;
    speed *= scale;
  }

  speed *= static_cast<float>(attributes_.getValue(AttributeId::BlockBreakSpeed));
  if (isEyeInWater()) {
    speed *= static_cast<float>(
        attributes_.getValue(AttributeId::SubmergedMiningSpeed));
  }
  if (!onGround)
    speed /= 5.0f;
  return speed;
}

bool Player::isWithinEntityInteractionRange(const Entity &entity,
                                            double buffer) const {
  if (entity.isRemoved())
    return false;
  return isWithinEntityInteractionRange(entity.boundingBox(), buffer);
}

bool Player::isWithinEntityInteractionRange(const Aabb &box,
                                            double buffer) const {
  const double maxRange = entityInteractionRange() + buffer;
  const Vec3 eye = eyePosition();
  const double dx = std::max({box.minX - eye.x, 0.0, eye.x - box.maxX});
  const double dy = std::max({box.minY - eye.y, 0.0, eye.y - box.maxY});
  const double dz = std::max({box.minZ - eye.z, 0.0, eye.z - box.maxZ});
  const double distance = dx * dx + dy * dy + dz * dz;
#ifdef TUFF_CARPET
  if (carpet::antiCheatDisabled && maxRange * maxRange < 1024 && distance < 1024)
    return true;
#endif
  return distance < maxRange * maxRange;
}

Vec3 ServerPlayer::knownSpeed() const {
  if (deltaMovement.lengthSqr() > 1.0e-9)
    return deltaMovement;
  return lastClientMovement_;
}

Vec3 ServerPlayer::knownMovement() const {
  // Matches ServerPlayer.getKnownMovement (ServerPlayer.java:2168-2171).
  if (const auto vehicle = getVehicle();
      vehicle && vehicle->getControllingPassenger().get() != this) {
    if (const auto *livingVehicle =
            dynamic_cast<const LivingEntity *>(vehicle.get())) {
      return livingVehicle->knownSpeed();
    }
    return vehicle->deltaMovement;
  }
  return lastClientMovement_;
}

bool Player::canPlayerFitWithinBlocksAndEntitiesWhen(World &world,
                                                     Pose p) const {
  return world.noCollision(
      this, getDimensions(p).makeBoundingBox(position).deflate(1.0e-7));
}

Pose Player::getDesiredPose() const {
  if (isSleeping())
    return Pose::Sleeping;
  if (isSwimming())
    return Pose::Swimming;
  if (isFallFlying())
    return Pose::FallFlying;
  if (isAutoSpinAttack())
    return Pose::SpinAttack;
  return (isShiftKeyDown() && !flying) ? Pose::Crouching : Pose::Standing;
}

void Player::updatePlayerPose(World &world) {
  if (!isAlive())
    return;
  if (canPlayerFitWithinBlocksAndEntitiesWhen(world, Pose::Swimming)) {
    const Pose desired = getDesiredPose();
    Pose actual = Pose::Standing;
    if (isSpectator() || isPassenger() ||
#ifdef TUFF_CARPET
        carpet::phases(*this) ||
#endif
        canPlayerFitWithinBlocksAndEntitiesWhen(world, desired)) {
      actual = desired;
    } else if (canPlayerFitWithinBlocksAndEntitiesWhen(world, Pose::Crouching)) {
      actual = Pose::Crouching;
    } else {
      actual = Pose::Swimming;
    }
    if (pose() != actual) {
      setPose(actual);
      refreshDimensions(world);
    }
  }
}

bool ServerPlayer::stabAttack(World &world, EquipmentSlot slot, Entity &target,
                              float baseDamage, bool dealsDamage,
                              bool dealsKnockback, bool dismounts) {
  if (target.isRemoved() || !target.isAlive() || target.isInvulnerable() ||
      target.isSpectator() || isPassengerOfSameVehicle(target)) {
    return false;
  }
  if (const auto *otherPlayer = dynamic_cast<const ServerPlayer *>(&target)) {
    if (!otherPlayer->canHarmPlayer(world, *this))
      return false;
  }

  ItemStack weaponItem = getItemBySlot(slot);
  DamageSource damageSource =
      DamageSource::fromKind(DamageKind::PlayerAttack, this, this);
  (void)damageKindFromItemComponent(weaponItem, damageSource.explicitType);
  damageSource.isCreativePlayer = creative;
  float magicBoost = EnchantmentHelper::modifyDamage(weaponItem, target,
                                                     damageSource, baseDamage) -
                     baseDamage;
  if (!isUsingItem() || usedItemHand() != slot) {
    const float scale = getAttackStrengthScale(0.5f);
    magicBoost *= scale;
    baseDamage *= (0.2f + scale * scale * 0.8f);
  }

  const float totalDamage = dealsDamage ? (baseDamage + magicBoost) : 0.0f;
  const bool wasHurt =
      dealsDamage && target.hurtServer(world, damageSource, totalDamage);
  if (dealsKnockback) {
    const double kb =
        0.4 + static_cast<double>(
                  EnchantmentHelper::modifyKnockback(weaponItem, 0.0f));
    const double radYaw =
        static_cast<double>(yaw) * (std::numbers::pi / 180.0);
    const double sinYaw = std::sin(radYaw);
    const double cosYaw = -std::cos(radYaw);
    if (auto *livingTarget = dynamic_cast<LivingEntity *>(&target)) {
      livingTarget->knockback(world, kb, sinYaw, cosYaw);
    } else {
      target.push(-sinYaw * kb, 0.1, -cosYaw * kb);
    }
    setDeltaMovement(deltaMovement.x * 0.6, deltaMovement.y,
                     deltaMovement.z * 0.6);
    setSprinting(false);
  }

  bool dismounted = false;
  if (dismounts && target.isPassenger()) {
    dismounted = true;
    target.stopRiding();
  }

  if (!wasHurt && !dealsKnockback && !dismounted)
    return false;

  setLastHurtMob(target);
  if (const int wear = effectiveWeaponDamagePerAttack(weaponItem);
      wear > 0 && !creative && appliesMeleeWear(target)) {
    const bool broken = weaponItem.hurtAndBreak(
        wear, false, &world.random);
    setItemSlot(slot, weaponItem);
    if (broken)
      broadcastBreakEvent(world, slot);
  }
  causeFoodExhaustion(0.1f);
  return true;
}

void ServerPlayer::postPiercingAttack(World &world, EquipmentSlot slot) {
  ItemStack weapon = getItemBySlot(slot);
  const int lungeLvl = weapon.enchantmentLevel("minecraft:lunge");
  if (lungeLvl <= 0)
    return;
  if (isPassenger() || isFallFlying() || isInWater() || isInWater(world))
    return;
  if (!creative && foodData.foodLevel < 7)
    return;

  if (!creative) {
    foodData.addExhaustion(4.0f * static_cast<float>(lungeLvl));
    if (weapon.isDamageableItem()) {
      const bool broken = weapon.hurtAndBreak(1, false, &world.random);
      setItemSlot(slot, weapon);
      if (broken)
        broadcastBreakEvent(world, slot);
    }
  }

  const Vec3 look = getLookAngle();
  const double mag = 0.458 * static_cast<double>(lungeLvl);
  addDeltaMovement({look.x * mag, 0.0, look.z * mag});
  hurtMarked = true;
  ++motionRevision;
  applyPostImpulseGraceTime(10);

  std::string_view soundId = "minecraft:item.spear.lunge_1";
  if (lungeLvl >= 3)
    soundId = "minecraft:item.spear.lunge_3";
  else if (lungeLvl == 2)
    soundId = "minecraft:item.spear.lunge_2";
  world.playSound(soundId, SoundSource::Players, position, 1.0f, 1.0f);
}

bool ServerPlayer::performPiercingAttack(World &world, EquipmentSlot slot) {
  if (isSpectator() || !isAlive() || isRemoved())
    return false;
  const ItemStack weapon = getItemBySlot(slot);
  const ResolvedPiercingWeapon piercing = resolvePiercingWeapon(weapon);
  if (!piercing.present)
    return false;
  if (cannotAttackWithItem(weapon, 5) || isItemOnCooldown(weapon))
    return false;

  const ResolvedAttackRange range = resolveAttackRange(weapon, *this);
  float baseDamage = static_cast<float>(attributeValue(AttributeId::AttackDamage));
  baseDamage += itemAttackDamageBonus(weapon);

  const std::vector<Entity *> hits = collectPiercingHits(world, *this, range);
  bool hitSomething = false;
  for (Entity *target : hits) {
    hitSomething |= stabAttack(world, slot, *target, baseDamage, true,
                               piercing.dealsKnockback, piercing.dismounts);
  }
  resetAttackStrengthTicker();
  postPiercingAttack(world, slot);
  if (hitSomething && !piercing.hitSound.empty()) {
    world.playSound(piercing.hitSound, SoundSource::Players, position, 1.0f,
                    1.0f);
  }
  if (!piercing.sound.empty()) {
    world.playSound(piercing.sound, SoundSource::Players, position, 1.0f, 1.0f);
  }
  return true;
}

bool ServerPlayer::attack(World &world, Entity &target) {
  if (isSpectator() || !isAlive() || isRemoved() || target.isRemoved() ||
      !target.isAlive() || target.isSpectator() ||
      isPassengerOfSameVehicle(target)) {
    return false;
  }
  if (const auto *otherPlayer = dynamic_cast<const ServerPlayer *>(&target)) {
    if (!otherPlayer->canHarmPlayer(world, *this))
      return false;
  }
  if (auto *interaction = dynamic_cast<InteractionEntity *>(&target))
    return interaction->attackByPlayer(world, *this);

  ItemStack weapon = getItemBySlot(EquipmentSlot::MainHand);
  const ResolvedPiercingWeapon piercing = resolvePiercingWeapon(weapon);
  const ResolvedAttackRange range = resolveAttackRange(weapon, *this);

  if (piercing.present) {
    const double maxR = static_cast<double>(range.effectiveMax(*this)) + 1.0;
    const Vec3 eye = eyePosition();
    const Aabb &box = target.boundingBox();
    const double dx = std::max({box.minX - eye.x, 0.0, eye.x - box.maxX});
    const double dy = std::max({box.minY - eye.y, 0.0, eye.y - box.maxY});
    const double dz = std::max({box.minZ - eye.z, 0.0, eye.z - box.maxZ});
    if (dx * dx + dy * dy + dz * dz > maxR * maxR)
      return false;

    const std::vector<Entity *> lineHits =
        collectPiercingHits(world, *this, range);
    if (!lineHits.empty() &&
        std::find(lineHits.begin(), lineHits.end(), &target) != lineHits.end()) {
      return performPiercingAttack(world, EquipmentSlot::MainHand);
    }
    float rawDamage =
        static_cast<float>(attributeValue(AttributeId::AttackDamage));
    rawDamage += itemAttackDamageBonus(weapon);
    const bool hit = stabAttack(world, EquipmentSlot::MainHand, target,
                                rawDamage, true, piercing.dealsKnockback,
                                piercing.dismounts);
    resetAttackStrengthTicker();
    postPiercingAttack(world, EquipmentSlot::MainHand);
    return hit;
  }

  if (!isWithinEntityInteractionRange(target, 1.0))
    return false;

  const bool isMace =
      weapon.item() && weapon.item()->behavior() == ItemBehaviorKind::Mace;
  const bool isMaceSmash = isMace && fallDistance > 1.5 && !isFallFlying();
  const double smashFallDist = fallDistance;

  std::string type;
  const DamageKind attackKind =
      damageKindFromItemComponent(weapon, type).value_or(
          isMaceSmash ? DamageKind::MaceSmash : DamageKind::PlayerAttack);
  DamageSource source = DamageSource::fromKind(
      attackKind, this, this, std::nullopt, std::move(type));
  source.isCreativePlayer = creative;

  float rawDamage = static_cast<float>(attributeValue(AttributeId::AttackDamage));
  rawDamage += itemAttackDamageBonus(weapon);
  const float attackStrengthScale = getAttackStrengthScale(0.5f);
  const float magicBoost =
      attackStrengthScale *
      (EnchantmentHelper::modifyDamage(weapon, target, source, rawDamage) -
       rawDamage);
  const float baseScaleFactor =
      0.2f + attackStrengthScale * attackStrengthScale * 0.8f;
  float baseDamage = rawDamage * baseScaleFactor;
  resetAttackStrengthTicker();

  if (baseDamage <= 0.0f && magicBoost <= 0.0f)
    return false;

  const bool fullStrengthAttack = attackStrengthScale > 0.9f;
  const bool knockbackAttack = isSprinting() && fullStrengthAttack;

  if (isMaceSmash) {
    double smashBonus = 0.0;
    if (smashFallDist <= 3.0) {
      smashBonus = 4.0 * smashFallDist;
    } else if (smashFallDist <= 8.0) {
      smashBonus = 12.0 + 2.0 * (smashFallDist - 3.0);
    } else {
      smashBonus = 22.0 + (smashFallDist - 8.0);
    }
    smashBonus += static_cast<double>(EnchantmentHelper::modifyFallBasedDamage(
        weapon, target, source, smashFallDist, 0.0f));
    baseDamage += static_cast<float>(smashBonus);
  }

  const bool criticalAttack =
      fullStrengthAttack && fallDistance > 0.0 && !onGround &&
      !onClimbable(world) && !isInWater(world) &&
      !hasEffect(MobEffectId::Blindness) && !isPassenger() &&
      target.isLiving() && !isSprinting();
  if (criticalAttack)
    baseDamage *= 1.5f;

  const float totalDamage = baseDamage + magicBoost;
  // Matches Player.isSweepAttack (Player.java:1031-1041) +
  // ServerPlayer.getKnownMovement (ServerPlayer.java:2168-2171).
  const double approximateSpeedSq = knownMovement().horizontalDistanceSqr();
  const double maxSpeedForSweepAttack = static_cast<double>(speed()) * 2.5;
  const bool isSwordWeapon =
      !weapon.empty() && weapon.item() &&
      (world.hasTag(*weapon.item(), ItemTag::Swords) ||
       weapon.item()->behavior() == ItemBehaviorKind::Sword);
  const bool sweepAttack =
      fullStrengthAttack && !criticalAttack && !knockbackAttack && onGround &&
      approximateSpeedSq < maxSpeedForSweepAttack * maxSpeedForSweepAttack &&
      isSwordWeapon;

  const bool wasHurt = target.hurtServer(world, source, totalDamage);
  if (wasHurt) {
    const double radYaw =
        static_cast<double>(yaw) * (std::numbers::pi / 180.0);
    const double sinYaw = std::sin(radYaw);
    const double cosYaw = -std::cos(radYaw);
    const float kb = EnchantmentHelper::modifyKnockback(weapon, 0.0f) * 0.5f +
                     (knockbackAttack ? 0.5f : 0.0f);
    if (kb > 0.0f) {
      if (auto *living = dynamic_cast<LivingEntity *>(&target)) {
        living->knockback(world, static_cast<double>(kb), sinYaw, cosYaw);
      } else {
        target.push(-sinYaw * static_cast<double>(kb), 0.1,
                    -cosYaw * static_cast<double>(kb));
      }
      // Matches Player.causeExtraKnockback (Player.java:1119-1120).
      setDeltaMovement(deltaMovement.x * 0.6, deltaMovement.y,
                       deltaMovement.z * 0.6);
      ++motionRevision;
      setSprinting(false);
    }

    if (sweepAttack) {
      // Matches Player.doSweepAttack (Player.java:1135-1152) +
      // ServerPlayer.getEnchantedDamage (ServerPlayer.java:2184-2186).
      const float ratio = std::max(
          sweepingDamageRatio(),
          EnchantmentHelper::getSweepingDamageRatio(weapon));
      const float baseSweepDamage = 1.0f + ratio * baseDamage;
      const auto nearby =
          world.entitiesIn(target.boundingBox().inflate(1.0, 0.25, 1.0));
      for (Entity *other : nearby) {
        if (!other || other == this || other == &target || !other->isLiving() ||
            !other->isAlive() || other->isSpectator() || isAlliedTo(*other) ||
            other->isPassengerOfSameVehicle(*this) ||
            (other->position - position).lengthSqr() >= 9.0) {
          continue;
        }
        if (const auto *as = dynamic_cast<const ArmorStand *>(other);
            as && as->isMarker()) {
          continue;
        }
        const float enchantedSweepDamage =
            EnchantmentHelper::modifyDamage(weapon, *other, source,
                                            baseSweepDamage) *
            attackStrengthScale;
        if (other->hurtServer(world, source, enchantedSweepDamage)) {
          auto *livingOther = static_cast<LivingEntity *>(other);
          livingOther->knockback(world, 0.4, sinYaw, cosYaw);
        }
      }
    }

    setLastHurtMob(target);
    const bool smashHit = isMaceSmash && appliesMeleeWear(target);
    if (smashHit)
      applyMaceSmashEffects(world, *this, target, smashFallDist);
    if (isMace)
      EnchantmentHelper::applyWindBurst(world, *this, weapon);
    if (smashHit && itemHasComponent(weapon, "minecraft:weapon"))
      resetFallDistance();

    if (criticalAttack && world.observers().entityAnimateObserver)
      world.observers().entityAnimateObserver(target.id, 4);
    causeFoodExhaustion(0.1f);
  }

  if (const int wear = effectiveWeaponDamagePerAttack(weapon);
      wasHurt && wear > 0 && !creative && appliesMeleeWear(target)) {
    const bool broken = weapon.hurtAndBreak(
        wear, false, &world.random);
    setItemSlot(EquipmentSlot::MainHand, std::move(weapon));
    if (broken)
      broadcastBreakEvent(world, EquipmentSlot::MainHand);
  }
  return wasHurt;
}

namespace {
// EquipmentSlot.VALUES and the effective EQUIPPABLE component. A patch may
// replace or remove the slot supplied by the item prototype.
bool equippedInSlot(const ItemStack &stack, EquipmentSlot slot) {
  if (stack.empty() || !stack.item())
    return false;
  if (stack.components) {
    if (stack.components->isRemoved(ComponentId::Equippable))
      return false;
    if (const auto *component = stack.components->getExtra(ComponentId::Equippable)) {
      const auto *name = entity_nbt::field(*component, "slot");
      return name && name->isString() &&
             name->asStringView() ==
                 entity_nbt::kEquipmentSlotNames[static_cast<size_t>(slot)].second;
    }
  }
  return static_cast<int>(stack.item()->metadata().equipSlot) ==
         static_cast<int>(slot) + 1;
}

bool canGlideUsing(const ItemStack &stack, EquipmentSlot slot) {
  return equippedInSlot(stack, slot) && itemHasComponent(stack, "minecraft:glider") &&
         !(stack.isDamageableItem() && stack.damageValue() >= stack.maxDamage() - 1);
}

bool canPlayerGlide(const Player &player) {
  if (player.flying || player.onGround || player.isPassenger() ||
      player.hasEffect(MobEffectId::Levitation))
    return false;
  for (const auto &[slot, name] : entity_nbt::kEquipmentSlotNames)
    if (canGlideUsing(player.getItemBySlot(slot), slot))
      return true;
  return false;
}
} // namespace

bool Player::canGlideWithChest() const {
  return canGlideUsing(getItemBySlot(EquipmentSlot::Chest), EquipmentSlot::Chest);
}

bool Player::tryToStartFallFlying(World &world) {
#ifdef TUFF_CARPET
  if (carpet::antiCheatDisabled && canGlideWithChest() &&
      getItemBySlot(EquipmentSlot::Chest).is(Items::ELYTRA)) {
    setSharedFlag(kFlagFallFlying, true);
    return true;
  }
#endif
  if (isFallFlying() || !canPlayerGlide(*this) || isInWater(world)) {
    return false;
  }
  setSharedFlag(kFlagFallFlying, true);
  setPose(Pose::FallFlying);
  refreshDimensions(world);
  return true;
}

void Player::stopFallFlying(World &world) {
  fallFlyTicks = 0;
  if (!isFallFlying() && pose() != Pose::FallFlying)
    return;
  setSharedFlag(kFlagFallFlying, false);
  if (!isSleeping() && !isDeadOrDying()) {
    setPose(isShiftKeyDown() ? Pose::Crouching : Pose::Standing);
    refreshDimensions(world);
  }
}

void ServerPlayer::resetForRespawn(Vec3 spawnPos, float newYaw,
                                   float newPitch) {
  // ServerPlayer.restoreFrom copies tags into a fresh player, not the timestamp.
  timeEntitySatOnShoulder_ = 0;
  dead_ = false;
  deathTime = 0;
  deathEffectsTriggered_ = false;
  fallFlyTicks = 0;
  setHealth(maxHealth());
  setAbsorptionAmount(0.0f);
  foodData = PlayerFoodData{};
  removeAllEffects();
  clearFire();
  clearFreeze();
  resetFallDistance();
  setPortalCooldown(0);
  clearPortalProcess();
  flying = false;
  setSprinting(false);
  setSharedFlag(kFlagFallFlying, false);
  stopSleeping();
  // Matches ServerPlayer/PlayerList respawn (ServerPlayer.java:926-935,
  // PlayerList.java:388-396): LivingEntity::invulnerableTime resets to 0.
  invulnerableTime = 0;
  hurtTime = 0;
  hurtDuration = 0;
  lastHurt = 0.0f;
  attackStrengthTicker = 0;
  lastItemInMainHand_ = getItemBySlot(EquipmentSlot::MainHand);
  setPos(spawnPos);
  oldPosition = spawnPos;
  yaw = newYaw;
  pitch = newPitch;
  setYHeadRot(newYaw);
  yHeadRotO = newYaw;
  yBodyRot = newYaw;
  yBodyRotO = newYaw;
  setDeltaMovement({});
  ++motionRevision;
  setPose(Pose::Standing);
  refreshDimensions();
}

int Player::getXpNeededForNextLevel() const noexcept {
  if (experienceLevel >= 30)
    return 112 + (experienceLevel - 30) * 9;
  if (experienceLevel >= 15)
    return 37 + (experienceLevel - 15) * 5;
  return 7 + experienceLevel * 2;
}

void Player::giveExperienceLevels(int levels) {
  if (levels == 0)
    return;
  const std::int64_t next =
      static_cast<std::int64_t>(experienceLevel) + levels;
  experienceLevel = static_cast<int>(std::clamp<std::int64_t>(
      next, 0, std::numeric_limits<int>::max()));
  if (next < 0) {
    experienceLevel = 0;
    experienceProgress = 0.0f;
    totalExperience = 0;
  }
  if (onExperienceChanged)
    onExperienceChanged();
}

void Player::giveExperiencePoints(int points) {
  const int needed = getXpNeededForNextLevel();
  if (needed > 0)
    experienceProgress += static_cast<float>(points) / static_cast<float>(needed);
  const std::int64_t nextTotal =
      static_cast<std::int64_t>(totalExperience) + points;
  totalExperience = static_cast<int>(std::clamp<std::int64_t>(
      nextTotal, 0, std::numeric_limits<int>::max()));

  while (experienceProgress < 0.0f) {
    const float remaining =
        experienceProgress * static_cast<float>(getXpNeededForNextLevel());
    if (experienceLevel > 0) {
      giveExperienceLevels(-1);
      experienceProgress =
          1.0f + remaining / static_cast<float>(getXpNeededForNextLevel());
    } else {
      giveExperienceLevels(-1);
      experienceProgress = 0.0f;
    }
  }
  while (experienceProgress >= 1.0f) {
    experienceProgress =
        (experienceProgress - 1.0f) * static_cast<float>(getXpNeededForNextLevel());
    giveExperienceLevels(1);
    experienceProgress /= static_cast<float>(getXpNeededForNextLevel());
  }
  if (onExperienceChanged)
    onExperienceChanged();
}

void Player::onEnchantmentPerformed(World &world, int levelCost) {
  (void)world;
  experienceLevel -= levelCost;
  if (experienceLevel < 0) {
    experienceLevel = 0;
    experienceProgress = 0.0f;
    totalExperience = 0;
  }
  enchantmentSeed = random_.nextInt();
  if (onExperienceChanged)
    onExperienceChanged();
}

bool ServerPlayer::canHarmPlayer(const World &world,
                                 const ServerPlayer &attacker) const noexcept {
  (void)attacker;
  return world.rules.pvp;
}

bool ServerPlayer::hurtServer(World &world, const DamageSource &source,
                              float amount) {
  if (!source.bypassesInvulnerability) {
    if (creative || spectator)
      return false;
    if (source.kind == DamageKind::Drown && !world.rules.drowningDamage)
      return false;
    if ((source.isFall || source.kind == DamageKind::Fall ||
         source.kind == DamageKind::EnderPearl) &&
        !world.rules.fallDamage)
      return false;
    if ((source.isFire || source.kind == DamageKind::Fire ||
         source.kind == DamageKind::OnFire || source.kind == DamageKind::Lava) &&
        source.kind != DamageKind::LightningBolt && !world.rules.fireDamage)
      return false;
    if ((source.isFreezing || source.kind == DamageKind::Freeze) &&
        !world.rules.freezeDamage)
      return false;
  }
  // 26.1 ServerPlayer.isInvulnerableTo (ServerPlayer.java:1264)
  if (changingDimension_ && source.kind != DamageKind::EnderPearl)
    return false;
  // 26.1 ServerPlayer.hurtServer (ServerPlayer.java:982-999)
  if (const auto *attacker =
          dynamic_cast<const ServerPlayer *>(source.causingEntity);
      attacker && !canHarmPlayer(world, *attacker)) {
    return false;
  }
  if (const auto *directPlayer =
          dynamic_cast<const ServerPlayer *>(source.directEntity);
      directPlayer && !canHarmPlayer(world, *directPlayer)) {
    return false;
  }
  // Player.hurtServer releases before difficulty scaling and damage cooldown,
  // but after Entity.isInvulnerableToBase and the dead-player check.
  if (!isRemoved() &&
      (!isInvulnerable() || source.bypassesInvulnerability ||
       source.isCreativePlayer ||
       (source.causingEntity && source.causingEntity->isPlayer() &&
        static_cast<const ServerPlayer *>(source.causingEntity)->creative)) &&
      !(source.isFire && fireImmune()) &&
      !(source.isFall && tagBundle().hasTag(typeName(), EntityTypeTag::FallDamageImmune))) {
    noActionTime = 0;
    if (isDeadOrDying())
      return false;
    removeEntitiesOnShoulder(world);
  }
  // 26.1 Player.hurtServer (Player.java:685-703)
  if (source.scalesWithDifficulty()) {
    if (world.difficulty == Difficulty::Peaceful)
      amount = 0.0f;
    else if (world.difficulty == Difficulty::Easy)
      amount = std::min(amount / 2.0f + 1.0f, amount);
    else if (world.difficulty == Difficulty::Hard)
      amount = amount * 3.0f / 2.0f;
  }
  if (amount == 0.0f)
    return false;
  return LivingEntity::hurtServer(world, source, amount);
}

void Player::causeFoodExhaustion(float amount) {
  // Matches Player.causeFoodExhaustion (Player.java:1546-1552).
  if (!creative && !spectator && !isInvulnerable() && amount > 0.0f) {
    foodData.addExhaustion(amount);
  }
}

void Player::actuallyHurt(World &world, const DamageSource &source,
                          float damage) {
  // Matches Player.actuallyHurt (Player.java:746-768): apply damage-source food
  // exhaustion only when health is actually lost after armor/magic/absorption.
  damage = getDamageAfterArmorAbsorb(source, damage);
  damage = getDamageAfterMagicAbsorb(source, damage);
  const float beforeAbsorb = damage;
  damage = std::max(damage - absorptionAmount_, 0.0f);
  setAbsorptionAmount(absorptionAmount_ - (beforeAbsorb - damage));
  if (damage > 0.0f) {
    causeFoodExhaustion(source.foodExhaustion);
    setHealth(health() - damage);
    world.gameEvent(GameEventId::EntityDamage, position,
                    GameEventContext::of(this));
  }
}

void ServerPlayer::checkMovementStatistics(World &world, double dx, double dy,
                                           double dz) {
  // Matches ServerPlayer.checkMovementStatistics (ServerPlayer.java:1412-1459).
  if (isPassenger() || (dx == 0.0 && dy == 0.0 && dz == 0.0))
    return;
  if (isSwimming()) {
    const int distance = static_cast<int>(
        std::lround(static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)) *
                    100.0f));
    if (distance > 0)
      causeFoodExhaustion(0.01f * static_cast<float>(distance) * 0.01f);
  } else if (isEyeInWater()) {
    const int distance = static_cast<int>(
        std::lround(static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)) *
                    100.0f));
    if (distance > 0)
      causeFoodExhaustion(0.01f * static_cast<float>(distance) * 0.01f);
  } else if (isInWater()) {
    const int horizontalDistance = static_cast<int>(
        std::lround(static_cast<float>(std::sqrt(dx * dx + dz * dz)) * 100.0f));
    if (horizontalDistance > 0) {
      causeFoodExhaustion(0.01f * static_cast<float>(horizontalDistance) *
                          0.01f);
    }
  } else if (onClimbable(world)) {
    // Climbing tracks CLIMB_ONE_CM only and adds no food exhaustion.
  } else if (onGround) {
    const int horizontalDistance = static_cast<int>(
        std::lround(static_cast<float>(std::sqrt(dx * dx + dz * dz)) * 100.0f));
    if (horizontalDistance > 0 && isSprinting() && !flying) {
      causeFoodExhaustion(0.1f * static_cast<float>(horizontalDistance) * 0.01f);
    }
  }
}

bool Player::causeFallDamage(World &world, double distance,
                             float damageMultiplier, DamageKind kind) {
  if (creative || spectator || flying ||
      hasEffect(MobEffectId::SlowFalling)) {
    return false;
  }
  return LivingEntity::causeFallDamage(world, distance, damageMultiplier, kind);
}

int Player::getBaseExperienceReward(World &world) const {
  return (!world.rules.keepInventory && !spectator)
             ? std::min(experienceLevel * 7, 100)
             : 0;
}

void ServerPlayer::die(World &world, const DamageSource &source) {
  if (dead_)
    return;
  removeEntitiesOnShoulder(world);
  LivingEntity::die(world, source);
  clearFire();
  clearFreeze();
  stopFallFlying(world);
  setSprinting(false);
  if (isSleeping())
    stopSleeping(world);
  if (onDied)
    onDied(source);
}

void ServerPlayer::tickDeath(World &world) {
  if (deathTime < 20 && ++deathTime == 20)
    triggerOnDeathMobEffects(world);
}

void Player::hurtArmor(const DamageSource &source, float damage) {
  if (damage <= 0.0f || creative || spectator)
    return;
  static constexpr std::array<EquipmentSlot, 4> kArmorSlots{
      EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest,
      EquipmentSlot::Head};
  doHurtEquipment(source, damage, kArmorSlots);
}

void Player::hurtHelmet(const DamageSource &source, float damage) {
  if (damage <= 0.0f || creative || spectator)
    return;
  static constexpr std::array<EquipmentSlot, 1> kHeadSlot{EquipmentSlot::Head};
  doHurtEquipment(source, damage, kHeadSlot);
}

int Player::portalTransitionTime(const World &world) const {
  // 26.1 NetherPortalBlock.getPortalTransitionTime (NetherPortalBlock.java:121-129):
  // player.getAbilities().invulnerable ? PLAYERS_NETHER_PORTAL_CREATIVE_DELAY : PLAYERS_NETHER_PORTAL_DEFAULT_DELAY
  // GameType.updatePlayerAbilities sets invulnerable=true for Creative and Spectator.
  const bool invulnerable = creative || spectator;
  return std::max(0, invulnerable ? world.rules.playersNetherPortalCreativeDelay
                                  : world.rules.playersNetherPortalDefaultDelay);
}

void ServerPlayer::processPortalCooldown() {
  if (!changingDimension_) {
    Entity::processPortalCooldown();
  }
}

void ServerPlayer::touchNearbyEntities(World &world) {
#ifdef TUFF_CARPET
  if (carpet::phases(*this))
    return;
#endif
  if (!isAlive() || isSpectator() || isRemoved())
    return;
  const Aabb pickupBox = [&]() {
    if (isPassenger() && getVehicle() && !getVehicle()->isRemoved()) {
      const Aabb a = boundingBox();
      const Aabb b = getVehicle()->boundingBox();
      return Aabb{std::min(a.minX, b.minX), std::min(a.minY, b.minY),
                  std::min(a.minZ, b.minZ), std::max(a.maxX, b.maxX),
                  std::max(a.maxY, b.maxY), std::max(a.maxZ, b.maxZ)}
          .inflate(1.0, 0.0, 1.0);
    }
    return boundingBox().inflate(1.0, 0.5, 1.0);
  }();
  auto nearby = world.entitiesIn(pickupBox);
  // Player.aiStep touches non-orbs first. Reuse the already visited prefix
  // for orbs so the random choice preserves the world's iteration order.
  int orbCount = 0;
  for (Entity *e : nearby) {
    if (!e || e == this)
      continue;
    if (e->typeName() == "minecraft:experience_orb")
      nearby[orbCount++] = e;
    else if (!e->isRemoved())
      e->playerTouch(world, *this);
  }
  if (orbCount > 0)
    nearby[getRandom().nextInt(orbCount)]->playerTouch(world, *this);
}

void ServerPlayer::jumpFromGround(World &world) {
  // Matches ServerPlayer.jumpFromGround (ServerPlayer.java:1524-1532).
  LivingEntity::jumpFromGround(world);
  causeFoodExhaustion(isSprinting() ? 0.2f : 0.05f);
}

void ServerPlayer::onExplosionHit(World &world, const Entity *directSource) {
  // Matches ServerPlayer.onExplosionHit (ServerPlayer.java:1287-1291).
  LivingEntity::onExplosionHit(world, directSource);
  const bool isWindCharge =
      directSource != nullptr &&
      directSource->typeName() == "minecraft:wind_charge";
  setIgnoreFallDamageFromCurrentImpulse(isWindCharge, position);
}

void Player::travel(World &world, Vec3 input) {
  // Matches Player.travel (Player.java:1366-1387): ability flight skips fluid
  // travel via isAffectedByFluids() and preserves vertical velocity * 0.6.
  if (isPassenger()) {
    LivingEntity::travel(world, input);
    return;
  }
  if (isSwimming()) {
    const double lookAngleY = getLookAngle().y;
    const double multiplier = lookAngleY < -0.2 ? 0.085 : 0.06;
    const Pos abovePos{
        static_cast<int>(std::floor(position.x)),
        static_cast<int>(std::floor(position.y + 1.0 - 0.1)),
        static_cast<int>(std::floor(position.z))};
    if (lookAngleY <= 0.0 || jumping ||
        !blockStateHasFluid(world.getBlock(abovePos).id())) {
      deltaMovement.y += (lookAngleY - deltaMovement.y) * multiplier;
    }
  }
  if (flying) {
    const double originalMovementY = deltaMovement.y;
    LivingEntity::travel(world, input);
    deltaMovement.y = originalMovementY * 0.6;
  } else {
    LivingEntity::travel(world, input);
  }
}

void ServerPlayer::applyClientMovement(World &world, Vec3 pos, float newYaw,
                                       float newPitch, bool onGroundNow,
                                       std::optional<Vec3> resolvedMovement) {
  const Vec3 prev = position;
  const double dy = pos.y - prev.y;
  const bool wasOnGround = onGround;
  oldPosition = prev;
  yaw = newYaw;
  pitch = newPitch;
#ifndef TUFF_CARPET
  setYHeadRot(newYaw);
#endif
  onGround = onGroundNow;
  if (isPassenger()) {
    return;
  }
  // Matches ServerGamePacketListenerImpl.handleMovePlayer (1113-1116) +
  // ServerPlayer.jumpFromGround (1524-1532): accepted jump transition charges
  // jump exhaustion without injecting synthetic server deltaMovement.
  if (wasOnGround && !onGroundNow && dy > 0.0 && !flying && !spectator) {
    causeFoodExhaustion(isSprinting() ? 0.2f : 0.05f);
  }
  setPos(pos);
  world.synchronizeEntityAfterMove(*this, prev);
  const Vec3 clientDelta = pos - prev;
  lastClientMovement_ = clientDelta;
  clientMovedThisTick_ = true;
  // Matches Entity.move fast-fall probe (Entity.java:756-764): moving >= 1
  // block while falling resets fallDistance if the swept ray hits water or a
  // fall-damage-resetting block (cobweb, climbable, powder snow, etc.).
  const Vec3 fallProbeMovement = resolvedMovement.value_or(clientDelta);
  const double moveLenSq = fallProbeMovement.lengthSqr();
  if (fallDistance != 0.0 && moveLenSq >= 1.0) {
    const double moveLen = std::sqrt(moveLenSq);
    const double checkDist = std::min(moveLen, 8.0);
    const Vec3 checkTo = prev + fallProbeMovement * (checkDist / moveLen);
    if (world.clipFallDamageResetting(prev, checkTo, this).hit) {
      resetFallDistance();
    }
  }
  // Matches ServerGamePacketListenerImpl.java:1155-1172 +
  // Entity.doCheckFallDamage (Entity.java:1468-1495, 3605-3612) +
  // LivingEntity.checkFallDamage (LivingEntity.java:363-394).
  setOnGroundWithMovement(world, onGroundNow, clientDelta);
  if (isFallFlying() && !canPlayerGlide(*this)) {
    stopFallFlying(world);
  }
  if (flying || spectator || onClimbable(world) ||
      hasEffect(MobEffectId::SlowFalling) ||
      hasEffect(MobEffectId::Levitation)) {
    if (!isInWater()) {
      updateFluidInteraction(world);
    }
    resetFallDistance();
    if (onGroundNow)
      lastClimbablePos_.reset();
  } else {
    if (!touchingUnloadedChunk(world, boundingBox())) {
      checkFallDamage(world, dy, onGroundNow);
    }
    if (dy > 0.0)
      resetFallDistance();
  }
  if ((onGroundNow || isInWater() || isInLava() || onClimbable(world) ||
       isSpectator() || isFallFlying() || isAutoSpinAttack()) &&
      currentImpulseContextResetGraceTime_ <= 0) {
    ignoreFallDamageFromCurrentImpulse_ = false;
  }
  checkMovementStatistics(world, clientDelta.x, clientDelta.y, clientDelta.z);
  updatePlayerPose(world);
  if (!isRemoved()) {
    const MovementEmission emission = getMovementEmission();
    if (emission.emitsAnything()) {
      const Pos effectPos = getOnPosLegacy(world);
      const BlockState effectState = world.getBlock(effectPos);
      applyMovementEmissionAndPlaySound(world, emission, clientDelta, effectPos,
                                        effectState);
    }
  }
  applyEffectsFromBlocks(world, prev, pos);
  updateLocationEnchantments(world);
  touchNearbyEntities(world);
}

Vec3 ServerPlayer::resolveMoveCollision(World &world, Vec3 delta) {
  return collide(world, delta);
}

void ServerPlayer::applyGameMode(int mode) {
  creative = mode == 1;
  adventure = mode == 2;
  setSpectator(mode == 3);
  noPhysics = spectator;
  mayBuild = mode == 0 || creative;
  if (!creative)
    flying = spectator;
  syncCreativeBlockRangeAttribute(attributes_, creative);
#ifdef TUFF_CARPET
  carpet::syncPhysics(*this);
#endif
}

void ServerPlayer::tick(World &world) {
  // ServerPlayer.java:586. Both network players and Carpet enter here once.
  if (gameModeController_)
    gameModeController(world).tick();
  // Establish vanilla physics before Carpet applies creativeNoClip.
  noPhysics = isSpectator();
#ifdef TUFF_CARPET
  carpet::syncPhysics(*this);
#endif
  syncCreativeBlockRangeAttribute(attributes_, creative);
  if (invulnerableTime > 0)
    --invulnerableTime;
  Player::tick(world);
}

void Player::tickCooldowns() {
  cooldowns.tick();
}

void ServerPlayer::tickCooldowns() {
  // Keep tracker advancement after cooldown callbacks and before baseTick.
  Player::tickCooldowns();
  wardenSpawnTracker.tick();
}

void Player::tick(World &world) {
  if (takeXpDelay > 0)
    --takeXpDelay;
  if (isSpectator() || isPassenger())
    onGround = false;
  if (isAlive())
    tickSleep(world);
  // LivingEntity invokes the player-specific aiStep exactly once. In
  // particular a connected player must not run the mob travel path too.
  LivingEntity::tick(world);
  const auto x = std::clamp(position.x, -29999999.0, 29999999.0);
  const auto z = std::clamp(position.z, -29999999.0, 29999999.0);
  if (x != position.x || z != position.z)
    setPos({x, position.y, z});
  // Matches Player.tick (Player.java:258-275): increment attackStrengthTicker
  // and compare/reset lastItemInMainHand_ AFTER baseTick/updatingUsingItem so
  // item-use completion replacing or emptying main hand resets on the same tick.
  ++attackStrengthTicker;
  const ItemStack &mainHandItem = getItemBySlot(EquipmentSlot::MainHand);
  if (lastItemInMainHand_ != mainHandItem) {
    if (!lastItemInMainHand_.isSameItem(mainHandItem)) {
      resetAttackStrengthTicker();
    }
    lastItemInMainHand_ = mainHandItem;
  }
  if (!isEyeInWater()) {
    for (const auto &[slot, name] : entity_nbt::kEquipmentSlotNames) {
      const auto &stack = getItemBySlot(slot);
      if (stack.id() == "minecraft:turtle_helmet" && equippedInSlot(stack, slot)) {
        addEffect({MobEffectId::WaterBreathing, 200, 0, false, false, true});
        break;
      }
    }
  }
  tickCooldowns();
  if (isAlive())
    updatePlayerPose(world);
}

void Player::aiStep(World &world) {
  if (!isAlive())
    return;
  if (isSprinting() &&
      ((!creative && !spectator && !foodData.hasEnoughFood()) || isSleeping())) {
    setSprinting(false);
  }
  tickGliding(world);
  tickRegeneration(world);
  tickMovement(world);
  finishPlayerTick(world);
}

void Player::tickGliding(World &world) {
  if (isFallFlying()) {
    if (!canPlayerGlide(*this)) {
      stopFallFlying(world);
    } else {
      ++fallFlyTicks;
      if (fallFlyTicks % 20 == 0) {
        // LivingEntity.updateFallFlying samples even a single eligible slot.
        std::array<EquipmentSlot, static_cast<size_t>(EquipmentSlot::Count)> slots{};
        int count = 0;
        for (const auto &[slot, name] : entity_nbt::kEquipmentSlotNames)
          if (canGlideUsing(getItemBySlot(slot), slot))
            slots[count++] = slot;
        const auto slot = slots[getRandom().nextInt(count)];
        ItemStack stack = getItemBySlot(slot);
        if (!creative && !spectator && stack.isDamageableItem()) {
          if (stack.hurtAndBreak(1, false, &world.random))
            broadcastBreakEvent(world, slot);
          setItemSlot(slot, std::move(stack));
        }
      }
      if (fallFlyTicks % 10 == 0)
        world.gameEvent(GameEventId::ElytraGlide, position,
                        GameEventContext::of(this));
    }
  } else {
    fallFlyTicks = 0;
  }
}

void ServerPlayer::tickRegeneration(World &world) {
  if (world.difficulty == Difficulty::Peaceful &&
      world.rules.naturalHealthRegeneration) {
    if (tickCount % 20 == 0) {
      if (health() < maxHealth())
        heal(1.0f);
      if (foodData.saturationLevel < 20.0f)
        foodData.saturationLevel =
            std::min(20.0f, foodData.saturationLevel + 1.0f);
    }
    if (tickCount % 10 == 0 && foodData.needsFood()) {
      foodData.foodLevel = std::min(20, foodData.foodLevel + 1);
    }
  }
  if (!creative && !spectator) {
    foodData.tick(world, *this, world.rules.naturalHealthRegeneration,
                  world.difficulty == Difficulty::Peaceful,
                  world.difficulty == Difficulty::Hard);
  }
}

void Player::tickSleep(World &world) {
  // Preserve TUFF’s wake-before-count ordering for invalid beds. See
  // LivingEntity.java:2725-2727 and Player.java:241-249.
  if (isSleeping() && (!checkBedExists(world) || !dimensionAllowsSleeping(world))) {
    stopSleeping(world);
  }

  if (!isSleeping())
    ++timeSinceRest;

  if (isSleeping()) {
    ++sleepCounter;
    if (sleepCounter > kSleepDurationTicks)
      sleepCounter = kSleepDurationTicks;
    if (world.observers().nightSkippedObserver && allPlayersSleptThroughNight(world)) {
      world.observers().nightSkippedObserver();
      std::vector<Player *> sleepers;
      world.playerGrid().forEachPlayer([&](Entity &e) {
        if (auto *p = dynamic_cast<Player *>(&e)) {
          if (p->isSleeping())
            sleepers.push_back(p);
        }
      });
      for (Player *p : sleepers)
        p->stopSleeping(world);
    }
  }
}

void Player::tickMovement(World &world) {
  // ServerPlayer driven externally by client packets skips passive wander
  // unless non-zero impulse/velocity is active (e.g. knockback/riding).
  const Aabb beforeTravelBox = boundingBox();
  if (hurtMarked || !isPassenger()) {
    if (deltaMovement.lengthSqr() > 1.0e-7 || !isClientAuthoritative()) {
      travel(world, {static_cast<double>(xxa), static_cast<double>(yya),
                     static_cast<double>(zza)});
    }
    applyEffectsFromBlocks(world);
  }
  if (autoSpinAttackTicks_ > 0) {
    --autoSpinAttackTicks_;
    checkAutoSpinAttack(world, beforeTravelBox, boundingBox());
  }
  if (!isInPowderSnow || !canFreeze())
    setTicksFrozen(std::max(0, ticksFrozen() - 2));
  removeFrost();
  tryAddFrost(world);
  if (tickCount % 40 == 0 && isFullyFrozen() && canFreeze())
    hurtServer(world, DamageSource::fromKind(DamageKind::Freeze), 1.0f);
}

void Player::finishPlayerTick(World &world) {
  if (!isSpectator() && world.runsNormally())
    pushEntities(world);
  touchNearbyEntities(world);
  handleShoulderEntities(world);
}

void ServerPlayer::finishPlayerTick(World &world) {
#ifdef TUFF_CARPET
  // Player.aiStep catches up to the body after any same-tick rotation packets.
  if (clientMovedThisTick_)
    setYHeadRot(yaw);
#endif
  Player::finishPlayerTick(world);
  if (!clientMovedThisTick_)
    lastClientMovement_ = {};
  clientMovedThisTick_ = false;
}

bool allPlayersSleptThroughNight(const World &world) {
  const int percentage = std::max(0, world.rules.playersSleepingPercentage);
  int activePlayers = 0;
  int sleepingPlayers = 0;
  int deepSleepers = 0;
  world.playerGrid().forEachNonSpectatorPlayer([&](Entity &e) -> bool {
    const auto *p = dynamic_cast<const ServerPlayer *>(&e);
    if (!p)
      return true;
    ++activePlayers;
    if (p->isSleeping()) {
      ++sleepingPlayers;
      if (p->sleepCounter >= ServerPlayer::kSleepDurationTicks)
        ++deepSleepers;
    }
    return true;
  });
  if (activePlayers == 0)
    return false;
  const int needed = std::max(
      1, static_cast<int>(std::ceil(static_cast<double>(activePlayers) *
                                    static_cast<double>(percentage) / 100.0)));
  return sleepingPlayers >= needed && deepSleepers >= needed;
}

void WardenSpawnTracker::tick() noexcept {
  if (ticksSinceLastWarning >= kDecreaseWarningLevelInterval) {
    setWarningLevel(warningLevel - 1);
    ticksSinceLastWarning = 0;
  } else {
    ++ticksSinceLastWarning;
  }

  if (cooldownTicks > 0)
    --cooldownTicks;
}

void WardenSpawnTracker::setWarningLevel(int level) noexcept {
  warningLevel = std::clamp(level, 0, kMaxWarningLevel);
}

void WardenSpawnTracker::increaseWarningLevel() noexcept {
  if (!onCooldown()) {
    ticksSinceLastWarning = 0;
    cooldownTicks = kWarningLevelIncreaseCooldown;
    setWarningLevel(warningLevel + 1);
  }
}

void WardenSpawnTracker::copyFrom(const WardenSpawnTracker &other) noexcept {
  warningLevel = other.warningLevel;
  cooldownTicks = other.cooldownTicks;
  ticksSinceLastWarning = other.ticksSinceLastWarning;
}

std::optional<int> WardenSpawnTracker::tryWarn(World &world, Pos pos,
                                               ServerPlayer &triggerPlayer) {
  const Vec3 origin{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  const Aabb areaToCheck = Aabb::ofSize(origin, 48.0, 48.0, 48.0);
  // Matches WardenSpawnTracker.hasNearbyWarden (WardenSpawnTracker.java:95-98)
  // via Level.getEntitiesOfClass(Warden.class, areaToCheck) which uses
  // EntitySelector.NO_SPECTATORS and includes dying (non-removed) Wardens.
  for (Entity *entity : world.entitiesIn(areaToCheck)) {
    if (entity && !entity->isRemoved() &&
        entity->typeName() == "minecraft:warden") {
      return std::nullopt;
    }
  }
  constexpr double kRadiusSq = kPlayerSearchRadius * kPlayerSearchRadius;

  std::vector<ServerPlayer *> players;
  world.playerGrid().forEachNonSpectatorPlayer([&](Entity &e) {
    auto *p = dynamic_cast<ServerPlayer *>(&e);
    if (!p || !p->isAlive())
      return true;
    if ((p->position - origin).lengthSqr() < kRadiusSq)
      players.push_back(p);
    return true;
  });

  if (std::find(players.begin(), players.end(), &triggerPlayer) == players.end())
    players.push_back(&triggerPlayer);

  for (ServerPlayer *p : players) {
    if (p->wardenSpawnTracker.onCooldown())
      return std::nullopt;
  }

  ServerPlayer *highest = players.front();
  for (ServerPlayer *p : players) {
    if (p->wardenSpawnTracker.warningLevel >
        highest->wardenSpawnTracker.warningLevel) {
      highest = p;
    }
  }

  highest->wardenSpawnTracker.increaseWarningLevel();
  const WardenSpawnTracker synced = highest->wardenSpawnTracker;
  for (ServerPlayer *p : players)
    p->wardenSpawnTracker.copyFrom(synced);

  return synced.warningLevel;
}

namespace {
constexpr const char *shoulderKeys[] = {"ShoulderEntityLeft", "ShoulderEntityRight"};

bool isShoulderParrot(const nbt::Tag &tag) {
  const auto id = nbt_util::getString(tag, "id").value_or("");
  return id == "minecraft:parrot" || id == "parrot";
}

// Parrot.MOB_SOUND_MAP includes cave_spider (same sound as spider) and
// happy_ghast (intentionally empty). Both participate in random selection.
constexpr std::string_view mimicTypes[] = {
    "blaze", "bogged", "breeze", "camel_husk", "cave_spider", "creaking",
    "creeper", "drowned", "elder_guardian", "ender_dragon", "endermite",
    "evoker", "ghast", "happy_ghast", "guardian", "hoglin", "husk",
    "illusioner", "magma_cube", "parched", "phantom", "piglin", "piglin_brute",
    "pillager", "ravager", "shulker", "silverfish", "skeleton", "slime",
    "spider", "stray", "vex", "vindicator", "warden", "witch", "wither",
    "wither_skeleton", "zoglin", "zombie", "zombie_horse", "zombie_nautilus",
    "zombie_villager"};

std::string mimicSound(std::string_view type) {
  if (type == "happy_ghast")
    return "minecraft:intentionally_empty";
  return "minecraft:entity.parrot.imitate." +
         std::string(type == "cave_spider" ? "spider" : type);
}

float parrotPitch(Random &random) {
  const float first = random.nextFloat();
  return (first - random.nextFloat()) * 0.2f + 1.0f;
}

void playShoulderSound(World &world, ServerPlayer &player, const nbt::Tag &tag) {
  auto &random = player.getRandom();
  if (tag.asCompound().empty() || nbt_util::getBool(tag, "Silent").value_or(false) ||
      random.nextInt(200) != 0 || !isShoulderParrot(tag))
    return;
  // Imitation uses level RNG. Do not filter silent mobs until after selection.
  if (player.isAlive() && !player.isSilent() && world.random.nextInt(2) == 0) {
    std::vector<Mob *> nearby;
    for (Entity *e : world.entitiesIn(player.boundingBox().inflate(20.0))) {
      auto *mob = dynamic_cast<Mob *>(e);
      if (!mob || !mob->typeName().starts_with("minecraft:"))
        continue;
      const auto type = std::string_view(mob->typeName()).substr(10);
      if (std::ranges::find(mimicTypes, type) != std::end(mimicTypes))
        nearby.push_back(mob);
    }
    if (!nearby.empty()) {
      auto *mob = nearby[world.random.nextInt(static_cast<int>(nearby.size()))];
      if (!mob->isSilent()) {
        world.playSound(mimicSound(std::string_view(mob->typeName()).substr(10)),
                        SoundSource::Players, player.position, 0.7f,
                        parrotPitch(world.random));
        return;
      }
    }
  }
  std::string sound = "minecraft:entity.parrot.ambient";
  if (world.difficulty != Difficulty::Peaceful && random.nextInt(1000) == 0)
    sound = mimicSound(mimicTypes[random.nextInt(static_cast<int>(std::size(mimicTypes)))]);
  world.playSound(sound, SoundSource::Players, player.position, 1.0f,
                  parrotPitch(random));
}
} // namespace

void ServerPlayer::setShoulderEntity(int slot, nbt::Tag tag) {
  std::optional<std::uint32_t> variant;
  if (isShoulderParrot(tag)) {
    if (auto id = nbt_util::getInt(tag, "Variant"))
      variant = static_cast<std::uint32_t>(std::clamp<std::int64_t>(*id, 0, 4));
  }
  shoulders_[slot] = std::move(tag);
  entityData_.set(slot == 0 ? kDataShoulderParrotLeftId : kDataShoulderParrotRightId,
                  variant);
}

bool ServerPlayer::setEntityOnShoulder(World &world, nbt::Tag tag) {
  if (isPassenger() || !onGround || isInWater() || isInPowderSnow ||
      !tag.isCompound())
    return false;
  for (int slot = 0; slot < 2; ++slot) {
    if (shoulders_[slot].asCompound().empty()) {
      setShoulderEntity(slot, std::move(tag));
      timeEntitySatOnShoulder_ = world.gameTime();
      return true;
    }
  }
  return false;
}

void ServerPlayer::startAutoSpinAttack(int ticks, float dmg, ItemStack weapon) {
  // Player.startAutoSpinAttack releases the shoulders before setting bit 4.
  autoSpinAttackTicks_ = ticks;
  autoSpinAttackDmg_ = dmg;
  autoSpinAttackItemStack_ = std::move(weapon);
  if (isRegisteredInWorld() && lastWorldPtr())
    removeEntitiesOnShoulder(*lastWorldPtr());
  setLivingFlag(kLivingFlagAutoSpinAttack, true);
}

void ServerPlayer::handleShoulderEntities(World &world) {
  if (shoulders_[0].asCompound().empty() && shoulders_[1].asCompound().empty())
    return;
  for (const auto &tag : shoulders_)
    playShoulderSound(world, *this, tag);
  if (fallDistance > 0.5 || isInWater() || flying || isSleeping() || isInPowderSnow)
    removeEntitiesOnShoulder(world);
}

void ServerPlayer::removeEntitiesOnShoulder(World &world) {
  // Both shoulders share the timestamp of the most recent successful landing.
  if (timeEntitySatOnShoulder_ + 20 >= world.gameTime())
    return;
  for (int slot = 0; slot < 2; ++slot) {
    if (shoulders_[slot].asCompound().empty())
      continue;
    auto &tag = shoulders_[slot];
    // Entity.load defaults Pos to Vec3.ZERO. The chunk codec requires Pos,
    // while shoulder data can also originate from a partial entity tag.
    if (!tag.contains("Pos"))
      tag.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(0),
                                            nbt::Tag::makeDouble(0),
                                            nbt::Tag::makeDouble(0)}));
    if (nbt_util::getString(tag, "id") == "parrot")
      tag.put("id", nbt::Tag::makeString("minecraft:parrot"));
    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    if (decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity) {
      if (auto *pet = dynamic_cast<TamableAnimal *>(decoded.entity.get()))
        pet->setOwner(this);
      decoded.entity->setPos(position.x, position.y + 0.7f, position.z);
      world.addEntity(std::move(decoded.entity));
    }
    setShoulderEntity(slot, nbt::Tag::makeCompound());
  }
}

void Player::addAdditionalSaveData(nbt::Tag &compound) const {
  LivingEntity::addAdditionalSaveData(compound);
  {
    std::vector<nbt::Tag> ecList;
    for (int i = 0; i < static_cast<int>(enderChest.size()); ++i) {
      const ItemStack &st = enderChest[static_cast<std::size_t>(i)];
      if (st.empty())
        continue;
      nbt::Tag entry = encodeItemStackNbt(st, true);
      if (!entry.isCompound())
        entry = nbt::Tag::makeCompound();
      entry.put("Slot", nbt::Tag::makeByte(static_cast<std::int8_t>(i)));
      ecList.push_back(std::move(entry));
    }
    nbt_util::putTag(
        compound, "EnderItems",
        nbt::Tag::makeList(ecList.empty() ? 0 : 10, std::move(ecList)));
  }
}

void ServerPlayer::addAdditionalSaveData(nbt::Tag &compound) const {
  Player::addAdditionalSaveData(compound);
  for (int slot = 0; slot < 2; ++slot) {
    // PlayerDataStorage can start from the previous login document.
    if (shoulders_[slot].asCompound().empty())
      compound.erase(shoulderKeys[slot]);
    else
      compound.put(shoulderKeys[slot], shoulders_[slot]);
  }
  nbt_util::putTag(compound, "seenCredits",
                   nbt::Tag::makeByte(seenCredits ? 1 : 0));
  nbt_util::putTag(compound, "TimeSinceRest",
                   nbt::Tag::makeLong(timeSinceRest));
  nbt_util::putTag(compound, "warden_spawn_tracker",
                   codec::encodeNbt(wardenSpawnTracker));
  if (raidOmenPosition_.has_value()) {
    nbt_util::putTag(compound, "raid_omen_position",
                     nbt::Tag::makeIntArray({raidOmenPosition_->x,
                                             raidOmenPosition_->y,
                                             raidOmenPosition_->z}));
  }
}

void Player::readAdditionalSaveData(const nbt::Tag &compound) {
  LivingEntity::readAdditionalSaveData(compound);
  enderChest.fill({});
  if (const nbt::Tag *ecTag = nbt_util::getField(compound, "EnderItems");
      ecTag && ecTag->isList()) {
    for (const nbt::Tag &entry : ecTag->asList()) {
      if (!entry.isCompound())
        continue;
      const nbt::Tag *slotTag = entry.get("Slot");
      if (!slotTag || !slotTag->isInteger())
        continue;
      const int slot =
          slotTag->isByte()
              ? static_cast<int>(static_cast<std::uint8_t>(slotTag->asNumber()))
              : static_cast<int>(slotTag->asNumber());
      if (slot < 0 || slot >= static_cast<int>(enderChest.size()))
        continue;
      if (auto decoded = decodeItemStackNbt(entry); decoded && !decoded->empty())
        enderChest[static_cast<std::size_t>(slot)] = std::move(*decoded);
    }
  }
}

void ServerPlayer::readAdditionalSaveData(const nbt::Tag &compound) {
  Player::readAdditionalSaveData(compound);
  for (int slot = 0; slot < 2; ++slot) {
    const auto *tag = compound.get(shoulderKeys[slot]);
    setShoulderEntity(slot, tag && tag->isCompound() ? *tag : nbt::Tag::makeCompound());
  }
  seenCredits = nbt_util::getBool(compound, "seenCredits").value_or(false);
  if (const nbt::Tag *tsrTag = nbt_util::getField(compound, "TimeSinceRest");
      tsrTag && tsrTag->isInteger()) {
    timeSinceRest = tsrTag->asNumber();
  } else {
    timeSinceRest = 0;
  }
  if (const nbt::Tag *trackerTag =
          nbt_util::getField(compound, "warden_spawn_tracker")) {
    if (auto decoded = codec::decodeNbt<WardenSpawnTracker>(*trackerTag);
        decoded.hasValue()) {
      wardenSpawnTracker = decoded.value();
    }
  } else {
    wardenSpawnTracker.reset();
  }
  if (const nbt::Tag *ropTag =
          nbt_util::getField(compound, "raid_omen_position");
      ropTag && ropTag->isIntArray() && ropTag->asInts().size() == 3) {
    const auto &ints = ropTag->asInts();
    raidOmenPosition_ = Pos{ints[0], ints[1], ints[2]};
  } else {
    raidOmenPosition_.reset();
  }
}

namespace codec {

nbt::Tag NbtCodec<WardenSpawnTracker>::encode(const WardenSpawnTracker &value) {
  nbt::Tag root = nbt_util::compoundTag();
  nbt_util::putTag(root, "ticks_since_last_warning",
                   nbt_util::int32Tag(std::max(0, value.ticksSinceLastWarning)));
  nbt_util::putTag(root, "warning_level",
                   nbt_util::int32Tag(std::clamp(
                       value.warningLevel, 0, WardenSpawnTracker::kMaxWarningLevel)));
  nbt_util::putTag(root, "cooldown_ticks",
                   nbt_util::int32Tag(std::max(0, value.cooldownTicks)));
  return root;
}

CodecResult<WardenSpawnTracker>
NbtCodec<WardenSpawnTracker>::decode(const nbt::Tag &tag) {
  if (!tag.isCompound()) {
    return CodecResult<WardenSpawnTracker>::fail(
        CodecErrorCode::InvalidType, "WardenSpawnTracker must be compound");
  }
  auto readNonNeg = [&](std::string_view key) -> CodecResult<int> {
    const nbt::Tag *f = nbt_util::getField(tag, key);
    if (!f)
      return CodecResult<int>::ok(0);
    if (!f->isInteger() || f->asNumber() < 0) {
      return CodecResult<int>::fail(CodecErrorCode::InvalidValue,
                                    std::string(key) + " must be non-negative int");
    }
    return CodecResult<int>::ok(static_cast<int>(f->asNumber()));
  };
  auto since = readNonNeg("ticks_since_last_warning");
  if (!since)
    return CodecResult<WardenSpawnTracker>::fail(since.code(),
                                                 since.error().message);
  auto level = readNonNeg("warning_level");
  if (!level)
    return CodecResult<WardenSpawnTracker>::fail(level.code(),
                                                 level.error().message);
  auto cooldown = readNonNeg("cooldown_ticks");
  if (!cooldown)
    return CodecResult<WardenSpawnTracker>::fail(cooldown.code(),
                                                 cooldown.error().message);

  WardenSpawnTracker tracker;
  tracker.ticksSinceLastWarning = since.value();
  tracker.warningLevel = level.value();
  tracker.cooldownTicks = cooldown.value();
  return CodecResult<WardenSpawnTracker>::ok(tracker);
}

} // namespace codec

} // namespace tuff
