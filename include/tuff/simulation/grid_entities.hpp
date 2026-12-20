#pragma once
// 独立网格世界轻量实体、移动活塞方块实体与爆炸核心（零 World / Mob / Loot / tuff_core 依赖）：
// 复用 E1–E4 已解耦的 `EntityTickList`、`CollisionKernel`、`EntitySpatialIndex` 与
// `simple_entity_kernels`，为 `FixedGridWorld` 补齐 800x800 世吞所需的
// `GridPistonEntity`、`Minecart`、`PrimedTnt`、`FallingBlock` 与 26.1 爆炸算法。
#include "tuff/core/flat_hash_map.hpp"
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/blocks/dripstone_core.hpp"
#include "tuff/simulation/collision_kernel.hpp"
#include "tuff/simulation/containers/hopper_core.hpp"
#include "tuff/simulation/entity_spatial_index.hpp"
#include "tuff/simulation/entity_tick_list.hpp"
#include "tuff/simulation/piston_core.hpp"
#include "tuff/simulation/rail_core.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/simulation/simple_entity_kernels.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tuff {

// 兼容 `java.util.Random`（与 `tuff::Random` 逐比特一致）的 48 位 LCG 随机数源。
class GridRandom {
public:
  explicit GridRandom(std::int64_t seed = 0) noexcept { setSeed(seed); }

  void setSeed(std::int64_t seed) noexcept {
    state_ = (static_cast<std::uint64_t>(seed) ^ 0x5deece66dULL) &
             ((1ULL << 48) - 1);
    haveNextNextGaussian_ = false;
    nextNextGaussian_ = 0.0;
  }

  int nextInt() noexcept { return static_cast<std::int32_t>(next(32)); }

  int nextInt(int bound) {
    if (bound <= 0)
      throw std::invalid_argument("GridRandom::nextInt bound must be positive");
    if ((bound & -bound) == bound)
      return static_cast<int>((static_cast<std::uint64_t>(bound) * next(31)) >>
                              31);
    int bits, value;
    do {
      bits = static_cast<int>(next(31));
      value = bits % bound;
    } while (static_cast<std::int32_t>(
                 static_cast<std::uint32_t>(bits) -
                 static_cast<std::uint32_t>(value) +
                 static_cast<std::uint32_t>(bound - 1)) < 0);
    return value;
  }

  float nextFloat() noexcept {
    return static_cast<float>(next(24)) / static_cast<float>(1 << 24);
  }

  double nextDouble() noexcept {
    const std::uint64_t hi = next(26);
    const std::uint64_t lo = next(27);
    return static_cast<double>((hi << 27) + lo) /
           static_cast<double>(1ULL << 53);
  }

  double nextGaussian() noexcept {
    if (haveNextNextGaussian_) {
      haveNextNextGaussian_ = false;
      return nextNextGaussian_;
    }
    double x = 0.0;
    double y = 0.0;
    double radiusSquared = 0.0;
    do {
      x = 2.0 * nextDouble() - 1.0;
      y = 2.0 * nextDouble() - 1.0;
      radiusSquared = x * x + y * y;
    } while (radiusSquared >= 1.0 || radiusSquared == 0.0);
    const double multiplier =
        std::sqrt(-2.0 * std::log(radiusSquared) / radiusSquared);
    nextNextGaussian_ = y * multiplier;
    haveNextNextGaussian_ = true;
    return x * multiplier;
  }

private:
  std::uint32_t next(int bits) noexcept {
    state_ = (state_ * 0x5deece66dULL + 0xbULL) & ((1ULL << 48) - 1);
    return static_cast<std::uint32_t>(state_ >> (48 - bits));
  }

  std::uint64_t state_ = 0;
  double nextNextGaussian_ = 0.0;
  bool haveNextNextGaussian_ = false;
};

// 独立网格世界的移动活塞方块实体（字段与 `PistonMovingBlockEntity` 保持一致）。
struct GridPistonEntity {
  Pos pos{};
  BlockState movedState;
  Direction direction = Direction::Down;
  bool extending = false;
  bool source = false;
  float progress = 0.0f;
  float progressO = 0.0f;
  long long lastTicked = -1;
  bool removed = false;

  bool isLive() const noexcept { return !removed; }
  Direction movementDirection() const noexcept {
    return extending ? direction : opposite(direction);
  }
  float extendedProgress() const noexcept {
    return extending ? progress - 1.0f : 1.0f - progress;
  }
};

struct GridPistonTickerSlot {
  Pos pos{};
  std::shared_ptr<GridPistonEntity> entity;
  bool removed = false;
};

struct GridHopperTickerSlot {
  Pos pos{};
  bool removed = false;
};

struct GridCrafterTickerSlot {
  Pos pos{};
  bool removed = false;
};

struct GridFurnaceTickerSlot {
  Pos pos{};
  bool removed = false;
};

enum class GridBlockEntityTickerKind : std::uint8_t {
  Piston,
  Hopper,
  Crafter,
  Furnace,
};

struct GridUnifiedBlockEntityTicker {
  GridBlockEntityTickerKind kind = GridBlockEntityTickerKind::Piston;
  GridPistonTickerSlot *piston = nullptr;
  GridHopperTickerSlot *hopper = nullptr;
  GridCrafterTickerSlot *crafter = nullptr;
  GridFurnaceTickerSlot *furnace = nullptr;
};

struct GridBlockEntityTickerManager {
  std::vector<GridUnifiedBlockEntityTicker> unifiedBlockEntityTickers;
  std::vector<GridUnifiedBlockEntityTicker> pendingUnifiedBlockEntityTickers;
  bool tickingUnifiedBlockEntities = false;
  bool hasDeadBlockEntityTickers = false;

  void enqueueUnifiedTicker(GridUnifiedBlockEntityTicker entry) {
    (tickingUnifiedBlockEntities ? pendingUnifiedBlockEntityTickers
                                 : unifiedBlockEntityTickers)
        .push_back(entry);
  }

  PosMap<GridPistonTickerSlot *> pistonTickerSlots;
  std::vector<std::unique_ptr<GridPistonTickerSlot>> pistonTickers;
  std::vector<std::unique_ptr<GridPistonTickerSlot>> pendingPistonTickers;
  bool tickingPistonBlockEntities = false;

