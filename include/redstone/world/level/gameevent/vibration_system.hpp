#pragma once
/// @file vibration_system.hpp
/// @brief 26.1 VibrationSystem core: VibrationInfo, VibrationSelector, VibrationData,
/// NbtCodec specializations, 6-ray DDA occlusion, validity filtering, and ticker.
/// Belongs to `redstone_core`; must not include any network/protocol headers.

#include "redstone/core/codec.hpp"
#include "redstone/world/entity/entity_codec.hpp"
#include "redstone/world/level/gameevent/game_event.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace redstone {

inline constexpr std::string_view kVibrationDataNbtKey = "listener";

/// Mirrors `net.minecraft.world.level.gameevent.vibrations.VibrationInfo`.
struct VibrationInfo {
  GameEventId gameEvent = GameEventId::BlockActivate;
  float distance = 0.0f;
  Vec3 pos{};
  std::optional<entity_codec::EntityUuid> uuid;
  std::optional<entity_codec::EntityUuid> projectileOwnerUuid;
  std::weak_ptr<Entity> entity;

  VibrationInfo() = default;
  VibrationInfo(GameEventId event, float dist, Vec3 position,
                std::optional<entity_codec::EntityUuid> sourceUuid = std::nullopt,
                std::optional<entity_codec::EntityUuid> ownerUuid = std::nullopt) noexcept
      : gameEvent(event), distance(dist), pos(position), uuid(sourceUuid),
        projectileOwnerUuid(ownerUuid) {}

  static VibrationInfo fromEntity(GameEventId event, float dist, Vec3 position,
                                  Entity *sourceEntity);

  std::shared_ptr<Entity> getEntity(World &world) const;
  std::shared_ptr<Entity> getProjectileOwner(World &world) const;

  friend bool operator==(const VibrationInfo &a,
                         const VibrationInfo &b) noexcept {
    return a.gameEvent == b.gameEvent && a.distance == b.distance &&
           a.pos.x == b.pos.x && a.pos.y == b.pos.y && a.pos.z == b.pos.z &&
           a.uuid == b.uuid && a.projectileOwnerUuid == b.projectileOwnerUuid;
  }
};

/// Mirrors `net.minecraft.world.level.gameevent.vibrations.VibrationSelector`.
struct VibrationSelector {
  struct Candidate {
    VibrationInfo info;
    std::int64_t tick = -1;

    friend bool operator==(const Candidate &, const Candidate &) = default;
  };

  std::optional<Candidate> currentVibrationData;

  void addCandidate(VibrationInfo newVibration, std::int64_t tickTime);
  std::optional<VibrationInfo> chosenCandidate(std::int64_t time) const;
  void startOver() noexcept { currentVibrationData.reset(); }

  friend bool operator==(const VibrationSelector &,
                         const VibrationSelector &) = default;
};

/// Mirrors `VibrationSystem.Data`.
struct VibrationData {
  std::optional<VibrationInfo> currentVibration;
  VibrationSelector selectionStrategy;
  int travelTimeInTicks = 0;
  bool reloadVibrationParticle = false;

  friend bool operator==(const VibrationData &a,
                         const VibrationData &b) noexcept {
    return a.currentVibration == b.currentVibration &&
           a.selectionStrategy == b.selectionStrategy &&
           a.travelTimeInTicks == b.travelTimeInTicks;
  }
};

/// Zero-vtable user callbacks mirroring `VibrationSystem.User`.
struct VibrationUserCallbacks {
  int radius = 8;
  Pos pos{};
  std::optional<Vec3> (*positionFn)(const World &world, void *userData) = nullptr;
  GameEventTag listenableTag = GameEventTag::Vibrations;
  bool requiresAdjacentChunksToBeTicking = false;
  int (*calculateTravelTimeInTicks)(float distance) = nullptr;
  bool (*canReceiveVibration)(World &world, Pos sourcePos, GameEventId event,
                              const GameEventContext &ctx,
                              void *userData) = nullptr;
  void (*onReceiveVibration)(World &world, Pos sourcePos, GameEventId event,
                             Entity *sourceEntity, Entity *projectileOwner,
                             float receivingDistance, void *userData) = nullptr;
  void (*onDataChanged)(void *userData) = nullptr;
  void *userData = nullptr;

  std::optional<Vec3> resolvePosition(const World &world) const;
  int computeTravelTime(float distance) const noexcept;
};

int vibrationRedstoneStrengthForDistance(float distance,
                                         int listenerRadius) noexcept;

bool isVibrationValid(const World &world, GameEventId event,
                      const GameEventContext &ctx,
                      GameEventTag listenableTag);

bool isVibrationOccluded(const World &world, Vec3 origin, Vec3 dest);

bool handleVibrationGameEvent(World &world, VibrationData &data,
                              const VibrationUserCallbacks &user,
                              GameEventId event, Vec3 sourcePos,
                              const GameEventContext &ctx);

void forceScheduleVibration(World &world, VibrationData &data,
                            const VibrationUserCallbacks &user,
                            GameEventId event, Vec3 origin,
                            const GameEventContext &ctx);

void tickVibrationSystem(World &world, VibrationData &data,
                         const VibrationUserCallbacks &user);

namespace codec {

template <> struct NbtCodec<VibrationInfo> {
  static nbt::Tag encode(const VibrationInfo &value);
  static CodecResult<VibrationInfo> decode(const nbt::Tag &tag);
};

template <> struct NbtCodec<VibrationSelector> {
  static nbt::Tag encode(const VibrationSelector &value);
  static CodecResult<VibrationSelector> decode(const nbt::Tag &tag);
};

template <> struct NbtCodec<VibrationData> {
  static nbt::Tag encode(const VibrationData &value);
  static CodecResult<VibrationData> decode(const nbt::Tag &tag);
};

} // namespace codec

} // namespace redstone
