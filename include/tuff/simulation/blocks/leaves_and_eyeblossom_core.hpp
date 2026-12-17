#pragma once
// 独立树叶距离/衰减更新与眼花昼夜切换模拟模板核心（零 World / Entity /
// GameEvent / Loot / RandomTickAccess / tuff_core 依赖）。
#include "tuff/simulation/blocks/plant_common.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace tuff::plant_sim {

inline constexpr int kLeavesDecayDistance = 7;

// ---------------------------------------------------------------------------
// LeavesBlock (26.1 LeavesBlock.java)
// ---------------------------------------------------------------------------
template <class W>
inline bool preventsNearbyLeafDecayT(const W &world, const BlockState &state) {
  return PlantWorldTraits<W>::hasBlockTag(
      world, state, "minecraft:prevents_nearby_leaf_decay");
}

template <class W>
inline std::optional<int> leavesOptionalDistanceAtT(const W &world,
                                                    const BlockState &state) {
  if (preventsNearbyLeafDecayT(world, state))
    return 0;
  if (state.block().isLeaves() && state.hasProperty("distance"))
    return plant_sim::parseIntView(state.getView("distance"),
                                   kLeavesDecayDistance);
  return std::nullopt;
}

template <class W>
inline int leavesDistanceAtT(const W &world, const BlockState &state) {
  return leavesOptionalDistanceAtT(world, state).value_or(kLeavesDecayDistance);
}

inline int leavesDistanceOf(const BlockState &state) noexcept {
  return plant_sim::parseIntView(state.getView("distance"),
                                 kLeavesDecayDistance);
}

template <class W>
inline BlockState leavesUpdateDistanceT(W &world, Pos pos,
                                        const BlockState &state) {
  int newDistance = kLeavesDecayDistance;
  for (Direction direction : kJavaDirectionValues) {
    newDistance = std::min(
        newDistance,
        leavesDistanceAtT(world, world.getBlock(pos.relative(direction))) + 1);
    if (newDistance == 1)
      break;
  }
  return state.with("distance", plant_sim::intDigitView(newDistance));
}

inline bool leavesDecaying(const BlockState &state) noexcept {
  return state.getView("persistent") != "true" &&
         plant_sim::leavesDistanceOf(state) == kLeavesDecayDistance;
}

template <class W>
inline BlockState leavesUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                     Direction, Pos,
                                     const BlockState &neighbor) {
  const int distanceFromNeighbor = leavesDistanceAtT(world, neighbor) + 1;
  if (distanceFromNeighbor != 1 ||
      plant_sim::leavesDistanceOf(state) != distanceFromNeighbor)
    world.scheduleTick(pos, state.block(), 1);
  return state;
}

template <class W>
inline void leavesTickT(W &world, Pos pos, const BlockState &state) {
  world.setBlock(pos, leavesUpdateDistanceT(world, pos, state), 3);
}

template <class W>
inline BlockState leavesPlacementStateT(BlockState defaultState, W &world,
                                        Pos pos) {
  const bool waterlogged =
      tuff::fluidStateOf(world.getBlock(pos)).is(Fluids::water());
  BlockState state = defaultState.with("persistent", "true");
  if (state.hasProperty("waterlogged"))
    state = state.with("waterlogged", waterlogged ? "true" : "false");
  return leavesUpdateDistanceT(world, pos, state);
}

// ---------------------------------------------------------------------------
// EyeblossomBlock (26.1 EyeblossomBlock.java)
// ---------------------------------------------------------------------------
inline bool eyeblossomIsOpenVariant(const BlockState &state) noexcept {
  return state.is(Blocks::OPEN_EYEBLOSSOM) ||
         state.is(Blocks::POTTED_OPEN_EYEBLOSSOM);
}

