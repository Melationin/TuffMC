#pragma once
// 完整 `World` 的 B4 行为适配特征特化：
// 提供 `PlantWorldTraits<World>`，将农作物、生长植物、陆生植物、树叶与眼花
// 核心模板中的世界环境查询、掉落物、事件、音效与粒子转发至 `World` 原生实现。
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/blocks/plant_common.hpp"
#include "tuff/world/block/block_eyeblossom.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace tuff::plant_sim {

template <> struct PlantWorldTraits<World> {
  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static bool isFaceFullBlockSupportOrCollision(World &w, Pos neighbourPos,
                                                const BlockState &neighbourState,
                                                Direction dirToNeighbour) {
    return tuff::faceSturdy(w, neighbourPos, neighbourState,
                            tuff::opposite(dirToNeighbour), SupportType::Full) ||
           neighbourState.block().isLeaves();
  }

  static bool isSolidRender(const World &, Pos, const BlockState &state) {
    return tuff::isSolidRenderState(state);
  }

  static std::optional<int> rawBrightness(const World &w, Pos pos) {
    return w.rawBrightness(pos);
  }

  static bool hasBlockTag(const World &w, const BlockState &s,
                          std::string_view tagName) {
    return w.hasBlockTag(s, tagName).value_or(false);
  }

  static bool hasTag(const World &w, const BlockState &s, BlockTag tag) noexcept {
    return w.hasTag(s, tag);
  }

  static void scheduleWaterTick(World &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static void dropBlockLoot(World &w, Pos pos, const BlockState &state) {
    w.dropBlockLoot(pos, state);
  }

  static void removeBlock(World &w, Pos pos, bool movedByPiston) {
    w.removeBlock(pos, movedByPiston);
  }

  static void destroyBlockWithFluidFallback(World &w, Pos pos, bool drop) {
    tuff::detail::destroyBlockWithFluidFallback(w, pos, drop);
  }

  static void playSound(World &w, std::string_view soundId, Pos pos,
                        float volume, float pitch) {
    w.playSound(soundId, SoundSource::Blocks, pos, volume, pitch);
  }

  static void gameEventBlockChange(World &w, Pos pos, const BlockState &state) {
    w.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(state));
  }

  static void sendEyeblossomTrailParticle(World &w, Pos pos, bool nowOpen,
                                           double lifetime, double vx,
                                           double vy, double vz) {
    const Vec3 start{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
    const Vec3 target{start.x + vx * lifetime, start.y + vy * lifetime,
                      start.z + vz * lifetime};
    const std::int32_t rgb = nowOpen ? 16545810 : 6250335;
    const std::int32_t duration = static_cast<std::int32_t>(20.0 * lifetime);
    w.sendParticles("minecraft:trail", start, 1, Vec3{0.0, 0.0, 0.0}, 0.0f,
                    TrailParticlePayload{target, rgb, duration});
  }

  static std::int64_t dayTime(const World &w) { return w.dayTime(); }

  static bool isOverworldNatural(const World &w) noexcept {
    return !w.dimension().hasFixedTime &&
           w.dimension().defaultClock == "minecraft:overworld";
  }

  static std::optional<bool> eyeblossomOpen(const World &w) {
    return tuff::eyeblossomOpenIn(w);
  }

  static bool isPeaceful(const World &w) noexcept {
    return w.difficulty == Difficulty::Peaceful;
  }

  static bool canSurvive(World &w, Pos pos, const BlockState &state) {
    return state.block().canSurvive(w, pos, state);
  }

  static void turnToDirt(World &w, Pos pos) {
    tuff::detail::turnToDirtWithoutSource(w, pos);
  }
};

} // namespace tuff::plant_sim
