#pragma once
#include "tuff/world/entity/item/falling_block.hpp"
// 完整 `World` 的 B3 行为适配特征特化：
// 提供 `FireWorldTraits<World>`、`AquaticWorldTraits<World>` 与
// `DripstoneWorldTraits<World>`，将火焰、水生/冰雪、滴水石锥与紫水晶核心
// 模板中的世界环境查询、掉落物、事件、音效与实体生成转发至 `World` 原生实现。
#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "world/fluid/fluid_world_traits.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/blocks/aquatic_core.hpp"
#include "tuff/simulation/blocks/dripstone_core.hpp"
#include "tuff/simulation/blocks/fire_core.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <string_view>

namespace tuff::fire_sim {

template <> struct FireWorldTraits<World> {
  static bool doFireTick(const World &w) noexcept {
    return w.rules.fireSpreadRadiusAroundPlayer != 0;
  }

  static bool tntExplodes(const World &w) noexcept {
    return w.rules.tntExplodes;
  }

  static bool isRaining(const World &w) noexcept { return w.isRaining(); }

  static bool isRainingAt(const World &w, Pos pos) noexcept {
    return w.isRainingAt(pos);
  }

  static bool infiniburn(const World &w, const BlockState &state) {
    return w.hasBlockTag(state, w.dimension().infiniburn).value_or(false);
  }

  static bool hasSoulFireBase(const World &w, const BlockState &state) {
    return w.hasBlockTag(state, "minecraft:soul_fire_base_blocks")
        .value_or(false);
  }

  static int difficultyId(const World &w) noexcept {
    return static_cast<int>(w.difficulty);
  }

  static bool isHumidBiome(const World &w, Pos pos) {
    return EnvironmentAttributes::increasedFireBurnout(w.dimension(),
                                                       w.getBiome(pos));
  }

  static bool anyPlayerCloseEnough(const World &w, Pos pos) {
    return w.anyPlayerCloseEnoughForFireSpread(pos);
  }

  static bool tryIgniteNetherPortal(World &w, Pos pos) {
    if (isInPortalDimension(w)) {
      if (auto shape =
              PortalShape::findEmptyPortalShape(w, pos, PortalAxis::X);
          shape.has_value()) {
        shape->createPortalBlocks(w);
        return true;
      }
    }
    return false;
  }

  static void spawnPrimedTnt(World &w, Pos pos) {
    const Vec3 spawnPos{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5};
    w.spawnPrimedTnt(spawnPos, 80);
  }

  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static void playSound(World &w, std::string_view soundId, Pos pos,
                        float volume, float pitch) {
    const Vec3 spawnPos{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5};
    w.playSound(soundId, SoundSource::Blocks, spawnPos, volume, pitch);
  }

  static void gameEventPrimeFuse(World &w, Pos pos) {
    w.gameEvent(GameEventId::PrimeFuse, pos);
  }
};

} // namespace tuff::fire_sim

namespace tuff::aquatic_sim {

template <> struct AquaticWorldTraits<World> {
  static bool waterEvaporates(const World &w) noexcept {
    return w.waterEvaporates;
  }

  static void scheduleWaterTick(World &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static void scheduleLavaTick(World &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::lava()),
                        Fluids::lava().tickDelay());
  }

  static int blockBrightness(const World &w, Pos pos) {
    return w.blockBrightness(pos).value_or(0);
  }

  static int skyDarken(const World &w) noexcept { return w.skyDarken; }

  static int localBrightnessForFrostedIce(World &w, Pos p) {
    int brightness = 0;
    if (!w.dimension().hasSkyLight) {
      brightness = w.blockBrightness(p).value_or(0);
    } else if (w.skyBrightness(p).has_value() ||
               w.blockBrightness(p).has_value()) {
      brightness = w.maxLocalRawBrightness(p, w.skyDarken);
    } else if (w.canSeeSky(p.relative(Direction::Up))) {
      brightness = std::max(0, 15 - w.skyDarken);
    }
    return brightness;
  }

  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static VoxelShape collisionShape(World &w, Pos pos, const BlockState &state) {
    return tuff::collisionShape(w, pos, state);
  }

