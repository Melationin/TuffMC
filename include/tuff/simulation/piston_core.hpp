#pragma once
#ifdef TUFF_CARPET
#include "mods/carpet/mechanisms.hpp"
#include "mods/carpet/redstone.hpp"
#endif
// 独立活塞推进与移动方块实体核心（零 World / Entity 继承树 / tuff_core 依赖）：
// 完整保留原版 26.1 `PistonStructureResolver`、`PistonBaseBlock` 与 `PistonMovingBlockEntity`
// 的推进、破坏、桶序与实体推动语义，通过 `PistonWorldTraits<W>` 供 `World` 与 `FixedGridWorld` 共用。
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace tuff::piston_core {

inline PushReaction pistonReaction(const BlockState &s) {
#ifdef TUFF_CARPET
  if (carpet::movableAmethyst && s.is(Blocks::BUDDING_AMETHYST))
    return PushReaction::Normal;
#endif
  return pushReactionOf(s);
}

inline int pushLimit() {
#ifdef TUFF_CARPET
  return carpet::pushLimit;
#else
  return 12;
#endif
}

// 宿主世界适配特征：默认实现直接面向 `FixedGridWorld` 等轻量化网格世界，
// 音效/游戏事件/世界边界/观察者等非核心旁路默认为零开销内联空操作；
// 完整 `World` 在 `src/world/block/entity/piston.cpp` 中提供特化转发。
template <class W> struct PistonWorldTraits {
  static bool isWithinWorldBorder(const W &, Pos) noexcept { return true; }
  static void emplacePistonEntity(W &w, Pos p, BlockState s, Direction d,
                                  bool extending, bool source) {
    w.emplacePistonEntity(p, std::move(s), d, extending, source);
  }
  static void dropBlockLoot(W &, Pos, const BlockState &) noexcept {}
  static void gameEventBlockDestroy(W &, Pos, const BlockState &) noexcept {}
  static void onPistonExtendEffects(W &, Pos, const BlockState &,
                                    float) noexcept {}
  static void onPistonContractEffects(W &, Pos, const BlockState &,
                                      float) noexcept {}
  static bool isBlockTickPosReady(W &, Pos) noexcept { return true; }
  static void onPistonCompleted(W &, Pos) noexcept {}
  static void onPistonMutated(W &, Pos) noexcept {}
  template <class E> static bool entityIgnoresPistonPush(const E &e) noexcept {
    if constexpr (requires { e.ignoresPistonPush(); }) {
      return e.ignoresPistonPush();
    } else {
      return false;
    }
  }
  template <class E> static bool entityIsPlayer(const E &e) noexcept {
    if constexpr (requires { e.isPlayer(); }) {
      return e.isPlayer();
    } else {
      return false;
    }
  }
  static bool isHandlingTick(const W &w) noexcept { return w.isHandlingTick(); }
};

// Optional value type for hosts that do not have a block entity hierarchy.
struct MovingPiston {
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

// Specialize for a host's own body layout and movement pipeline. Piston
// geometry, slime impulses and honey support rules remain in the kernel.
template <class E> struct PistonBodyTraits {
  static Aabb bounds(const E &e) { return e.boundingBox(); }
  static Vec3 position(const E &e) { return e.position; }
  static Vec3 velocity(const E &e) { return e.deltaMovement; }
  static void setVelocity(E &e, Vec3 velocity) { e.setDeltaMovement(velocity); }
  static bool onGround(const E &e) { return e.onGround; }
  static bool supportedBy(const E &e, Pos p) { return e.isSupportedBy(p); }
  template <class W> static void move(W &w, E &e, Vec3 delta) {
    e.move(w, delta, true);
  }
  template <class W> static void afterMove(W &w, E &e, Vec3 previous) {
    w.synchronizeEntityAfterMove(e, previous);
    e.applyEffectsFromBlocks(w);
  }
};

namespace detail {

template <class W, class Value>
inline void trace(W &w, const char *event, Pos pos, const Value &value) {
  if constexpr (requires { w.traceUpdates; w.log.push_back({event, pos, value}); }) {
    if (w.traceUpdates)
      w.log.push_back({event, pos, value});
  }
}

inline constexpr Direction kDirections[] = {Direction::Down,  Direction::Up,
                                            Direction::North, Direction::South,
                                            Direction::West,  Direction::East};

constexpr int axis(Direction d) noexcept {
  return d == Direction::Down || d == Direction::Up       ? 0
         : d == Direction::North || d == Direction::South ? 1
                                                          : 2;
}

constexpr bool eq(Pos a, Pos b) noexcept {
  return a.x == b.x && a.y == b.y && a.z == b.z;
}

constexpr Pos relative(Pos p, Direction d, int n) noexcept {
  while (n-- > 0)
    p = p.relative(d);
  return p;
}

inline Direction facing(const BlockState &s) {
  return static_cast<Direction>(
      facingOf(s, static_cast<Facing>(Direction::North)));
}
inline bool air(const BlockState &s) noexcept { return stateIsAir(s); }

#ifdef TUFF_CARPET
// ChainBlock and WeatheringCopperChainBlock, independent of data pack tags.
inline bool chain(const BlockState &s) noexcept {
  return s.is(Blocks::IRON_CHAIN) || s.is(Blocks::COPPER_CHAIN) ||
         s.is(Blocks::EXPOSED_COPPER_CHAIN) ||
         s.is(Blocks::WEATHERED_COPPER_CHAIN) ||
         s.is(Blocks::OXIDIZED_COPPER_CHAIN) ||
         s.is(Blocks::WAXED_COPPER_CHAIN) ||
         s.is(Blocks::WAXED_EXPOSED_COPPER_CHAIN) ||
         s.is(Blocks::WAXED_WEATHERED_COPPER_CHAIN) ||
         s.is(Blocks::WAXED_OXIDIZED_COPPER_CHAIN);
}
#endif

inline bool sticky(const BlockState &s) noexcept {
#ifdef TUFF_CARPET
  if (carpet::chainStone != "false" && chain(s))
    return true;
#endif
  return s.is(Blocks::SLIME_BLOCK) || s.is(Blocks::HONEY_BLOCK);
}

// Both Carpet redirects test the sticky origin, even though vanilla passes
// the neighbour first in addBranchingBlocks. Slime can still grab a chain side.
template <class W>
inline bool sticks(W &world, const BlockState &a, const BlockState &b,
                   Pos neighbor, Direction dir) {
#ifdef TUFF_CARPET
  if (carpet::chainStone != "false" && chain(a)) {
    // detail::axis orders Y,Z,X; PropertyKind::Axis encodes X,Y,Z.
    constexpr std::array<unsigned, 3> pillarAxis{1, 2, 0};
    const auto chainAxis = propertyValue(a, PropertyKind::Axis);
    if (chainAxis != pillarAxis[axis(dir)])
      return false;
    if (carpet::chainStone == "stick_to_all")
      return true;
    if (b.is(a.block()))
      return chainAxis == propertyValue(b, PropertyKind::Axis);
    if (b.is(Blocks::END_ROD))
      return axis(dir) == axis(facing(b));
    const Direction face = opposite(dir);
    if (face == Direction::Down) {
      if constexpr (requires { world.hasTag(b, BlockTag::UnstableBottomCenter); }) {
        if (world.hasTag(b, BlockTag::UnstableBottomCenter))
          return false;
      } else if (b.block().isFenceGate()) {
        return false;
      }
    }
    return shapes_detail::faceSturdyDispatch(world, neighbor, b, face,
                                             SupportType::Center);
  }
#else
  (void)world;
  (void)neighbor;
  (void)dir;
#endif
  return !((a.is(Blocks::HONEY_BLOCK) && b.is(Blocks::SLIME_BLOCK)) ||
           (a.is(Blocks::SLIME_BLOCK) && b.is(Blocks::HONEY_BLOCK))) &&
         (sticky(a) || sticky(b));
}

inline bool base(const BlockState &s) noexcept { return s.block().isPiston(); }

// 对应 `Vec3i.hashCode()` + `java.util.HashMap.hash(Object)`，用于复现
// `PistonBaseBlock.moveBlocks` 里 `Maps.newHashMap()` 对剩余腾空格子的遍历序。
constexpr std::uint32_t javaBlockPosHash(Pos p) noexcept {
  const std::uint32_t x = static_cast<std::uint32_t>(p.x);
  const std::uint32_t y = static_cast<std::uint32_t>(p.y);
  const std::uint32_t z = static_cast<std::uint32_t>(p.z);
  const std::uint32_t h = (y + z * 31u) * 31u + x;
  return h ^ (h >> 16);
}

// 计算把 `positions`（<= 12 个互异坐标）逐一 `put` 进默认初始容量 16、负载阈值
// 12 的 `java.util.HashMap` 后的表容量：12 <= 12 不会因 size 扩容，仅在单桶达到
// TREEIFY_THRESHOLD(8) 且 cap < MIN_TREEIFY_CAPACITY(64) 时翻倍扩容。
inline std::uint32_t
javaHashMapCapacityForPushed(std::span<const Pos> positions) noexcept {
  std::uint32_t cap = 16;
#ifdef TUFF_CARPET
  // Beyond 48 keys the load factor alone requires at least 128 buckets.
  if (positions.size() > 48) {
    while (positions.size() > (cap * 3u) / 4u)
      cap <<= 1;
    return cap;
  }
#endif
  std::array<std::uint8_t, 64> counts{};
  for (std::size_t i = 0; i < positions.size(); ++i) {
    const std::uint32_t bucket = javaBlockPosHash(positions[i]) & (cap - 1u);
    ++counts[bucket];
    if ((counts[bucket] >= 8 || i + 1 > cap * 3 / 4) && cap < 64) {
      cap <<= 1;
      counts.fill(0);
      for (std::size_t j = 0; j <= i; ++j)
        ++counts[javaBlockPosHash(positions[j]) & (cap - 1u)];
    }
  }
  return cap;
}

inline BlockState moving(Direction d, bool stickyType = false) {
  return Blocks::MOVING_PISTON.defaultState()
      .with(PropertyKind::Facing,
            static_cast<std::uint8_t>(static_cast<Facing>(d)))
      .with(PropertyKind::Type,
            stickyType ? static_cast<std::uint8_t>(PistonType::Sticky)
                       : static_cast<std::uint8_t>(PistonType::Normal));
}

inline float deterministicPitchUnit(Pos p, std::int64_t gameTime,
                                    int salt) noexcept {
  std::uint64_t x =
      static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) |
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.y)) << 21) |
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.z)) << 42);
  x ^= static_cast<std::uint64_t>(gameTime) * 0x9E3779B97F4A7C15ULL;
  x ^= static_cast<std::uint64_t>(salt) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  x ^= (x >> 31);
  return static_cast<float>((x >> 40) & 0xFFFFFFu) /
         static_cast<float>(1u << 24);
}

