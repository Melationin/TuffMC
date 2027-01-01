#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/combust.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/events.hpp"
#endif
#include "team_check.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/mob/flying_and_witch.hpp"
#include "tuff/world/entity/mob/happy_ghast.hpp"
#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/simulation/entity_base_tick.hpp"
#include "tuff/simulation/entity_motion.hpp"
#include "tuff/simulation/entity_tracking.hpp"
#include "tuff/simulation/fluid/entity_fluid.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/chunk/local_section_cache.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numbers>
#include <string_view>

namespace tuff {

Entity::~Entity() = default;

bool canSerializeEntityById(std::string_view typeId) {
  const EntityType *type = entityType(std::string(typeId));
  return type && type->canSerialize && canCreateEntityById(type->name);
}

bool Entity::excludedFromChunkStorage() const {
  return isPlayer() || !type().canSerialize ||
         (typeName() == "minecraft:ender_dragon" &&
          dynamic_cast<const EnderDragonPart *>(this));
}

std::string Entity::persistenceDescription() const {
  return typeName() + " uuid=" + PlayerDataStorage::formatUuid(uuid) +
         " pos=(" + std::to_string(position.x) + "," +
         std::to_string(position.y) + "," + std::to_string(position.z) + ")";
}

bool Entity::canSerialize() const {
  return type().canSerialize && canCreateEntityById(typeName());
}

bool Entity::considersEntityAsAlly(const Entity &other) const {
  return lastWorld_ && sameScoreboardTeam(*lastWorld_, *this, other);
}

bool sameScoreboardTeam(const World &world, const Entity &a, const Entity &b) {
  if (!world.scoreboard().hasTeamMembers())
    return false;
  const auto member = [](const Entity &entity) {
    if (const auto *player = dynamic_cast<const ServerPlayer *>(&entity))
      return player->username;
    return PlayerDataStorage::formatUuid(entity.uuid);
  };
  const auto &board = world.scoreboard();
  const auto *team = board.getPlayersTeam(member(a));
  return team && team == board.getPlayersTeam(member(b));
}

namespace {

#include "../loot/requires_correct_tool.inc"

std::int64_t nextEntityRandomSeed() noexcept {
  static std::atomic<std::uint64_t> uniquifier{8682522807148012ULL};
  std::uint64_t prev = uniquifier.load(std::memory_order_relaxed);
  std::uint64_t next = 0;
  do {
    next = prev * 1181783497276652981ULL;
  } while (!uniquifier.compare_exchange_weak(prev, next,
                                             std::memory_order_relaxed));
  return static_cast<std::int64_t>(next);
}

} // namespace
std::string blockItem(const BlockState &state) {
  const std::string_view name = state.name();
  if (name == "minecraft:air" || name == "minecraft:cave_air" ||
      name == "minecraft:void_air" || name == "minecraft:water" ||
      name == "minecraft:lava" || name == "minecraft:fire" ||
      name == "minecraft:soul_fire" || name == "minecraft:moving_piston" ||
      name == "minecraft:piston_head" || name == "minecraft:nether_portal" ||
      name == "minecraft:end_portal" || name == "minecraft:end_gateway" ||
      name == "minecraft:frosted_ice" || name == "minecraft:bubble_column" ||
      name == "minecraft:powder_snow" || name == "minecraft:melon_stem" ||
      name == "minecraft:pumpkin_stem" ||
      name == "minecraft:attached_melon_stem" ||
      name == "minecraft:attached_pumpkin_stem")
    return {};
  if (const Item *item = itemForBlockState(state)) {
    return item->id() == 0 ? std::string{} : item->name();
  }
  return {};
}
bool blockRequiresCorrectToolForDrops(const BlockState &state) {
  const std::string_view name = state.name();
  return std::binary_search(kRequiresCorrectToolBlocks.begin(),
                            kRequiresCorrectToolBlocks.end(), name);
}

bool blockCanHarvestWithTool(const BlockState &state, const ItemStack &tool) {
  if (!blockRequiresCorrectToolForDrops(state))
    return true;
  if (tool.empty())
    return false;
  const Item *item = tool.item();
  return item && item->isCorrectToolForDrops(state);
}

std::vector<ItemStack> blockDrops(const BlockState &state, Random *random) {
  const Block *b = &state.block();
  if (state.isAir() || b == &Blocks::WATER || b == &Blocks::LAVA ||
      b == &Blocks::MOVING_PISTON || b == &Blocks::PISTON_HEAD ||
      b == &Blocks::BEDROCK || b == &Blocks::FIRE ||
      b == &Blocks::SOUL_FIRE || b == &Blocks::NETHER_PORTAL ||
      b == &Blocks::END_PORTAL || b == &Blocks::END_GATEWAY ||
      b == &Blocks::POWDER_SNOW)
    return {};
  if (b == &Blocks::TNT && unstableOf(state))
    return {};
  if (blockRequiresCorrectToolForDrops(state))
    return {};
  // Legacy worldless contract (entity_tests): leaves / grasses yield {} when
  // random == nullptr.
  if (!random &&
      (b->isLeaves() || b == &Blocks::SHORT_GRASS || b == &Blocks::FERN ||
       b == &Blocks::TALL_GRASS || b == &Blocks::LARGE_FERN ||
       b == &Blocks::DEAD_BUSH)) {
    return {};
  }
  // Worldless tall_grass/large_fern compatibility (entity_tests): `tall_grass.json`
  // uses `location_check(offsetY=1)` which requires a `World` to inspect.
  if (random && (b == &Blocks::TALL_GRASS || b == &Blocks::LARGE_FERN)) {
    if (state.get("half") != "lower")
      return {};
    if (random->nextFloat() < 0.125f)
      return {itemStack("minecraft:wheat_seeds", 1)};
    return {};
  }
  const LootTable *table = findBlockLootTable(state.name());
  if (!table)
    return {};
  ItemStack emptyTool;
  Random fallbackRandom(0x4C4F4F54ULL);
  LootParams params;
  params.blockState = state;
  params.tool = &emptyTool;
  params.legacyRandom = random ? random : &fallbackRandom;
  return table->getRandomItems(params);
}
bool isReplaceable(const BlockState &state) {
  return state.block().canBeReplaced(state, BlockPlaceContext{});
}
bool isAirState(const BlockState &state) { return air(state); }

Entity::Entity(std::string type)
    : type_(entityType(type)),
      entityData_([this](std::uint8_t id) { onSyncedDataUpdated(id); }),
      random_(nextEntityRandomSeed()) {
  if (!type_)
    throw std::invalid_argument("unregistered entity type: " + type);
  dimensions_ = type_->dimensions();
  eyeHeight_ = dimensions_.eyeHeight;
  entityData_.define(kDataSharedFlagsId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  const int initialAirSupply = maxAirSupply();
  cachedAirSupply_ = initialAirSupply;
  entityData_.define(kDataAirSupplyId, EntityDataSerializer::Int,
                     initialAirSupply);
  entityData_.define(kDataCustomNameId, EntityDataSerializer::OptionalComponent,
                     std::optional<std::string>{});
  entityData_.define(kDataCustomNameVisibleId, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataSilentId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataNoGravityId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataPoseId, EntityDataSerializer::Pose, Pose::Standing);
  entityData_.define(kDataTicksFrozenId, EntityDataSerializer::Int, 0);
}
EntityDimensions Entity::getDimensions(Pose) const {
  return type_->dimensions();
}

namespace {
void appendTextComponentPlainText(const nbt::Tag &tag, std::string &out) {
  if (tag.isString()) {
    out.append(tag.asStringView());
    return;
  }
  if (tag.isCompound()) {
    if (const nbt::Tag *text = tag.get("text"); text && text->isString())
      out.append(text->asStringView());
    else if (const nbt::Tag *emptyKey = tag.get("");
             emptyKey && emptyKey->isString())
      out.append(emptyKey->asStringView());
    if (const nbt::Tag *extra = tag.get("extra"); extra && extra->isList()) {
      for (const nbt::Tag &child : extra->asList())
        appendTextComponentPlainText(child, out);
    }
    return;
  }
  if (tag.isList()) {
    for (const nbt::Tag &child : tag.asList())
      appendTextComponentPlainText(child, out);
  }
}
} // namespace

void Entity::setCustomNameComponent(std::optional<nbt::Tag> component) {
  if (!component || component->isEnd()) {
    customNameComponent_.reset();
    entityData_.set(kDataCustomNameId, std::optional<std::string>{});
    return;
  }
  std::string plain;
  appendTextComponentPlainText(*component, plain);
  customNameComponent_ = std::move(component);
  entityData_.set(kDataCustomNameId, std::optional<std::string>(std::move(plain)));
}
bool Entity::isInWall(World &world) const {
  if (noPhysics)
    return false;
  const double checkWidth = static_cast<double>(dimensions_.width) * 0.8;
  const Vec3 eye = eyePosition();
  const Aabb eyeBb{eye.x - checkWidth * 0.5, eye.y - 1.0e-6,
                   eye.z - checkWidth * 0.5, eye.x + checkWidth * 0.5,
                   eye.y + 1.0e-6,          eye.z + checkWidth * 0.5};
  const int x0 = static_cast<int>(std::floor(eyeBb.minX));
  const int y0 =
      std::max(world.minY(), static_cast<int>(std::floor(eyeBb.minY)));
  const int z0 = static_cast<int>(std::floor(eyeBb.minZ));
  const int x1 = static_cast<int>(std::floor(eyeBb.maxX));
  const int y1 =
      std::min(world.maxY() - 1, static_cast<int>(std::floor(eyeBb.maxY)));
  const int z1 = static_cast<int>(std::floor(eyeBb.maxZ));
  for (int x = x0; x <= x1; ++x) {
    for (int y = y0; y <= y1; ++y) {
      for (int z = z0; z <= z1; ++z) {
        const Pos pos{x, y, z};
        if (!world.isLoaded(pos))
          continue;
        const BlockState state = world.getBlock(pos);
        if (state.isAir() || !isSuffocating(world, pos, state))
          continue;
        const VoxelShape &shape = collisionShape(state);
        for (const ShapeBox &b : shape) {
          if (b.x1 / 16.0 + x > eyeBb.minX && b.x0 / 16.0 + x < eyeBb.maxX &&
              b.y1 / 16.0 + y > eyeBb.minY && b.y0 / 16.0 + y < eyeBb.maxY &&
              b.z1 / 16.0 + z > eyeBb.minZ && b.z0 / 16.0 + z < eyeBb.maxZ) {
            return true;
          }
        }
      }
    }
  }
  return false;
}
void Entity::onSyncedDataUpdated(std::uint8_t id) {
  switch (id) {
  case kDataSharedFlagsId:
    cachedSharedFlags_ = entityData_.get<std::int8_t>(kDataSharedFlagsId);
    break;
  case kDataAirSupplyId:
    cachedAirSupply_ = entityData_.get<int>(kDataAirSupplyId);
    break;
  case kDataSilentId:
    cachedSilent_ = entityData_.get<bool>(kDataSilentId);
    break;
  case kDataNoGravityId:
    cachedNoGravity_ = entityData_.get<bool>(kDataNoGravityId);
    break;
  case kDataPoseId:
    cachedPose_ = entityData_.get<Pose>(kDataPoseId);
    refreshDimensions();
    break;
  case kDataTicksFrozenId:
    cachedTicksFrozen_ = entityData_.get<int>(kDataTicksFrozenId);
    break;
  default:
    break;
  }
}
void Entity::refreshDimensions() {
  const Pose p = pose();
  const EntityDimensions newDim = getDimensions(p);
  dimensions_ = newDim;
  if (levelCallback_ && isLiving())
    levelCallback_->noteLivingWidth(newDim.width);
  eyeHeight_ = newDim.eyeHeight;
  reapplyPosition();
}
void Entity::refreshDimensions(World &world) {
  const EntityDimensions oldDim = dimensions_;
  const Pose p = pose();
  const EntityDimensions newDim = getDimensions(p);
  dimensions_ = newDim;
  if (levelCallback_ && isLiving())
    levelCallback_->noteLivingWidth(newDim.width);
  eyeHeight_ = newDim.eyeHeight;
  reapplyPosition();
  const bool isSmall = newDim.width <= 4.0f && newDim.height <= 4.0f;
  if (!firstTick_ && !noPhysics && isSmall &&
      (newDim.width > oldDim.width || newDim.height > oldDim.height) &&
      !isPlayer()) {
    fudgePositionAfterSizeChange(world, oldDim);
  }
}
bool Entity::fudgePositionAfterSizeChange(World &world,
                                          const EntityDimensions &previous) {
  const EntityDimensions newDim = getDimensions(pose());
  const Vec3 oldCenter =
      position + Vec3{0.0, static_cast<double>(previous.height) * 0.5, 0.0};
  const double widthDelta =
      std::max(0.0f, newDim.width - previous.width) + 1.0e-6;
  const double heightDelta =
      std::max(0.0f, newDim.height - previous.height) + 1.0e-6;
  const Aabb allowed =
      Aabb::ofSize(oldCenter, widthDelta, heightDelta, widthDelta);
  if (auto free = world.findFreePosition(this, allowed, oldCenter, newDim.width,
                                         newDim.height, newDim.width)) {
    setPos(*free + Vec3{0.0, -static_cast<double>(newDim.height) * 0.5, 0.0});
    return true;
  }
  if (newDim.width > previous.width && newDim.height > previous.height) {
    const Aabb allowedIgnoreY =
        Aabb::ofSize(oldCenter, widthDelta, 1.0e-6, widthDelta);
    if (auto free = world.findFreePosition(this, allowedIgnoreY, oldCenter,
                                           newDim.width, previous.height,
                                           newDim.width)) {
      setPos(*free + Vec3{0.0,
                          -static_cast<double>(previous.height) * 0.5 + 1.0e-6,
                          0.0});
      return true;
    }
  }
  return false;
}
void Entity::setSharedFlag(int flag, bool value) {
  const std::int8_t next =
      value ? static_cast<std::int8_t>(cachedSharedFlags_ | (1 << flag))
            : static_cast<std::int8_t>(cachedSharedFlags_ & ~(1 << flag));
  if (next == cachedSharedFlags_)
    return;
  cachedSharedFlags_ = next;
  entityData_.set(kDataSharedFlagsId, next);
}
void Entity::discard() {
  discardOnce([&] {
#ifdef TUFF_CARPET
    if (carpet::monitor::audience.fallingBlocks || carpet::monitor::audience.projectiles)
      carpet::monitor::finishTrajectory(*this);
#endif
    unRide();
    if (levelCallback_ != nullptr) {
      EntitySectionManager *cb = levelCallback_;
      levelCallback_ = nullptr;
      cb->onEntityRemove(*this);
    }
  });
}
bool Entity::fireImmune() const { return type_->fireImmune; }
bool Entity::hurt(World &, DamageKind, float) { return false; }
bool Entity::hurtServer(World &world, const DamageSource &source, float amount) {
  return hurt(world, source.kind, amount);
}
bool Entity::causeFallDamage(World &, double, float, DamageKind) {
  return false;
}
void Entity::checkFallDamage(World &world, double ya, bool onGroundNow) {
  // Matches Entity.checkFallDamage (Entity.java:1477-1495):
  // accumulate the current tick's downward travel before checking onGround,
  // so the landing tick's vertical displacement is included in fallDistance.
  if (!isInWater() && ya < 0.0) {
    fallDistance -= static_cast<double>(static_cast<float>(ya));
  }
  if (onGroundNow) {
    if (fallDistance > 0.0) {
      const Pos onPos = getOnPosLegacy(world);
      const BlockState onState = world.getBlock(onPos);
      onState.block().fallOn(world, onPos, onState, *this, fallDistance);
      // Matches Entity.java:1485-1490: sample mainSupportingBlockPos AFTER
      // fallOn so destroyed supporting blocks (e.g. final turtle egg -> air)
      // report their live post-callback state instead of pre-callback onState.
      const BlockState hitState = mainSupportingBlockPos.has_value()
                                      ? world.getBlock(*mainSupportingBlockPos)
                                      : onState;
      world.gameEvent(GameEventId::HitGround, position,
                      GameEventContext::of(this, hitState));
    }
    resetFallDistance();
  }
}
bool Entity::ignoreExplosion(World &) const { return false; }
Aabb Entity::boundingBox() const {
  return dimensions_.makeBoundingBox(position);
}
void Entity::notifyContainerInventoryChanged() {
  if (levelCallback_ && isContainerVehicle_)
    levelCallback_->onContainerChanged(*this);
}
void Entity::syncSectionBoundingBox() {
  if (isContainerVehicle_ && levelCallback_)
    levelCallback_->onContainerMove(*this, entitySection);
  if (sectionBucket_)
    sim::refreshEntityPosition(*sectionBucket_, entitySectionIndex, *this);
}
double Entity::distanceToSqr(const Vec3 &to) const {
  Vec3 d = position - to;
  return d.lengthSqr();
}
void Entity::setPos(double x, double y, double z) {
  position = {x, y, z};
  if (sectionBucket_ != nullptr) {
    const std::uint64_t newKey = entitySectionKey(position);
    if (isContainerVehicle_ && levelCallback_)
      levelCallback_->onContainerMove(*this, newKey);
    if (newKey == entitySection) {
      sim::refreshEntityPosition(*sectionBucket_, entitySectionIndex, *this);
    } else if (levelCallback_ != nullptr) {
      levelCallback_->onEntityMove(*this, newKey);
    }
  }
  if (isPlayer_ && levelCallback_ != nullptr) {
    levelCallback_->onPlayerMoved(*this);
  }
}
void Entity::kill(World &) { discard(); }
void Entity::onBelowWorld(World &) { discard(); }
void Entity::checkBelowWorld(World &world) {
  if (position.y < world.minY() - 64.0)
    onBelowWorld(world);
}
void Entity::push(const Vec3 &value) { push(value.x, value.y, value.z); }
void Entity::push(Entity &entity) {
  if (isPassengerOfSameVehicle(entity))
    return;
  if (!entity.noPhysics && !noPhysics) {
    double xa = entity.position.x - position.x;
    double za = entity.position.z - position.z;
    double dd = std::max(std::abs(xa), std::abs(za));
    if (dd >= 0.01f) {
      dd = std::sqrt(dd);
      xa /= dd;
      za /= dd;
      double pow = 1.0 / dd;
      if (pow > 1)
        pow = 1;
      xa *= pow * 0.05f;
      za *= pow * 0.05f;
      if (!isVehicle() && isPushable())
        push(-xa, 0, -za);
      if (!entity.isVehicle() && entity.isPushable())
        entity.push(xa, 0, za);
    }
  }
}
void Entity::igniteForTicks(int ticks) {
#ifdef TUFF_PLUGIN_LOADER
  if (auto *c = plugin::FireContact::current; c && &c->player == this)
    ticks = std::max(ticks, remainingFireTicks + c->increment);
  // LivingEntity has already applied burning_time. Never shorten an existing
  // burn, even if a listener lowers the proposed duration below it.
  if (ticks > remainingFireTicks && ticks > 0 && lastWorld_) {
    plugin::Action combust(*lastWorld_, this, TP_COMBUST);
    if (combust) {
      combust.data = typeName();
      combust.mutableFields = TP_EDIT_VALUE;
      combust.value = ticks;
      combust.minValue = 0;
      combust.maxValue = 32767;
      if (!combust.allow())
        return;
      if (combust.value != ticks) {
        if (!(combust.value >= 0 && combust.value <= combust.maxValue) ||
            std::floor(combust.value) != combust.value) {
          combust.finish(false);
          return;
        }
        ticks = static_cast<int>(combust.value);
      }
      const bool extend = ticks > 0 && ticks > remainingFireTicks;
      if (extend) remainingFireTicks = ticks;
      if (ticks > 0) clearFreeze();
      combust.finish(extend);
      return;
    }
  }
#endif
  if (remainingFireTicks < ticks)
    remainingFireTicks = ticks;
  clearFreeze();
}
void Entity::igniteForSeconds(float seconds) {
  igniteForTicks(static_cast<int>(std::floor(seconds * 20.0f)));
}
void Entity::clearFire() {
  remainingFireTicks = std::min(0, remainingFireTicks);
  if (remainingFireTicks <= 0)
    setSharedFlag(kFlagOnFire, false);
}
void Entity::lavaIgnite(World &world) {
  (void)world;
  if (!fireImmune())
    igniteForSeconds(15.0f);
}
void Entity::lavaHurt(World &world) {
  if (fireImmune())
    return;
  igniteForSeconds(15.0f);
  hurt(world, DamageKind::Lava, 4.0f);
}
// 26.1 Entity.java:2575-2578: delegates to player passenger's delay if present.
int Entity::dimensionChangingDelay() const {
  if (auto first = getFirstPassenger(); first && first->isPlayer())
    return first->dimensionChangingDelay();
  return 300;
}
// 26.1 Entity.java:3134-3136: (ignorePassenger || !this.isPassenger()) && this.isAlive()
bool Entity::canUsePortal(bool allowVehicles) const {
#ifdef TUFF_CARPET
  if (carpet::phases(*this))
    return false;
#endif
  return (allowVehicles || !isPassenger()) && isAlive();
}
// 26.1 Entity.java:3138-3148: prevent End->Overworld vehicle transfer while a player rider has not seenCredits.
bool Entity::canTeleport(const World &from, const World &to) const {
  if (from.dimensionId() == "minecraft:the_end" &&
      to.dimensionId() == "minecraft:overworld") {
    for (const auto &passenger : getPassengers()) {
      if (passenger && passenger->isPlayer()) {
        const auto *sp = static_cast<const ServerPlayer *>(passenger.get());
        if (!sp->seenCredits)
          return false;
      }
    }
  }
  return true;
}
void Entity::processPortalCooldown() {
  if (portalCooldown > 0)
    --portalCooldown;
}
void Entity::setAsInsidePortal(Pos pos, PortalKind kind) {
  if (isOnPortalCooldown()) {
    setPortalCooldown();
    return;
  }
  if (!portalProcess_.active || portalProcess_.kind != kind) {
    portalProcess_.active = true;
    portalProcess_.kind = kind;
    portalProcess_.entryPosition = pos;
    portalProcess_.portalTime = 0;
    portalProcess_.insidePortalThisTick = true;
  } else if (!portalProcess_.insidePortalThisTick) {
    portalProcess_.entryPosition = pos;
    portalProcess_.insidePortalThisTick = true;
  }
}
void Entity::handlePortal(World &world) {
  processPortalCooldown();
  if (!portalProcess_.active)
    return;
  const bool allowed = canUsePortal(false);
  bool ready = false;
  if (!portalProcess_.insidePortalThisTick) {
    portalProcess_.portalTime = std::max(portalProcess_.portalTime - 4, 0);
  } else {
    portalProcess_.insidePortalThisTick = false;
    // 26.1 PortalProcessor.processPortalTeleportation:
    // allowedToTeleport && this.portalTime++ >= this.portal.getPortalTransitionTime(serverLevel, entity)
    const int transitionTime =
        portalProcess_.kind == PortalKind::NetherPortal
            ? portalTransitionTime(world)
            : 0;
    ready = allowed && portalProcess_.portalTime++ >= transitionTime;
  }
  if (ready) {
#ifdef TUFF_PLUGIN_LOADER
    // This action reports admission to the portal path, not arrival.
    const bool registered = id > 0;
    plugin::Action portal(world, this, TP_TELEPORT);
    if (portal) {
      portal.pos = portalProcess_.entryPosition;
      portal.text = "portal_request";
      portal.value = static_cast<int>(portalProcess_.kind);
      if (!portal.allow())
        return;
    }
#endif
    setPortalCooldown();
    world.queuePortalTransfer(*this, portalProcess_.entryPosition,
                              portalProcess_.kind);
#ifdef TUFF_PLUGIN_LOADER
    portal.finish(registered);
#endif
  } else if (!portalProcess_.insidePortalThisTick &&
             portalProcess_.portalTime <= 0) {
    portalProcess_ = {};
  }
}
void Entity::applyFireBlockEffect(World &world, float fireDamage) {
  if (!fireImmune()) {
    if (remainingFireTicks < 0)
      ++remainingFireTicks;
    if (remainingFireTicks >= 0)
      igniteForSeconds(8.0f);
  }
  hurt(world, DamageKind::Fire, fireDamage);
}
void Entity::baseTick(World &world) {
  inBlockState_ = std::nullopt;
  struct Hooks {
    Entity &self;
    World &world;

    void beforeEnvironment() {
      self.tickLeash(world);
      self.handlePortal(world);
    }
    void updateFluids() { self.updateFluidInteraction(world); }
    void updateSwimming() { self.updateSwimming(world); }
    void onFireDamage(float amount) {
      self.hurt(world, DamageKind::OnFire, amount);
    }
    void checkBelowWorld() { self.checkBelowWorld(world); }
  };
  sim::tickEntityBase(*this, Hooks{*this, world});
  firstTick_ = false;
}
Vec3 Entity::limitPistonMovement(World &world, Vec3 movement) {
  return sim::pistonMovement(movement, world.gameTime(), pistonDeltas_,
                             pistonDeltasGameTime_);
}
void Entity::setOnGroundWithMovement(World &world, bool ground, Vec3 movement) {
  setOnGroundWithMovement(world, ground, horizontalCollision, movement);
}
void Entity::setOnGroundWithMovement(World &world, bool ground,
                                     bool horizontalCollided, Vec3 movement) {
  onGround = ground;
  horizontalCollision = horizontalCollided;
  checkSupportingBlock(world, ground, movement);
}
void Entity::checkSupportingBlock(World &world, bool ground,
                                  std::optional<Vec3> movement) {
  mainSupportingBlockPos = sim::supportAfterMove(
      ground, onGroundNoBlocks_, boundingBox(), movement,
      [&](const Aabb &feet) { return world.findSupportingBlock(*this, feet); });
}
Pos Entity::getOnPos(World &world, float yOffset) const {
  if (mainSupportingBlockPos.has_value()) {
    const Pos support = *mainSupportingBlockPos;
    const BlockState state = world.getBlock(support);
    bool tallSupport = false;
    if (!world.hasCustomBlockTags()) {
      const Block &blk = state.block();
      tallSupport = (yOffset <= 0.5f && blk.isFence()) || blk.isWall() ||
                    blk.isFenceGate();
    } else {
      tallSupport =
          (yOffset <= 0.5f &&
           world.hasBlockTag(state, "minecraft:fences").value_or(false)) ||
          world.hasBlockTag(state, "minecraft:walls").value_or(false) ||
          world.hasBlockTag(state, "minecraft:fence_gates").value_or(false);
    }
    if (tallSupport)
      return support;
    return {support.x, static_cast<int>(std::floor(position.y - yOffset)),
            support.z};
  }
  return {static_cast<int>(std::floor(position.x)),
          static_cast<int>(std::floor(position.y - yOffset)),
          static_cast<int>(std::floor(position.z))};
}
BlockState Entity::getInBlockState(World &world) {
  if (!inBlockState_.has_value()) {
    inBlockState_ =
        world.getBlock({static_cast<int>(std::floor(position.x)),
                        static_cast<int>(std::floor(position.y)),
                        static_cast<int>(std::floor(position.z))});
  }
  return *inBlockState_;
}
float Entity::getBlockSpeedFactor(World &world) const {
  const Pos feet{static_cast<int>(std::floor(position.x)),
                 static_cast<int>(std::floor(position.y)),
                 static_cast<int>(std::floor(position.z))};
  const BlockState block = world.getBlock(feet);
  return sim::blockSpeedFactor(block, [&] {
    return world.getBlock(getBlockPosBelowThatAffectsMyMovement(world));
  });
}
void Entity::makeStuckInBlock(const BlockState &, Vec3 multiplier) {
  resetFallDistance();
  stuckSpeedMultiplier_ = multiplier;
}
void Entity::onAboveBubbleColumn(World &world, bool dragDown, Pos) {
  (void)world;
  deltaMovement.y = sim::bubbleVelocity(deltaMovement.y, dragDown, true);
}
void Entity::onInsideBubbleColumn(World &, bool dragDown) {
  deltaMovement.y = sim::bubbleVelocity(deltaMovement.y, dragDown, false);
  resetFallDistance();
}
Vec3 Entity::collide(World &world, Vec3 movement) {
  if (movement.x == 0.0 && movement.y == 0.0 && movement.z == 0.0)
    return movement;
  const Aabb box = boundingBox();
  const double mx = movement.x;
  double my = movement.y;
  const double mz = movement.z;

  if (my < 0.0 &&
      box.minY + my < static_cast<double>(floorToInt(box.minY - EPS) + 1)) {
    if (auto clippedY = world.tryCollideSupportingBlockY(box, my, this)) {
      if (*clippedY == 0.0) {
        my = 0.0;
        if (mx == 0.0 && mz == 0.0)
          return {};
      }
    }
  }

  auto &entityColliders = entityColliders_;
  entityColliders.clear();
  const Aabb swept = box.expandTowards(movement);
  world.collectEntityCollisions(this, swept, entityColliders);
  const std::size_t entityColliderCount = entityColliders.size();
  world.collectWorldBorderCollisions(this, swept, entityColliders);
  if (entityColliders.empty() && !world.hasMovingPistons()) {
    const int x0 = floorToInt(swept.minX) - 1;
    const int y0 = floorToInt(swept.minY) - 1;
    const int z0 = floorToInt(swept.minZ) - 1;
    const int x1 = floorToInt(swept.maxX) + 1;
    const int y1 = floorToInt(swept.maxY) + 1;
    const int z1 = floorToInt(swept.maxZ) + 1;
    const LocalSectionCache<2, 2, 2> cache(world, x0, y0, z0);
    if (cache.isAllAirInBox(x0, y0, z0, x1, y1, z1))
      return {mx, my, mz};
  }

  // Matches Entity.java:1179-1182 (collideWithShapes): when no collider
  // intersects the swept AABB, return movement untouched so sub-EPS
  // displacements are not zeroed into false collisions or landings.
  const bool hasSubEpsAxis =
      (mx != 0.0 && std::abs(mx) < EPS) ||
      (my != 0.0 && std::abs(my) < EPS) ||
      (mz != 0.0 && std::abs(mz) < EPS);
  // Reuse the same swept shapes for Y and both horizontal axes. A long
  // diagonal can enclose a huge mostly irrelevant cuboid, so keep the
  // bounded-memory directional walk for exceptional sweeps.
  const double cells = (swept.maxX - swept.minX + 1.0) *
                       (swept.maxY - swept.minY + 1.0) *
                       (swept.maxZ - swept.minZ + 1.0);
  const bool sharedSweep = cells <= kLightVolume;
  if (sharedSweep) {
    world.collectCollisionBoxes(swept, movementColliders_, this);
    if (entityColliders.empty() && movementColliders_.empty())
      return {mx, my, mz};
  } else if (hasSubEpsAxis && entityColliders.empty() &&
             !world.hasBlockCollision(swept, this)) {
    return {mx, my, mz};
  }

  const float maxStep = maxUpStep();
  auto blockAxis = [&](int axis, const Aabb &curBox, double dist) {
    if (!sharedSweep)
      return world.collideBlocksOnAxis(axis, curBox, dist, this);
    const double clipped = collideAxis(axis, curBox, movementColliders_, dist);
    return std::abs(clipped) < EPS ? 0.0 : clipped;
  };
  // The initial axes are resolved before step-up reuses the scratch vector.
  auto steps = [&](const Aabb &groundedBox, const Aabb &stepUpBox,
                   Vec3 movementStep) -> std::span<const ShapeBox> {
    const bool canSkip = entityColliders.empty() && !world.hasMovingPistons() &&
        (movement.x == movementStep.x || movementStep.x != 0.0) &&
        (movement.z == movementStep.z || movementStep.z != 0.0) &&
        (movementStep.x != 0.0 || movementStep.z != 0.0);
    if (canSkip && world.isStepUpFullyBlocked(groundedBox, maxStep,
                                               movementStep, this))
      return {};
    auto &colliders = movementColliders_;
    world.collectCollisionBoxes(stepUpBox, colliders, this);
    colliders.insert(colliders.end(), entityColliders.begin(),
                     entityColliders.begin() +
                         static_cast<std::ptrdiff_t>(entityColliderCount));
    world.collectWorldBorderCollisions(this, stepUpBox, colliders);
    return colliders;
  };
  return resolveCollisionAxes(box, movement, my, maxStep, onGround,
                              entityColliders, blockAxis, steps);
}
void Entity::move(World &world, MoverType moverType, Vec3 movement) {
  struct Hooks {
    Entity &self;
    World &world;

    Vec3 limitPistonMovement(Vec3 delta) {
      return self.limitPistonMovement(world, delta);
    }
    Vec3 stuckMultiplier() const { return self.stuckSpeedMultiplier_; }
    void clearStuck() { self.stuckSpeedMultiplier_ = {}; }
    Vec3 collide(Vec3 delta) { return self.collide(world, delta); }
    void beforeMove(Vec3 requested, Vec3 resolved) {
      const double lengthSqr = resolved.lengthSqr();
      if (self.fallDistance != 0.0 && lengthSqr >= 1.0) {
        const double length = std::sqrt(lengthSqr);
        const Vec3 to = self.position + resolved * (std::min(length, 8.0) / length);
        if (world.clipFallDamageResetting(self.position, to, &self).hit)
          self.resetFallDistance();
      }
      auto &history = self.movementThisTick_;
      if (history.size() >= 100) {
        const Vec3 from = history.front().from;
        history.erase(history.begin());
        history.front() = Movement{from, history.front().to, std::nullopt};
      }
      history.push_back(Movement{self.position, self.position + resolved, requested});
    }
    bool authoritative() const { return self.isLocalInstanceAuthoritative(); }
    void updateGround(bool ground, Vec3 resolved) {
      self.setOnGroundWithMovement(world, ground, self.horizontalCollision, resolved);
    }
    void checkFallDamage(double dy) {
      self.checkFallDamage(world, dy, self.onGround);
    }
    void afterCollision(bool landed, Vec3 resolved) {
      const Pos pos = self.getOnPosLegacy(world);
      const BlockState state = world.getBlock(pos);
      if (landed)
        state.block().updateEntityMovementAfterFallOn(world, self);
      if (!self.isRemoved()) {
        const MovementEmission emission = self.getMovementEmission();
        if (emission.emitsAnything() && !self.isPassenger())
          self.applyMovementEmissionAndPlaySound(world, emission, resolved, pos,
                                                 state);
      }
    }
    float speedFactor() { return self.getBlockSpeedFactor(world); }
  };
  sim::moveEntity(*this, movement, moverType == MoverType::Piston,
                  Hooks{*this, world});
}

bool Entity::isStateClimbable(const World &world,
                              const BlockState &state) const {
  return state.is(Blocks::POWDER_SNOW) ||
         world.hasBlockTag(state, "minecraft:climbable").value_or(false);
}

bool Entity::vibrationAndSoundEffectsFromBlock(
    World &world, Pos pos, const BlockState &blockState, bool shouldSound,
    bool shouldVibrate, Vec3 clippedMovement) {
  if (blockState.isAir())
    return false;
  const bool isClimbable = isStateClimbable(world, blockState);
  if ((onGround || isClimbable ||
       (isCrouching() && clippedMovement.y == 0.0) || isOnRails()) &&
      !isSwimming()) {
    if (shouldSound) {
      // TODO(sound): walkingStepSound / playStepSound when entity step sounds are wired.
      (void)pos;
    }
    if (shouldVibrate) {
      world.gameEvent(GameEventId::Step, position,
                      GameEventContext::of(this, blockState));
    }
    return true;
  }
  return false;
}

void Entity::processFlappingMovement(World &world) {
  if (isFlapping()) {
    onFlap(world);
    if (getMovementEmission().emitsEvents()) {
      world.gameEvent(GameEventId::Flap, position, GameEventContext::of(this));
    }
  }
}

void Entity::applyMovementEmissionAndPlaySound(World &world,
                                               MovementEmission emission,
                                               Vec3 clippedMovement,
                                               Pos effectPos,
                                               const BlockState &effectState) {
  constexpr float kMoveDistScale = 0.6f;
  const float movedDistance =
      static_cast<float>(clippedMovement.length()) * kMoveDistScale;
  const float horizontalMovedDistance =
      static_cast<float>(clippedMovement.horizontalDistance()) *
      kMoveDistScale;
  const Pos supportingPos = getOnPos(world);
  const BlockState supportingState = world.getBlock(supportingPos);
  const bool climbing = isStateClimbable(world, supportingState);
  moveDist += static_cast<double>(climbing ? movedDistance
                                           : horizontalMovedDistance);
  flyDist += static_cast<double>(movedDistance);
  if (moveDist > static_cast<double>(nextStep) && !supportingState.isAir()) {
    const bool onlyEffectStateEmissions = (supportingPos == effectPos);
    bool producedSideEffects = vibrationAndSoundEffectsFromBlock(
        world, effectPos, effectState, emission.emitsSounds(),
        emission.emitsEvents() && onlyEffectStateEmissions, clippedMovement);
    if (!onlyEffectStateEmissions) {
      producedSideEffects |= vibrationAndSoundEffectsFromBlock(
          world, supportingPos, supportingState, false, emission.emitsEvents(),
          clippedMovement);
    }
    if (producedSideEffects) {
      nextStep = computeNextStep();
    } else if (isInWater()) {
      nextStep = computeNextStep();
      if (emission.emitsSounds()) {
        // TODO(sound): waterSwimSound when entity swim sounds are wired.
      }
      if (emission.emitsEvents()) {
        world.gameEvent(GameEventId::Swim, position,
                        GameEventContext::of(this));
      }
    }
  } else if (supportingState.isAir()) {
    processFlappingMovement(world);
  }
}
void Entity::moveTowardsClosestSpace(World &world, double x, double y,
                                     double z) {
  Pos pos{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)),
          static_cast<int>(std::floor(z))};
  Vec3 delta{x - pos.x, y - pos.y, z - pos.z};
  Direction closestDirection = Direction::Up;
  double closest = std::numeric_limits<double>::max();
  for (auto direction : {Direction::North, Direction::South, Direction::West,
                         Direction::East, Direction::Up}) {
    auto neighbor = pos.relative(direction);
    if (!world.isLoaded(neighbor) || !fullCube(world, neighbor)) {
      int axis = direction == Direction::North || direction == Direction::South
                     ? 2
                     : direction == Direction::West || direction == Direction::East
                           ? 0
                           : 1;
      double d = axis == 0 ? delta.x : axis == 1 ? delta.y : delta.z;
      bool positive = direction == Direction::South ||
                      direction == Direction::East || direction == Direction::Up;
      double oriented = positive ? 1.0 - d : d;
      if (oriented < closest) {
        closest = oriented;
        closestDirection = direction;
      }
    }
  }
  const float speed = random_.nextFloat() * 0.2f + 0.1f;
  Vec3 scaled = deltaMovement * 0.75;
  if (closestDirection == Direction::West)
    deltaMovement = {-speed, scaled.y, scaled.z};
  else if (closestDirection == Direction::East)
    deltaMovement = {speed, scaled.y, scaled.z};
  else if (closestDirection == Direction::Down)
    deltaMovement = {scaled.x, -speed, scaled.z};
  else if (closestDirection == Direction::Up)
    deltaMovement = {scaled.x, speed, scaled.z};
  else if (closestDirection == Direction::North)
    deltaMovement = {scaled.x, scaled.y, -speed};
  else
    deltaMovement = {scaled.x, scaled.y, speed};
}
void EntityFluidTracker::applyCurrentTo(Entity &entity, double scale) const {
  if (sim::applyFluidCurrent(entity.deltaMovement, accumulatedCurrent,
                             currentCount, scale, entity.isPlayer()))
    ++entity.motionRevision;
}
void EntityFluidInteraction::applyCurrentTo(bool lava, Entity &entity,
                                            double scale) const {
  if (lava)
    lava_.applyCurrentTo(entity, scale);
  else
    water_.applyCurrentTo(entity, scale);
}
void EntityFluidInteraction::update(World &world, const Entity &entity,
                                    bool ignoreCurrent) {
  water_.reset();
  lava_.reset();
  Aabb box = entity.boundingBox().deflate(0.001);
  if (auto veh = entity.getVehicle()) {
    if (auto overrideBox = veh->getFluidInteractionBoxForPassenger(entity)) {
      box = *overrideBox;
    }
  }
  if (box.minX >= box.maxX || box.minY >= box.maxY || box.minZ >= box.maxZ)
    return;
  const int x0 = static_cast<int>(std::floor(box.minX));
  const int y0 = static_cast<int>(std::floor(box.minY));
  const int z0 = static_cast<int>(std::floor(box.minZ));
  const int x1 = static_cast<int>(std::ceil(box.maxX)) - 1;
  const int y1 = static_cast<int>(std::ceil(box.maxY)) - 1;
  const int z1 = static_cast<int>(std::ceil(box.maxZ)) - 1;
  if (x0 > x1 || y0 > y1 || z0 > z1)
    return;
  const int cx0 = blockToSection(x0);
  const int cz0 = blockToSection(z0);
  const int cx1 = blockToSection(x1);
  const int cz1 = blockToSection(z1);
  const int haloCx0 = blockToSection(x0 - 1);
  const int haloCz0 = blockToSection(z0 - 1);
  const int haloCx1 = blockToSection(x1 + 1);
  const int haloCz1 = blockToSection(z1 + 1);
  const int minY = world.minY();
  const int maxY = world.maxY();
  const int cy0 = std::max(y0, minY);
  const int cy1 = std::min(y1, maxY - 1);
  if (cy0 > cy1)
    return;
  const int sy0 = (cy0 - minY) >> 4;
  const int sy1 = (cy1 - minY) >> 4;

  // Matches EntityFluidInteraction.hasFluidAndLoaded (26.1
  // EntityFluidInteraction.java:42, 91-119): every chunk intersecting the
  // 1-block horizontal halo [x0 - 1 .. x1 + 1] x [z0 - 1 .. z1 + 1] must be
  // loaded before scanning, including single-chunk boxes touching a border.
  const WorldChunk *chunk00 = nullptr;
  bool anyFluidInBox = false;
  if (haloCx0 == haloCx1 && haloCz0 == haloCz1) {
    if (!world.isLoaded(Pos{x0, cy0, z0}, chunk00))
      return;
    for (int sy = sy0; sy <= sy1; ++sy) {
      if (chunk00->sections[static_cast<std::size_t>(sy)].hasFluid()) {
        anyFluidInBox = true;
        break;
      }
    }
    if (!anyFluidInBox)
      return;
  } else {
    for (int cz = haloCz0; cz <= haloCz1; ++cz) {
      for (int cx = haloCx0; cx <= haloCx1; ++cx) {
        const WorldChunk *chunk = nullptr;
        if (!world.isLoaded(Pos{cx * 16, cy0, cz * 16}, chunk))
          return;
        if (cx == cx0 && cz == cz0)
          chunk00 = chunk;
        if (!anyFluidInBox && cx >= cx0 && cx <= cx1 && cz >= cz0 &&
            cz <= cz1) {
          for (int sy = sy0; sy <= sy1; ++sy) {
            if (chunk->sections[static_cast<std::size_t>(sy)].hasFluid()) {
              anyFluidInBox = true;
              break;
            }
          }
        }
      }
    }
    if (!anyFluidInBox)
      return;
  }

  const double entityY = entity.boundingBox().minY;
  const int eyeBlockX = static_cast<int>(std::floor(entity.position.x));
  const double eyeY = entity.position.y + entity.eyeHeight();
  const int eyeBlockZ = static_cast<int>(std::floor(entity.position.z));

  const auto processCell = [&](int x, int y, int z, BlockState::Id stateId) {
    if (!blockStateHasFluid(stateId))
      return;
    const BlockState state = BlockState::fromId(stateId);
    const FluidState fs = resolveEntityFluidState(state);
    if (fs.isEmpty())
      return;
    const bool isLava = fluidHasTag(fs.getType(), FluidTag::Lava);
    const bool isWater =
        !isLava && fluidHasTag(fs.getType(), FluidTag::Water);
    if (!isLava && !isWater)
      return;
    const Pos pos{x, y, z};
    const double fluidBottom = static_cast<double>(y);
    const double fluidTop =
        fluidBottom + static_cast<double>(tuff::fluidHeight(world, pos, fs));
    if (fluidTop < box.minY)
      return;
    EntityFluidTracker &tracker = isLava ? lava_ : water_;
    if (x == eyeBlockX && z == eyeBlockZ && eyeY >= fluidBottom &&
        eyeY <= fluidTop) {
      tracker.eyesInside = true;
    }
    sim::sampleFluidCell(tracker, fluidTop, entityY, ignoreCurrent,
                         [&] { return fluidFlow(world, pos, fs); });
  };

  if (cx0 == cx1 && cz0 == cz1 && sy0 == sy1) {
    const BlockSection &sec = chunk00->sections[static_cast<std::size_t>(sy0)];
    for (int x = x0; x <= x1; ++x) {
      const int lx = x & 15;
      for (int y = cy0; y <= cy1; ++y) {
        const int lyBase = ((y & 15) << 8) | lx;
        for (int z = z0; z <= z1; ++z)
          processCell(x, y, z, sec.get(lyBase | ((z & 15) << 4)));
      }
    }
    return;
  }

  for (int cx = cx0; cx <= cx1; ++cx) {
    const int bx0 = std::max(x0, cx * 16);
    const int bx1 = std::min(x1, cx * 16 + 15);
    for (int cz = cz0; cz <= cz1; ++cz) {
      const WorldChunk *chunk = nullptr;
      if (cx == cx0 && cz == cz0) {
        chunk = chunk00;
      } else if (!world.isLoaded(Pos{cx * 16, cy0, cz * 16}, chunk)) {
        continue;
      }
      const int bz0 = std::max(z0, cz * 16);
      const int bz1 = std::min(z1, cz * 16 + 15);
      for (int sy = sy0; sy <= sy1; ++sy) {
        const BlockSection &sec = chunk->sections[static_cast<std::size_t>(sy)];
        if (!sec.hasFluid())
          continue;
        const int secYMin = minY + (sy << 4);
        const int by0 = std::max(cy0, secYMin);
        const int by1 = std::min(cy1, secYMin + 15);
        for (int x = bx0; x <= bx1; ++x) {
          const int lx = x & 15;
          for (int y = by0; y <= by1; ++y) {
            const int lyBase = ((y & 15) << 8) | lx;
            for (int z = bz0; z <= bz1; ++z)
              processCell(x, y, z, sec.get(lyBase | ((z & 15) << 4)));
          }
        }
      }
    }
  }
}
bool Entity::updateFluidHeightAndDoFluidPushing(World &world, bool lava) {
  const bool pushed = isPushedByFluid();
  fluidInteraction_.update(world, *this, !pushed);
  if (pushed) {
    const double scale =
        lava ? (world.fastLava ? 0.007 : 0.0023333333333333335) : 0.014;
    fluidInteraction_.applyCurrentTo(lava, *this, scale);
  }
  return fluidInteraction_.isInFluid(lava);
}
void Entity::doWaterSplashEffect(World &world) {
  // TODO(sound): swim splash sound & bubble/splash particles when entity splash FX are wired.
  world.gameEvent(GameEventId::Splash, position, GameEventContext::of(this));
}
bool Entity::updateFluidInteraction(World &world) {
  const bool pushed = isPushedByFluid();
  fluidInteraction_.update(world, *this, !pushed);
  const bool inWater = fluidInteraction_.isInFluid(false);
  const bool inLava = fluidInteraction_.isInFluid(true);
  if (inWater) {
    resetFallDistance();
    if (!wasTouchingWater && !firstTick_) {
      doWaterSplashEffect(world);
    }
    // WaterFluid.entityInside queues Extinguish after baseTick's fire damage.
    wasTouchingWater = true;
  } else {
    wasTouchingWater = false;
  }
  if (pushed) {
    if (inWater)
      fluidInteraction_.applyCurrentTo(false, *this, 0.014);
    if (inLava)
      fluidInteraction_.applyCurrentTo(
          true, *this, world.fastLava ? 0.007 : 0.0023333333333333335);
  }
  return inWater || inLava;
}
void Entity::updateSwimming(World &world) {
  if (isSwimming()) {
    setSwimming(isSprinting() && isInWater() && !isPassenger());
  } else {
    setSwimming(isSprinting() && isUnderWater() && !isPassenger() &&
                entity_internal::isWaterFluidState(
                    fluidStateOf(world.getBlock(blockPosition()))));
  }
}
double Entity::fluidHeight(World &world, bool lava) const {
  if (!firstTick_)
    return fluidInteraction_.getFluidHeight(lava);
  EntityFluidInteraction probe;
  probe.update(world, *this, true);
  return probe.getFluidHeight(lava);
}
bool Entity::isInWater(World &world) const {
  return fluidHeight(world, false) > 0.0;
}
bool Entity::isInLava(World &world) const {
  return fluidHeight(world, true) > 0.0;
}
bool Entity::isInRain(const World &world) const {
  if (!world.isRaining())
    return false;
  const Pos pos = blockPosition();
  return world.isRainingAt(pos) ||
         world.isRainingAt(Pos{pos.x, floorToInt(boundingBox().maxY), pos.z});
}
bool Entity::isFree(World &world, double dx, double dy, double dz) const {
  const Aabb moved = boundingBox().move(dx, dy, dz);
  return world.noCollision(this, moved) && !world.containsAnyLiquid(moved);
}
bool Entity::isClientAuthoritative() const {
  if (isPlayer())
    return true;
  if (auto passenger = getControllingPassenger())
    return passenger->isClientAuthoritative();
  return false;
}
bool Entity::isLocalInstanceAuthoritative() const {
  return !isClientAuthoritative();
}
void Entity::spawnAtLocation(World &world, const ItemStack &stack) {
  if (!stack.empty())
    world.spawnItemAt(position, stack);
}