  PosMap<GridHopperTickerSlot *> hopperTickerSlots;
  std::vector<std::unique_ptr<GridHopperTickerSlot>> hopperTickers;
  std::vector<std::unique_ptr<GridHopperTickerSlot>> pendingHopperTickers;
  bool tickingHopperBlockEntities = false;

  PosMap<GridCrafterTickerSlot *> crafterTickerSlots;
  std::vector<std::unique_ptr<GridCrafterTickerSlot>> crafterTickers;
  std::vector<std::unique_ptr<GridCrafterTickerSlot>> pendingCrafterTickers;
  bool tickingCrafterBlockEntities = false;

  PosMap<GridFurnaceTickerSlot *> furnaceTickerSlots;
  std::vector<std::unique_ptr<GridFurnaceTickerSlot>> furnaceTickers;
  std::vector<std::unique_ptr<GridFurnaceTickerSlot>> pendingFurnaceTickers;
  bool tickingFurnaceBlockEntities = false;
};

enum class GridEntityKind : std::uint8_t {
  Minecart = 0,
  PrimedTnt = 1,
  FallingBlock = 2,
  Item = 3,
};

struct GridEntity;
struct GridEntitySpatialTraits;
using GridEntityBucket =
    EntitySectionBucketOf<GridEntity, GridEntitySpatialTraits>;
using GridEntitySpatialStorage =
    EntitySectionStorageOf<GridEntity, GridEntitySpatialTraits>;

struct GridEntity {
  static constexpr std::uint32_t kInvalidSlotIndex =
      std::numeric_limits<std::uint32_t>::max();

  int id = 0;
  std::uint64_t spatialSectionKey = 0;
  GridEntityBucket *spatialBucket = nullptr;
  std::uint32_t spatialSlotIndex = kInvalidSlotIndex;
  GridEntityKind kind = GridEntityKind::Minecart;
  Vec3 position{};
  Vec3 oldPosition{};
  Vec3 deltaMovement{};
  double width = 0.98;
  double height = 0.7;
  double eyeHeightVal = 0.595;
  bool onGround = false;
  bool horizontalCollision = false;
  bool verticalCollision = false;
  bool verticalCollisionBelow = false;
  bool noGravity = false;
  bool removed = false;
  bool firstTick = true;
  bool onRails = false;
  int tickCount = 0;
  std::optional<Pos> mainSupportingBlockPos;
  Aabb cachedBox{};

  // Item fields
  ItemStack itemStack{};
  int pickupDelay = 0;
  int itemAge = 0;
  bool noPhysics = false;

  // Minecart fields
  float yaw = 0.0f;
  float oldYaw = 0.0f;
  float pitch = 0.0f;
  bool flipped = false;
  int hurtTime = 0;
  int hurtDir = 1;
  float damage = 0.0f;
  double fallDistance = 0.0;

  // PrimedTnt / FallingBlock fields
  int fuse = 80;
  float explosionPower = 4.0f;
  BlockState blockState = Blocks::TNT.defaultState();
  int fallTime = 0;
  bool dropItem = true;
  bool cancelDrop = false;

  static GridEntity makeMinecart(Vec3 pos) {
    GridEntity e;
    e.kind = GridEntityKind::Minecart;
    e.width = 0.98;
    e.height = 0.7;
    e.eyeHeightVal = 0.7 * 0.85;
    e.setPos(pos);
    e.oldPosition = pos;
    return e;
  }

  static GridEntity makePrimedTnt(Vec3 pos, Vec3 motion, int fuseTicks = 80) {
    GridEntity e;
    e.kind = GridEntityKind::PrimedTnt;
    e.width = 0.98;
    e.height = 0.98;
    e.eyeHeightVal = 0.15;
    e.fuse = fuseTicks;
    e.blockState = Blocks::TNT.defaultState();
    e.setPos(pos);
    e.oldPosition = pos;
    e.deltaMovement = motion;
    return e;
  }

  static GridEntity makeFallingBlock(Vec3 pos, BlockState state) {
    GridEntity e;
    e.kind = GridEntityKind::FallingBlock;
    e.width = 0.98;
    e.height = 0.98;
    e.eyeHeightVal = 0.98 * 0.85;
    e.blockState = std::move(state);
    e.setPos(pos);
    e.oldPosition = pos;
    return e;
  }

  static GridEntity makeItem(Vec3 pos, ItemStack stack, Vec3 vel = {},
                             int delay = 0) {
    GridEntity e;
    e.kind = GridEntityKind::Item;
    e.width = 0.25;
    e.height = 0.25;
    e.eyeHeightVal = 0.25 * 0.85;
    e.itemStack = std::move(stack);
    e.pickupDelay = delay;
    e.itemAge = 0;
    e.setPos(pos);
    e.oldPosition = pos;
    e.deltaMovement = vel;
    return e;
  }

  bool isRemoved() const noexcept { return removed; }
  void discard() noexcept { removed = true; }
  bool isMinecart() const noexcept { return kind == GridEntityKind::Minecart; }
  bool isItemEntity() const noexcept { return kind == GridEntityKind::Item; }
  bool isPlayer() const noexcept { return false; }
  bool ignoresPistonPush() const noexcept { return false; }
  bool isNoGravity() const noexcept { return noGravity; }

  Aabb boundingBox() const noexcept { return cachedBox; }
  Vec3 eyePosition() const noexcept {
    return {position.x, position.y + eyeHeightVal, position.z};
  }
  Pos blockPosition() const noexcept {
    return {static_cast<int>(std::floor(position.x)),
            static_cast<int>(std::floor(position.y)),
            static_cast<int>(std::floor(position.z))};
  }
  double distanceToSqr(const Vec3 &p) const noexcept {
    const double dx = position.x - p.x;
    const double dy = position.y - p.y;
    const double dz = position.z - p.z;
    return dx * dx + dy * dy + dz * dz;
  }

  void setPos(double x, double y, double z) noexcept {
    position = {x, y, z};
    const double half = width * 0.5;
    cachedBox = {x - half, y, z - half, x + half, y + height, z + half};
  }
  void setPos(const Vec3 &p) noexcept { setPos(p.x, p.y, p.z); }
  void setDeltaMovement(const Vec3 &v) noexcept { deltaMovement = v; }
  void setDeltaMovement(double x, double y, double z) noexcept {
    deltaMovement = {x, y, z};
  }
  void push(const Vec3 &delta) noexcept { deltaMovement += delta; }

  bool isSupportedBy(Pos pos) const noexcept {
    return mainSupportingBlockPos.has_value() &&
           *mainSupportingBlockPos == pos;
  }