  static void playSound(World &w, std::string_view soundId, Pos pos,
                        float volume, float pitch) {
    w.playSound(soundId, SoundSource::Blocks, pos, volume, pitch);
  }

  static void levelEvent(World &w, int eventId, Pos pos, int data) {
    w.levelEvent(eventId, pos, data);
  }

  static void levelEventBlockState(World &w, int eventId, Pos pos,
                                   const BlockState &state) {
    w.levelEventBlockState(eventId, pos, state);
  }

  static void gameEventBlockChange(World &w, Pos pos) {
    w.gameEvent(GameEventId::BlockChange, pos);
  }

  static void gameEventBlockDestroy(World &w, Pos pos,
                                    const BlockState &state) {
    w.gameEvent(GameEventId::BlockDestroy, pos, GameEventContext::of(state));
  }

  static void dropBlockLoot(World &w, Pos pos, const BlockState &state) {
    w.dropBlockLoot(pos, state);
  }

  static void dropBlockLootForSponge(World &w, Pos pos,
                                     const BlockState &state) {
    BlockLootOptions opts;
    std::shared_ptr<BlockEntity> be;
    if (state.block().hasBlockEntity()) {
      be = w.getBlockEntity(pos);
      opts.blockEntity = be.get();
    }
    w.dropBlockLoot(pos, state, opts);
  }

  static void destroyBlockWithFluidFallback(World &w, Pos pos, bool drop) {
    tuff::detail::destroyBlockWithFluidFallback(w, pos, drop);
  }

  static void spawnBabyTurtle(World &, Pos, int) noexcept {}

  static void spawnTadpoles(World &w, Pos pos) {
    const int tadpoleAmount = 2 + w.random.nextInt(4);
    for (int i = 1; i <= tadpoleAmount; ++i) {
      auto tadpole = createMob(w, "minecraft:tadpole");
      if (!tadpole)
        continue;
      const double xPos =
          static_cast<double>(pos.x) +
          std::clamp(w.random.nextDouble(), static_cast<double>(0.2f),
                     0.7999999970197678);
      const double zPos =
          static_cast<double>(pos.z) +
          std::clamp(w.random.nextDouble(), static_cast<double>(0.2f),
                     0.7999999970197678);
      const float yRot = static_cast<float>(1 + w.random.nextInt(360));
      tadpole->setPos(xPos, static_cast<double>(pos.y) - 0.5, zPos);
      tadpole->oldPosition = tadpole->position;
      tadpole->yaw = yRot;
      tadpole->oldYaw = yRot;
      tadpole->pitch = 0.0f;
      tadpole->oldPitch = 0.0f;
      tadpole->setYHeadRot(yRot);
      tadpole->yHeadRotO = yRot;
      tadpole->yBodyRot = yRot;
      tadpole->yBodyRotO = yRot;
      tadpole->setPersistenceRequired();
      tadpole->setSpawnReason(EntitySpawnReason::Breeding);
      w.addEntity(std::move(tadpole));
    }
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
};

} // namespace tuff::aquatic_sim

namespace tuff::dripstone_sim {

template <> struct DripstoneWorldTraits<World> {
  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static void scheduleWaterTick(World &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static void destroyBlockWithFluidFallback(World &w, Pos pos, bool drop) {
    tuff::detail::destroyBlockWithFluidFallback(w, pos, drop);
  }

  static void spawnFallingDripstone(World &w, Pos fallPos,
                                    const BlockState &fallState, bool isTip,
                                    int rootY) {
    auto *falling = FallingBlockEntity::fall(w, fallPos, fallState);
    if (isTip && falling) {
      const int size = std::max(1 + rootY - fallPos.y, 6);
      falling->setHurtsEntities(1.0f * static_cast<float>(size), 40);
    }
  }
};

} // namespace tuff::dripstone_sim
