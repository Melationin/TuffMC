// `BaseFireBlock` / `FireBlock` / `SoulFireBlock` 行为实现与 O(1) 可燃性查找表。

#include "world/block/blocks/block_families_internal.hpp"
#include "world/block/blocks/fluid_env_world_traits.hpp"
#include "tuff/simulation/blocks/fire_core.hpp"

#include <array>
#include <span>
#include <string_view>

namespace tuff {
namespace {

bool fireCanBurn(const BlockState &state) {
  return fireFlammability(state).ignite > 0;
}

void fireOnPlace(World &world, Pos p, const BlockState &state,
                 const BlockState &oldState, bool movedByPiston) {
  fire_sim::fireOnPlaceT(world, p, state, oldState, movedByPiston);
}

BlockState fireUpdateShape(World &world, Pos p, const BlockState &state,
                           Direction dir, Pos neighborPos,
                           const BlockState &neighbor) {
  return fire_sim::fireUpdateShapeT(world, p, state, dir, neighborPos,
                                    neighbor);
}

void fireTick(World &world, Pos pos, const BlockState &initialState, Random &) {
  fire_sim::fireTickT(world, pos, initialState);
}

BlockState soulFireUpdateShape(World &world, Pos p, const BlockState &state,
                               Direction dir, Pos neighborPos,
                               const BlockState &neighbor) {
  return fire_sim::soulFireUpdateShapeT(world, p, state, dir, neighborPos,
                                        neighbor);
}

} // namespace

FireOdds fireFlammability(const BlockState &state) {
  const fire_sim::FireOdds odds = fire_sim::fireFlammability(state);
  return FireOdds{odds.ignite, odds.burn};
}

BlockState baseFireStateForPlacement(const RandomTickAccess &level, Pos pos) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = level.getBlock(belowPos);
  const auto soulBase =
      level.hasBlockTag(belowState, "minecraft:soul_fire_base_blocks");
  if (soulBase && *soulBase)
    return Blocks::SOUL_FIRE.defaultState();
  if (!fireCanBurn(belowState) &&
      !level.isFaceSturdy(belowPos, belowState, Direction::Up)) {
    BlockState result = Blocks::FIRE.defaultState();
    for (Direction dir : detail::kAllDirections) {
      const std::string_view prop = detail::facePropertyName(dir);
      if (!prop.empty()) {
        const bool burn = fireCanBurn(level.getBlock(pos.relative(dir)));
        result = result.with(prop, burn ? "true" : "false");
      }
    }
    return result;
  }
  return Blocks::FIRE.defaultState();
}

namespace detail {

void bindFireBlockBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr std::array<BlockBehavioursEntry, 2> kEntries{{
      {&Blocks::FIRE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &fireOnPlace;
         beh.updateShape = &fireUpdateShape;
         beh.tick = &fireTick;
       }},
      {&Blocks::SOUL_FIRE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &fireOnPlace;
         beh.updateShape = &soulFireUpdateShape;
       }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

} // namespace detail
} // namespace tuff
