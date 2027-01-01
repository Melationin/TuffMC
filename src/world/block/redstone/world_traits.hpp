#pragma once
#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
// 完整 `World` 的 `RedstoneWorldTraits<World>` 特化适配器：
// 将 `tuff_simulation` 红石模板内核的音效、游戏事件、掉落物、流体刻、方块实体、
// 支撑面判定与实体查询转发至 `World` 原生实现。
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/redstone/common.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"

#include <optional>
#include <string_view>

namespace tuff::redstone_sim {

template <> struct RedstoneWorldTraits<World> {
  static void dropAndRemove(World &, Pos, const BlockState &);
  static void refreshComparator(World &, Pos, const BlockState &, int, int);
  static bool writeSignal(World &, Pos, BlockState, int, int *);

  static void dropBlockLoot(World &w, Pos pos, const BlockState &state) {
    w.dropBlockLoot(pos, state);
  }

  static void playSound(World &w, std::string_view soundId, Pos pos,
                        float volume, float pitch,
                        std::optional<int> excludePlayer = std::nullopt) {
    w.playSound(soundId, SoundSource::Blocks, pos, volume, pitch,
                excludePlayer);
  }

  static GameEventId mapGameEvent(RedstoneGameEvent ev) noexcept {
    switch (ev) {
    case RedstoneGameEvent::BlockActivate:
      return GameEventId::BlockActivate;
    case RedstoneGameEvent::BlockDeactivate:
      return GameEventId::BlockDeactivate;
    case RedstoneGameEvent::BlockOpen:
      return GameEventId::BlockOpen;
    case RedstoneGameEvent::BlockClose:
      return GameEventId::BlockClose;
    case RedstoneGameEvent::BlockAttach:
      return GameEventId::BlockAttach;
    case RedstoneGameEvent::BlockDetach:
      return GameEventId::BlockDetach;
    }
    return GameEventId::BlockActivate;
  }

  static void gameEvent(World &w, RedstoneGameEvent ev, Pos pos) {
    w.gameEvent(mapGameEvent(ev), pos);
  }

  static void gameEvent(World &w, RedstoneGameEvent ev, Pos pos,
                        Entity *sourceEntity) {
    w.gameEvent(mapGameEvent(ev), pos, GameEventContext::of(sourceEntity));
  }

  static void levelEventTorchBurnout(World &w, Pos pos) {
    w.levelEvent(LevelEvents::REDSTONE_TORCH_BURNOUT, pos, 0);
  }

  static void scheduleWaterTick(World &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static void ensureComparatorBlockEntity(World &w, Pos pos,
                                          const BlockState &state) {
    w.ensureBlockEntity(pos, state);
  }

  static bool faceSturdy(World &w, Pos pos, const BlockState &state,
                         Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdy(w, pos, state, dir, type);
  }

  static bool isSignalSource(const World &w, const BlockState &state) {
    return tuff::isRedstoneSignalSource(w, state);
  }

  static bool hasAnalogOutputSignal(const World &, const BlockState &state) {
    return tuff::hasAnalogOutputSignal(state);
  }

  static int getAnalogOutputSignal(World &w, Pos pos, const BlockState &state,
                                   Direction dir) {
    return tuff::comparatorAnalogOutput(w, pos, state, dir);
  }

  static int itemFrameAnalogOutput(World &w, Pos targetPos, Direction dir) {
    const Aabb frameBox{static_cast<double>(targetPos.x),
                        static_cast<double>(targetPos.y),
                        static_cast<double>(targetPos.z),
                        targetPos.x + 1.0, targetPos.y + 1.0,
                        targetPos.z + 1.0};
    ItemFrame *matchedFrame = nullptr;
    int matchedCount = 0;
    for (Entity *entity : w.entitiesIn(frameBox)) {
      if (auto *frame = dynamic_cast<ItemFrame *>(entity);
          frame && !frame->isRemoved() && frame->attachDirection() == dir) {
        matchedFrame = frame;
        ++matchedCount;
      }
    }
    return (matchedCount == 1 && matchedFrame) ? matchedFrame->getAnalogOutput()
                                               : -1;
  }

  static int countPressurePlateEntities(const World &w, const Aabb &box,
                                        bool mobsOnly) {
    const auto candidates = w.entitiesIn(box);
    int count = 0;
    for (Entity *entity : candidates) {
      if (!entity || entity->isRemoved() || entity->isSpectator() ||
          entity->isIgnoringBlockTriggers())
        continue;
      if (!mobsOnly || entity->isLiving())
        ++count;
    }
    return count;
  }

  static Entity *findArrowOnButton(World &w, const Aabb &box) {
    for (Entity *entity : w.entitiesIn(box)) {
      if (auto *arrow = dynamic_cast<AbstractArrow *>(entity);
          arrow && !arrow->isRemoved() && arrow->boundingBox().intersects(box)) {
        return arrow;
      }
    }
    return nullptr;
  }

  static bool hasArrowOnButton(World &w, const Aabb &box) {
    return findArrowOnButton(w, box) != nullptr;
  }

  static bool hasTripwireEntity(World &w, const Aabb &box) {
    for (Entity *e : w.entitiesIn(box)) {
      if (e && !e->isRemoved() && !e->isSpectator() &&
          !e->isIgnoringBlockTriggers() && e->boundingBox().intersects(box)) {
        return true;
      }
    }
    return false;
  }

  static void tripWireHookCalculateState(
      World &world, Pos pos, const BlockState &state, bool isBeingDestroyed,
      bool canUpdate, int wireSource,
      const std::optional<BlockState> &wireSourceState) {
    tuff::tripWireHookCalculateState(world, pos, state, isBeingDestroyed,
                                     canUpdate, wireSource, wireSourceState);
  }

  template <class E>
  static bool entityIsSpectator(const E &entity) noexcept {
    return entity.isSpectator();
  }

  template <class E>
  static bool entityIsIgnoringBlockTriggers(const E &entity) noexcept {
    return entity.isIgnoringBlockTriggers();
  }

  template <class E>
  static bool entityIsShiftKeyDown(const E &entity) noexcept {
    return entity.isShiftKeyDown();
  }

  template <class E>
  static std::optional<int> excludePlayerId(const E *source) noexcept {
    return (source && source->isPlayer()) ? std::optional<int>(source->id)
                                          : std::nullopt;
  }
};

} // namespace tuff::redstone_sim