inline Aabb boundsOf(const VoxelShape &shape) {
  Aabb bounds{16, 16, 16, 0, 0, 0};
  for (const auto &box : shape) {
    bounds.minX = std::min(bounds.minX, box.x0 / 16.0);
    bounds.minY = std::min(bounds.minY, box.y0 / 16.0);
    bounds.minZ = std::min(bounds.minZ, box.z0 / 16.0);
    bounds.maxX = std::max(bounds.maxX, box.x1 / 16.0);
    bounds.maxY = std::max(bounds.maxY, box.y1 / 16.0);
    bounds.maxZ = std::max(bounds.maxZ, box.z1 / 16.0);
  }
  return bounds;
}

inline Aabb toAabb(const ShapeBox &box) noexcept {
  return {box.x0 / 16.0, box.y0 / 16.0, box.z0 / 16.0,
          box.x1 / 16.0, box.y1 / 16.0, box.z1 / 16.0};
}

inline Aabb unionBox(const Aabb &a, const Aabb &b) noexcept {
  return {std::min(a.minX, b.minX), std::min(a.minY, b.minY),
          std::min(a.minZ, b.minZ), std::max(a.maxX, b.maxX),
          std::max(a.maxY, b.maxY), std::max(a.maxZ, b.maxZ)};
}

