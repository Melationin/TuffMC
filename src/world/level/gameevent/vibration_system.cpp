#include "tuff/world/level/gameevent/vibration_system.hpp"

#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>

namespace tuff {
namespace detail {
World *currentVibrationTickWorld() noexcept;
} // namespace detail

namespace {
thread_local World *gCurrentVibrationWorld = nullptr;

using entity_codec::EntityUuid;

Pos blockPosContaining(Vec3 v) noexcept {
  return Pos{static_cast<int>(std::floor(v.x)),
             static_cast<int>(std::floor(v.y)),
             static_cast<int>(std::floor(v.z))};
}

double mthLerp(double delta, double start, double end) noexcept {
  return start + delta * (end - start);
}

int mthSign(double v) noexcept {
  return v == 0.0 ? 0 : (v > 0.0 ? 1 : -1);
}

double mthFrac(double v) noexcept {
  return v - std::floor(v);
}

float distanceBetweenInBlocks(Pos origin, Pos dest) noexcept {
  const double dx = static_cast<double>(origin.x) - static_cast<double>(dest.x);
  const double dy = static_cast<double>(origin.y) - static_cast<double>(dest.y);
  const double dz = static_cast<double>(origin.z) - static_cast<double>(dest.z);
  return static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz));
}

bool shouldReplaceVibration(const VibrationSelector::Candidate &prev,
                            const VibrationInfo &next,
                            std::int64_t tickTime) noexcept {
  if (tickTime != prev.tick)
    return false;
  if (next.distance < prev.info.distance)
    return true;
  if (next.distance > prev.info.distance)
    return false;
  return gameEventFrequency(next.gameEvent) >
         gameEventFrequency(prev.info.gameEvent);
}

bool blocksVibrationRay(const World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  return world.hasBlockTag(state, "minecraft:occludes_vibration_signals")
      .value_or(false);
}

/// Exact 26.1 `BlockGetter.traverseBlocks` 3D DDA returning true iff any visited
/// block satisfies `blocksVibrationRay`.
bool isOccludingBlockInLine(const World &world, Vec3 from, Vec3 to) {
  if (from.x == to.x && from.y == to.y && from.z == to.z)
    return false;

  const double toX = mthLerp(-1.0e-7, to.x, from.x);
  const double toY = mthLerp(-1.0e-7, to.y, from.y);
  const double toZ = mthLerp(-1.0e-7, to.z, from.z);
  const double fromX = mthLerp(-1.0e-7, from.x, to.x);
  const double fromY = mthLerp(-1.0e-7, from.y, to.y);
  const double fromZ = mthLerp(-1.0e-7, from.z, to.z);

  int currentBlockX = static_cast<int>(std::floor(fromX));
  int currentBlockY = static_cast<int>(std::floor(fromY));
  int currentBlockZ = static_cast<int>(std::floor(fromZ));

  if (blocksVibrationRay(world,
                         Pos{currentBlockX, currentBlockY, currentBlockZ})) {
    return true;
  }

  const double dx = toX - fromX;
  const double dy = toY - fromY;
  const double dz = toZ - fromZ;
  const int signX = mthSign(dx);
  const int signY = mthSign(dy);
  const int signZ = mthSign(dz);
  constexpr double kMaxDouble = std::numeric_limits<double>::max();
  const double tDeltaX = signX == 0 ? kMaxDouble : signX / dx;
  const double tDeltaY = signY == 0 ? kMaxDouble : signY / dy;
  const double tDeltaZ = signZ == 0 ? kMaxDouble : signZ / dz;
  double tX = tDeltaX * (signX > 0 ? 1.0 - mthFrac(fromX) : mthFrac(fromX));
  double tY = tDeltaY * (signY > 0 ? 1.0 - mthFrac(fromY) : mthFrac(fromY));
  double tZ = tDeltaZ * (signZ > 0 ? 1.0 - mthFrac(fromZ) : mthFrac(fromZ));

  while (tX <= 1.0 || tY <= 1.0 || tZ <= 1.0) {
    if (tX < tY) {
      if (tX < tZ) {
        currentBlockX += signX;
        tX += tDeltaX;
      } else {
        currentBlockZ += signZ;
        tZ += tDeltaZ;
      }
    } else if (tY < tZ) {
      currentBlockY += signY;
      tY += tDeltaY;
    } else {
      currentBlockZ += signZ;
      tZ += tDeltaZ;
    }

    if (blocksVibrationRay(world,
                           Pos{currentBlockX, currentBlockY, currentBlockZ})) {
      return true;
    }
  }

  return false;
}