  std::uint8_t spatialFlags() const noexcept {
    if (isMinecart())
      return static_cast<std::uint8_t>(EntitySectionFlag::Minecart);
    if (isItemEntity())
      return static_cast<std::uint8_t>(EntitySectionFlag::Item);
    return std::uint8_t{0};
  }

  static constexpr ShapeBox toWorldShapeBox(Pos bp,
                                            const ShapeBox &sb) noexcept {
    return {bp.x + sb.x0 / 16.0, bp.y + sb.y0 / 16.0, bp.z + sb.z0 / 16.0,
            bp.x + sb.x1 / 16.0, bp.y + sb.y1 / 16.0, bp.z + sb.z1 / 16.0};
  }

  static constexpr bool shapeIntersectsAabb(const ShapeBox &s,
                                            const Aabb &a) noexcept {
    return s.x1 > a.minX && s.x0 < a.maxX && s.y1 > a.minY && s.y0 < a.maxY &&
           s.z1 > a.minZ && s.z0 < a.maxZ;
  }

  template <class W>
  Vec3 collideMovement(W &world, const Vec3 &movement) const {
    const Aabb box = boundingBox();
    if (movement.lengthSqr() == 0.0)
      return movement;
    const Aabb expanded = box.expandTowards(movement);
    const int minX = static_cast<int>(std::floor(expanded.minX - 1.0e-7)) - 1;
    const int maxX = static_cast<int>(std::floor(expanded.maxX + 1.0e-7)) + 1;
    const int minY = static_cast<int>(std::floor(expanded.minY - 1.0e-7)) - 1;
    const int maxY = static_cast<int>(std::floor(expanded.maxY + 1.0e-7)) + 1;
    const int minZ = static_cast<int>(std::floor(expanded.minZ - 1.0e-7)) - 1;
    const int maxZ = static_cast<int>(std::floor(expanded.maxZ + 1.0e-7)) + 1;

    std::array<ShapeBox, 32> stackShapes{};
    std::size_t stackCount = 0;
    std::vector<ShapeBox> heapShapes;
    auto pushShape = [&](const ShapeBox &wb) {
      if (!heapShapes.empty()) {
        heapShapes.push_back(wb);
      } else if (stackCount < stackShapes.size()) {
        stackShapes[stackCount++] = wb;
      } else {
        heapShapes.reserve(64);
        heapShapes.assign(stackShapes.begin(), stackShapes.end());
        heapShapes.push_back(wb);
      }
    };
    for (int x = minX; x <= maxX; ++x) {
      for (int z = minZ; z <= maxZ; ++z) {
        for (int y = minY; y <= maxY; ++y) {
          const Pos bp{x, y, z};
          const BlockState s = world.getBlock(bp);
          if (s.isAir())
            continue;
          if (s.is(Blocks::MOVING_PISTON)) {
            const VoxelShape dyn = movingPistonCollisionShapeT(world, bp);
            for (const ShapeBox &sb : dyn) {
              const ShapeBox wb = toWorldShapeBox(bp, sb);
              if (shapeIntersectsAabb(wb, expanded))
                pushShape(wb);
            }
          } else {
            const VoxelShape &vs = collisionShape(s);
            for (const ShapeBox &sb : vs) {
              const ShapeBox wb = toWorldShapeBox(bp, sb);
              if (shapeIntersectsAabb(wb, expanded))
                pushShape(wb);
            }
          }
        }
      }
    }
    if (stackCount == 0 && heapShapes.empty())
      return movement;
    const std::span<const ShapeBox> colliders =
        heapShapes.empty() ? std::span<const ShapeBox>(stackShapes.data(),
                                                       stackCount)
                           : std::span<const ShapeBox>(heapShapes.data(),
                                                       heapShapes.size());
    return collideWithShapes(movement, box, colliders);
  }

  template <class W>
  void move(W &world, const Vec3 &requested, bool isPiston = false) {
    const Vec3 clipped = collideMovement(world, requested);
    if (clipped.lengthSqr() > 1.0e-7) {
      setPos(position.x + clipped.x, position.y + clipped.y,
             position.z + clipped.z);
    }
    const bool xCollided = std::abs(requested.x - clipped.x) > 1.0e-5;
    const bool zCollided = std::abs(requested.z - clipped.z) > 1.0e-5;
    horizontalCollision = xCollided || zCollided;
    verticalCollision = requested.y != clipped.y;
    verticalCollisionBelow = verticalCollision && requested.y < 0.0;
    onGround = verticalCollisionBelow;
    if (onGround) {
      mainSupportingBlockPos =
          Pos{static_cast<int>(std::floor(position.x)),
              static_cast<int>(std::floor(position.y - 0.2)),
              static_cast<int>(std::floor(position.z))};
    } else {
      mainSupportingBlockPos.reset();
    }
    if (!isPiston) {
      if (xCollided)
        deltaMovement.x = 0.0;
      if (verticalCollision)
        deltaMovement.y = 0.0;
      if (zCollided)
        deltaMovement.z = 0.0;
    }
  }

  template <class W> void applyEffectsFromBlocks(W &world) {
    if constexpr (requires { world.synchronizeEntityAfterMove(*this, position); }) {
      world.synchronizeEntityAfterMove(*this, position);
    }
    const Aabb box = boundingBox().deflate(1.0e-5);
    const int minX = static_cast<int>(std::floor(box.minX));
    const int maxX = static_cast<int>(std::floor(box.maxX));
    const int minY = static_cast<int>(std::floor(box.minY));
    const int maxY = static_cast<int>(std::floor(box.maxY));
    const int minZ = static_cast<int>(std::floor(box.minZ));
    const int maxZ = static_cast<int>(std::floor(box.maxZ));
    for (int x = minX; x <= maxX; ++x) {
      for (int y = minY; y <= maxY; ++y) {
        for (int z = minZ; z <= maxZ; ++z) {
          const Pos bp{x, y, z};
          const BlockState s = world.getBlock(bp);
          if (s.is(Blocks::DETECTOR_RAIL)) {
            rail_core::railEntityInsideT(world, bp, s, *this);
          } else if (s.is(Blocks::HOPPER) && isItemEntity() &&
                     !itemStack.empty()) {
            sim::hopperEntityInsideT(world, bp, s, *this);
          } else if constexpr (requires { world.onEntityInsideBlock(bp, s, *this); }) {
            world.onEntityInsideBlock(bp, s, *this);
          }
        }
      }
    }
  }

