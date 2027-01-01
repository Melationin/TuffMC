#pragma once
// 完整 `World` 的 `FluidWorldTraits<World>` 特化适配器：
// 将 `tuff_simulation` 流体模拟模板内核的环境规则、掉落物、世界事件、音效、
// 动态碰撞箱与支撑面查询转发至 `World` 原生实现。
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/fluid/fluid_flow_core.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"

#include <string_view>

namespace tuff::fluid_sim {

template <> struct FluidWorldTraits<World> {
  static void spreadTo(World &, Pos, const BlockState &, Direction,
                       const FluidState &, const Fluid &);

  static bool fastLava(const World &w) noexcept { return w.fastLava; }

  static bool waterSourceConversion(const World &w) noexcept {
    return w.rules.waterSourceConversion;
  }

  static bool lavaSourceConversion(const World &w) noexcept {
    return w.rules.lavaSourceConversion;
  }

  static void dropBlockLoot(World &w, Pos pos, const BlockState &state) {
    w.dropBlockLoot(pos, state);
  }

  static void levelEvent(World &w, int eventId, Pos pos, int data) {
    w.levelEvent(eventId, pos, data);
  }

  static void playSound(World &w, std::string_view soundId, Pos pos,
                        float volume, float pitch) {
    w.playSound(soundId, SoundSource::Blocks, pos, volume, pitch);
  }

  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static VoxelShape collisionShape(World &w, Pos pos, const BlockState &state) {
    return tuff::collisionShape(w, pos, state);
  }

  static bool hasTag(const World &w, const BlockState &state,
                     BlockTag tag) noexcept {
    return w.hasTag(state, tag);
  }
};

} // namespace tuff::fluid_sim