// PistonMath.getMovementArea.
inline Aabb movementArea(const Aabb &aabb, Direction direction,
                         double amount) noexcept {
  double delta = amount * (direction == Direction::Down ||
                                   direction == Direction::West ||
                                   direction == Direction::North
                               ? -1.0
                               : 1.0);
  double min = std::min(delta, 0.0), max = std::max(delta, 0.0);
  switch (direction) {
  case Direction::West:
    return {aabb.minX + min, aabb.minY, aabb.minZ, aabb.minX + max, aabb.maxY,
            aabb.maxZ};
  case Direction::East:
    return {aabb.maxX + min, aabb.minY, aabb.minZ, aabb.maxX + max, aabb.maxY,
            aabb.maxZ};
  case Direction::Down:
    return {aabb.minX, aabb.minY + min, aabb.minZ, aabb.maxX, aabb.minY + max,
            aabb.maxZ};
  case Direction::North:
    return {aabb.minX, aabb.minY, aabb.minZ + min, aabb.maxX, aabb.maxY,
            aabb.minZ + max};
  case Direction::South:
    return {aabb.minX, aabb.minY, aabb.maxZ + min, aabb.maxX, aabb.maxY,
            aabb.maxZ + max};
  case Direction::Up:
  default:
    return {aabb.minX, aabb.maxY + min, aabb.minZ, aabb.maxX, aabb.maxY + max,
            aabb.maxZ};
  }
}

template <class PistonEntity>
inline Aabb byPositionAndProgress(Pos pos, const Aabb &aabb,
                                  const PistonEntity &entity) noexcept {
  double progress = entity.extendedProgress();
  return aabb.move(pos.x + progress * (entity.direction == Direction::East
                                           ? 1.0
                                           : entity.direction == Direction::West
                                                 ? -1.0
                                                 : 0.0),
                   pos.y + progress * (entity.direction == Direction::Up
                                           ? 1.0
                                           : entity.direction == Direction::Down
                                                 ? -1.0
                                                 : 0.0),
                   pos.z + progress *
                               (entity.direction == Direction::South
                                    ? 1.0
                                    : entity.direction == Direction::North
                                          ? -1.0
                                          : 0.0));
}

template <class PistonEntity>
inline BlockState collisionRelatedState(const PistonEntity &entity) {
  if (!entity.extending && entity.source &&
      (entity.movedState.is(Blocks::PISTON) ||
       entity.movedState.is(Blocks::STICKY_PISTON))) {
    auto head = Blocks::PISTON_HEAD.defaultState();
    head = head.with(
        PropertyKind::Facing,
        static_cast<std::uint8_t>(facingOf(
            entity.movedState, static_cast<Facing>(entity.direction))));
    head = head.with(PropertyKind::Short, entity.progress > 0.25f
                                              ? std::uint8_t{1}
                                              : std::uint8_t{0});
    head = head.with(PropertyKind::Type,
                     entity.movedState.is(Blocks::STICKY_PISTON)
                         ? static_cast<std::uint8_t>(PistonType::Sticky)
                         : static_cast<std::uint8_t>(PistonType::Normal));
    return head;
  }
  return entity.movedState;
}