// ---- Riding & Passenger Tree ----
void Entity::rideTick(World &world) {
  sim::rideTick(*this, [&] { tick(world); });
}
Vec3 Entity::getVehicleAttachmentPoint(const Entity &vehicle) const {
  // Entity.java:2345 and EntityAttachment.VEHICLE: the default is at the
  // feet. All 26.1 vehicle points are vertical, so yaw leaves them unchanged.
  const std::string_view id = typeName();
  const auto *living = dynamic_cast<const LivingEntity *>(this);
  float scale = living
                    ? static_cast<float>(living->attributeValue(AttributeId::Scale))
                    : 1.0f;
  // Spider.java:178 and CaveSpider.java:60 override the dimensions lookup.
  if (id == "minecraft:spider" || id == "minecraft:cave_spider") {
    if (vehicle.dimensions().width > dimensions().width)
      return {};
    const double y = id == "minecraft:cave_spider" ? 0.21875 : 0.3125;
    return {0.0, y * scale, 0.0};
  }
  if (pose() == Pose::Sleeping)
    return {};

  // EntityType.Builder.ridingOffset(float) stores the negated float as a
  // double. Avatar instead registers a Vec3 directly (Avatar.java:18-38).
  const bool baby = living && living->isBaby();
  double y;
  if (id == "minecraft:player" || id == "minecraft:mannequin") {
    if (pose() == Pose::FallFlying || pose() == Pose::Swimming ||
        pose() == Pose::SpinAttack || pose() == Pose::Dying)
      return {};
    y = 0.6;
  } else if (id == "minecraft:zombie" || id == "minecraft:zombie_villager" ||
             id == "minecraft:husk" || id == "minecraft:drowned" ||
             id == "minecraft:zombified_piglin" || id == "minecraft:piglin") {
    // These classes replace the entire dimensions object for babies.
    y = baby ? (id == "minecraft:zombie_villager" ? 0.125f : 0.1875f) : 0.7f;
  } else if (id == "minecraft:happy_ghast") {
    scale = std::min(scale, 1.0f);
    y = -0.5 * (baby ? HappyGhast::kBabyScale : 1.0f);
  } else {
    if (id == "minecraft:bogged" || id == "minecraft:parched" ||
        id == "minecraft:skeleton" || id == "minecraft:stray" ||
        id == "minecraft:piglin_brute")
      y = 0.7f;
    else if (id == "minecraft:evoker" || id == "minecraft:illusioner" ||
             id == "minecraft:pillager" || id == "minecraft:vindicator")
      y = 0.6f;
    else if (id == "minecraft:allay" || id == "minecraft:vex")
      y = -0.04f;
    else if (id == "minecraft:ghast")
      y = -0.5f;
    else if (id == "minecraft:giant")
      y = 3.75f;
    else if (id == "minecraft:wither_skeleton")
      y = 0.875f;
    else if (id == "minecraft:phantom")
      y = 0.125f;
    else
      return {};
    // LivingEntity.getDefaultDimensions, then Phantom.java:206-209.
    if (baby)
      y *= 0.5f;
    if (id == "minecraft:phantom") {
      if (const auto *phantom = dynamic_cast<const Phantom *>(this))
        y *= 1.0f + 0.15f * static_cast<float>(phantom->getPhantomSize());
    }
  }
  // LivingEntity.java:3660-3666 scales the attachment once, after age/size.
  return {0.0, y * scale, 0.0};
}
Vec3 Entity::getPassengerAttachmentPoint(const Entity &, EntityDimensions dims,
                                         float scale) const {
  return {0.0, static_cast<double>(dims.height) * static_cast<double>(scale),
          0.0};
}
Vec3 Entity::getPassengerRidingPosition(const Entity &passenger) const {
  return position + getPassengerAttachmentPoint(passenger, dimensions_, 1.0f);
}
void Entity::positionRider(Entity &passenger) {
  sim::positionRider(*this, passenger);
}
#ifdef TUFF_PLUGIN_LOADER
namespace plugin {
namespace {
// Only explicit SDK requests may veto a detach. Native cleanup, ejection
// and mountVehicle's implicit detach must always leave both links consistent.
thread_local Entity *requestedDismount = nullptr;
void describeRide(Action &a, Entity &vehicle) {
  a.text = vehicle.typeName();
  a.value = vehicle.id; // world-local id, look up with entity.by_id
  a.destination = {vehicle.position.x, vehicle.position.y, vehicle.position.z};
}
} // namespace

bool requestDismount(Entity &rider) {
  struct Restore {
    Entity *saved = requestedDismount;
    ~Restore() { requestedDismount = saved; }
  } restore;
  requestedDismount = &rider;
  rider.stopRiding();
  return !rider.isPassenger();
}
} // namespace plugin
#endif