  // ---- Minecart old-behavior helpers (verbatim from minecart.cpp) ----
  template <class W> Pos currentBlockPosOrRailBelow(const W &world) const {
    int xt = static_cast<int>(std::floor(position.x));
    int yt = static_cast<int>(std::floor(position.y));
    int zt = static_cast<int>(std::floor(position.z));
    if (isRailBlock(world.getBlock({xt, yt - 1, zt})))
      --yt;
    return {xt, yt, zt};
  }

  template <class W>
  std::optional<Vec3> railPosAt(const W &world, double x, double y,
                                double z) const {
    int xt = static_cast<int>(std::floor(x));
    int yt = static_cast<int>(std::floor(y));
    int zt = static_cast<int>(std::floor(z));
    if (isRailBlock(world.getBlock({xt, yt - 1, zt})))
      --yt;
    const BlockState state = world.getBlock({xt, yt, zt});
    if (!isRailBlock(state))
      return std::nullopt;
    const RailShape shape = railShapeOf(state);
    const auto exits = railExits(shape);
    const Pos exit0 = exits.first, exit1 = exits.second;
    const double x0 = xt + 0.5 + exit0.x * 0.5;
    const double y0 = yt + 0.0625 + exit0.y * 0.5;
    const double z0 = zt + 0.5 + exit0.z * 0.5;
    const double x1 = xt + 0.5 + exit1.x * 0.5;
    const double y1 = yt + 0.0625 + exit1.y * 0.5;
    const double z1 = zt + 0.5 + exit1.z * 0.5;
    const double xD = x1 - x0;
    const double yD = (y1 - y0) * 2.0;
    const double zD = z1 - z0;
    double progress;
    if (xD == 0.0)
      progress = z - zt;
    else if (zD == 0.0)
      progress = x - xt;
    else {
      const double xx = x - x0, zz = z - z0;
      progress = (xx * xD + zz * zD) * 2.0;
    }
    x = x0 + xD * progress;
    y = y0 + yD * progress;
    z = z0 + zD * progress;
    if (yD < 0.0)
      y += 1.0;
    else if (yD > 0.0)
      y += 0.5;
    return Vec3{x, y, z};
  }

  template <class W> void comeOffTrack(W &world) {
    const double max = 0.4;
    deltaMovement = {std::clamp(deltaMovement.x, -max, max), deltaMovement.y,
                     std::clamp(deltaMovement.z, -max, max)};
    if (onGround)
      deltaMovement = deltaMovement * 0.5;
    move(world, deltaMovement);
    if (!onGround)
      deltaMovement = deltaMovement * 0.95;
  }

  template <class W> void moveAlongTrack(W &world) {
    const Pos pos = currentBlockPosOrRailBelow(world);
    const BlockState state = world.getBlock(pos);
    fallDistance = 0.0;
    double x = position.x, y = position.y, z = position.z;
    const auto oldP = railPosAt(world, x, y, z);
    y = pos.y;
    bool powerTrack = false, haltTrack = false;
    if (state.is(Blocks::POWERED_RAIL)) {
      powerTrack = poweredOf(state);
      haltTrack = !powerTrack;
    }
    const double slideSpeed = 0.0078125;
    const RailShape shape = railShapeOf(state);
    switch (shape) {
    case RailShape::AscendingEast:
      deltaMovement.x -= slideSpeed;
      ++y;
      break;
    case RailShape::AscendingWest:
      deltaMovement.x += slideSpeed;
      ++y;
      break;
    case RailShape::AscendingNorth:
      deltaMovement.z += slideSpeed;
      ++y;
      break;
    case RailShape::AscendingSouth:
      deltaMovement.z -= slideSpeed;
      ++y;
      break;
    default:
      break;
    }
    Vec3 movement = deltaMovement;
    const auto exits = railExits(shape);
    const Pos exit0 = exits.first, exit1 = exits.second;
    double xD = exit1.x - exit0.x, zD = exit1.z - exit0.z;
    const double length = std::sqrt(xD * xD + zD * zD);
    if (movement.x * xD + movement.z * zD < 0.0) {
      xD = -xD;
      zD = -zD;
    }
    const double pow = std::min(2.0, movement.horizontalDistance());
    deltaMovement = {pow * xD / length, movement.y, pow * zD / length};
    if (haltTrack) {
      const double speedLength = deltaMovement.horizontalDistance();
      if (speedLength < 0.03)
        deltaMovement = {};
      else
        deltaMovement = deltaMovement.multiply(0.5, 0.0, 0.5);
    }
    const double x0 = pos.x + 0.5 + exit0.x * 0.5;
    const double z0 = pos.z + 0.5 + exit0.z * 0.5;
    const double x1 = pos.x + 0.5 + exit1.x * 0.5;
    const double z1 = pos.z + 0.5 + exit1.z * 0.5;
    xD = x1 - x0;
    zD = z1 - z0;
    double progress;
    if (xD == 0.0)
      progress = z - pos.z;
    else if (zD == 0.0)
      progress = x - pos.x;
    else {
      const double xx = x - x0, zz = z - z0;
      progress = (xx * xD + zz * zD) * 2.0;
    }
    x = x0 + xD * progress;
    z = z0 + zD * progress;
    setPos(x, y, z);
    const double max = 0.4;
    movement = deltaMovement;
    move(world, {std::clamp(movement.x, -max, max), 0.0,
                 std::clamp(movement.z, -max, max)});
    if (exit0.y != 0 &&
        static_cast<int>(std::floor(position.x)) - pos.x == exit0.x &&
        static_cast<int>(std::floor(position.z)) - pos.z == exit0.z)
      setPos(position.x, position.y + exit0.y, position.z);
    else if (exit1.y != 0 &&
             static_cast<int>(std::floor(position.x)) - pos.x == exit1.x &&
             static_cast<int>(std::floor(position.z)) - pos.z == exit1.z)
      setPos(position.x, position.y + exit1.y, position.z);
    deltaMovement = deltaMovement.multiply(0.96, 0.0, 0.96);
    const auto newP = railPosAt(world, position.x, position.y, position.z);
    if (newP && oldP) {
      const double speed = (oldP->y - newP->y) * 0.05;
      const double otherPow = deltaMovement.horizontalDistance();
      if (otherPow > 0.0)
        deltaMovement = deltaMovement.multiply((otherPow + speed) / otherPow,
                                               1.0,
                                               (otherPow + speed) / otherPow);
      setPos(position.x, newP->y, position.z);
    }
    const int xn = static_cast<int>(std::floor(position.x));
    const int zn = static_cast<int>(std::floor(position.z));
    if (xn != pos.x || zn != pos.z) {
      const double otherPow = deltaMovement.horizontalDistance();
      deltaMovement = {otherPow * (xn - pos.x), deltaMovement.y,
                       otherPow * (zn - pos.z)};
    }
    if (powerTrack) {
      const double speedLength = deltaMovement.horizontalDistance();
      if (speedLength > 0.01)
        deltaMovement += Vec3{deltaMovement.x / speedLength * 0.06, 0.0,
                              deltaMovement.z / speedLength * 0.06};
      else {
        double dx = deltaMovement.x, dz = deltaMovement.z;
        if (shape == RailShape::EastWest) {
          if (isRedstoneConductor(world.getBlock(pos.relative(Direction::West))))
            dx = 0.02;
          else if (isRedstoneConductor(
                       world.getBlock(pos.relative(Direction::East))))
            dx = -0.02;
        } else if (shape == RailShape::NorthSouth) {
          if (isRedstoneConductor(
                  world.getBlock(pos.relative(Direction::North))))
            dz = 0.02;
          else if (isRedstoneConductor(
                       world.getBlock(pos.relative(Direction::South))))
            dz = -0.02;
        }
        deltaMovement = {dx, deltaMovement.y, dz};
      }
    }
  }