inline double getMovement(const Aabb &moving, Direction movement,
                          const Aabb &entity) noexcept {
  switch (movement) {
  case Direction::East:
    return moving.maxX - entity.minX;
  case Direction::West:
    return entity.maxX - moving.minX;
  case Direction::Down:
    return entity.maxY - moving.minY;
  case Direction::South:
    return moving.maxZ - entity.minZ;
  case Direction::North:
    return entity.maxZ - moving.minZ;
  case Direction::Up:
  default:
    return moving.maxY - entity.minY;
  }
}

template <class W, class PistonEntityPtr>
inline void finalTickT(W &w, const PistonEntityPtr &e) {
  if (!e || e->progressO >= 1)
    return;
  e->progress = e->progressO = 1;
  const Pos pos = e->pos;
  const bool source = e->source;
  const BlockState movedState = e->movedState;
  w.removePistonEntity(pos);
  if (w.getBlock(pos).is(Blocks::MOVING_PISTON)) {
    auto s = source ? airState() : w.updateFromNeighbourShapes(pos, movedState);
    w.setBlock(pos, s, 3);
    w.neighborChanged(pos, s.block());
  }
}

template <class W> inline bool poweredT(W &w, Pos p, Direction f) {
  for (auto d : kDirections)
    if (d != f && w.getSignal(p.relative(d), d) > 0)
      return true;
  if (w.getSignal(p, Direction::Down) > 0)
    return true;
#ifdef TUFF_CARPET
  return carpet::hasQuasiSignal(w, p);
#else
  auto above = p.relative(Direction::Up);
  for (auto d : kDirections)
    if (d != Direction::Down && w.getSignal(above.relative(d), d) > 0)
      return true;
#endif
  return false;
}

} // namespace detail

template <class W>
inline bool pistonIsPushableT(W &w, Pos p, const BlockState &s, Direction d,
                              bool allowDestroy, Direction connection) {
  if (p.y < w.minY() || p.y >= w.maxY() ||
      !PistonWorldTraits<W>::isWithinWorldBorder(w, p))
    return false;
  if (detail::air(s))
    return true;
  if ((d == Direction::Down && p.y == w.minY()) ||
      (d == Direction::Up && p.y == w.maxY() - 1))
    return false;
  if (s.is(Blocks::MOVING_PISTON) || s.is(Blocks::PISTON_HEAD) ||
      s.is(Blocks::OBSIDIAN) || s.is(Blocks::CRYING_OBSIDIAN) ||
      s.is(Blocks::RESPAWN_ANCHOR) || s.is(Blocks::REINFORCED_DEEPSLATE) ||
      s.is(Blocks::BEDROCK))
    return false;
  if (detail::base(s))
    return !extendedOf(s);
  const auto &metadata = blockMetadata(s);
  const PushReaction reaction = pistonReaction(s);
  // Only imported extension states can override these metadata fields.
  const bool extension = !s.isSchemaState();
  if (metadata.hardness == -1 || reaction == PushReaction::Block ||
      (extension && s.getView("hardness") == "-1"))
    return false;
  if (reaction == PushReaction::Destroy)
    return allowDestroy;
  if (reaction == PushReaction::PushOnly)
    return d == connection;
  return !s.block().hasBlockEntity() &&
         !(extension && s.getView("has_block_entity") == "true");
}