bool Entity::startRiding(Entity &vehicle, bool force, bool sendEvent) {
#ifdef TUFF_PLUGIN_LOADER
  std::optional<plugin::Action> mount;
  // Silent mounts include saved passenger-tree reconstruction. Refusing
  // one there would discard a passenger during load.
  if (auto *w = lastWorld_ ? lastWorld_ : vehicle.lastWorldPtr(); sendEvent && w) {
    mount.emplace(*w, this, TP_MOUNT);
    if (*mount) {
      plugin::describeRide(*mount, vehicle);
      mount->flags = force ? 1u : 0u;
      if (!mount->allow()) return false;
    }
  }
#endif
  if (!mountVehicle(
          vehicle, force,
          [](const Entity &e) {
            return e.couldAcceptPassenger() && e.type().canSerialize;
          },
          [&] { setPose(Pose::Standing); },
          [](Entity &e) { e.syncSectionPushState(); })) {
#ifdef TUFF_PLUGIN_LOADER
    if (mount) mount->finish(false);
#endif
    return false;
  }
  if (sendEvent) {
    if (World *w = lastWorld_ ? lastWorld_ : vehicle.lastWorldPtr()) {
      w->gameEvent(GameEventId::EntityMount, vehicle.position,
                   GameEventContext::of(this));
    }
  }
  // 26.1 Mob.startRiding (Mob.java:1280-1286): drop leash when a mob mounts.
  if (auto *mob = dynamic_cast<Mob *>(this);
      mob && (mob->isLeashed() || hasLeash())) {
    if (World *w = lastWorld_ ? lastWorld_ : vehicle.lastWorldPtr()) {
      dropLeash(*w);
    } else {
      leashData_.reset();
      mob->setLeashed(false);
    }
  }
#ifdef TUFF_PLUGIN_LOADER
  if (mount) mount->finish(true);
#endif
  return true;
}
void Entity::removeVehicle() {
#ifdef TUFF_PLUGIN_LOADER
  std::optional<plugin::Action> dismount;
  if (auto parent = getVehicle(); parent && lastWorld_) {
    dismount.emplace(*lastWorld_, this, TP_DISMOUNT);
    if (*dismount) {
      plugin::describeRide(*dismount, *parent);
      if (plugin::requestedDismount == this) {
        dismount->flags = 1;
        if (!dismount->allow()) return;
      }
    }
  }
#endif
  auto old = detachVehicle([](Entity &e) { e.syncSectionPushState(); });
  if (old && !unloading_ && lastWorld_ != nullptr) {
    lastWorld_->gameEvent(GameEventId::EntityDismount, old->position,
                          GameEventContext::of(this));
  }
#ifdef TUFF_PLUGIN_LOADER
  if (dismount) dismount->finish(bool(old));
#endif
}
void Entity::stopRiding() { removeVehicle(); }
Vec3 Entity::getDismountLocationForPassenger(
    World &world, LivingEntity &passenger) const {
  (void)world;
  (void)passenger;
  return {position.x, boundingBox().maxY, position.z};
}
Vec3 Entity::getLookAngle() const {
  constexpr double kDegToRad = std::numbers::pi / 180.0;
  const double xRot = static_cast<double>(pitch) * kDegToRad;
  const double yRot = -static_cast<double>(yaw) * kDegToRad;
  const double cosX = std::cos(xRot);
  return Vec3{std::sin(yRot) * cosX, -std::sin(xRot), std::cos(yRot) * cosX};
}

