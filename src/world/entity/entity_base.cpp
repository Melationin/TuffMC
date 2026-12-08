#include "world/entity/internal.hpp"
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
  eyeHeight_ = newDim.eyeHeight;
  reapplyPosition();
}
void Entity::refreshDimensions(World &world) {
  const EntityDimensions oldDim = dimensions_;
  const Pose p = pose();
  const EntityDimensions newDim = getDimensions(p);
  dimensions_ = newDim;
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
  if (removed_)
    return;
  removed_ = true;
  unRide();
  if (levelCallback_ != nullptr) {
    EntitySectionManager *cb = levelCallback_;
    levelCallback_ = nullptr;
    cb->onEntityRemove(*this);
  }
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
void Entity::syncSectionBoundingBox() {
  if (sectionBucket_ != nullptr &&
      entitySectionIndex < sectionBucket_->boxes.size()) {
    sectionBucket_->boxes[entitySectionIndex] = boundingBox();
  }
}
double Entity::distanceToSqr(const Vec3 &to) const {
  Vec3 d = position - to;
  return d.lengthSqr();
}
void Entity::setPos(double x, double y, double z) {
  position = {x, y, z};
  if (sectionBucket_ != nullptr) {
    const std::uint64_t newKey = entitySectionKey(position);
    if (newKey == entitySection) {
      if (entitySectionIndex < sectionBucket_->boxes.size()) {
        sectionBucket_->boxes[entitySectionIndex] = boundingBox();
        sectionBucket_->posXZ[entitySectionIndex] = {x, z};
      }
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
    setPortalCooldown();
    world.queuePortalTransfer(*this, portalProcess_.entryPosition,
                              portalProcess_.kind);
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
  if (isPassenger()) {
    auto v = getVehicle();
    if (!v || v->isRemoved())
      stopRiding();
  }
  if (boardingCooldown > 0)
    --boardingCooldown;
  tickLeash(world);
  handlePortal(world);
  wasInPowderSnow = isInPowderSnow;
  isInPowderSnow = false;
  wasEyeInWater = isEyeInWater();
  updateFluidInteraction(world);
  updateSwimming();
  if (remainingFireTicks > 0) {
    if (fireImmune())
      clearFire();
    else {
      if (remainingFireTicks % 20 == 0 && !isInLava())
        hurt(world, DamageKind::OnFire, 1.0f);
      --remainingFireTicks;
    }
  }
  if (isInLava())
    fallDistance *= 0.5;
  checkBelowWorld(world);
  setSharedFlagOnFire(remainingFireTicks > 0);
  firstTick_ = false;
}
Vec3 Entity::limitPistonMovement(World &world, Vec3 movement) {
  if (movement.lengthSqr() <= 1.0e-7)
    return movement;
  std::int64_t time = world.gameTime();
  if (time != pistonDeltasGameTime_) {
    pistonDeltas_.fill(0.0);
    pistonDeltasGameTime_ = time;
  }
  auto restrict = [&](int axis, double amount) {
    double next =
        std::clamp(amount + pistonDeltas_[axis], -0.51, 0.51);
    amount = next - pistonDeltas_[axis];
    pistonDeltas_[axis] = next;
    return amount;
  };
  if (movement.x != 0.0) {
    double x = restrict(0, movement.x);
    return std::abs(x) <= 1.0e-5 ? Vec3{} : Vec3{x, 0, 0};
  }
  if (movement.y != 0.0) {
    double y = restrict(1, movement.y);
    return std::abs(y) <= 1.0e-5 ? Vec3{} : Vec3{0, y, 0};
  }
  if (movement.z != 0.0) {
    double z = restrict(2, movement.z);
    return std::abs(z) <= 1.0e-5 ? Vec3{} : Vec3{0, 0, z};
  }
  return {};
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
  if (ground) {
    const Aabb box = boundingBox();
    const Aabb testArea{box.minX, box.minY - 1.0e-6, box.minZ,
                        box.maxX, box.minY,          box.maxZ};
    auto supporting = world.findSupportingBlock(*this, testArea);
    if (supporting.has_value() || onGroundNoBlocks_) {
      mainSupportingBlockPos = supporting;
    } else if (movement.has_value()) {
      const Aabb shifted{testArea.minX - movement->x, testArea.minY,
                         testArea.minZ - movement->z,
                         testArea.maxX - movement->x, testArea.maxY,
                         testArea.maxZ - movement->z};
      supporting = world.findSupportingBlock(*this, shifted);
      mainSupportingBlockPos = supporting;
    }
    onGroundNoBlocks_ = !supporting.has_value();
  } else {
    onGroundNoBlocks_ = false;
    if (mainSupportingBlockPos.has_value())
      mainSupportingBlockPos.reset();
  }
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
  const float speedFactor = blockMetadata(block).speedFactor;
  if (!block.is(Blocks::WATER) && !block.is(Blocks::BUBBLE_COLUMN)) {
    return speedFactor == 1.0f
               ? blockMetadata(
                     world.getBlock(getBlockPosBelowThatAffectsMyMovement(world)))
                     .speedFactor
               : speedFactor;
  }
  return speedFactor;
}
void Entity::makeStuckInBlock(const BlockState &, Vec3 multiplier) {
  resetFallDistance();
  stuckSpeedMultiplier_ = multiplier;
}
void Entity::onAboveBubbleColumn(World &world, bool dragDown, Pos) {
  (void)world;
  const double yd = dragDown ? std::max(-0.9, deltaMovement.y - 0.03)
                             : std::min(1.8, deltaMovement.y + 0.1);
  deltaMovement.y = yd;
}
void Entity::onInsideBubbleColumn(World &, bool dragDown) {
  const double yd = dragDown ? std::max(-0.3, deltaMovement.y - 0.03)
                             : std::min(0.7, deltaMovement.y + 0.06);
  deltaMovement.y = yd;
  resetFallDistance();
}
namespace {
Vec3 collideWithShapes(Vec3 movement, const Aabb &box,
                       const std::vector<ShapeBox> &colliders) {
  if (colliders.empty())
    return movement;
  Vec3 resolved;
  auto step = [&](int axis, double value) {
    if (value == 0.0)
      return;
    const double result =
        collideAxis(axis, box.move(resolved.x, resolved.y, resolved.z),
                    colliders, value);
    if (axis == 0)
      resolved.x = result;
    else if (axis == 1)
      resolved.y = result;
    else
      resolved.z = result;
  };
  // Direction.axisStepOrder: Y first, then the larger horizontal component.
  step(1, movement.y);
  if (std::abs(movement.x) < std::abs(movement.z)) {
    step(2, movement.z);
    step(0, movement.x);
  } else {
    step(0, movement.x);
    step(2, movement.z);
  }
  return resolved;
}
std::vector<float> collectCandidateStepUpHeights(
    const Aabb &box, const std::vector<ShapeBox> &colliders,
    float maxStepHeight, float stepHeightToSkip) {
  std::vector<float> candidates;
  candidates.reserve(8);
  for (const auto &c : colliders) {
    for (double coord : {c.y0, c.y1}) {
      const float rel = static_cast<float>(coord - box.minY);
      if (rel >= 0.0f && rel != stepHeightToSkip && rel <= maxStepHeight) {
        if (std::find(candidates.begin(), candidates.end(), rel) ==
            candidates.end())
          candidates.push_back(rel);
      }
    }
  }
  std::sort(candidates.begin(), candidates.end());
  return candidates;
}
} // namespace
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
  if (hasSubEpsAxis && entityColliders.empty() &&
      !world.hasBlockCollision(swept, this)) {
    return {mx, my, mz};
  }

  auto resolveAxis = [&](int axis, const Aabb &curBox, double dist) -> double {
    if (dist == 0.0)
      return 0.0;
    if (!entityColliders.empty())
      dist = collideAxis(axis, curBox, entityColliders, dist);
    if (std::abs(dist) < EPS)
      return 0.0;
    return world.collideBlocksOnAxis(axis, curBox, dist, this);
  };

  Vec3 movementStep;
  movementStep.y = (my == 0.0) ? 0.0 : resolveAxis(1, box, my);
  if (std::abs(mx) < std::abs(mz)) {
    movementStep.z = resolveAxis(2, box.move(0.0, movementStep.y, 0.0), mz);
    movementStep.x =
        resolveAxis(0, box.move(0.0, movementStep.y, movementStep.z), mx);
  } else {
    movementStep.x = resolveAxis(0, box.move(0.0, movementStep.y, 0.0), mx);
    movementStep.z =
        resolveAxis(2, box.move(movementStep.x, movementStep.y, 0.0), mz);
  }

  const bool xCollision = movement.x != movementStep.x;
  const bool yCollision = movement.y != movementStep.y;
  const bool zCollision = movement.z != movementStep.z;
  const bool onGroundAfterCollision = yCollision && movement.y < 0.0;
  const float maxStep = maxUpStep();
  if (maxStep > 0.0f && (onGroundAfterCollision || onGround) &&
      (xCollision || zCollision)) {
    const Aabb groundedBox =
        onGroundAfterCollision ? box.move(0.0, movementStep.y, 0.0) : box;
    // Only use the fast full-wall rejection shortcut when every collided
    // horizontal axis still has a nonzero resolved component and there are no
    // entity/piston colliders; otherwise fall back to the exact Java 26.1
    // candidate step-up search (Entity.java:1099-1119) so entities flush
    // against a slab step up cleanly.
    const bool canUseStepUpShortcut =
        entityColliders.empty() && !world.hasMovingPistons() &&
        (!xCollision || movementStep.x != 0.0) &&
        (!zCollision || movementStep.z != 0.0) &&
        (movementStep.x != 0.0 || movementStep.z != 0.0);
    if (!canUseStepUpShortcut ||
        !world.isStepUpFullyBlocked(groundedBox, maxStep, movementStep, this)) {
      auto &colliders = movementColliders_;
      Aabb stepUpBox =
          groundedBox.expandTowards({movement.x, maxStep, movement.z});
      if (!onGroundAfterCollision)
        stepUpBox = stepUpBox.expandTowards({0.0, -1.0e-5, 0.0});
      world.collectCollisionBoxes(stepUpBox, colliders, this);
      if (entityColliderCount > 0) {
        colliders.insert(
            colliders.end(), entityColliders.begin(),
            entityColliders.begin() +
                static_cast<std::ptrdiff_t>(entityColliderCount));
      }
      world.collectWorldBorderCollisions(this, stepUpBox, colliders);
      const auto candidates = collectCandidateStepUpHeights(
          groundedBox, colliders, maxStep, static_cast<float>(movementStep.y));
      for (float h : candidates) {
        const Vec3 stepFromGround = collideWithShapes(
            {movement.x, static_cast<double>(h), movement.z}, groundedBox,
            colliders);
        if (stepFromGround.horizontalDistanceSqr() >
            movementStep.horizontalDistanceSqr()) {
          const double distToGround = box.minY - groundedBox.minY;
          return stepFromGround - Vec3{0.0, distToGround, 0.0};
        }
      }
    }
  }
  return movementStep;
}
void Entity::move(World &world, MoverType moverType, Vec3 movement) {
  if (noPhysics) {
    setPos(position + movement);
    horizontalCollision = false;
    verticalCollision = false;
    verticalCollisionBelow = false;
    minorHorizontalCollision = false;
    return;
  }
  if (moverType == MoverType::Piston) {
    movement = limitPistonMovement(world, movement);
    if (movement.x == 0 && movement.y == 0 && movement.z == 0)
      return;
  }
  if (stuckSpeedMultiplier_.lengthSqr() > 1.0e-7) {
    if (moverType != MoverType::Piston)
      movement = movement.multiply(stuckSpeedMultiplier_.x,
                                   stuckSpeedMultiplier_.y,
                                   stuckSpeedMultiplier_.z);
    stuckSpeedMultiplier_ = {};
    setDeltaMovement(0.0, 0.0, 0.0);
  }
  const Vec3 resolved = collide(world, movement);
  const double resolvedLenSqr = resolved.lengthSqr();
  if (resolvedLenSqr > EPS || (movement - resolved).lengthSqr() < EPS) {
    if (fallDistance != 0.0 && resolvedLenSqr >= 1.0) {
      const double resolvedLen = std::sqrt(resolvedLenSqr);
      const double checkDist = std::min(resolvedLen, 8.0);
      const Vec3 checkTo = position + resolved * (checkDist / resolvedLen);
      if (world.clipFallDamageResetting(position, checkTo, this).hit)
        resetFallDistance();
    }
    const Vec3 oldPos = position;
    const Vec3 nextPos = oldPos + resolved;
    if (movementThisTick_.size() >= 100) {
      const Movement first = movementThisTick_.front();
      movementThisTick_.erase(movementThisTick_.begin());
      const Movement second = movementThisTick_.front();
      movementThisTick_.front() =
          Movement{first.from, second.to, std::nullopt};
    }
    movementThisTick_.push_back(Movement{oldPos, nextPos, movement});
    setPos(nextPos);
  }
  const bool xCollision = std::abs(movement.x - resolved.x) > COLLISION_EPS;
  const bool zCollision = std::abs(movement.z - resolved.z) > COLLISION_EPS;
  horizontalCollision = xCollision || zCollision;
  if (std::abs(movement.y) > 0.0 || isLocalInstanceAuthoritative()) {
    verticalCollision = movement.y != resolved.y;
    verticalCollisionBelow = verticalCollision && movement.y < 0.0;
    setOnGroundWithMovement(world, verticalCollisionBelow, horizontalCollision,
                            resolved);
  }
  checkFallDamage(world, resolved.y, onGround);
  minorHorizontalCollision = false;
  if (horizontalCollision) {
    if (xCollision)
      deltaMovement.x = 0;
    if (zCollision)
      deltaMovement.z = 0;
  }
  const Pos effectPos = getOnPosLegacy(world);
  const BlockState effectState = world.getBlock(effectPos);
  if (verticalCollision && movement.y != resolved.y) {
    effectState.block().updateEntityMovementAfterFallOn(world, *this);
  }
  if (!isRemoved()) {
    const MovementEmission emission = getMovementEmission();
    if (emission.emitsAnything() && !isPassenger()) {
      applyMovementEmissionAndPlaySound(world, emission, resolved, effectPos,
                                        effectState);
    }
  }
  const float speedFactor = getBlockSpeedFactor(world);
  deltaMovement.x *= speedFactor;
  deltaMovement.z *= speedFactor;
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
  double speed = world.random.nextFloat() * 0.2 + 0.1;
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
  if (currentCount == 0 || accumulatedCurrent.lengthSqr() < 1.0e-5)
    return;
  Vec3 impulse = entity.isPlayer()
                     ? accumulatedCurrent * (1.0 / currentCount)
                     : accumulatedCurrent.normalize();
  const Vec3 oldMovement = entity.deltaMovement;
  impulse = impulse * scale;
  if (std::abs(oldMovement.x) < 0.003 && std::abs(oldMovement.z) < 0.003 &&
      impulse.length() < 0.0045000000000000005) {
    impulse = impulse.normalize() * 0.0045000000000000005;
  }
  entity.addDeltaMovement(impulse);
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
    tracker.height = std::max(fluidTop - entityY, tracker.height);
    if (!ignoreCurrent) {
      Vec3 flow = fluidFlow(world, pos, fs);
      if (tracker.height < 0.4)
        flow = flow * tracker.height;
      tracker.accumulateCurrent(flow);
    }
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
    wasTouchingWater = true;
    clearFire();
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
void Entity::updateSwimming() {
  if (isSwimming()) {
    setSwimming(isSprinting() && isInWater() && !isPassenger());
  } else {
    setSwimming(isSprinting() && isUnderWater() && !isPassenger());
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
  setDeltaMovement(Vec3{});
  tick(world);
  if (auto v = getVehicle())
    v->positionRider(*this);
}
Vec3 Entity::getVehicleAttachmentPoint(const Entity &) const { return {}; }
Vec3 Entity::getPassengerAttachmentPoint(const Entity &, EntityDimensions dims,
                                         float scale) const {
  return {0.0, static_cast<double>(dims.height) * static_cast<double>(scale),
          0.0};
}
Vec3 Entity::getPassengerRidingPosition(const Entity &passenger) const {
  return position + getPassengerAttachmentPoint(passenger, dimensions_, 1.0f);
}
void Entity::positionRider(Entity &passenger) {
  if (!hasPassenger(passenger))
    return;
  const Vec3 target = getPassengerRidingPosition(passenger);
  const Vec3 offset = passenger.getVehicleAttachmentPoint(*this);
  passenger.setPos(target.x - offset.x, target.y - offset.y,
                   target.z - offset.z);
}
bool Entity::startRiding(Entity &vehicle, bool force, bool sendEvent) {
  if (&vehicle == vehicle_.lock().get())
    return false;
  if (!vehicle.couldAcceptPassenger())
    return false;
  if (!vehicle.type().canSerialize)
    return false;
  for (const Entity *cursor = &vehicle; cursor != nullptr;
       cursor = cursor->vehicle_.lock().get()) {
    if (cursor == this)
      return false;
  }
  if (!force && (!canRide(vehicle) || !vehicle.canAddPassenger(*this)))
    return false;
  if (isPassenger())
    stopRiding();
  setPose(Pose::Standing);
  vehicle_ = vehicle.weak_from_this();
  hasVehicle_ = true;
  syncSectionPushState();
  vehicle.addPassenger(*this);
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
  return true;
}
void Entity::removeVehicle() {
  if (auto old = vehicle_.lock()) {
    vehicle_.reset();
    hasVehicle_ = false;
    syncSectionPushState();
    old->removePassenger(*this);
    if (!unloading_ && lastWorld_ != nullptr) {
      lastWorld_->gameEvent(GameEventId::EntityDismount, old->position,
                            GameEventContext::of(this));
    }
  } else {
    hasVehicle_ = false;
    syncSectionPushState();
  }
}
void Entity::stopRiding() { removeVehicle(); }
Vec3 Entity::getDismountLocationForPassenger(
    World &world, LivingEntity &passenger) const {
  (void)world;
  (void)passenger;
  return {position.x, boundingBox().maxY, position.z};
}
void Entity::ejectPassengers() {
  for (std::size_t i = passengers_.size(); i > 0; --i) {
    if (auto p = passengers_[i - 1].lock())
      p->stopRiding();
  }
  passengers_.clear();
  hasPassengers_ = false;
  syncSectionPushState();
}
void Entity::unRide() {
  if (isVehicle())
    ejectPassengers();
  if (isPassenger())
    stopRiding();
}
void Entity::addPassenger(Entity &passenger) {
  if (passenger.vehicle_.lock().get() != this)
    throw std::logic_error("Use x.startRiding(y), not y.addPassenger(x)");
  if (passengers_.empty()) {
    passengers_.push_back(passenger.weak_from_this());
    hasPassengers_ = true;
    syncSectionPushState();
    return;
  }
  auto first = getFirstPassenger();
  if (passenger.isPlayer() && (!first || !first->isPlayer()))
    passengers_.insert(passengers_.begin(), passenger.weak_from_this());
  else
    passengers_.push_back(passenger.weak_from_this());
  hasPassengers_ = true;
  syncSectionPushState();
}
void Entity::removePassenger(Entity &passenger) {
  if (passenger.vehicle_.lock().get() == this)
    throw std::logic_error("Use x.stopRiding(y), not y.removePassenger(x)");
  passengers_.erase(
      std::remove_if(passengers_.begin(), passengers_.end(),
                     [&](const std::weak_ptr<Entity> &w) {
                       auto s = w.lock();
                       return !s || s.get() == &passenger;
                     }),
      passengers_.end());
  hasPassengers_ = !passengers_.empty();
  syncSectionPushState();
  passenger.boardingCooldown = kBoardingCooldown;
}
std::vector<std::shared_ptr<Entity>> Entity::getPassengers() const {
  std::vector<std::shared_ptr<Entity>> out;
  out.reserve(passengers_.size());
  for (const auto &w : passengers_) {
    if (auto s = w.lock(); s && !s->isRemoved())
      out.push_back(std::move(s));
  }
  return out;
}
std::shared_ptr<Entity> Entity::getFirstPassenger() const {
  for (const auto &w : passengers_) {
    if (auto s = w.lock(); s && !s->isRemoved())
      return s;
  }
  return {};
}
Entity &Entity::getRootVehicle() {
  Entity *cursor = this;
  while (auto v = cursor->vehicle_.lock()) {
    cursor = v.get();
  }
  return *cursor;
}
const Entity &Entity::getRootVehicle() const {
  const Entity *cursor = this;
  while (auto v = cursor->vehicle_.lock()) {
    cursor = v.get();
  }
  return *cursor;
}
bool Entity::hasPassenger(const Entity &e) const {
  for (const auto &w : passengers_) {
    if (auto s = w.lock(); s.get() == &e)
      return true;
  }
  return false;
}
bool Entity::hasIndirectPassenger(const Entity &e) const {
  if (hasPassenger(e))
    return true;
  for (const auto &w : passengers_) {
    if (auto s = w.lock(); s && s->hasIndirectPassenger(e))
      return true;
  }
  return false;
}
int Entity::countPlayerPassengers() const {
  int count = 0;
  for (const auto &w : passengers_) {
    if (auto s = w.lock(); s && !s->isRemoved()) {
      if (s->isPlayer())
        ++count;
      count += s->countPlayerPassengers();
    }
  }
  return count;
}

Vec3 Entity::getLookAngle() const {
  constexpr double kDegToRad = std::numbers::pi / 180.0;
  const double xRot = static_cast<double>(pitch) * kDegToRad;
  const double yRot = -static_cast<double>(yaw) * kDegToRad;
  const double cosX = std::cos(xRot);
  return Vec3{std::sin(yRot) * cosX, -std::sin(xRot), std::cos(yRot) * cosX};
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
    leashData_.emplace();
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

  if (onLeashChanged && oldHolder.get() != &holder)
    onLeashChanged(*this, &holder);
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

  if (onLeashChanged && hadLink)
    onLeashChanged(*this, nullptr);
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
      for (const auto &ent : world.entities) {
        if (ent && !ent->isRemoved() && ent->uuid == targetUuid) {
          resolved = ent.get();
          break;
        }
      }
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