template <class W> class PistonStructureResolverT {
public:
  PistonStructureResolverT(W &w, Pos p, Direction f, bool e)
      : world_(w), piston_(p), start_(detail::relative(p, f, e ? 1 : 2)),
        facing_(f), movement_(e ? f : opposite(f)), extending_(e) {}

  bool resolve() {
#ifdef TUFF_CARPET
    push_.resize(pushLimit());
#endif
    pushCount_ = 0;
    destroy_.clear();
    auto s = world_.getBlock(start_);
    if (!pistonIsPushableT(world_, start_, s, movement_, false, facing_)) {
      if (extending_ && pistonReaction(s) == PushReaction::Destroy) {
        destroy_.push_back(start_);
        return true;
      }
      return false;
    }
    if (!addBlockLine(start_, movement_))
      return false;
    for (std::size_t i = 0; i < pushCount_; ++i)
      if (detail::sticky(world_.getBlock(push_[i])) &&
          !addBranchingBlocks(push_[i]))
        return false;
    return true;
  }

  std::span<const Pos> toPush() const noexcept {
    return {push_.data(), pushCount_};
  }
  const std::vector<Pos> &toDestroy() const noexcept { return destroy_; }

private:
  bool addBlockLine(Pos start, Direction connection) {
    auto s = world_.getBlock(start);
    if (detail::air(s) ||
        !pistonIsPushableT(world_, start, s, movement_, false, connection) ||
        detail::eq(start, piston_) ||
        std::any_of(push_.begin(), push_.begin() + pushCount_,
                    [&](Pos p) { return detail::eq(p, start); }))
      return true;
    int count = 1;
    if (count + static_cast<int>(pushCount_) > pushLimit())
      return false;
    while (detail::sticky(s)) {
      auto p = detail::relative(start, opposite(movement_), count);
      auto previous = s;
      s = world_.getBlock(p);
      if (detail::air(s) ||
          !detail::sticks(world_, previous, s, p, opposite(movement_)) ||
          !pistonIsPushableT(world_, p, s, movement_, false,
                             opposite(movement_)) ||
          detail::eq(p, piston_))
        break;
      if (++count + static_cast<int>(pushCount_) > pushLimit())
        return false;
    }
    int added = 0;
    for (int i = count - 1; i >= 0; --i) {
      push_[pushCount_++] = detail::relative(start, opposite(movement_), i);
      ++added;
    }
    for (int i = 1;; ++i) {
      auto p = detail::relative(start, movement_, i);
      auto it = std::find_if(push_.begin(), push_.begin() + pushCount_,
                             [&](Pos q) { return detail::eq(p, q); });
      if (it != push_.begin() + pushCount_) {
        auto index = static_cast<std::size_t>(it - push_.begin());
        std::rotate(push_.begin() + index, push_.begin() + pushCount_ - added,
                    push_.begin() + pushCount_);
        for (std::size_t j = 0; j <= index + static_cast<std::size_t>(added);
             ++j)
          if (detail::sticky(world_.getBlock(push_[j])) &&
              !addBranchingBlocks(push_[j]))
            return false;
        return true;
      }
      s = world_.getBlock(p);
      if (detail::air(s))
        return true;
      if (!pistonIsPushableT(world_, p, s, movement_, true, movement_) ||
          detail::eq(p, piston_))
        return false;
      if (pistonReaction(s) == PushReaction::Destroy) {
        destroy_.push_back(p);
        return true;
      }
      if (pushCount_ >= static_cast<std::size_t>(pushLimit()))
        return false;
      push_[pushCount_++] = p;
      ++added;
    }
  }

  bool addBranchingBlocks(Pos p) {
    auto s = world_.getBlock(p);
    for (auto d : detail::kDirections)
      if (detail::axis(d) != detail::axis(movement_)) {
        auto q = p.relative(d);
        if (detail::sticks(world_, s, world_.getBlock(q), q, d) &&
            !addBlockLine(q, d))
          return false;
      }
    return true;
  }

  W &world_;
  Pos piston_, start_;
  Direction facing_, movement_;
  bool extending_;
#ifdef TUFF_CARPET
  std::vector<Pos> push_;
#else
  std::array<Pos, 12> push_{};
#endif
  std::size_t pushCount_ = 0;
  std::vector<Pos> destroy_;
};