  template <class W> void tickMinecart(W &world) {
    if (hurtTime > 0)
      --hurtTime;
    if (damage > 0.0f)
      damage = std::max(0.0f, damage - 1.0f);
    if (position.y < static_cast<double>(world.minY() - 64)) {
      discard();
      return;
    }
    if (!noGravity)
      deltaMovement.y -= 0.04;
    const Pos rpos = currentBlockPosOrRailBelow(world);
    const BlockState state = world.getBlock(rpos);
    onRails = isRailBlock(state);
    if (onRails) {
      moveAlongTrack(world);
      if (state.is(Blocks::ACTIVATOR_RAIL) && poweredOf(state) &&
          hurtTime == 0) {
        hurtDir = -hurtDir;
        hurtTime = 10;
        damage = 50.0f;
      }
    } else {
      comeOffTrack(world);
    }
    applyEffectsFromBlocks(world);
    pitch = 0.0f;
    const double xDiff = oldPosition.x - position.x;
    const double zDiff = oldPosition.z - position.z;
    if (xDiff * xDiff + zDiff * zDiff > 0.001) {
      yaw = static_cast<float>(std::atan2(zDiff, xDiff) * 180.0 /
                               std::numbers::pi);
      if (flipped)
        yaw += 180.0f;
    }
    float rotDiff = std::fmod(yaw - oldYaw + 180.0f, 360.0f);
    if (rotDiff < 0.0f)
      rotDiff += 360.0f;
    rotDiff -= 180.0f;
    if (rotDiff < -170.0f || rotDiff >= 170.0f) {
      yaw += 180.0f;
      flipped = !flipped;
    }
    yaw = std::fmod(yaw, 360.0f);
    pitch = std::fmod(pitch, 360.0f);
    firstTick = false;
  }

  template <class W> void tickPrimedTnt(W &world) {
    struct Hooks {
      W &w;
      GridEntity &self;
      void handlePortal() noexcept {}
      bool isNoGravity() const noexcept { return self.noGravity; }
      Vec3 &deltaMovement() noexcept { return self.deltaMovement; }
      void move(const Vec3 &m) { self.move(w, m); }
      void applyEffectsFromBlocks() { self.applyEffectsFromBlocks(w); }
      bool isOnGround() const noexcept { return self.onGround; }
      int decrementFuse() noexcept { return --self.fuse; }
      void discard() noexcept { self.discard(); }
      void explode() {
        if (w.rules.tntExplodes) {
          const Vec3 center{self.position.x,
                            self.position.y + self.height * 0.0625,
                            self.position.z};
          w.explodeGrid(&self, center, self.explosionPower);
        }
      }
      void updateFluidInteraction() noexcept {}
    };
    Hooks hooks{world, *this};
    stepPrimedTnt(hooks);
    if (!removed && position.y < static_cast<double>(world.minY() - 64))
      discard();
    firstTick = false;
  }

  template <class W> void tickFallingBlock(W &world) {
    struct Hooks {
      W &w;
      GridEntity &self;
      bool isBlockStateAir() const noexcept { return self.blockState.isAir(); }
      void discard() noexcept { self.discard(); }
      void handlePortal() noexcept {}
      int incrementTime() noexcept { return ++self.fallTime; }
      bool isNoGravity() const noexcept { return self.noGravity; }
      Vec3 &deltaMovement() noexcept { return self.deltaMovement; }
      void move(const Vec3 &m) { self.move(w, m); }
      void applyEffectsFromBlocks() { self.applyEffectsFromBlocks(w); }
      bool isRemoved() const noexcept { return self.removed; }
      Vec3 position() const noexcept { return self.position; }
      bool checkConcreteWaterContact(Pos &) noexcept { return false; }
      bool isOnGround() const noexcept { return self.onGround; }
      int minY() const noexcept { return w.minY(); }
      int maxY() const noexcept { return w.maxY(); }
      void dropIfAllowed() noexcept {}
      BlockState getBlock(Pos pos) const { return w.getBlock(pos); }
      bool isCancelDrop() const noexcept { return self.cancelDrop; }
      bool canPlaceAt(Pos pos, const BlockState &current, bool) const {
        const bool freeBelow =
            w.getBlock(pos.relative(Direction::Down)).isAir();
        const bool replaceable =
            current.isAir() || current.block().metadata().replaceable;
        if (freeBelow || !replaceable)
          return false;
        if (self.blockState.is(Blocks::POINTED_DRIPSTONE) &&
            !dripstone_sim::pointedDripstoneCanSurviveT(w, pos,
                                                        self.blockState)) {
          return false;
        }
        return true;
      }
      bool placeLandedBlock(Pos pos, const BlockState &) {
        return w.setBlock(pos, self.blockState, 3);
      }
      void onLanded(Pos, const BlockState &) noexcept {}
      bool shouldDropItem() const noexcept { return self.dropItem; }
      void onBrokenAfterFall(Pos) noexcept {}
      void dropItemNow() noexcept {}
      void onCancelDropBeforeDiscard(Pos) noexcept {}
    };
    Hooks hooks{world, *this};
    stepFallingBlock(hooks);
    if (!removed && position.y < static_cast<double>(world.minY() - 64))
      discard();
    firstTick = false;
  }