void Entity::writeLeashData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  if (const auto &leashData = getLeashData(); leashData.has_value()) {
    if (auto holder = leashData->leashHolder.lock()) {
      if (holder->typeName() == "minecraft:leash_knot") {
        const Pos kp = holder->blockPosition();
        addTag(compound, "leash", makeIntArray({kp.x, kp.y, kp.z}));
      } else {
        nbt::Tag lt = nbt::Tag::makeCompound();
        lt.put("UUID", makeIntArray({holder->uuid[0], holder->uuid[1],
                                     holder->uuid[2], holder->uuid[3]}));
        addTag(compound, "leash", std::move(lt));
      }
    } else if (leashData->delayedLeashBlockPos.has_value()) {
      const Pos &kp = *leashData->delayedLeashBlockPos;
      addTag(compound, "leash", makeIntArray({kp.x, kp.y, kp.z}));
    } else if (leashData->delayedLeashUuid.has_value()) {
      const EntityUuid &u = *leashData->delayedLeashUuid;
      nbt::Tag lt = nbt::Tag::makeCompound();
      lt.put("UUID", makeIntArray({u[0], u[1], u[2], u[3]}));
      addTag(compound, "leash", std::move(lt));
    }
  }
}

void Entity::readLeashData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  setLeashData(std::nullopt);
  if (const nbt::Tag *leashTag = field(compound, "leash")) {
    if (leashTag->isIntArray() && leashTag->asInts().size() == 3) {
      const auto &ints = leashTag->asInts();
      LeashData data;
      data.delayedLeashBlockPos = Pos{ints[0], ints[1], ints[2]};
      setLeashData(std::move(data));
    } else if (leashTag->isCompound()) {
      if (const nbt::Tag *uuidTag = leashTag->get("UUID");
          uuidTag && uuidTag->isIntArray() && uuidTag->asInts().size() == 4) {
        const auto &ints = uuidTag->asInts();
        LeashData data;
        data.delayedLeashUuid = EntityUuid{ints[0], ints[1], ints[2], ints[3]};
        setLeashData(std::move(data));
      }
    }
  }
}

