#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>

namespace tuff {

namespace {

void syncCreativeBlockRangeAttribute(AttributeMap &attributes, bool creative) {
  auto &attr = attributes.ensure(AttributeId::BlockInteractionRange);
  if (creative) {
    attr.addOrUpdateTransientModifier(AttributeModifier{
        "minecraft:creative_mode_block_range", 0.5, AttributeOp::AddValue});
  } else {
    attr.removeModifier("minecraft:creative_mode_block_range");
  }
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
    if (stack.components->useCooldown &&
        stack.components->useCooldown->cooldownGroup &&
        !stack.components->useCooldown->cooldownGroup->empty()) {
      return *stack.components->useCooldown->cooldownGroup;
    }
    if (auto it = stack.components->extraComponents.find("minecraft:use_cooldown");
        it != stack.components->extraComponents.end() && it->second.isCompound()) {
      if (auto grp = nbt_util::getString(it->second, "cooldown_group");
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
  return it->second - tickCount_;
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
  attributes_.ensure(AttributeId::BlockInteractionRange).setBaseValue(4.5);
  syncCreativeBlockRangeAttribute(attributes_, creative);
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

void ServerPlayer::completeUsingItem(World &world) {
  if (!useItem_.empty() && isUsingItem()) {
    world.sendEntityEventToSelf(*this, EntityEvent::UseItemComplete);
    LivingEntity::completeUsingItem(world);
  }
}

void ServerPlayer::setSprinting(bool value) {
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

void ServerPlayer::stopSleeping(World &world) {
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

void ServerPlayer::stopSleeping() {
  sleepCounter = 0;
  LivingEntity::stopSleeping();
  if (isShiftKeyDown()) {
    setPose(Pose::Crouching);
    refreshDimensions();
  }
  if (onStopSleeping)
    onStopSleeping();
}

bool ServerPlayer::sleepInBedAt(World &world, Pos bedPos) {
  if (!isAlive() || isSpectator())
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

void ServerPlayer::applyEquipmentSlotInternal(EquipmentSlot slot,
                                              const ItemStack &stack) {
  LivingEntity::setItemSlot(slot, stack);
  const ItemStack &stored = equipment_[static_cast<std::size_t>(slot)];
  if (slot == EquipmentSlot::MainHand) {
    auto &attackSpeed = attributes_.ensure(AttributeId::AttackSpeed);
    if (!stored.empty() && stored.item() &&
        stored.item()->attackSpeedModifier() != 0.0f) {
      attackSpeed.addOrUpdateTransientModifier(AttributeModifier{
          "minecraft:base_attack_speed",
          static_cast<double>(stored.item()->attackSpeedModifier()),
          AttributeOp::AddValue});
    } else {
      attackSpeed.removeModifier("minecraft:base_attack_speed");
    }
  }
}

void ServerPlayer::setItemSlot(EquipmentSlot slot, ItemStack stack) {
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
  if (invSlot >= 0 && invSlot < static_cast<int>(inventory.size()))
    inventory[static_cast<std::size_t>(invSlot)] = stored;
  if (onEquipmentChanged)
    onEquipmentChanged(slot, stored);
}

const ItemStack &ServerPlayer::getInventoryItem(int slot) const {
  static const ItemStack kEmpty;
  if (slot < 0 || slot >= static_cast<int>(inventory.size()))
    return kEmpty;
  return inventory[static_cast<std::size_t>(slot)];
}

void ServerPlayer::setInventoryItem(int slot, ItemStack stack) {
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

void ServerPlayer::setSelectedSlot(int slot) {
  selectedSlot = std::clamp(slot, 0, 8);
  applyEquipmentSlotInternal(
      EquipmentSlot::MainHand,
      inventory[static_cast<std::size_t>(selectedSlot)]);
}

const ItemStack &ServerPlayer::getEnderChestItem(int slot) const {
  static const ItemStack kEmpty;
  if (slot < 0 || slot >= static_cast<int>(enderChest.size()))
    return kEmpty;
  return enderChest[static_cast<std::size_t>(slot)];
}

void ServerPlayer::setEnderChestItem(int slot, ItemStack stack) {
  if (slot < 0 || slot >= static_cast<int>(enderChest.size()))
    return;
  enderChest[static_cast<std::size_t>(slot)] = std::move(stack);
}

void ServerPlayer::syncInventoryFromSession(const std::array<ItemStack, 41> &inv,
                                            int selected) {
  inventory = inv;
  selectedSlot = std::clamp(selected, 0, 8);
  applyEquipmentSlotInternal(
      EquipmentSlot::MainHand,
      inventory[static_cast<std::size_t>(selectedSlot)]);
  applyEquipmentSlotInternal(EquipmentSlot::OffHand, inventory[40]);
  applyEquipmentSlotInternal(EquipmentSlot::Feet, inventory[36]);
  applyEquipmentSlotInternal(EquipmentSlot::Legs, inventory[37]);
  applyEquipmentSlotInternal(EquipmentSlot::Chest, inventory[38]);
  applyEquipmentSlotInternal(EquipmentSlot::Head, inventory[39]);
}

float ServerPlayer::getCurrentItemAttackStrengthDelay() const noexcept {
  const double speed = attributes_.getValue(AttributeId::AttackSpeed);
  if (speed <= 0.0)
    return 20.0f;
  return static_cast<float>(1.0 / speed * 20.0);
}

float ServerPlayer::getAttackStrengthScale(float adjustTicks) const noexcept {
  const float delay = getCurrentItemAttackStrengthDelay();
  if (delay <= 0.0f)
    return 1.0f;
  return std::clamp(
      (static_cast<float>(attackStrengthTicker) + adjustTicks) / delay, 0.0f,
      1.0f);
}

bool ServerPlayer::canGlideWithChest() const {
  const ItemStack &chest = getItemBySlot(EquipmentSlot::Chest);
  if (chest.empty() || !chest.item() || !chest.item()->glider())
    return false;
  if (chest.isDamageableItem() && chest.damageValue() >= chest.maxDamage() - 1)
    return false;
  return true;
}

bool ServerPlayer::tryToStartFallFlying(World &world) {
  if (onGround || isFallFlying() || isInWater(world) ||
      hasEffect(MobEffectId::Levitation) || !canGlideWithChest()) {
    return false;
  }
  setSharedFlag(kFlagFallFlying, true);
  setPose(Pose::FallFlying);
  refreshDimensions(world);
  return true;
}

void ServerPlayer::stopFallFlying(World &world) {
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
  dead_ = false;
  deathTime = 0;
  fallFlyTicks = 0;
  setHealth(maxHealth());
  setAbsorptionAmount(0.0f);
  foodData = PlayerFoodData{};
  removeAllEffects();
  clearFire();
  resetFallDistance();
  setPortalCooldown(0);
  clearPortalProcess();
  flying = false;
  setSprinting(false);
  setSharedFlag(kFlagFallFlying, false);
  stopSleeping();
  invulnerableTime = 60;
  hurtTime = 0;
  hurtDuration = 0;
  lastHurt = 0.0f;
  attackStrengthTicker = 0;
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
         source.kind == DamageKind::Lava) &&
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

bool ServerPlayer::causeFallDamage(World &world, double distance,
                                   float damageMultiplier, DamageKind kind) {
  if (creative || spectator || flying ||
      hasEffect(MobEffectId::SlowFalling)) {
    return false;
  }
  return LivingEntity::causeFallDamage(world, distance, damageMultiplier, kind);
}

int ServerPlayer::getBaseExperienceReward(World &world) const {
  return (!world.rules.keepInventory && !spectator)
             ? std::min(experienceLevel * 7, 100)
             : 0;
}

void ServerPlayer::die(World &world, const DamageSource &source) {
  if (dead_)
    return;
  LivingEntity::die(world, source);
  clearFire();
  stopFallFlying(world);
  setSprinting(false);
  if (isSleeping())
    stopSleeping(world);
  if (onDied)
    onDied(source);
}

void ServerPlayer::tickDeath(World &) {
  if (deathTime < 20)
    ++deathTime;
}

void ServerPlayer::hurtArmor(const DamageSource &source, float damage) {
  if (damage <= 0.0f || creative || spectator)
    return;
  static constexpr std::array<EquipmentSlot, 4> kArmorSlots{
      EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest,
      EquipmentSlot::Head};
  doHurtEquipment(source, damage, kArmorSlots);
}

void ServerPlayer::hurtHelmet(const DamageSource &source, float damage) {
  if (damage <= 0.0f || creative || spectator)
    return;
  static constexpr std::array<EquipmentSlot, 1> kHeadSlot{EquipmentSlot::Head};
  doHurtEquipment(source, damage, kHeadSlot);
}

int ServerPlayer::portalTransitionTime(const World &world) const {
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
  const double dy = pos.y - prev.y;
  const double horizDist = std::hypot(pos.x - prev.x, pos.z - prev.z);
  oldPosition = prev;
  yaw = newYaw;
  pitch = newPitch;
  onGround = onGroundNow;
  if (isPassenger()) {
    return;
  }
  setPos(pos);
  world.synchronizeEntityAfterMove(*this, prev);
  const Vec3 clientDelta = pos - prev;
  checkSupportingBlock(world, onGroundNow, clientDelta);
  if (isSprinting() && onGroundNow && horizDist > 0.0 && !creative &&
      !spectator && !flying) {
    foodData.addExhaustion(0.1f * static_cast<float>(horizDist));
  }
  if (isFallFlying() &&
      (onGroundNow || isInWater(world) || hasEffect(MobEffectId::Levitation) ||
       !canGlideWithChest())) {
    stopFallFlying(world);
  }
  if (creative || spectator || flying || isInWater(world) || isInLava(world) ||
      onClimbable(world) || hasEffect(MobEffectId::SlowFalling)) {
    resetFallDistance();
  } else {
    if (!onGroundNow && dy < 0.0) {
      fallDistance += -dy;
    }
    if (onGroundNow) {
      if (fallDistance > 0.0) {
        causeFallDamage(world, fallDistance, 1.0f, DamageKind::Fall);
      }
      resetFallDistance();
    }
  }
  if (isFallFlying()) {
    setPose(Pose::FallFlying);
    refreshDimensions(world);
  } else if (isShiftKeyDown() && !isSleeping()) {
    setPose(Pose::Crouching);
    refreshDimensions(world);
  } else if (!isSleeping()) {
    setPose(Pose::Standing);
    refreshDimensions(world);
  }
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

void ServerPlayer::tick(World &world) {
  syncCreativeBlockRangeAttribute(attributes_, creative);
  ++attackStrengthTicker;
  if (invulnerableTime > 0)
    --invulnerableTime;
  if (takeXpDelay > 0)
    --takeXpDelay;
  cooldowns.tick();
  wardenSpawnTracker.tick();

  baseTick(world);
  updatingUsingItem(world);
  if (!isAlive())
    return;
  if (isSprinting() &&
      ((!creative && !spectator && !foodData.hasEnoughFood()) || isSleeping())) {
    setSprinting(false);
  }
  if (isFallFlying()) {
    if (onGround || isInWater(world) || hasEffect(MobEffectId::Levitation) ||
        !canGlideWithChest()) {
      stopFallFlying(world);
    } else {
      if ((fallFlyTicks + 1) % 20 == 0 && !creative && !spectator) {
        ItemStack chest = getItemBySlot(EquipmentSlot::Chest);
        if (!chest.empty() && chest.item() && chest.item()->glider() &&
            chest.isDamageableItem()) {
          if (chest.hurtAndBreak(1, false, &world.random)) {
            broadcastBreakEvent(world, EquipmentSlot::Chest);
          }
          setItemSlot(EquipmentSlot::Chest, std::move(chest));
        }
      }
      ++fallFlyTicks;
      if (fallFlyTicks % 10 == 0) {
        world.gameEvent(GameEventId::ElytraGlide, position,
                        GameEventContext::of(this));
      }
      if (!canGlideWithChest()) {
        stopFallFlying(world);
      }
    }
  } else {
    fallFlyTicks = 0;
  }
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

  if (!isSleeping())
    ++timeSinceRest;

  if (isSleeping()) {
    ++sleepCounter;
    if (sleepCounter > kSleepDurationTicks)
      sleepCounter = kSleepDurationTicks;
    if (world.observers().nightSkippedObserver && allPlayersSleptThroughNight(world)) {
      world.observers().nightSkippedObserver();
      std::vector<ServerPlayer *> sleepers;
      world.playerGrid().forEachPlayer([&](Entity &e) {
        if (auto *p = dynamic_cast<ServerPlayer *>(&e)) {
          if (p->isSleeping())
            sleepers.push_back(p);
        }
      });
      for (ServerPlayer *p : sleepers)
        p->stopSleeping(world);
    }
  }

  // ServerPlayer driven externally by client packets skips passive wander
  // unless non-zero impulse/velocity is active (e.g. knockback/riding).
  const Aabb beforeTravelBox = boundingBox();
  if (hurtMarked || !isPassenger()) {
    if (deltaMovement.lengthSqr() > 1.0e-7) {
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
  if (tickCount % 40 == 0 && isFullyFrozen() && canFreeze())
    hurtServer(world, DamageSource::fromKind(DamageKind::Freeze), 1.0f);
  if (!isSpectator() && world.runsNormally())
    pushEntities(world);
  touchNearbyEntities(world);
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
  for (Entity *entity : world.entitiesIn(areaToCheck)) {
    if (entity && !entity->isRemoved() && entity->isAlive() &&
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

void ServerPlayer::addAdditionalSaveData(nbt::Tag &compound) const {
  LivingEntity::addAdditionalSaveData(compound);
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

void ServerPlayer::readAdditionalSaveData(const nbt::Tag &compound) {
  LivingEntity::readAdditionalSaveData(compound);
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
