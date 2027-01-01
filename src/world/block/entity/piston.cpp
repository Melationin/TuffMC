#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/physics.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "tuff/simulation/blocks/piston_callbacks.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/piston_core.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <memory>
#include <string_view>

namespace tuff {

template <> struct piston_core::PistonWorldTraits<World> {
  static bool isWithinWorldBorder(const World &w, Pos p) {
    return w.worldBorder().isWithinBounds(p);
  }
  static void emplacePistonEntity(World &w, Pos p, BlockState s, Direction d,
                                  bool extending, bool source) {
    w.setPistonEntity(
        p, std::make_shared<PistonMovingBlockEntity>(
               PistonMovingBlockEntity{p, std::move(s), d, extending, source}));
  }
  static void dropBlockLoot(World &w, Pos p, const BlockState &s) {
    w.dropBlockLoot(p, s);
  }
  static void gameEventBlockDestroy(World &w, Pos p, const BlockState &s) {
    w.gameEvent(GameEventId::BlockDestroy, p, GameEventContext::of(s));
  }
  static void onPistonExtendEffects(World &w, Pos p, const BlockState &extended,
                                    float pitch) {
    w.playSound("minecraft:block.piston.extend", SoundSource::Blocks, p, 0.5f,
                pitch);
    w.gameEvent(GameEventId::BlockActivate, p, GameEventContext::of(extended));
  }
  static void onPistonContractEffects(World &w, Pos p, const BlockState &moving,
                                      float pitch) {
    w.playSound("minecraft:block.piston.contract", SoundSource::Blocks, p, 0.5f,
                pitch);
    w.gameEvent(GameEventId::BlockDeactivate, p, GameEventContext::of(moving));
  }
  static bool isBlockTickPosReady(World &w, Pos p) {
    return !w.observers().blockTickPositionReady ||
           w.observers().blockTickPositionReady(p);
  }
  static void onPistonCompleted(World &w, Pos p) {
    if (w.observers().pistonCompletionObserver)
      w.observers().pistonCompletionObserver(w, p);
  }
  static void onPistonMutated(World &w, Pos p) {
    if (w.observers().pistonEntityMutationObserver)
      w.observers().pistonEntityMutationObserver(p);
  }
  static bool entityIgnoresPistonPush(const Entity &entity) {
#ifdef TUFF_CARPET
    if (carpet::phases(entity))
      return true;
#endif
    if (const auto *stand = dynamic_cast<const ArmorStand *>(&entity))
      return stand->isMarker();
    const std::string_view type = entity.typeName();
    return type == "minecraft:area_effect_cloud" ||
           type == "minecraft:block_display" ||
           type == "minecraft:item_display" ||
           type == "minecraft:text_display" ||
           type == "minecraft:interaction" ||
           type == "minecraft:marker" ||
           type == "minecraft:ominous_item_spawner";
  }
  static bool entityIsPlayer(const Entity &entity) {
    return dynamic_cast<const ServerPlayer *>(&entity) != nullptr;
  }
  static bool isHandlingTick(const World &w) noexcept {
    return w.isHandlingTick();
  }
};

void detail::bindPistonBehaviours(const Block &block, BlockBehaviours &b) {
  piston_core::bindPiston(block, b);
#ifdef TUFF_PLUGIN_LOADER
  if (&block == &Blocks::PISTON || &block == &Blocks::STICKY_PISTON)
    b.triggerEvent = &pistonBlockEvent;
#endif
}

bool pistonIsPushable(World &w, Pos p, const BlockState &s, Direction d,
                      bool allowDestroy, Direction connection) {
  return piston_core::pistonIsPushableT(w, p, s, d, allowDestroy, connection);
}

PistonStructureResolver::PistonStructureResolver(World &w, Pos p, Direction f,
                                                 bool e)
    : world_(w), piston_(p),
      start_(piston_core::detail::relative(p, f, e ? 1 : 2)), facing_(f),
      movement_(e ? f : opposite(f)), extending_(e) {}

bool PistonStructureResolver::resolve() {
  piston_core::PistonStructureResolverT<World> impl(world_, piston_, facing_,
                                                    extending_);
  const bool ok = impl.resolve();
  const auto pushed = impl.toPush();
  pushCount_ = pushed.size();
#ifdef TUFF_CARPET
  push_.assign(pushed.begin(), pushed.end());
#else
  for (std::size_t i = 0; i < pushCount_; ++i)
    push_[i] = pushed[i];
#endif
  destroy_ = impl.toDestroy();
  return ok;
}

bool PistonStructureResolver::addBlockLine(Pos, Direction) { return false; }
bool PistonStructureResolver::addBranchingBlocks(Pos) { return false; }

void pistonNeighborChanged(World &w, Pos p, const BlockState &s) {
  piston_core::pistonNeighborChangedT(w, p, s);
}

void pistonOnPlace(World &w, Pos p, const BlockState &s,
                   const BlockState &old) {
  piston_core::pistonOnPlaceT(w, p, s, old);
}

bool pistonBlockEvent(World &w, Pos p, const BlockState &s, int type,
                      int data) {
#ifdef TUFF_PLUGIN_LOADER
  plugin::PhysicsCommit commit(w);
  plugin::Action a(w, nullptr, TP_PISTON);
  if (a && type >= 0 && type <= 2) {
    const Direction facing = piston_core::detail::facing(s);
    // Stale power events still need the native correction path.
    if (piston_core::detail::poweredT(w, p, facing) == (type == 0)) {
      if (type == 0 && !PistonStructureResolver(w, p, facing, true).resolve())
        return false;
      const Pos arm = p.relative(facing);
      a.pos = p;
      a.destination = {double(arm.x), double(arm.y), double(arm.z)};
      a.text = s.name();
      a.flags = type;
      a.value = type == 0 ? 1 : 0;
      if (!a.allow())
        return false;
      const bool result = w.getBlock(p) == s &&
                          piston_core::pistonBlockEventT(w, p, s, type, data);
      a.finish(result);
      return result;
    }
  }
#endif
  return piston_core::pistonBlockEventT(w, p, s, type, data);
}

void moveEntityByPiston(World &world, Direction pistonDirection, Entity &entity,
                        double delta, Direction movement) {
#ifdef TUFF_CARPET
  if (carpet::phases(entity))
    return;
#endif
  piston_core::moveEntityByPistonT(world, pistonDirection, entity, delta,
                                   movement);
}

void pistonTickSingleSlot(World &w, PistonTickerSlot &slot) {
#ifdef TUFF_PLUGIN_LOADER
  plugin::PhysicsCommit commit(w);
#endif
  piston_core::pistonTickSingleSlotT(w, slot);
}

void pistonTickBlockEntities(World &w) {
#ifdef TUFF_PLUGIN_LOADER
  plugin::PhysicsCommit commit(w);
#endif
  piston_core::pistonTickBlockEntitiesT(w);
}

void pistonPreRemoveSideEffects(World &w, Pos p) {
#ifdef TUFF_PLUGIN_LOADER
  plugin::PhysicsCommit commit(w);
#endif
  piston_core::pistonPreRemoveSideEffectsT(w, p);
}

void pistonForgetWorld(World &w) {
  if (w.chunkMap_) {
    for (const auto &[key, chunk] : w.chunkMap_->worldIndex()) {
      (void)key;
      if (!chunk || chunk->blockEntities.empty())
        continue;
      for (auto it = chunk->blockEntities.begin();
           it != chunk->blockEntities.end();) {
        if (it->second && it->second->type == BlockEntityType::Piston) {
          it->second->removed = true;
          it = chunk->blockEntities.erase(it);
        } else {
          ++it;
        }
      }
    }
  }
  auto &tickers = w.blockEntityTickers();
  auto eraseUnifiedPistons = [](std::vector<UnifiedBlockEntityTicker> &list) {
    std::erase_if(list, [](const UnifiedBlockEntityTicker &entry) {
      return entry.kind == BlockEntityTickerKind::Piston;
    });
  };
  eraseUnifiedPistons(tickers.unifiedBlockEntityTickers);
  eraseUnifiedPistons(tickers.pendingUnifiedBlockEntityTickers);
  tickers.pistonTickerSlots.clear();
  tickers.pistonTickers.clear();
  tickers.pendingPistonTickers.clear();
  tickers.tickingPistonBlockEntities = false;
}

} // namespace tuff