std::shared_ptr<Entity> findEntityByUuid(World &world,
                                         const EntityUuid &uuid) {
  for (const auto &ptr : world.entities) {
    if (ptr && ptr->uuid == uuid)
      return ptr;
  }
  return nullptr;
}

bool areAdjacentChunksTicking(const World &world, Pos listenerPos) {
  const int cx = listenerPos.x >> 4;
  const int cz = listenerPos.z >> 4;
  const auto &tickReady = world.observers().blockTickPositionReady;

  for (int x = cx - 1; x <= cx + 1; ++x) {
    for (int z = cz - 1; z <= cz + 1; ++z) {
      if (!world.isChunkLoaded(x, z))
        return false;
      if (tickReady && !tickReady(Pos{x * 16, world.minY(), z * 16}))
        return false;
    }
  }
  return true;
}

nbt::Tag encodeUuid(const EntityUuid &uuid) {
  return nbt::Tag::makeIntArray(
      std::vector<std::int32_t>(uuid.begin(), uuid.end()));
}

codec::CodecResult<EntityUuid> decodeUuid(const nbt::Tag &tag,
                                          std::string_view fieldName) {
  if (!tag.isIntArray() || tag.asInts().size() != 4) {
    return codec::CodecResult<EntityUuid>::fail(
        codec::CodecErrorCode::InvalidType,
        std::string(fieldName) + " must be a 4-int array");
  }
  const auto &ints = tag.asInts();
  return codec::CodecResult<EntityUuid>::ok(
      EntityUuid{ints[0], ints[1], ints[2], ints[3]});
}

void scheduleVibration(World &world, VibrationData &data, GameEventId event,
                       const GameEventContext &ctx, Vec3 origin, Vec3 dest) {
  const float dist = static_cast<float>((origin - dest).length());
  VibrationInfo info =
      VibrationInfo::fromEntity(event, dist, origin, ctx.sourceEntity);
  if (!info.projectileOwnerUuid) {
    if (const auto *proj = dynamic_cast<const Projectile *>(ctx.sourceEntity)) {
      if (Entity *owner = proj->getOwner(world);
          owner && owner->uuid != entity_codec::EntityUuid{}) {
        info.projectileOwnerUuid = owner->uuid;
      }
    }
  }
  data.selectionStrategy.addCandidate(std::move(info), world.gameTime());
}

} // namespace

VibrationInfo VibrationInfo::fromEntity(GameEventId event, float dist,
                                        Vec3 position, Entity *sourceEntity) {
  VibrationInfo info;
  info.gameEvent = event;
  info.distance = dist;
  info.pos = position;
  if (sourceEntity) {
    info.uuid = sourceEntity->uuid;
    if (const auto *proj = dynamic_cast<const Projectile *>(sourceEntity);
        proj && proj->ownerUuid() != entity_codec::EntityUuid{}) {
      info.projectileOwnerUuid = proj->ownerUuid();
    }
    info.entity = sourceEntity->weak_from_this();
  }
  return info;
}

std::shared_ptr<Entity> VibrationInfo::getEntity(World &world) const {
  if (auto locked = entity.lock())
    return locked;
  if (uuid)
    return findEntityByUuid(world, *uuid);
  return nullptr;
}

std::shared_ptr<Entity> VibrationInfo::getProjectileOwner(World &world) const {
  if (auto src = getEntity(world)) {
    if (const auto *proj = dynamic_cast<const Projectile *>(src.get())) {
      if (Entity *owner = proj->getOwner(world)) {
        if (auto sharedOwner = owner->weak_from_this().lock())
          return sharedOwner;
        if (owner->uuid != entity_codec::EntityUuid{})
          return findEntityByUuid(world, owner->uuid);
      }
    }
  }
  if (projectileOwnerUuid)
    return findEntityByUuid(world, *projectileOwnerUuid);
  return nullptr;
}