namespace detail {

template <class W>
inline bool moveBlocksT(W &w, Pos p, Direction f, bool extending,
                        bool stickyBase) {
  auto arm = p.relative(f);
  if (!extending && w.getBlock(arm).is(Blocks::PISTON_HEAD))
    w.setBlock(arm, airState(), 276);
  PistonStructureResolverT<W> resolver(w, p, f, extending);
  if (!resolver.resolve())
    return false;
  const auto push = resolver.toPush();
  const auto &destroy = resolver.toDestroy();
#ifdef TUFF_CARPET
  std::vector<std::pair<Pos, BlockState>> removedStorage(push.size());
  std::vector<BlockState> original(push.size()), pushedUpdates(push.size());
#else
  std::array<std::pair<Pos, BlockState>, 12> removedStorage;
  std::array<BlockState, 12> original, pushedUpdates;
#endif
  std::span removed(removedStorage.data(), push.size());
  for (std::size_t i = 0; i < push.size(); ++i) {
    const auto q = push[i];
    auto s = w.getBlock(q);
    original[i] = s;
    removed[i] = {q, s};
  }
  auto movement = extending ? f : opposite(f);
  std::vector<BlockState> destroyedUpdates;
  destroyedUpdates.reserve(destroy.size());
  const auto forgetRemoved = [&](Pos dest) {
    const auto end = std::remove_if(
        removed.begin(), removed.end(),
        [&](const auto &pair) { return eq(pair.first, dest); });
    removed = removed.first(static_cast<std::size_t>(end - removed.begin()));
  };
  for (auto it = destroy.rbegin(); it != destroy.rend(); ++it) {
    auto s = w.getBlock(*it);
    destroyedUpdates.push_back(s);
    PistonWorldTraits<W>::dropBlockLoot(w, *it, s);
    w.setBlock(*it, airState(), 18);
    PistonWorldTraits<W>::gameEventBlockDestroy(w, *it, s);
  }
  for (int i = static_cast<int>(push.size()) - 1; i >= 0; --i) {
    auto s = w.getBlock(push[i]);
    auto dest = push[i].relative(movement);
    forgetRemoved(dest);
    w.setBlock(dest, moving(f), 324);
    PistonWorldTraits<W>::emplacePistonEntity(w, dest, original[i], f,
                                              extending, false);
    pushedUpdates[i] = s;
  }
  if (extending) {
    auto head =
        Blocks::PISTON_HEAD.defaultState()
            .with(PropertyKind::Facing,
                  static_cast<std::uint8_t>(static_cast<Facing>(f)))
            .with(PropertyKind::Type,
                  stickyBase ? static_cast<std::uint8_t>(PistonType::Sticky)
                             : static_cast<std::uint8_t>(PistonType::Normal));
    forgetRemoved(arm);
    w.setBlock(arm, moving(f, stickyBase), 324);
    PistonWorldTraits<W>::emplacePistonEntity(w, arm, head, f, true, true);
  }
  if (removed.size() > 1) {
    const std::uint32_t mask = javaHashMapCapacityForPushed(push) - 1u;
    std::stable_sort(
        removed.begin(), removed.end(),
        [mask](const std::pair<Pos, BlockState> &a,
               const std::pair<Pos, BlockState> &b) {
          return (javaBlockPosHash(a.first) & mask) <
                 (javaBlockPosHash(b.first) & mask);
        });
  }
  for (auto &pair : removed)
    w.setBlock(pair.first, airState(), 82);
  for (auto &pair : removed) {
    w.updateIndirectNeighbourShapes(pair.first, pair.second, 2, 512);
    w.updateNeighbourShapes(pair.first, airState(), 2, 512);
    w.updateIndirectNeighbourShapes(pair.first, airState(), 2, 512);
  }
  std::size_t index = 0;
  for (auto it = destroy.rbegin(); it != destroy.rend(); ++it) {
    auto old = destroyedUpdates[index++];
    w.affectNeighborsAfterRemoval(*it, old, false);
    w.updateIndirectNeighbourShapes(*it, old, 2, 512);
    w.updateNeighborsAt(*it, old.block());
  }
  for (std::size_t i = push.size(); i-- > 0;)
    w.updateNeighborsAt(push[i], pushedUpdates[i].block());
  if (extending)
    w.updateNeighborsAt(arm, Blocks::PISTON_HEAD);
  return true;
}

template <class W> inline void checkT(W &w, Pos p, const BlockState &s) {
  auto f = facing(s);
  bool power = poweredT(w, p, f);
  bool extended = extendedOf(s);
  if (power && !extended) {
    PistonStructureResolverT<W> resolver(w, p, f, true);
    if (resolver.resolve())
      w.blockEvent(p, s.block(), 0, static_cast<int>(f));
  } else if (!power && extended) {
    auto e = w.pistonEntityAt(relative(p, f, 2));
    int event = 1;
    if (w.getBlock(relative(p, f, 2)).is(Blocks::MOVING_PISTON) && e &&
        e->direction == f && e->extending &&
        (e->progressO < 0.5f || w.gameTime() == e->lastTicked ||
         PistonWorldTraits<W>::isHandlingTick(w)))
      event = 2;
    w.blockEvent(p, s.block(), event, static_cast<int>(f));
  }
}

template <class W, class E>
inline void moveEntityByPistonImplT(W &world, Direction pistonDirection,
                                    E &entity, double delta,
                                    Direction movement) {
  using Body = PistonBodyTraits<E>;
  const Vec3 previous = Body::position(entity);
  const Pos step = Pos{}.relative(movement);
  {
    struct RestoreClip {
      std::optional<Direction> &clip;
      std::optional<Direction> previous;
      ~RestoreClip() { clip = previous; }
    } restore{world.pistonNoClip, world.pistonNoClip};
    world.pistonNoClip = pistonDirection;
    Body::move(world, entity, {delta * step.x, delta * step.y, delta * step.z});
  }
  Body::afterMove(world, entity, previous);
}

template <class W, class E>
inline void fixEntityWithinPistonBaseT(W &world, Pos pos, E &entity,
                                       Direction movement,
                                       double deltaProgress) {
  Aabb entityBox = PistonBodyTraits<E>::bounds(entity);
  Aabb pistonBox{double(pos.x), double(pos.y), double(pos.z), pos.x + 1.0,
                 pos.y + 1.0, pos.z + 1.0};
  if (!entityBox.intersects(pistonBox))
    return;
  Direction opp = tuff::opposite(movement);
  double delta = getMovement(pistonBox, opp, entityBox) + 0.01;
  Aabb intersection{std::max(entityBox.minX, pistonBox.minX),
                    std::max(entityBox.minY, pistonBox.minY),
                    std::max(entityBox.minZ, pistonBox.minZ),
                    std::min(entityBox.maxX, pistonBox.maxX),
                    std::min(entityBox.maxY, pistonBox.maxY),
                    std::min(entityBox.maxZ, pistonBox.maxZ)};
  double deltaIntersected = getMovement(pistonBox, opp, intersection) + 0.01;
  if (std::abs(delta - deltaIntersected) < 0.01) {
    delta = std::min(delta, deltaProgress) + 0.01;
    moveEntityByPistonImplT(world, movement, entity, delta, opp);
  }
}

template <class W, class PistonEntity>
inline void moveCollidedEntitiesT(W &world, Pos pos, float newProgress,
                                  const PistonEntity &self) {
  Direction movement = self.movementDirection();
  double deltaProgress = newProgress - self.progress;
  const BlockState relatedState = collisionRelatedState(self);
  const VoxelShape &shape = collisionShape(relatedState);
  if (shape.empty())
    return;
  Aabb aabb = byPositionAndProgress(pos, boundsOf(shape), self);
  auto entities = world.entitiesIn(
      unionBox(movementArea(aabb, movement, deltaProgress), aabb));
  if (entities.empty())
    return;
  bool causeBounce = self.movedState.is(Blocks::SLIME_BLOCK);
  for (auto *entityPtr : entities) {
    if (!entityPtr)
      continue;
    auto &entity = *entityPtr;
    using Body = PistonBodyTraits<std::remove_reference_t<decltype(entity)>>;
    if (PistonWorldTraits<W>::entityIgnoresPistonPush(entity))
      continue;
    if (causeBounce) {
      if (PistonWorldTraits<W>::entityIsPlayer(entity))
        continue;
      Vec3 movementVec = Body::velocity(entity);
      if (movement == Direction::East || movement == Direction::West)
        movementVec.x = movement == Direction::East ? 1.0 : -1.0;
      else if (movement == Direction::Up || movement == Direction::Down)
        movementVec.y = movement == Direction::Up ? 1.0 : -1.0;
      else
        movementVec.z = movement == Direction::South ? 1.0 : -1.0;
      Body::setVelocity(entity, movementVec);
    }
    const Aabb bounds = Body::bounds(entity);
    double delta = 0;
    for (const auto &part : shape) {
      Aabb moving = movementArea(
          byPositionAndProgress(pos, toAabb(part), self), movement,
          deltaProgress);
      if (!moving.intersects(bounds))
        continue;
      delta = std::max(delta, getMovement(moving, movement, bounds));
      if (delta >= deltaProgress)
        break;
    }
    if (delta <= 0)
      continue;
    delta = std::min(delta, deltaProgress) + 0.01;
    moveEntityByPistonImplT(world, movement, entity, delta, movement);
    if (!self.extending && self.source)
      fixEntityWithinPistonBaseT(world, pos, entity, movement, deltaProgress);
  }
}

template <class W, class PistonEntity>
inline void moveStuckEntitiesT(W &world, Pos pos, float newProgress,
                               const PistonEntity &self) {
  if (!self.movedState.is(Blocks::HONEY_BLOCK))
    return;
  Direction movement = self.movementDirection();
  if (movement != Direction::East && movement != Direction::West &&
      movement != Direction::North && movement != Direction::South)
    return;
  double stickyTop = boundsOf(collisionShape(self.movedState)).maxY;
  Aabb aabb = byPositionAndProgress(pos, {0, stickyTop, 0, 1, 1.500001, 1}, self);
  double deltaProgress = newProgress - self.progress;
  for (auto *entityPtr : world.entitiesIn(aabb)) {
    if (!entityPtr)
      continue;
    auto &entity = *entityPtr;
    using Body = PistonBodyTraits<std::remove_reference_t<decltype(entity)>>;
    if (PistonWorldTraits<W>::entityIgnoresPistonPush(entity) ||
        !Body::onGround(entity))
      continue;
    const Vec3 position = Body::position(entity);
    if (!Body::supportedBy(entity, pos) &&
        !(position.x >= aabb.minX && position.x <= aabb.maxX &&
          position.z >= aabb.minZ && position.z <= aabb.maxZ))
      continue;
    moveEntityByPistonImplT(world, movement, entity, deltaProgress, movement);
  }
}

} // namespace detail

