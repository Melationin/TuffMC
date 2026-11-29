#pragma once
/// @file sculk_entities.hpp
/// @brief 26.1 SculkSpreader, SculkSensorBlockEntity, CalibratedSculkSensorBlockEntity,
/// SculkShriekerBlockEntity, and SculkCatalystBlockEntity (zero-vtable).

#include "redstone/core/codec.hpp"
#include "redstone/world/block/entity/block_entity.hpp"
#include "redstone/world/level/gameevent/vibration_system.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace redstone {

class Entity;
class Random;
class ServerPlayer;
class World;

/// Mirrors `SculkSpreader.ChargeCursor`.
struct SculkChargeCursor {
  static constexpr int kMaxCursorDecayDelay = 1;

  Pos pos{};
  int charge = 0;
  int updateDelay = 0;
  int decayDelay = 1;
  /// Bitmask of `Direction` (`1 << static_cast<int>(dir)`), absent if uninitialized.
  std::optional<std::uint8_t> facingsMask;

  SculkChargeCursor() = default;
  SculkChargeCursor(Pos startPos, int initialCharge) noexcept
      : pos(startPos), charge(initialCharge), updateDelay(0),
        decayDelay(kMaxCursorDecayDelay) {}

  friend bool operator==(const SculkChargeCursor &,
                         const SculkChargeCursor &) = default;
};

namespace codec {
template <> struct NbtCodec<SculkChargeCursor> {
  static nbt::Tag encode(const SculkChargeCursor &value);
  static CodecResult<SculkChargeCursor> decode(const nbt::Tag &tag);
};
} // namespace codec

/// Mirrors `net.minecraft.world.level.block.SculkSpreader`.
struct SculkSpreader {
  static constexpr int kMaxGrowthRateRadius = 24;
  static constexpr int kMaxCharge = 1000;
  static constexpr int kMaxCursors = 32;
  static constexpr int kShriekerPlacementRate = 11;
  static constexpr int kMaxCursorDistance = 1024;

  bool isWorldGeneration = false;
  std::string replaceableBlocksTag = "minecraft:sculk_replaceable";
  int growthSpawnCost = 10;
  int noGrowthRadius = 4;
  int chargeDecayRate = 10;
  int additionalDecayRate = 5;
  std::vector<SculkChargeCursor> cursors;

  static SculkSpreader createLevelSpreader();
  static SculkSpreader createWorldGenSpreader();

  void clear() noexcept { cursors.clear(); }
  void addCursors(Pos startPos, int charge);
  void addCursor(SculkChargeCursor cursor);
  void load(const nbt::Tag &compound);
  void save(nbt::Tag &compound) const;
  void updateCursors(World &world, Pos originPos, Random &random,
                     bool spreadVeins);
};

/// Non-polymorphic `SculkSensorBlockEntity` (also serves as base of `CalibratedSculkSensorBlockEntity`).
struct SculkSensorBlockEntity : BlockEntity {
  SculkSensorBlockEntity() : BlockEntity(BlockEntityType::SculkSensor) {}
  explicit SculkSensorBlockEntity(Pos pos, BlockState cachedState = {}) noexcept
      : BlockEntity(BlockEntityType::SculkSensor, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::SculkSensor ||
           t == BlockEntityType::CalibratedSculkSensor;
  }

  bool isCalibrated() const noexcept {
    return type == BlockEntityType::CalibratedSculkSensor;
  }

  VibrationUserCallbacks makeVibrationUser();

  VibrationData vibrationData;
  int lastVibrationFrequency = 0;
  GameEventListenerHandle listenerHandle{};

protected:
  SculkSensorBlockEntity(BlockEntityType typeIn, Pos pos,
                         BlockState cachedState) noexcept
      : BlockEntity(typeIn, pos, cachedState) {}
};

struct CalibratedSculkSensorBlockEntity final : SculkSensorBlockEntity {
  CalibratedSculkSensorBlockEntity()
      : SculkSensorBlockEntity(BlockEntityType::CalibratedSculkSensor, Pos{},
                               BlockState{}) {}
  explicit CalibratedSculkSensorBlockEntity(
      Pos pos, BlockState cachedState = {}) noexcept
      : SculkSensorBlockEntity(BlockEntityType::CalibratedSculkSensor, pos,
                               cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::CalibratedSculkSensor;
  }
};

struct SculkShriekerBlockEntity final : BlockEntity {
  static constexpr int kShriekingTicks = 90;
  static constexpr int kDarknessRadius = 40;

  SculkShriekerBlockEntity() : BlockEntity(BlockEntityType::SculkShrieker) {}
  explicit SculkShriekerBlockEntity(Pos pos,
                                    BlockState cachedState = {}) noexcept
      : BlockEntity(BlockEntityType::SculkShrieker, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::SculkShrieker;
  }

  VibrationUserCallbacks makeVibrationUser();

  static ServerPlayer *tryGetPlayer(World &world, Entity *sourceEntity);
  void tryShriek(World &world, ServerPlayer *player);
  void tryRespond(World &world);
  void tryRespond(World &world, const BlockState &state);

  int warningLevel = 0;
  VibrationData vibrationData;
  GameEventListenerHandle listenerHandle{};
};

struct SculkCatalystBlockEntity final : BlockEntity {
  static constexpr int kPulseTicks = 8;

  SculkCatalystBlockEntity()
      : BlockEntity(BlockEntityType::SculkCatalyst),
        spreader(SculkSpreader::createLevelSpreader()) {}
  explicit SculkCatalystBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::SculkCatalyst, pos, cachedState),
        spreader(SculkSpreader::createLevelSpreader()) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::SculkCatalyst;
  }

  SculkSpreader spreader;
  GameEventListenerHandle listenerHandle{};
};

static_assert(!std::is_polymorphic_v<SculkSensorBlockEntity>);
static_assert(!std::is_polymorphic_v<CalibratedSculkSensorBlockEntity>);
static_assert(!std::is_polymorphic_v<SculkShriekerBlockEntity>);
static_assert(!std::is_polymorphic_v<SculkCatalystBlockEntity>);

// Shared Sculk sensor & vein helpers used by both BlockEntities and Block behaviours.
bool sculkSensorCanActivate(const BlockState &state) noexcept;
void activateSculkSensor(World &world, Pos pos, const BlockState &state,
                         Entity *sourceEntity, int calculatedPower,
                         int vibrationFrequency);
void sculkSensorStepOn(World &world, Pos pos, const BlockState &onState,
                       Entity &entity);
void sculkShriekerStepOn(World &world, Pos pos, const BlockState &onState,
                         Entity &entity);
bool sculkVeinCanAttachTo(World &world, Pos pos, Direction dirToNeighbour);
bool sculkVeinHasFace(const BlockState &state, Direction dir) noexcept;

} // namespace redstone