void VibrationSelector::addCandidate(VibrationInfo newVibration,
                                     std::int64_t tickTime) {
  if (!currentVibrationData ||
      shouldReplaceVibration(*currentVibrationData, newVibration, tickTime)) {
    currentVibrationData = Candidate{std::move(newVibration), tickTime};
  }
}

std::optional<VibrationInfo>
VibrationSelector::chosenCandidate(std::int64_t time) const {
  if (!currentVibrationData || currentVibrationData->tick >= time)
    return std::nullopt;
  return currentVibrationData->info;
}

std::optional<Vec3>
VibrationUserCallbacks::resolvePosition(const World &world) const {
  if (positionFn)
    return positionFn(world, userData);
  return Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
}

int VibrationUserCallbacks::computeTravelTime(float distance) const noexcept {
  if (calculateTravelTimeInTicks)
    return calculateTravelTimeInTicks(distance);
  return static_cast<int>(std::floor(distance));
}

int vibrationRedstoneStrengthForDistance(float distance,
                                         int listenerRadius) noexcept {
  if (listenerRadius <= 0)
    return 1;
  const double powerScale = 15.0 / static_cast<double>(listenerRadius);
  return std::max(1, 15 - static_cast<int>(std::floor(
                              powerScale * static_cast<double>(distance))));
}

bool isVibrationValid(const World &world, GameEventId event,
                      const GameEventContext &ctx,
                      GameEventTag listenableTag) {
  // TODO(S3A-R-P1-10): query datapack-loaded `tags/game_event` from
  // `world.tagBundle()` once `WorldTagBundle` supports game_event tags
  // (`VibrationSystem.java:380-419`).
  if (!gameEventHasTag(event, listenableTag))
    return false;

  if (Entity *sourceEntity = ctx.sourceEntity) {
    if (sourceEntity->isSpectator())
      return false;
    if (sourceEntity->isDescending() &&
        gameEventHasTag(event, GameEventTag::IgnoreVibrationsSneaking)) {
      // TODO: CriteriaTriggers.AVOID_VIBRATION for sneaking ServerPlayer when advancements exist.
      return false;
    }
    if (sourceEntity->dampensVibrations())
      return false;
  }

  if (ctx.affectedState) {
    if (world.hasBlockTag(*ctx.affectedState, "minecraft:dampens_vibrations")
            .value_or(false)) {
      return false;
    }
  }

  return true;
}

bool isVibrationOccluded(const World &world, Vec3 origin, Vec3 dest) {
  const Vec3 from{std::floor(origin.x) + 0.5, std::floor(origin.y) + 0.5,
                  std::floor(origin.z) + 0.5};
  const Vec3 to{std::floor(dest.x) + 0.5, std::floor(dest.y) + 0.5,
                std::floor(dest.z) + 0.5};

  constexpr double kNudge = static_cast<double>(1.0e-5f);
  constexpr std::array<Vec3, 6> kOffsets = {{
      {0.0, -kNudge, 0.0},
      {0.0, kNudge, 0.0},
      {0.0, 0.0, -kNudge},
      {0.0, 0.0, kNudge},
      {-kNudge, 0.0, 0.0},
      {kNudge, 0.0, 0.0},
  }};

  for (const Vec3 &offset : kOffsets) {
    const Vec3 nudged = from + offset;
    if (!isOccludingBlockInLine(world, nudged, to))
      return false;
  }
  return true;
}

bool handleVibrationGameEvent(World &world, VibrationData &data,
                              const VibrationUserCallbacks &user,
                              GameEventId event, Vec3 sourcePos,
                              const GameEventContext &ctx) {
  if (data.currentVibration)
    return false;
  if (!isVibrationValid(world, event, ctx, user.listenableTag))
    return false;

  const std::optional<Vec3> listenerSourcePos = user.resolvePosition(world);
  if (!listenerSourcePos)
    return false;

  const Vec3 destination = *listenerSourcePos;
  const Pos sourceBlockPos = blockPosContaining(sourcePos);
  if (user.canReceiveVibration &&
      !user.canReceiveVibration(world, sourceBlockPos, event, ctx,
                                user.userData)) {
    return false;
  }
  if (isVibrationOccluded(world, sourcePos, destination))
    return false;

  scheduleVibration(world, data, event, ctx, sourcePos, destination);
  return true;
}