template <class W>
inline void pistonNeighborChangedT(W &w, Pos p, const BlockState &s) {
  if (detail::base(s))
    detail::checkT(w, p, s);
}

template <class W>
inline void pistonOnPlaceT(W &w, Pos p, const BlockState &s,
                           const BlockState &old) {
  if (detail::base(s) && !old.sameBlock(s) && !w.pistonEntityAt(p))
    detail::checkT(w, p, s);
}

template <class W>
inline bool pistonBlockEventT(W &w, Pos p, const BlockState &s, int type,
                              int data) {
  auto f = detail::facing(s);
  bool power = detail::poweredT(w, p, f);
  auto extended = s.with(PropertyKind::Extended, std::uint8_t{1});
  if (power && (type == 1 || type == 2)) {
    w.setBlock(p, extended, 2);
    return false;
  }
  if (!power && type == 0)
    return false;
  bool isSticky = s.is(Blocks::STICKY_PISTON);
  if (type == 0) {
    if (!detail::moveBlocksT(w, p, f, true, isSticky))
      return false;
    w.setBlock(p, extended, 67);
    const float pitch =
        detail::deterministicPitchUnit(p, w.gameTime(), 0) * 0.25f + 0.6f;
    PistonWorldTraits<W>::onPistonExtendEffects(w, p, extended, pitch);
  } else if (type == 1 || type == 2) {
    auto arm = p.relative(f);
    detail::finalTickT(w, w.pistonEntityAt(arm));
    auto m = detail::moving(f, isSticky);
    w.setBlock(p, m, 276);
    Direction saved = detail::kDirections[(data & 7) % 6];
    PistonWorldTraits<W>::emplacePistonEntity(
        w, p,
        (isSticky ? Blocks::STICKY_PISTON : Blocks::PISTON)
            .defaultState()
            .with(PropertyKind::Facing,
                  static_cast<std::uint8_t>(static_cast<Facing>(saved)))
            .with(PropertyKind::Extended, std::uint8_t{0}),
        f, false, true);
    w.updateNeighborsAt(p, m.block());
    w.updateNeighbourShapes(p, m, 2, 512);
    if (isSticky) {
      auto two = detail::relative(p, f, 2);
      auto moved = w.getBlock(two);
      auto e = w.pistonEntityAt(two);
      bool piece = moved.is(Blocks::MOVING_PISTON) && e && e->direction == f &&
                   e->extending;
      if (piece)
        detail::finalTickT(w, e);
      else if (type != 1 || detail::air(moved) ||
               !pistonIsPushableT(w, two, moved, opposite(f), false, f) ||
               (pistonReaction(moved) != PushReaction::Normal &&
                !detail::base(moved)))
        w.setBlock(arm, airState(), 3);
      else
        detail::moveBlocksT(w, p, f, false, true);
    } else
      w.setBlock(arm, airState(), 3);
    const float pitch =
        detail::deterministicPitchUnit(p, w.gameTime(), 1) * 0.15f + 0.6f;
    PistonWorldTraits<W>::onPistonContractEffects(w, p, m, pitch);
  }
  return true;
}