  bool isItemMergable() const noexcept {
    return isItemStackMergable(removed, pickupDelay, itemAge, itemStack.count,
                               itemStack.maxStackSize());
  }

  template <class W>
  bool hasBlockCollision(const W &world, const Aabb &box) const {
    const int minX = static_cast<int>(std::floor(box.minX - 1.0e-7)) - 1;
    const int maxX = static_cast<int>(std::floor(box.maxX + 1.0e-7)) + 1;
    const int minY = static_cast<int>(std::floor(box.minY - 1.0e-7)) - 1;
    const int maxY = static_cast<int>(std::floor(box.maxY + 1.0e-7)) + 1;
    const int minZ = static_cast<int>(std::floor(box.minZ - 1.0e-7)) - 1;
    const int maxZ = static_cast<int>(std::floor(box.maxZ + 1.0e-7)) + 1;
    for (int x = minX; x <= maxX; ++x) {
      for (int z = minZ; z <= maxZ; ++z) {
        for (int y = minY; y <= maxY; ++y) {
          const Pos bp{x, y, z};
          const BlockState s = world.getBlock(bp);
          if (s.isAir())
            continue;
          const VoxelShape &vs = collisionShape(s);
          for (const ShapeBox &sb : vs) {
            const ShapeBox wb = toWorldShapeBox(bp, sb);
            if (shapeIntersectsAabb(wb, box))
              return true;
          }
        }
      }
    }
    return false;
  }

  template <class W> void pushOutOfBlocks(const W &world) {
    const Aabb box = boundingBox();
    const double x = position.x;
    const double y = (box.minY + box.maxY) * 0.5;
    const double z = position.z;
    const Pos bp{static_cast<int>(std::floor(x)),
                 static_cast<int>(std::floor(y)),
                 static_cast<int>(std::floor(z))};
    auto isFreeBlock = [&](Pos p) {
      return !hasBlockCollision(
          world, Aabb{static_cast<double>(p.x), static_cast<double>(p.y),
                      static_cast<double>(p.z), p.x + 1.0, p.y + 1.0,
                      p.z + 1.0}
                     .deflate(1.0e-7));
    };
    if (isFreeBlock(bp))
      return;
    const double dx = x - bp.x;
    const double dy = y - bp.y;
    const double dz = z - bp.z;
    Direction bestDir = Direction::Up;
    double bestDist = 9999.0;
    auto checkFace = [&](Direction dir, double dist) {
      if (dist < bestDist && isFreeBlock(bp.relative(dir))) {
        bestDist = dist;
        bestDir = dir;
      }
    };
    checkFace(Direction::West, dx);
    checkFace(Direction::East, 1.0 - dx);
    checkFace(Direction::Down, dy);
    checkFace(Direction::Up, 1.0 - dy);
    checkFace(Direction::North, dz);
    checkFace(Direction::South, 1.0 - dz);
    if (bestDist < 9999.0) {
      const Pos step = Pos{}.relative(bestDir);
      deltaMovement = {step.x * 0.1, step.y * 0.1, step.z * 0.1};
    }
  }

  template <class W>
  double fluidHeightFor(const W &world, bool isLava) const {
    const Aabb box = boundingBox().deflate(0.001);
    const int minX = static_cast<int>(std::floor(box.minX));
    const int maxX = static_cast<int>(std::ceil(box.maxX)) - 1;
    const int minY = static_cast<int>(std::floor(box.minY));
    const int maxY = static_cast<int>(std::ceil(box.maxY)) - 1;
    const int minZ = static_cast<int>(std::floor(box.minZ));
    const int maxZ = static_cast<int>(std::ceil(box.maxZ)) - 1;
    double maxHeight = 0.0;
    for (int x = minX; x <= maxX; ++x) {
      for (int y = minY; y <= maxY; ++y) {
        for (int z = minZ; z <= maxZ; ++z) {
          const FluidState fs = fluidStateOf(world.getBlock({x, y, z}));
          if (fs.isEmpty())
            continue;
          const bool matches =
              isLava ? fs.getType().isSame(Fluids::lava())
                     : fs.getType().isSame(Fluids::water());
          if (!matches)
            continue;
          const double top = static_cast<double>(y) + fs.getOwnHeight();
          if (top >= box.minY) {
            maxHeight = std::max(maxHeight, top - box.minY);
          }
        }
      }
    }
    return maxHeight;
  }

  template <class W> void tryToMergeItem(W &world, GridEntity &other) {
    if (other.isItemMergable() &&
        itemStack.isSameItemSameComponents(other.itemStack) &&
        itemStack.count + other.itemStack.count <=
            other.itemStack.maxStackSize()) {
      GridEntity *to;
      GridEntity *from;
      if (other.itemStack.count < itemStack.count) {
        to = this;
        from = &other;
      } else {
        to = &other;
        from = this;
      }
      const int maxS = to->itemStack.maxStackSize();
      const int delta =
          std::min(std::min(maxS, 64) - to->itemStack.count, from->itemStack.count);
      to->itemStack.count += delta;
      from->itemStack.count -= delta;
      to->pickupDelay = std::max(to->pickupDelay, from->pickupDelay);
      to->itemAge = std::min(to->itemAge, from->itemAge);
      if (from->itemStack.count <= 0) {
        from->discard();
        if constexpr (requires { world.markEntityRemoved(); }) {
          world.markEntityRemoved();
        }
      }
    }
  }

  template <class W> void mergeItemWithNeighbours(W &world) {
    if (!isItemMergable())
      return;
    const Aabb box = boundingBox().inflate(0.5, 0.0, 0.5);
    for (GridEntity *entity : world.entitiesIn(box)) {
      if (!entity || entity == this || !entity->isItemEntity() ||
          !entity->isItemMergable()) {
        continue;
      }
      tryToMergeItem(world, *entity);
      if (removed)
        break;
    }
  }