inline BlockState eyeblossomOppositeState(const BlockState &state) {
  if (state.is(Blocks::OPEN_EYEBLOSSOM))
    return Blocks::CLOSED_EYEBLOSSOM.defaultState();
  if (state.is(Blocks::CLOSED_EYEBLOSSOM))
    return Blocks::OPEN_EYEBLOSSOM.defaultState();
  if (state.is(Blocks::POTTED_OPEN_EYEBLOSSOM))
    return Blocks::POTTED_CLOSED_EYEBLOSSOM.defaultState();
  if (state.is(Blocks::POTTED_CLOSED_EYEBLOSSOM))
    return Blocks::POTTED_OPEN_EYEBLOSSOM.defaultState();
  return state;
}

inline bool eyeblossomShouldBeOpen(const BlockState &state,
                                   std::optional<bool> attribute) noexcept {
  return attribute.value_or(plant_sim::eyeblossomIsOpenVariant(state));
}

template <class Host, class R>
inline bool eyeblossomTryChangeStateT(Host &host, Pos pos,
                                      const BlockState &state, R &random) {
  const bool isOpen = plant_sim::eyeblossomIsOpenVariant(state);
  if (plant_sim::eyeblossomShouldBeOpen(state, host.open()) == isOpen)
    return false;
  host.setBlock(pos, plant_sim::eyeblossomOppositeState(state));
  host.gameEventBlockChange(pos, state);
  host.spawnTransformParticle(pos, !isOpen, random);
  // `BlockPos.betweenClosed`：x 最快、其次 y、最后 z。
  for (int z = pos.z - 3; z <= pos.z + 3; ++z) {
    for (int y = pos.y - 2; y <= pos.y + 2; ++y) {
      for (int x = pos.x - 3; x <= pos.x + 3; ++x) {
        const Pos nearby{x, y, z};
        if (!(host.blockAt(nearby) == state))
          continue;
        const double dx = static_cast<double>(x - pos.x);
        const double dy = static_cast<double>(y - pos.y);
        const double dz = static_cast<double>(z - pos.z);
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        const int minDelay = static_cast<int>(distance * 5.0);
        const int maxDelay = static_cast<int>(distance * 10.0);
        const int delay = random.nextInt(maxDelay - minDelay + 1) + minDelay;
        host.scheduleTick(nearby, state.block(), delay);
      }
    }
  }
  return true;
}

template <class W> struct PlantEyeblossomHost {
  W &world;
  std::optional<bool> open() const {
    return PlantWorldTraits<W>::eyeblossomOpen(world);
  }
  BlockState blockAt(Pos pos) const { return world.getBlock(pos); }
  void setBlock(Pos pos, BlockState state) { world.setBlock(pos, state, 3); }
  void scheduleTick(Pos pos, const Block &block, int delay) {
    world.scheduleTick(pos, block, delay);
  }
  void gameEventBlockChange(Pos pos, const BlockState &state) {
    PlantWorldTraits<W>::gameEventBlockChange(world, pos, state);
  }
  template <class R>
  void spawnTransformParticle(Pos pos, bool nowOpen, R &random) {
    const double lifetime = 0.5 + random.nextDouble();
    const double vx = random.nextDouble() - 0.5;
    const double vy = random.nextDouble() + 1.0;
    const double vz = random.nextDouble() - 0.5;
    PlantWorldTraits<W>::sendEyeblossomTrailParticle(world, pos, nowOpen,
                                                      lifetime, vx, vy, vz);
  }
};

template <class W, class R>
inline void eyeblossomTickWithRandomT(W &world, Pos pos,
                                      const BlockState &state, R &random) {
  PlantEyeblossomHost<W> host{world};
  if (eyeblossomTryChangeStateT(host, pos, state, random)) {
    const bool nowOpen = !plant_sim::eyeblossomIsOpenVariant(state);
    PlantWorldTraits<W>::playSound(
        world,
        nowOpen ? "minecraft:block.eyeblossom.open"
                : "minecraft:block.eyeblossom.close",
        pos, 1.0f, 1.0f);
  }
}

template <class W>
inline void eyeblossomTickT(W &world, Pos pos, const BlockState &state) {
  eyeblossomTickWithRandomT(world, pos, state, world.random);
}

} // namespace tuff::plant_sim