template <class W, class E>
inline void moveEntityByPistonT(W &world, Direction pistonDirection, E &entity,
                                double delta, Direction movement) {
  detail::moveEntityByPistonImplT(world, pistonDirection, entity, delta,
                                  movement);
}

// A host may schedule one motion directly, without ticker slots or a manager.
template <class W, class Motion>
inline void tickMovingPistonT(W &w, Motion &e) {
  if (e.removed || !w.isLoaded(e.pos))
    return;
  if (!PistonWorldTraits<W>::isBlockTickPosReady(w, e.pos))
    return;
  e.lastTicked = w.gameTime();
  e.progressO = e.progress;
  if (e.progressO >= 1) {
    // A sparse host may erase the motion immediately on removal.
    const Pos pos = e.pos;
    const BlockState movedState = e.movedState;
    w.removePistonEntity(pos);
    detail::trace(w, "piston_entity_remove", pos, "");
    PistonWorldTraits<W>::onPistonCompleted(w, pos);
    if (w.getBlock(pos).is(Blocks::MOVING_PISTON)) {
      detail::trace(w, "piston_shape_resolve", pos, "");
      auto s = w.updateFromNeighbourShapes(pos, movedState);
      if (detail::air(s)) {
        detail::trace(w, "piston_set_block", pos, "340");
        w.setBlock(pos, movedState, 340);
        w.updateOrDestroy(pos, movedState, s, 3, 512);
      } else {
        if (waterloggedOf(s))
          s = s.with(PropertyKind::Waterlogged, std::uint8_t{0});
        detail::trace(w, "piston_set_block", pos, "67");
        w.setBlock(pos, s, 67);
        detail::trace(w, "piston_self_notify", pos, s.name());
        w.neighborChanged(pos, s.block());
      }
    }
  } else {
    float next = e.progress + 0.5f;
    detail::moveCollidedEntitiesT(w, e.pos, next, e);
    detail::moveStuckEntitiesT(w, e.pos, next, e);
    e.progress = std::min(1.0f, next);
    PistonWorldTraits<W>::onPistonMutated(w, e.pos);
  }
}

template <class W, class Slot>
inline void pistonTickSingleSlotT(W &w, Slot &slot) {
  if (!slot.removed && slot.entity)
    tickMovingPistonT(w, *slot.entity);
}

template <class W> inline void pistonTickBlockEntitiesT(W &w) {
  w.mergePendingPistonTickers();
  auto &tickers = w.blockEntityTickers();
  struct PassGuard {
    bool &flag;
    explicit PassGuard(bool &value) : flag(value) { flag = true; }
    ~PassGuard() { flag = false; }
  } guard{tickers.tickingPistonBlockEntities};
  const std::size_t count = tickers.pistonTickers.size();
  for (std::size_t i = 0; i < count; ++i)
    pistonTickSingleSlotT(w, *tickers.pistonTickers[i]);
  w.sweepPistonTickers();
}

template <class W> inline void pistonPreRemoveSideEffectsT(W &w, Pos p) {
  detail::finalTickT(w, w.pistonEntityAt(p));
}

} // namespace tuff::piston_core
