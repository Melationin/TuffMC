#pragma once
#include "tuff/world/entity/item/falling_block.hpp"
// 完整 `World` 的 `BuildingWorldTraits<World>` 特化适配器：
// 将 `tuff_simulation` B2 建筑/装饰/告示牌/铜家族模板内核的支撑面、音效、
// 游戏事件、流体刻、下落方块实体生成、可替换判定与标签查询转发至 `World` 原生实现。
#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "world/block/redstone/world_traits.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/blocks/common.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

#include <string_view>

namespace tuff::building_sim {

template <> struct BuildingWorldTraits<World> {
  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static void playSound(World &w, std::string_view soundId, Pos pos,
                        float volume, float pitch) {
    w.playSound(soundId, SoundSource::Blocks, pos, volume, pitch);
  }

  static void playSoundRandomPitch(World &w, std::string_view soundId,
                                   Pos pos) {
    const float pitch = w.random.nextFloat() * 0.1f + 0.9f;
    w.playSound(soundId, SoundSource::Blocks, pos, 1.0f, pitch);
  }

  static void gameEvent(World &w, BuildingGameEvent ev, Pos pos) {
    switch (ev) {
    case BuildingGameEvent::BlockOpen:
      w.gameEvent(GameEventId::BlockOpen, pos);
      break;
    case BuildingGameEvent::BlockClose:
      w.gameEvent(GameEventId::BlockClose, pos);
      break;
    case BuildingGameEvent::BlockDestroy:
      w.gameEvent(GameEventId::BlockDestroy, pos);
      break;
    }
  }

  static void scheduleWaterTick(World &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static void spawnFallingBlock(World &w, Pos pos, const BlockState &state) {
    FallingBlockEntity::fall(w, pos, state);
  }

  static void destroyBlockWithFluidFallback(World &w, Pos pos, bool drop) {
    tuff::detail::destroyBlockWithFluidFallback(w, pos, drop);
  }

  static bool isReplaceableForFalling(const World &, const BlockState &state) {
    return tuff::isReplaceable(state);
  }

  static bool isWaterAt(const World &, Pos, const BlockState &state) {
    return fluidHasTag(fluidStateOf(state).getType(), FluidTag::Water);
  }

  static bool hasTag(const World &w, const BlockState &state,
                     BlockTag tag) noexcept {
    return w.hasTag(state, tag);
  }

  static bool hasBlockTag(const World &w, const BlockState &state,
                          std::string_view tagName) {
    return w.hasBlockTag(state, tagName).value_or(false);
  }

  static bool canSurvive(World &w, Pos pos, const BlockState &state) {
    return state.block().canSurvive(w, pos, state);
  }

  static BlockState wallUpdateShape(World &w, Pos pos, const BlockState &state,
                                    Direction dir, const BlockState &neighbor) {
    return tuff::wallUpdateShape(w, pos, state, dir, neighbor);
  }

  static BlockState stairUpdateShape(World &w, Pos pos, const BlockState &state,
                                     Direction dir,
                                     const BlockState &neighbor) {
    return tuff::stairUpdateShape(w, pos, state, dir, neighbor);
  }

  static BlockState fenceUpdateShape(World &w, Pos pos, const BlockState &state,
                                     Direction dir,
                                     const BlockState &neighbor) {
    return tuff::fenceUpdateShape(w, pos, state, dir, neighbor);
  }

  static BlockState ironBarsUpdateShape(World &w, Pos pos,
                                        const BlockState &state, Direction dir,
                                        const BlockState &neighbor) {
    return tuff::ironBarsUpdateShape(w, pos, state, dir, neighbor);
  }
};

} // namespace tuff::building_sim