void forceScheduleVibration(World &world, VibrationData &data,
                            const VibrationUserCallbacks &user,
                            GameEventId event, Vec3 origin,
                            const GameEventContext &ctx) {
  if (const std::optional<Vec3> dest = user.resolvePosition(world))
    scheduleVibration(world, data, event, ctx, origin, *dest);
}

void tickVibrationSystem(World &world, VibrationData &data,
                         const VibrationUserCallbacks &user) {
  struct VibrationWorldScope {
    World *prev;
    explicit VibrationWorldScope(World &w) noexcept
        : prev(gCurrentVibrationWorld) {
      gCurrentVibrationWorld = &w;
    }
    ~VibrationWorldScope() { gCurrentVibrationWorld = prev; }
  } worldScope(world);

  if (!data.currentVibration) {
    if (auto chosen = data.selectionStrategy.chosenCandidate(world.gameTime())) {
      data.currentVibration = std::move(*chosen);
      data.travelTimeInTicks =
          user.computeTravelTime(data.currentVibration->distance);
      const Vec3 origin = data.currentVibration->pos;
      const Pos destBlock =
          user.positionFn
              ? blockPosContaining(user.resolvePosition(world).value_or(origin))
              : user.pos;
      VibrationParticlePayload payload;
      payload.isEntity = false;
      payload.blockPos = destBlock;
      payload.arrivalInTicks = data.travelTimeInTicks;
      world.sendParticles("minecraft:vibration", origin, 1,
                          Vec3{0.0, 0.0, 0.0}, 0.0f, payload);
      if (user.onDataChanged)
        user.onDataChanged(user.userData);
      data.selectionStrategy.startOver();
    }
  }

  if (data.currentVibration) {
    bool hasChanged = data.travelTimeInTicks > 0;
    if (data.reloadVibrationParticle) {
      const Vec3 origin = data.currentVibration->pos;
      const Vec3 destination = user.resolvePosition(world).value_or(origin);
      const int travelTimeInTicks = data.travelTimeInTicks;
      const int initialTravelTime =
          user.computeTravelTime(data.currentVibration->distance);
      const double alpha =
          initialTravelTime > 0
              ? 1.0 - static_cast<double>(travelTimeInTicks) /
                          static_cast<double>(initialTravelTime)
              : 1.0;
      const Vec3 reloadPos{mthLerp(alpha, origin.x, destination.x),
                           mthLerp(alpha, origin.y, destination.y),
                           mthLerp(alpha, origin.z, destination.z)};
      VibrationParticlePayload payload;
      payload.isEntity = false;
      payload.blockPos =
          user.positionFn ? blockPosContaining(destination) : user.pos;
      payload.arrivalInTicks = travelTimeInTicks;
      world.sendParticles("minecraft:vibration", reloadPos, 1,
                          Vec3{0.0, 0.0, 0.0}, 0.0f, payload);
      data.reloadVibrationParticle = false;
    }

    data.travelTimeInTicks = std::max(0, data.travelTimeInTicks - 1);
    if (data.travelTimeInTicks <= 0) {
      const Pos origin = blockPosContaining(data.currentVibration->pos);
      const Pos destination = blockPosContaining(
          user.resolvePosition(world).value_or(data.currentVibration->pos));

      if (user.requiresAdjacentChunksToBeTicking &&
          !areAdjacentChunksTicking(world, destination)) {
        hasChanged = false;
      } else {
        auto sourceEntity = data.currentVibration->getEntity(world);
        auto projectileOwner =
            data.currentVibration->getProjectileOwner(world);
        if (user.onReceiveVibration) {
          user.onReceiveVibration(
              world, origin, data.currentVibration->gameEvent,
              sourceEntity.get(), projectileOwner.get(),
              distanceBetweenInBlocks(origin, destination), user.userData);
        }
        data.currentVibration.reset();
        hasChanged = true;
      }
    }

    if (hasChanged && user.onDataChanged)
      user.onDataChanged(user.userData);
  }
}