double Entity::leashDistanceTo(const Entity &other) const {
  const Vec3 a = boundingBox().getCenter();
  const Vec3 b = other.boundingBox().getCenter();
  return (b - a).length();
}

bool Entity::canHaveALeashAttachedTo(const Entity &holder) const {
  if (this == &holder)
    return false;
  if (leashDistanceTo(holder) > leashSnapDistance())
    return false;
  return canBeLeashed();
}

std::shared_ptr<Entity> Entity::getLeashHolder() const {
  if (!leashData_.has_value())
    return nullptr;
  return leashData_->leashHolder.lock();
}

void Entity::setLeashedTo(Entity &holder, bool sendPacket) {
  (void)sendPacket;
  if (this == &holder)
    return;
  std::shared_ptr<Entity> oldHolder;
  if (leashData_.has_value()) {
    oldHolder = leashData_->leashHolder.lock();
  } else {
    leashData_ = LeashData{};
  }
  leashData_->leashHolder = holder.weak_from_this();
  leashData_->delayedLeashUuid.reset();
  leashData_->delayedLeashBlockPos.reset();

  if (auto *mob = dynamic_cast<Mob *>(this)) {
    if (holder.typeName() == "minecraft:leash_knot") {
      mob->setLeashed(false);
      mob->setLeashed(true);
    } else {
      mob->setLeashHolderUuid(holder.uuid);
    }
  }

  if (oldHolder && oldHolder.get() != &holder)
    oldHolder->notifyLeasheeRemoved(*this);

  if (isPassenger())
    stopRiding();

  if (oldHolder.get() != &holder) {
    if (onLeashChanged)
      onLeashChanged(*this, &holder);
    else if (levelCallback_)
      levelCallback_->notifyLeashChanged(*this, &holder);
  }
}