  template <class W> void tickItem(W &world) {
    struct Hooks {
      W &w;
      GridEntity &self;
      bool isItemEmpty() const noexcept { return self.itemStack.empty(); }
      void discard() noexcept { self.discard(); }
      void baseTick() noexcept {
        ++self.tickCount;
        if (self.position.y < static_cast<double>(w.minY() - 64))
          self.discard();
      }
      bool isRemoved() const noexcept { return self.removed; }
      int &pickupDelay() noexcept { return self.pickupDelay; }
      Vec3 captureOldPosition() noexcept {
        self.oldPosition = self.position;
        return self.oldPosition;
      }
      bool isInWaterAboveThreshold() const {
        return self.fluidHeightFor(w, false) > 0.1;
      }
      bool isInLavaAboveThreshold() const {
        return self.fluidHeightFor(w, true) > 0.1;
      }
      bool isNoGravity() const noexcept { return self.noGravity; }
      Vec3 &deltaMovement() noexcept { return self.deltaMovement; }
      bool refreshNoPhysics() {
        self.noPhysics =
            self.hasBlockCollision(w, self.boundingBox().deflate(1.0e-7));
        return self.noPhysics;
      }
      void pushOutOfBlocks() { self.pushOutOfBlocks(w); }
      bool isOnGround() const noexcept { return self.onGround; }
      int tickCount() const noexcept { return self.tickCount; }
      int entityId() const noexcept { return self.id; }
      void applyEffectsFromBlocksForLastMovements() {
        self.applyEffectsFromBlocks(w);
      }
      void move(const Vec3 &m) { self.move(w, m); }
      Vec3 position() const noexcept { return self.position; }
      void onPositionMoved(const Vec3 &) noexcept {}
      void applyEffectsFromBlocks() { self.applyEffectsFromBlocks(w); }
      double groundFriction() const {
        const Pos below{
            static_cast<int>(std::floor(self.position.x)),
            static_cast<int>(std::floor(self.position.y - 0.999999)),
            static_cast<int>(std::floor(self.position.z))};
        return static_cast<double>(blockMetadata(w.getBlock(below)).friction);
      }
      bool isMergable() const noexcept { return self.isItemMergable(); }
      void mergeWithNeighbours() { self.mergeItemWithNeighbours(w); }
      int &age() noexcept { return self.itemAge; }
      void updateFluidInteraction() noexcept {}
    };
    static_assert(ItemEntityStepHooks<Hooks>);
    stepItemEntity(Hooks{world, *this});
    firstTick = false;
  }

  template <class W> void tick(W &world) {
    oldPosition = position;
    oldYaw = yaw;
    switch (kind) {
    case GridEntityKind::Minecart:
      tickMinecart(world);
      break;
    case GridEntityKind::PrimedTnt:
      tickPrimedTnt(world);
      break;
    case GridEntityKind::FallingBlock:
      tickFallingBlock(world);
      break;
    case GridEntityKind::Item:
      tickItem(world);
      break;
    }
  }
};

struct GridEntitySpatialTraits {
  static void bindSlot(GridEntity &entity, std::uint64_t sectionKey,
                       GridEntityBucket *bucket,
                       std::uint32_t index) noexcept {
    entity.spatialSectionKey = sectionKey;
    entity.spatialBucket = bucket;
    entity.spatialSlotIndex = index;
  }

  static void updateSlotIndex(GridEntity &entity,
                              std::uint32_t index) noexcept {
    entity.spatialSlotIndex = index;
  }

  static void clearSlotIfMatches(GridEntity &entity,
                                 const GridEntityBucket *bucket) noexcept {
    if (entity.spatialBucket == bucket) {
      entity.spatialBucket = nullptr;
      entity.spatialSlotIndex = GridEntity::kInvalidSlotIndex;
    }
  }

  static void clearSlot(GridEntity &entity) noexcept {
    entity.spatialBucket = nullptr;
    entity.spatialSlotIndex = GridEntity::kInvalidSlotIndex;
  }

  static std::uint32_t slotIndex(const GridEntity &entity) noexcept {
    return entity.spatialSlotIndex;
  }

  static EntitySpatialState captureState(const GridEntity &entity) noexcept {
    EntitySpatialState state{};
    state.bounds = entity.boundingBox();
    state.posX = entity.position.x;
    state.posZ = entity.position.z;
    state.isActive = !entity.removed;
    state.isMinecart = entity.isMinecart();
    state.isItem = entity.isItemEntity();
    state.typeId = static_cast<std::uint16_t>(entity.kind);
    return state;
  }
};

