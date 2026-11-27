#include "redstone/world/entity/entity.hpp"
#include "redstone/world/item/enchantment.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/block/redstone.hpp"

#include <algorithm>
#include <cmath>

namespace redstone {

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
      if (player.health() > 10.0f || hardDifficulty ||
          (player.health() > 1.0f && !peaceful)) {
        DamageSource src;
        src.kind = DamageKind::Starve;
        src.bypassesArmor = true;
        player.hurtServer(world, src, 1.0f);
      }
      tickTimer = 0;
    }
  } else {
    tickTimer = 0;
  }
}

void ItemCooldowns::tick() {
  ++tickCount_;
  for (auto it = endTicks_.begin(); it != endTicks_.end();) {
    if (it->second <= tickCount_)
      it = endTicks_.erase(it);
    else
      ++it;
  }
}

bool ItemCooldowns::isOnCooldown(std::string_view itemId) const {
  return remainingTicks(itemId) > 0;
}

int ItemCooldowns::remainingTicks(std::string_view itemId) const {
  const auto it = endTicks_.find(itemId);
  if (it == endTicks_.end() || it->second <= tickCount_)
    return 0;
  return it->second - tickCount_;
}

void ItemCooldowns::addCooldown(std::string itemId, int ticks) {
  if (itemId.empty() || ticks <= 0)
    return;
  endTicks_[std::move(itemId)] = tickCount_ + ticks;
}

void ItemCooldowns::removeCooldown(std::string_view itemId) {
  const auto it = endTicks_.find(itemId);
  if (it != endTicks_.end())
    endTicks_.erase(it);
}

ServerPlayer::ServerPlayer(World &world, Vec3 pos, std::string name)
    : LivingEntity("minecraft:player"), username(std::move(name)),
      enchantmentSeed(random_.nextInt()) {
  (void)world;
  isPlayer_ = true;
  entityData_.define(kDataPlayerMainHandId, EntityDataSerializer::HumanoidArm,
                     1);
  entityData_.define(kDataPlayerModeCustomisationId, EntityDataSerializer::Byte,
                     std::int8_t{0});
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
  setSpeed(0.1f);
  refreshDimensions();
  setPos(pos);
}