namespace detail {
World *currentVibrationTickWorld() noexcept { return gCurrentVibrationWorld; }
} // namespace detail

namespace codec {

nbt::Tag NbtCodec<VibrationInfo>::encode(const VibrationInfo &value) {
  nbt::Tag root = nbt_util::compoundTag();
  nbt_util::putTag(root, "game_event",
                   nbt_util::strTag(std::string(gameEventSpec(value.gameEvent).name)));
  nbt_util::putTag(root, "distance", nbt_util::floatTag(value.distance));

  nbt::Tag posList = nbt::Tag::makeList(
      6, {nbt_util::doubleTag(value.pos.x), nbt_util::doubleTag(value.pos.y),
          nbt_util::doubleTag(value.pos.z)});
  nbt_util::putTag(root, "pos", std::move(posList));

  if (value.uuid)
    nbt_util::putTag(root, "source", encodeUuid(*value.uuid));
  if (value.projectileOwnerUuid) {
    nbt_util::putTag(root, "projectile_owner",
                     encodeUuid(*value.projectileOwnerUuid));
  }
  return root;
}

CodecResult<VibrationInfo>
NbtCodec<VibrationInfo>::decode(const nbt::Tag &tag) {
  if (!tag.isCompound()) {
    return CodecResult<VibrationInfo>::fail(CodecErrorCode::InvalidType,
                                            "VibrationInfo must be compound");
  }

  const auto eventName = nbt_util::getString(tag, "game_event");
  if (!eventName) {
    return CodecResult<VibrationInfo>::fail(CodecErrorCode::Missing,
                                            "missing game_event");
  }
  const auto eventId = gameEventByName(*eventName);
  if (!eventId) {
    return CodecResult<VibrationInfo>::fail(
        CodecErrorCode::InvalidValue,
        "unknown game_event: " + std::string(*eventName));
  }

  const auto dist = nbt_util::getReal(tag, "distance");
  if (!dist || !std::isfinite(*dist) || *dist < 0.0) {
    return CodecResult<VibrationInfo>::fail(CodecErrorCode::InvalidValue,
                                            "invalid distance");
  }

  const nbt::Tag *posTag = nbt_util::getField(tag, "pos");
  if (!posTag || !posTag->isList() || posTag->asList().size() != 3) {
    return CodecResult<VibrationInfo>::fail(CodecErrorCode::InvalidType,
                                            "pos must be 3-element list");
  }
  std::array<double, 3> coords{};
  const auto &posItems = posTag->asList();
  for (std::size_t i = 0; i < 3; ++i) {
    const nbt::Tag &elem = posItems[i];
    if (elem.isFloat() || elem.isDouble()) {
      coords[i] = elem.asReal();
    } else if (elem.isInteger()) {
      coords[i] = static_cast<double>(elem.asNumber());
    } else {
      return CodecResult<VibrationInfo>::fail(CodecErrorCode::InvalidType,
                                              "pos element must be numeric");
    }
    if (!std::isfinite(coords[i])) {
      return CodecResult<VibrationInfo>::fail(CodecErrorCode::InvalidValue,
                                              "pos coordinate must be finite");
    }
  }

  VibrationInfo out(*eventId, static_cast<float>(*dist),
                    Vec3{coords[0], coords[1], coords[2]});

  if (const nbt::Tag *srcTag = nbt_util::getField(tag, "source")) {
    auto parsed = decodeUuid(*srcTag, "source");
    if (!parsed)
      return CodecResult<VibrationInfo>::fail(parsed.code(),
                                              parsed.error().message);
    out.uuid = parsed.value();
  }
  if (const nbt::Tag *ownerTag = nbt_util::getField(tag, "projectile_owner")) {
    auto parsed = decodeUuid(*ownerTag, "projectile_owner");
    if (!parsed)
      return CodecResult<VibrationInfo>::fail(parsed.code(),
                                              parsed.error().message);
    out.projectileOwnerUuid = parsed.value();
  }

  return CodecResult<VibrationInfo>::ok(std::move(out));
}

nbt::Tag NbtCodec<VibrationSelector>::encode(const VibrationSelector &value) {
  nbt::Tag root = nbt_util::compoundTag();
  if (value.currentVibrationData) {
    nbt_util::putTag(
        root, "event",
        NbtCodec<VibrationInfo>::encode(value.currentVibrationData->info));
    nbt_util::putTag(root, "tick",
                     nbt_util::longTag(value.currentVibrationData->tick));
  } else {
    nbt_util::putTag(root, "tick", nbt_util::longTag(-1));
  }
  return root;
}

CodecResult<VibrationSelector>
NbtCodec<VibrationSelector>::decode(const nbt::Tag &tag) {
  if (!tag.isCompound()) {
    return CodecResult<VibrationSelector>::fail(
        CodecErrorCode::InvalidType, "VibrationSelector must be compound");
  }

  const auto tick = nbt_util::getInt(tag, "tick");
  if (!tick) {
    return CodecResult<VibrationSelector>::fail(CodecErrorCode::Missing,
                                                "missing tick");
  }

  VibrationSelector out;
  if (const nbt::Tag *eventTag = nbt_util::getField(tag, "event")) {
    auto decoded = NbtCodec<VibrationInfo>::decode(*eventTag);
    if (!decoded) {
      return CodecResult<VibrationSelector>::fail(decoded.code(),
                                                  decoded.error().message);
    }
    out.currentVibrationData =
        VibrationSelector::Candidate{std::move(decoded.value()), *tick};
  }
  return CodecResult<VibrationSelector>::ok(std::move(out));
}

nbt::Tag NbtCodec<VibrationData>::encode(const VibrationData &value) {
  nbt::Tag root = nbt_util::compoundTag();
  if (value.currentVibration) {
    nbt_util::putTag(root, "event",
                     NbtCodec<VibrationInfo>::encode(*value.currentVibration));
  }
  nbt_util::putTag(root, "selector",
                   NbtCodec<VibrationSelector>::encode(value.selectionStrategy));
  nbt_util::putTag(root, "event_delay",
                   nbt_util::int32Tag(std::max(0, value.travelTimeInTicks)));
  return root;
}

CodecResult<VibrationData>
NbtCodec<VibrationData>::decode(const nbt::Tag &tag) {
  if (!tag.isCompound()) {
    return CodecResult<VibrationData>::fail(CodecErrorCode::InvalidType,
                                            "VibrationData must be compound");
  }

  const nbt::Tag *selectorTag = nbt_util::getField(tag, "selector");
  if (!selectorTag) {
    return CodecResult<VibrationData>::fail(CodecErrorCode::Missing,
                                            "missing selector");
  }
  auto selector = NbtCodec<VibrationSelector>::decode(*selectorTag);
  if (!selector) {
    return CodecResult<VibrationData>::fail(selector.code(),
                                            selector.error().message);
  }

  VibrationData out;
  out.selectionStrategy = std::move(selector.value());
  out.reloadVibrationParticle = true;

  if (const nbt::Tag *eventTag = nbt_util::getField(tag, "event")) {
    auto info = NbtCodec<VibrationInfo>::decode(*eventTag);
    if (!info) {
      return CodecResult<VibrationData>::fail(info.code(),
                                              info.error().message);
    }
    out.currentVibration = std::move(info.value());
  }

  if (const nbt::Tag *delayTag = nbt_util::getField(tag, "event_delay")) {
    if (!delayTag->isInteger() || delayTag->asNumber() < 0) {
      return CodecResult<VibrationData>::fail(
          CodecErrorCode::InvalidValue, "event_delay must be non-negative int");
    }
    out.travelTimeInTicks = static_cast<int>(delayTag->asNumber());
  } else {
    out.travelTimeInTicks = 0;
  }

  return CodecResult<VibrationData>::ok(std::move(out));
}

} // namespace codec

} // namespace tuff
