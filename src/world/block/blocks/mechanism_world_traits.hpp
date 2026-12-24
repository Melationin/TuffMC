#pragma once
#include "tuff/world/entity/mob/sniffer.hpp"
// 完整 `World` 的 B5 行为适配特征特化：
// 提供 `SculkWorldTraits<World>` 与 `MechanismWorldTraits<World>`，将幽匿与
// 剩余机关/杂项核心模板中的音效、事件、方块实体、PortalShape、实体生成、
// 支撑面与标签查询转发至 `World` 原生实现。
#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "world/block/blocks/fluid_env_world_traits.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/blocks/mechanism_misc_core.hpp"
#include "tuff/simulation/blocks/sculk_core.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>
#include <optional>
#include <string_view>

namespace tuff::sculk_sim {

template <> struct SculkWorldTraits<World> {
  static void playSound(World &w, std::string_view soundId, Pos pos,
                        float volume, float pitch) {
    w.playSound(soundId, SoundSource::Blocks, pos, volume, pitch);
  }

  static void gameEvent(World &, Pos, const BlockState &) noexcept {}

  static void updateNeighbourForOutputSignal(World &w, Pos pos,
                                             const Block &block) {
    w.updateNeighbourForOutputSignal(pos, block);
  }

  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static VoxelShape collisionShape(World &w, Pos pos, const BlockState &state) {
    return tuff::collisionShape(w, pos, state);
  }

  static bool isSolidRender(const World &, Pos, const BlockState &state) {
    return tuff::isSolidRenderState(state);
  }

  static void deactivateSculkSensorHook(World &, Pos,
                                        const BlockState &) noexcept {}

  static void scheduleWaterTick(World &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static void sculkShriekerTryRespond(World &w, Pos pos) {
    if (auto be = w.getBlockEntity<SculkShriekerBlockEntity>(pos))
      be->tryRespond(w);
  }

  static int sculkSensorAnalogOutput(World &w, Pos pos, const BlockState &state,
                                     Direction) {
    if (!sculkSensorIsActive(state))
      return 0;
    const auto be = w.getBlockEntity<SculkSensorBlockEntity>(pos);
    return be ? be->lastVibrationFrequency : 0;
  }
};

} // namespace tuff::sculk_sim

namespace tuff::mechanism_sim {

namespace detail_world {

inline float wrapDegreesMiscF(float deg) noexcept {
  float v = std::fmod(deg, 360.0f);
  if (v >= 180.0f)
    v -= 360.0f;
  if (v < -180.0f)
    v += 360.0f;
  return v;
}

inline float driedGhastDirectionYRot(Direction dir) noexcept {
  switch (dir) {
  case Direction::North:
    return 180.0f;
  case Direction::South:
    return 0.0f;
  case Direction::West:
    return 90.0f;
  case Direction::East:
    return -90.0f;
  default:
    return 0.0f;
  }
}

} // namespace detail_world

template <> struct MechanismWorldTraits<World> {
  static void playSound(World &w, std::string_view soundId, Pos pos,
                        float volume, float pitch) {
    w.playSound(soundId, SoundSource::Blocks, pos, volume, pitch);
  }

  static void gameEventBlockChange(World &w, Pos pos, const BlockState &state) {
    w.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(state));
  }

  static void gameEventBlockPlace(World &w, Pos pos, const BlockState &state) {
    w.gameEvent(GameEventId::BlockPlace, pos, GameEventContext::of(state));
  }

  static void levelEventParticlesEggCrack(World &w, Pos pos) {
    w.levelEvent(LevelEvents::PARTICLES_EGG_CRACK, pos, 0);
  }

  static void levelEventCauldronDrip(World &w, Pos pos, bool isWater) {
    w.levelEvent(isWater ? LevelEvents::SOUND_DRIP_WATER_INTO_CAULDRON
                         : LevelEvents::SOUND_DRIP_LAVA_INTO_CAULDRON,
                 pos, 0);
  }