EntityDimensions ServerPlayer::getDimensions(Pose p) const {
  switch (p) {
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

void ServerPlayer::syncDataFields() {
  LivingEntity::syncDataFields();
  entityData_.set(kDataPlayerAbsorptionId, absorptionAmount_);
}

void ServerPlayer::stopSleeping() {
  sleepCounter = 0;
  LivingEntity::stopSleeping();
  if (isShiftKeyDown()) {
    setPose(Pose::Crouching);
    refreshDimensions();
  }
}

bool ServerPlayer::sleepInBedAt(World &world, Pos bedPos) {
  if (!isAlive() || isSpectator())
    return false;
  const BlockState state = world.getBlock(bedPos);
  if (!isBedBlock(state))
    return false;
  lastWorld_ = &world;
  setSleepingPos(bedPos);
  // 对应 ServerPlayer.startSleeping：resetStat(TIME_SINCE_REST)。
  timeSinceRest = 0;
  setPose(Pose::Sleeping);
  refreshDimensions();
  setPos({bedPos.x + 0.5, bedPos.y + 0.6875, bedPos.z + 0.5});
  deltaMovement = {};
  sleepCounter = 0;
  return true;
}

void ServerPlayer::setItemSlot(EquipmentSlot slot, ItemStack stack) {
  LivingEntity::setItemSlot(slot, std::move(stack));
  if (onEquipmentChanged)
    onEquipmentChanged(slot, equipment_[static_cast<std::size_t>(slot)]);
}

int ServerPlayer::getXpNeededForNextLevel() const noexcept {
  if (experienceLevel >= 30)
    return 112 + (experienceLevel - 30) * 9;
  if (experienceLevel >= 15)
    return 37 + (experienceLevel - 15) * 5;
  return 7 + experienceLevel * 2;
}

void ServerPlayer::giveExperienceLevels(int levels) {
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

void ServerPlayer::giveExperiencePoints(int points) {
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

void ServerPlayer::onEnchantmentPerformed(World &world, int levelCost) {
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

bool ServerPlayer::hurtServer(World &world, const DamageSource &source,
                              float amount) {
  if (creative && !source.bypassesInvulnerability)
    return false;
  if (spectator && !source.bypassesInvulnerability)
    return false;
  // 26.1 ServerPlayer.isInvulnerableTo (ServerPlayer.java:1264)
  if (changingDimension_ && source.kind != DamageKind::EnderPearl)
    return false;
  return LivingEntity::hurtServer(world, source, amount);
}

void ServerPlayer::hurtArmor(const DamageSource &source, float damage) {
  (void)source;
  if (damage <= 0.0f || creative || spectator)
    return;
  const int durabilityDmg = std::max(1, static_cast<int>(damage / 4.0f));
  Random *rng = lastWorld_ ? &lastWorld_->random : nullptr;
  for (EquipmentSlot slot : {EquipmentSlot::Feet, EquipmentSlot::Legs,
                             EquipmentSlot::Chest, EquipmentSlot::Head}) {
    ItemStack piece = getItemBySlot(slot);
    if (piece.empty() || !piece.isDamageableItem())
      continue;
    const Item *def = piece.item();
    if (!def || !def->metadata().equipDamageOnHurt)
      continue;
    piece.hurtAndBreak(durabilityDmg, false, rng);
    setItemSlot(slot, std::move(piece));
  }
}

int ServerPlayer::portalTransitionTime(const World &world) const {
  // 26.1 NetherPortalBlock.getPortalTransitionTime (NetherPortalBlock.java:121-129):
  // player.getAbilities().invulnerable ? PLAYERS_NETHER_PORTAL_CREATIVE_DELAY : PLAYERS_NETHER_PORTAL_DEFAULT_DELAY
  // GameType.updatePlayerAbilities sets invulnerable=true for Creative and Spectator.
  const bool invulnerable = creative || spectator;
  return std::max(0, invulnerable ? world.playersNetherPortalCreativeDelay
                                  : world.playersNetherPortalDefaultDelay);
}

void ServerPlayer::processPortalCooldown() {
  if (!changingDimension_) {
    Entity::processPortalCooldown();
  }
}

void ServerPlayer::touchNearbyEntities(World &world) {
  if (!isAlive() || isSpectator() || isRemoved())
    return;
  const Aabb pickupBox = [&]() {
    if (isPassenger() && getVehicle()) {
      const Aabb a = boundingBox();
      const Aabb b = getVehicle()->boundingBox();
      return Aabb{std::min(a.minX, b.minX), std::min(a.minY, b.minY),
                  std::min(a.minZ, b.minZ), std::max(a.maxX, b.maxX),
                  std::max(a.maxY, b.maxY), std::max(a.maxZ, b.maxZ)};
    }
    return boundingBox().inflate(1.0, 0.5, 1.0);
  }();
  const auto nearby = world.entitiesIn(pickupBox);
  for (Entity *e : nearby) {
    if (!e || e->isRemoved())
      continue;
    e->playerTouch(world, *this);
  }
}

void ServerPlayer::applyClientMovement(World &world, Vec3 pos, float newYaw,
                                       float newPitch, bool onGroundNow) {
  const Vec3 prev = position;
  oldPosition = prev;
  yaw = newYaw;
  pitch = newPitch;
  onGround = onGroundNow;
  if (isPassenger()) {
    return;
  }
  setPos(pos);
  world.synchronizeEntityAfterMove(*this, prev);
  if (isShiftKeyDown() && !isSleeping()) {
    setPose(Pose::Crouching);
    refreshDimensions();
  } else if (!isSleeping()) {
    setPose(Pose::Standing);
    refreshDimensions();
  }
  applyEffectsFromBlocks(world, prev, pos);
  updateLocationEnchantments(world);
  touchNearbyEntities(world);
}

void ServerPlayer::tick(World &world) {
  if (invulnerableTime > 0)
    --invulnerableTime;
  if (takeXpDelay > 0)
    --takeXpDelay;
  cooldowns.tick();

  baseTick(world);
  if (!creative && !spectator && isAlive())
    foodData.tick(world, *this);

  if (!isSleeping())
    ++timeSinceRest;

  if (isSleeping()) {
    ++sleepCounter;
    if (sleepCounter > kSleepDurationTicks)
      sleepCounter = kSleepDurationTicks;
    if (world.nightSkippedObserver && allPlayersSleptThroughNight(world)) {
      world.nightSkippedObserver();
      world.playerGrid().forEachPlayer([](Entity &e) {
        if (auto *p = dynamic_cast<ServerPlayer *>(&e)) {
          if (p->isSleeping())
            p->stopSleeping();
        }
      });
    }
  }

  // ServerPlayer driven externally by client packets skips passive wander
  // unless non-zero impulse/velocity is active (e.g. knockback/riding).
  if (hurtMarked || !isPassenger()) {
    if (deltaMovement.lengthSqr() > 1.0e-7) {
      travel(world, {static_cast<double>(xxa), static_cast<double>(yya),
                     static_cast<double>(zza)});
    }
    applyEffectsFromBlocks(world);
  }
  if (!isSpectator())
    pushEntities(world);
  touchNearbyEntities(world);
}

bool allPlayersSleptThroughNight(const World &world) {
  bool anyNonSpectator = false;
  bool allSlept = true;
  world.playerGrid().forEachNonSpectatorPlayer([&](Entity &e) -> bool {
    const auto *p = dynamic_cast<const ServerPlayer *>(&e);
    if (!p)
      return true;
    anyNonSpectator = true;
    if (!p->isSleeping() ||
        p->sleepCounter < ServerPlayer::kSleepDurationTicks) {
      allSlept = false;
      return false;
    }
    return true;
  });
  return anyNonSpectator && allSlept;
}

} // namespace redstone