// 26.1 `ServerExplosion` 核心（直接读取 `FixedGridWorld` 扁平数组，含全空气快速路径、
// 16x16x16 射线采样、实体暴露率击飞、Fisher-Yates 洗牌与 TNT 连锁引爆）。
template <class W>
inline void explodeGridT(W &world, GridEntity *source, Vec3 center,
                         float radius) {
  if (radius <= 0.0f)
    return;

  // 1. 全空气快速路径：若最大射线可达包围盒内全部是空气且在网格内，跳过 1352 条射线。
  const int maxSteps = static_cast<int>(
      std::floor((static_cast<double>(radius) * 1.300001) / 0.22500001));
  const double maxDisp = static_cast<double>(maxSteps + 1) * 0.3;
  const int rMinX = static_cast<int>(std::floor(center.x - maxDisp));
  const int rMaxX = static_cast<int>(std::floor(center.x + maxDisp));
  const int rMinY = static_cast<int>(std::floor(center.y - maxDisp));
  const int rMaxY = static_cast<int>(std::floor(center.y + maxDisp));
  const int rMinZ = static_cast<int>(std::floor(center.z - maxDisp));
  const int rMaxZ = static_cast<int>(std::floor(center.z + maxDisp));

  bool allAir = true;
  for (int x = rMinX; x <= rMaxX && allAir; ++x) {
    for (int z = rMinZ; z <= rMaxZ && allAir; ++z) {
      for (int y = rMinY; y <= rMaxY; ++y) {
        if (!world.getBlock({x, y, z}).isAir()) {
          allAir = false;
          break;
        }
      }
    }
  }

  std::vector<Pos> toBlow;
  if (!allAir) {
    toBlow.reserve(128);
    for (int j = 0; j < 16; ++j) {
      for (int k = 0; k < 16; ++k) {
        for (int l = 0; l < 16; ++l) {
          if (j != 0 && j != 15 && k != 0 && k != 15 && l != 0 && l != 15)
            continue;
          double d0 = static_cast<double>(j) / 15.0 * 2.0 - 1.0;
          double d1 = static_cast<double>(k) / 15.0 * 2.0 - 1.0;
          double d2 = static_cast<double>(l) / 15.0 * 2.0 - 1.0;
          const double len = std::sqrt(d0 * d0 + d1 * d1 + d2 * d2);
          d0 /= len;
          d1 /= len;
          d2 /= len;
          float f = radius * (0.7f + world.random.nextFloat() * 0.6f);
          double x = center.x;
          double y = center.y;
          double z = center.z;
          while (f > 0.0f) {
            const Pos bp{static_cast<int>(std::floor(x)),
                         static_cast<int>(std::floor(y)),
                         static_cast<int>(std::floor(z))};
            if (!world.inBounds(bp))
              break;
            const BlockState state = world.getBlock(bp);
            if (!state.isAir()) {
              const float res = blockMetadata(state).explosionResistance;
              f -= (res + 0.3f) * 0.3f;
              if (f > 0.0f)
                toBlow.push_back(bp);
            }
            x += d0 * 0.3;
            y += d1 * 0.3;
            z += d2 * 0.3;
            f -= 0.22500001f;
          }
        }
      }
    }
    std::sort(toBlow.begin(), toBlow.end());
    toBlow.erase(std::unique(toBlow.begin(), toBlow.end()), toBlow.end());
  } else {
    // 即使全空气，仍推进与射线数等价的随机数流（1352 次 nextFloat）以保持 RNG 同步。
    for (int i = 0; i < 1352; ++i)
      (void)world.random.nextFloat();
  }

  // 2. 实体击飞（ServerExplosion.hurtEntities）
  const double doubleRadius = static_cast<double>(radius) * 2.0;
  const Aabb area{std::floor(center.x - doubleRadius - 1.0),
                  std::floor(center.y - doubleRadius - 1.0),
                  std::floor(center.z - doubleRadius - 1.0),
                  std::floor(center.x + doubleRadius + 1.0) + 1.0,
                  std::floor(center.y + doubleRadius + 1.0) + 1.0,
                  std::floor(center.z + doubleRadius + 1.0) + 1.0};
  auto hasBlockOcclusion = [&](const Vec3 &from, const Vec3 &to) -> bool {
    const Vec3 delta = to - from;
    const double len = delta.length();
    if (len < 1.0e-7)
      return false;
    const int steps = std::max(1, static_cast<int>(std::ceil(len * 4.0)));
    for (int s = 1; s < steps; ++s) {
      const double t = static_cast<double>(s) / static_cast<double>(steps);
      const Vec3 pt = from + delta * t;
      const Pos bp{static_cast<int>(std::floor(pt.x)),
                   static_cast<int>(std::floor(pt.y)),
                   static_cast<int>(std::floor(pt.z))};
      const BlockState st = world.getBlock(bp);
      if (st.isAir())
        continue;
      const VoxelShape &vs = collisionShape(st);
      if (vs.empty())
        continue;
      for (const ShapeBox &sb : vs) {
        const ShapeBox a = GridEntity::toWorldShapeBox(bp, sb);
        if (pt.x >= a.x0 && pt.x <= a.x1 && pt.y >= a.y0 && pt.y <= a.y1 &&
            pt.z >= a.z0 && pt.z <= a.z1) {
          return true;
        }
      }
    }
    return false;
  };
  for (GridEntity *entity : world.entitiesIn(area)) {
    if (!entity || entity == source || entity->isRemoved())
      continue;
    const double dist = std::sqrt(entity->distanceToSqr(center)) / doubleRadius;
    if (dist > 1.0)
      continue;
    const Vec3 origin = (entity->kind == GridEntityKind::PrimedTnt)
                            ? entity->position
                            : entity->eyePosition();
    const Vec3 dir = (origin - center).normalize();
    double exposure = 1.0;
    if (!allAir) {
      const Aabb box = entity->boundingBox();
      const double stepX = 1.0 / ((box.maxX - box.minX) * 2.0 + 1.0);
      const double stepY = 1.0 / ((box.maxY - box.minY) * 2.0 + 1.0);
      const double stepZ = 1.0 / ((box.maxZ - box.minZ) * 2.0 + 1.0);
      const double offX = (1.0 - std::floor(1.0 / stepX) * stepX) / 2.0;
      const double offZ = (1.0 - std::floor(1.0 / stepZ) * stepZ) / 2.0;
      if (stepX >= 0.0 && stepY >= 0.0 && stepZ >= 0.0) {
        int hits = 0, total = 0;
        for (double fx = 0.0; fx <= 1.0; fx += stepX) {
          for (double fy = 0.0; fy <= 1.0; fy += stepY) {
            for (double fz = 0.0; fz <= 1.0; fz += stepZ) {
              const Vec3 sample{
                  box.minX + (box.maxX - box.minX) * fx + offX,
                  box.minY + (box.maxY - box.minY) * fy,
                  box.minZ + (box.maxZ - box.minZ) * fz + offZ};
              if (!hasBlockOcclusion(sample, center))
                ++hits;
              ++total;
            }
          }
        }
        exposure = total > 0 ? static_cast<double>(hits) / total : 0.0;
      } else {
        exposure = 0.0;
      }
    }
    const double knockbackPower = (1.0 - dist) * exposure;
    entity->push(dir * knockbackPower);
  }

  // 3. 方块破坏与 TNT 连锁引爆（ServerExplosion.interactWithBlocks）
  if (!toBlow.empty()) {
    for (std::size_t i = toBlow.size(); i > 1; --i) {
      const int swapTo = world.random.nextInt(static_cast<int>(i));
      std::swap(toBlow[i - 1], toBlow[static_cast<std::size_t>(swapTo)]);
    }
    for (const Pos bp : toBlow) {
      const BlockState state = world.getBlock(bp);
      if (state.isAir())
        continue;
      if (state.is(Blocks::TNT)) {
        world.setBlock(bp, airState(), 3);
        if (world.rules.tntExplodes) {
          const double rot = world.random.nextDouble() * std::numbers::pi * 2.0;
          const Vec3 motion{-std::sin(rot) * 0.02, 0.2, -std::cos(rot) * 0.02};
          const int fuse = world.random.nextInt(80 / 4) + 80 / 8;
          world.addGridEntity(GridEntity::makePrimedTnt(
              {bp.x + 0.5, static_cast<double>(bp.y), bp.z + 0.5}, motion,
              fuse));
        }
      } else {
        world.setBlock(bp, airState(), 3);
      }
    }
  }
}

} // namespace tuff