void Entity::dropLeash(World &world, bool sendPacket, bool dropLead) {
  (void)sendPacket;
  if (!leashData_.has_value()) {
    if (auto *mob = dynamic_cast<Mob *>(this))
      mob->setLeashed(false);
    return;
  }
  auto oldHolder = leashData_->leashHolder.lock();
  const bool hadLink = oldHolder != nullptr ||
                       leashData_->delayedLeashUuid.has_value() ||
                       leashData_->delayedLeashBlockPos.has_value();
  leashData_.reset();
  if (auto *mob = dynamic_cast<Mob *>(this))
    mob->setLeashed(false);

  if (dropLead && hadLink)
    spawnAtLocation(world, itemStack(Items::LEAD, 1));

  if (oldHolder)
    oldHolder->notifyLeasheeRemoved(*this);

  if (hadLink) {
    if (onLeashChanged)
      onLeashChanged(*this, nullptr);
    else if (levelCallback_)
      levelCallback_->notifyLeashChanged(*this, nullptr);
  }
}

void Entity::tickLeash(World &world) {
  // Sync Mob::leashHolderUuid_ (e.g. WanderingTrader llamas or restored Mob NBT).
  if (!leashData_.has_value()) {
    if (const auto *mob = dynamic_cast<const Mob *>(this);
        mob && mob->isLeashed() && mob->leashHolderUuid().has_value()) {
      LeashData data;
      data.delayedLeashUuid = mob->leashHolderUuid();
      leashData_ = std::move(data);
    }
  }
  if (!leashData_.has_value())
    return;

  if (leashData_->delayedLeashUuid.has_value() ||
      leashData_->delayedLeashBlockPos.has_value()) {
    Entity *resolved = nullptr;
    if (leashData_->delayedLeashUuid.has_value()) {
      const EntityUuid targetUuid = *leashData_->delayedLeashUuid;
      resolved = world.entitySectionManager().findByUuid(targetUuid).get();
      if (!resolved) {
        world.playerGrid().forEachPlayer([&](Entity &p) {
          if (!p.isRemoved() && p.uuid == targetUuid) {
            resolved = &p;
            return false;
          }
          return true;
        });
      }
    } else if (leashData_->delayedLeashBlockPos.has_value()) {
      const Pos knotPos = *leashData_->delayedLeashBlockPos;
      const Aabb scan{static_cast<double>(knotPos.x) - 1.0,
                      static_cast<double>(knotPos.y) - 1.0,
                      static_cast<double>(knotPos.z) - 1.0,
                      static_cast<double>(knotPos.x) + 2.0,
                      static_cast<double>(knotPos.y) + 2.0,
                      static_cast<double>(knotPos.z) + 2.0};
      for (Entity *ent : world.entitiesIn(scan)) {
        if (ent && !ent->isRemoved() &&
            ent->typeName() == "minecraft:leash_knot" &&
            ent->blockPosition() == knotPos) {
          resolved = ent;
          break;
        }
      }
      if (!resolved) {
        auto created = createEntityById(
            world, "minecraft:leash_knot",
            Vec3{static_cast<double>(knotPos.x) + 0.5,
                 static_cast<double>(knotPos.y) + 0.375,
                 static_cast<double>(knotPos.z) + 0.5});
        if (created) {
          resolved = created.get();
          world.addEntity(std::move(created));
        }
      }
    }

    if (resolved) {
      setLeashedTo(*resolved, true);
    } else if (tickCount > 100) {
      if (world.rules.entityDrops)
        spawnAtLocation(world, itemStack(Items::LEAD, 1));
      leashData_.reset();
      if (auto *mob = dynamic_cast<Mob *>(this))
        mob->setLeashed(false);
      return;
    } else {
      return;
    }
  }

  auto holder = leashData_->leashHolder.lock();
  if (!holder || holder->isRemoved() || !isAlive() || !holder->isAlive() ||
      (holder->lastWorldPtr() != nullptr && holder->lastWorldPtr() != &world)) {
    if (world.rules.entityDrops)
      dropLeash(world, true, true);
    else
      removeLeash(world, true);
    return;
  }

  const double distanceTo = leashDistanceTo(*holder);
  if (distanceTo > leashSnapDistance()) {
    world.playSound("minecraft:item.lead.break", SoundSource::Neutral,
                    holder->position, 1.0f, 1.0f);
    dropLeash(world, true, true);
    return;
  }

  const double elasticDist = leashElasticDistance();
  if (distanceTo > elasticDist - static_cast<double>(holder->dimensions().width) -
                       static_cast<double>(dimensions().width)) {
    // 26.1 Leashable.computeElasticInteraction / computeDampenedSpringInteraction
    constexpr double kDegToRad = std::numbers::pi / 180.0;
    const double entityYRot = static_cast<double>(yaw) * kDegToRad;
    const double holderYRot = static_cast<double>(holder->yaw) * kDegToRad;
    const double ew = static_cast<double>(dimensions().width);
    const double eh = static_cast<double>(dimensions().height);
    const double hh = static_cast<double>(holder->dimensions().height);

    // ENTITY_ATTACHMENT_POINT = (0, 0.5, 0.5), LEASHER_ATTACHMENT_POINT = (0, 0.5, 0)
    const Vec3 entityAttachLocal{0.0, 0.5 * eh, 0.5 * ew};
    const double cosE = std::cos(-entityYRot);
    const double sinE = std::sin(-entityYRot);
    const Vec3 entityAttachVec{
        entityAttachLocal.x * cosE + entityAttachLocal.z * sinE,
        entityAttachLocal.y,
        -entityAttachLocal.x * sinE + entityAttachLocal.z * cosE};
    const Vec3 entityAttachPos = position + entityAttachVec;

    const Vec3 holderAttachLocal{0.0, 0.5 * hh, 0.0};
    const double cosH = std::cos(-holderYRot);
    const double sinH = std::sin(-holderYRot);
    const Vec3 holderAttachVec{
        holderAttachLocal.x * cosH + holderAttachLocal.z * sinH,
        holderAttachLocal.y,
        -holderAttachLocal.x * sinH + holderAttachLocal.z * cosH};
    const Vec3 holderAttachPos = holder->position + holderAttachVec;

    const Vec3 delta = holderAttachPos - entityAttachPos;
    const double attachDist = delta.length();
    if (attachDist >= elasticDist && attachDist > 1.0e-7) {
      Vec3 displacement =
          delta * ((attachDist - elasticDist) / attachDist);
      const double torque =
          entityAttachVec.z * displacement.x - entityAttachVec.x * displacement.z;
      Vec3 selfMotion = deltaMovement;
      if (const auto *selfMob = dynamic_cast<const Mob *>(this);
          selfMob && selfMob->isNoAi()) {
        selfMotion = Vec3{};
      }
      const double selfDot = selfMotion.x * displacement.x +
                           selfMotion.y * displacement.y +
                           selfMotion.z * displacement.z;
      if (selfDot >= 0.0)
        displacement = displacement * 0.3;

      Vec3 holderMotion = holder->deltaMovement;
      if (const auto *holderMob = dynamic_cast<const Mob *>(holder.get());
          holderMob && holderMob->isNoAi()) {
        holderMotion = Vec3{};
      }
      const Vec3 relativeVel = holderMotion - deltaMovement;
      const Vec3 springForce{displacement.x * 0.8 + relativeVel.x * 0.11,
                             displacement.y * 0.2 + relativeVel.y * 0.11,
                             displacement.z * 0.8 + relativeVel.z * 0.11};
      addDeltaMovement(springForce);
      ++motionRevision;
      hurtMarked = true;
      leashData_->angularMomentum += 10.0 * torque;
      fallDistance = 0.0;
    }
  }

  yaw -= static_cast<float>(leashData_->angularMomentum);
  float friction = 0.91f;
  if (onGround) {
    const Pos below = getBlockPosBelowThatAffectsMyMovement(world);
    friction = world.getBlock(below).block().metadata().friction * 0.91f;
  } else if (isInWater() || isInLava()) {
    friction = 0.8f;
  }
  leashData_->angularMomentum *= static_cast<double>(friction);
}

void Entity::syncSectionPushable() noexcept {
  if (levelCallback_ != nullptr)
    levelCallback_->syncEntityPushState(*this);
}

void Entity::syncSectionPushState() noexcept {
  if (levelCallback_ != nullptr)
    levelCallback_->syncEntityPushState(*this);
}

void Entity::syncSectionHardCollider() noexcept {
  if (levelCallback_ != nullptr)
    levelCallback_->syncEntityHardCollider(*this);
}
} // namespace tuff