  static void updateNeighbourForOutputSignal(World &w, Pos pos,
                                             const Block &block) {
    w.updateNeighbourForOutputSignal(pos, block);
  }

  static void scheduleWaterTick(World &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static VoxelShape collisionShape(World &w, Pos pos, const BlockState &state) {
    return tuff::collisionShape(w, pos, state);
  }

  static bool isSolidRender(const World &, Pos, const BlockState &state) {
    return tuff::isSolidRenderState(state);
  }

  static bool hasTag(const World &w, const BlockState &state,
                     BlockTag tag) noexcept {
    return w.hasTag(state, tag);
  }

  static bool hasBlockTag(const World &w, const BlockState &state,
                          std::string_view tagName) {
    return w.hasBlockTag(state, tagName).value_or(false);
  }

  static bool waterEvaporates(const World &w) noexcept {
    return w.dimension().waterEvaporates;
  }

  static void destroyBlockWithFluidFallback(World &w, Pos pos, bool drop) {
    tuff::detail::destroyBlockWithFluidFallback(w, pos, drop);
  }

  static void bellAttemptToRing(World &w, Pos pos, const BlockState &state) {
    (void)tuff::bellAttemptToRing(w, pos, state, std::nullopt);
  }

  static void spawnBabySniffer(World &w, Pos pos) {
    if (auto sniffer = createMob(w, "minecraft:sniffer")) {
      const float yaw =
          detail_world::wrapDegreesMiscF(w.random.nextFloat() * 360.0f);
      sniffer->setAge(Sniffer::kBabyStartAge);
      sniffer->setSpawnReason(EntitySpawnReason::Breeding);
      sniffer->setPos(pos.x + 0.5, pos.y + 0.5, pos.z + 0.5);
      sniffer->oldPosition = sniffer->position;
      sniffer->yaw = yaw;
      sniffer->oldYaw = yaw;
      sniffer->pitch = 0.0f;
      sniffer->oldPitch = 0.0f;
      sniffer->setYHeadRot(yaw);
      sniffer->yHeadRotO = yaw;
      sniffer->yBodyRot = yaw;
      sniffer->yBodyRotO = yaw;
      w.addEntity(std::move(sniffer));
    }
  }

  static void spawnBabyHappyGhast(World &w, Pos pos, const BlockState &state) {
    if (auto ghastling = createMob(w, "minecraft:happy_ghast")) {
      const float rot = detail_world::driedGhastDirectionYRot(
          directionOf(state, Direction::North));
      ghastling->setBaby(true);
      ghastling->setSpawnReason(EntitySpawnReason::Breeding);
      ghastling->setPos(pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5);
      ghastling->oldPosition = ghastling->position;
      ghastling->yaw = rot;
      ghastling->oldYaw = rot;
      ghastling->pitch = 0.0f;
      ghastling->oldPitch = 0.0f;
      ghastling->setYHeadRot(rot);
      ghastling->yHeadRotO = rot;
      ghastling->yBodyRot = rot;
      ghastling->yBodyRotO = rot;
      w.addEntity(ghastling);
      w.playEntitySound("minecraft:entity.ghastling.spawn", SoundSource::Blocks,
                        *ghastling, 1.0f, 1.0f);
    }
  }

  static void ensureContainerBlockEntity(World &w, Pos pos,
                                         const BlockState &state) {
    tuff::ensureContainerBlockEntity(w, pos, state);
  }

  static void wakeHopper(World &w, Pos pos) {
    if (auto hopper = tuff::hopperEntityAt(w, pos))
      hopper->wakeFromWatcher(w);
  }

  static void setCrafterTriggered(World &w, Pos pos, bool triggered) {
    if (auto crafter = tuff::crafterEntityAt(w, pos))
      crafter->triggered = triggered;
  }

  static bool isCompleteNetherPortal(const World &w, Pos pos, bool isAxisX) {
    return PortalShape::findAnyShape(w, pos,
                                     isAxisX ? PortalAxis::X : PortalAxis::Z)
        .isComplete();
  }
};

} // namespace tuff::mechanism_sim
