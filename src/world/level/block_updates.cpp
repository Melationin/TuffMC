#include "world/level/internal.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <array>
#include <cmath>
#include <mutex>

namespace tuff {
namespace {

struct HopperContainerWatcherRegistry {
  std::mutex mutex;
  FlatHashMap<const HopperBlockEntity *,
              std::vector<std::weak_ptr<ContainerBlockEntity>>>
      byHopper;
};

HopperContainerWatcherRegistry &hopperContainerWatcherRegistry() {
  static HopperContainerWatcherRegistry reg;
  return reg;
}

} // namespace

void recordHopperContainerWatcher(
    const HopperBlockEntity *hopper,
    const std::shared_ptr<ContainerBlockEntity> &container) {
  if (!hopper || !container)
    return;
  auto &reg = hopperContainerWatcherRegistry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  auto &list = reg.byHopper[hopper];
  std::erase_if(list, [](const std::weak_ptr<ContainerBlockEntity> &w) {
    auto locked = w.lock();
    return !locked || locked->removed;
  });
  for (const auto &w : list) {
    if (w.lock().get() == container.get())
      return;
  }
  list.push_back(container);
}

void unregisterHopperSleepWatchers(World &world, Pos pos,
                                   const HopperBlockEntity *hopper) {
  auto pruneList =
      [hopper](std::vector<std::weak_ptr<HopperBlockEntity>> &list) {
        std::erase_if(list,
                      [hopper](const std::weak_ptr<HopperBlockEntity> &weak) {
                        auto locked = weak.lock();
                        return !locked || locked->removed ||
                               (hopper != nullptr && locked.get() == hopper);
                      });
      };

  if (hopper != nullptr) {
    std::vector<std::weak_ptr<ContainerBlockEntity>> watchedContainers;
    {
      auto &reg = hopperContainerWatcherRegistry();
      std::lock_guard<std::mutex> lock(reg.mutex);
      if (auto it = reg.byHopper.find(hopper); it != reg.byHopper.end()) {
        watchedContainers = std::move(it->second);
        reg.byHopper.erase(it);
      }
    }
    for (const auto &weakContainer : watchedContainers) {
      if (auto container = weakContainer.lock()) {
        pruneList(container->watchers);
      }
    }
  }

  auto &tickers = world.blockEntityTickers();
  auto &byPos = tickers.hopperBlockWatchersByPos_;
  if (!byPos.empty()) {
    const std::array<Pos, 7> watchedPositions = {
        pos,
        pos.relative(Direction::Up),
        pos.relative(Direction::Down),
        pos.relative(Direction::North),
        pos.relative(Direction::South),
        pos.relative(Direction::East),
        pos.relative(Direction::West),
    };
    for (const Pos &p : watchedPositions) {
      auto it = byPos.find(p);
      if (it == byPos.end())
        continue;
      pruneList(it->second);
      if (it->second.empty())
        byPos.erase(it);
    }
  }

  auto &bySection = tickers.hopperItemWatchersBySection_;
  if (!bySection.empty()) {
    const double minX = static_cast<double>(pos.x);
    const double minY = static_cast<double>(pos.y) + 11.0 / 16.0;
    const double minZ = static_cast<double>(pos.z);
    const double maxX = static_cast<double>(pos.x) + 1.0;
    const double maxY = static_cast<double>(pos.y) + 2.0;
    const double maxZ = static_cast<double>(pos.z) + 1.0;
    const int x0 = static_cast<int>(std::floor(minX - 2.0)) >> 4;
    const int y0 = static_cast<int>(std::floor(minY - 4.0)) >> 4;
    const int z0 = static_cast<int>(std::floor(minZ - 2.0)) >> 4;
    const int x1 = static_cast<int>(std::floor(maxX + 2.0)) >> 4;
    const int y1 = static_cast<int>(std::floor(maxY)) >> 4;
    const int z1 = static_cast<int>(std::floor(maxZ + 2.0)) >> 4;
    for (int sx = x0; sx <= x1; ++sx) {
      for (int sy = y0; sy <= y1; ++sy) {
        for (int sz = z0; sz <= z1; ++sz) {
          const std::uint64_t key =
              (static_cast<std::uint64_t>(sx) & 0x3FFFFFFull) << 38 |
              (static_cast<std::uint64_t>(sz) & 0x3FFFFFFull) << 12 |
              (static_cast<std::uint64_t>(sy) & 0xFFFull);
          auto it = bySection.find(key);
          if (it == bySection.end())
            continue;
          pruneList(it->second);
          if (it->second.empty())
            bySection.erase(it);
        }
      }
    }
  }
}

World::Chunk *World::findChunkForBlockEntity(int chunkX, int chunkZ) const {
  if (!chunkMap_)
    return nullptr;
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  if (Chunk *chunk = chunkMap_->findWorldChunk(key))
    return chunk;
  if (auto holder = chunkMap_->findHolder(key))
    return holder->worldChunkRawMainThread();
  return nullptr;
}

std::shared_ptr<BlockEntity> World::getBlockEntity(Pos pos) const {
  if (pos.y < minY_ || pos.y >= maxY_)
    return nullptr;
  const Chunk *chunk = chunkAt(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk || chunk->blockEntities.empty())
    return nullptr;
  auto it = chunk->blockEntities.find(pos);
  return (it != chunk->blockEntities.end() && it->second &&
          !it->second->removed)
             ? it->second
             : nullptr;
}

void World::registerBlockEntityForTicking(
    const std::shared_ptr<BlockEntity> &entity) {
  if (!entity || entity->removed)
    return;
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(entity->type);
  if (desc.registerTicker) {
    desc.registerTicker(*this, entity);
    return;
  }
  if (desc.hasGenericTicker() && desc.tickServer) {
    auto &tickers = blockEntityTickers();
    GenericBlockEntityTicker entry{entity, entity->pos, desc.tickServer};
    auto &target = (tickers.tickingGenericBlockEntities_ ||
                    tickers.tickingUnifiedBlockEntities)
                       ? tickers.pendingGenericBlockEntityTickers_
                       : tickers.genericBlockEntityTickers;
    target.push_back(entry);
    tickers.enqueueUnifiedTicker(UnifiedBlockEntityTicker{
        BlockEntityTickerKind::Generic, nullptr, nullptr, std::move(entry)});
  }
}

void World::installLoadedBlockEntity(Chunk &chunk,
                                     std::shared_ptr<BlockEntity> entity) {
  if (!entity)
    return;
  const Pos pos = entity->pos;
  auto &current = chunk.blockEntities[pos];
  if (current && current != entity) {
    const BlockEntityTypeDesc &prevDesc = blockEntityTypeDesc(current->type);
    current->removed = true;
    if (prevDesc.onDetach)
      prevDesc.onDetach(*this, *current);
    if (current->type != entity->type && prevDesc.unregisterTicker)
      prevDesc.unregisterTicker(*this, pos);
  }
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(entity->type);
  entity->removed = false;
  if (desc.onLoaded)
    desc.onLoaded(*entity);
  current = entity;
  registerBlockEntityForTicking(entity);
  if (desc.onAttach)
    desc.onAttach(*this, *entity);
}

void World::clearChunkBlockEntities(Chunk &chunk) {
  if (chunk.blockEntities.empty())
    return;
  bool removedAnyTicker = false;
  for (auto &[bePos, be] : chunk.blockEntities) {
    if (!be)
      continue;
    be->removed = true;
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be->type);
    if (desc.unregisterTicker && desc.unregisterTicker(*this, bePos))
      removedAnyTicker = true;
  }
  for (auto &[bePos, be] : chunk.blockEntities) {
    (void)bePos;
    if (!be)
      continue;
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be->type);
    if (desc.onDetach)
      desc.onDetach(*this, *be);
  }
  chunk.blockEntities.clear();
  if (removedAnyTicker) {
    const auto &tickers = blockEntityTickers();
    if (!tickers.tickingUnifiedBlockEntities) {
      if (!tickers.tickingPistonBlockEntities)
        sweepPistonTickers();
      if (!tickers.tickingContainerBlockEntities)
        sweepContainerTickers();
    }
  }
}

void World::setBlockEntity(std::shared_ptr<BlockEntity> entity) {
  if (!entity)
    return;
  const Pos pos = entity->pos;
  if (pos.y < minY_ || pos.y >= maxY_)
    return;
  Chunk *chunk = findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk)
    return;
  auto &current = chunk->blockEntities[pos];
  if (current && current != entity) {
    const BlockEntityTypeDesc &prevDesc = blockEntityTypeDesc(current->type);
    current->removed = true;
    if (prevDesc.onDetach)
      prevDesc.onDetach(*this, *current);
    if (current->type != entity->type && prevDesc.unregisterTicker)
      prevDesc.unregisterTicker(*this, pos);
  }
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(entity->type);
  entity->removed = false;
  if (entity->cachedState.isAir() && chunk->loaded)
    entity->cachedState = getBlock(pos);
  current = entity;
  registerBlockEntityForTicking(entity);
  if (desc.onAttach)
    desc.onAttach(*this, *entity);
  if (desc.notifyMutation)
    desc.notifyMutation(*this, pos);
}

void World::removeBlockEntity(Pos pos) {
  if (pos.y < minY_ || pos.y >= maxY_)
    return;
  Chunk *chunk = findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  const BlockEntityTypeDesc *removedDesc = nullptr;
  if (chunk && !chunk->blockEntities.empty()) {
    if (auto it = chunk->blockEntities.find(pos);
        it != chunk->blockEntities.end()) {
      std::shared_ptr<BlockEntity> existing = std::move(it->second);
      chunk->blockEntities.erase(it);
      if (existing) {
        removedDesc = &blockEntityTypeDesc(existing->type);
        existing->removed = true;
        if (removedDesc->onDetach)
          removedDesc->onDetach(*this, *existing);
        if (removedDesc->unregisterTicker)
          removedDesc->unregisterTicker(*this, pos);
      }
    }
  }
  if (!removedDesc) {
    auto &tickers = blockEntityTickers();
    if (auto pit = tickers.pistonTickerSlots.find(pos);
        pit != tickers.pistonTickerSlots.end()) {
      pit->second->removed = true;
      tickers.pistonTickerSlots.erase(pit);
    }
    if (auto cit = tickers.containerTickerSlots.find(pos);
        cit != tickers.containerTickerSlots.end()) {
      if (cit->second && cit->second->entity &&
          cit->second->entity->type == BlockEntityType::Hopper) {
        unregisterHopperSleepWatchers(
            *this, pos,
            static_cast<const HopperBlockEntity *>(cit->second->entity.get()));
      }
      cit->second->removed = true;
      tickers.containerTickerSlots.erase(cit);
    }
  }
  if (removedDesc && removedDesc->notifyMutation)
    removedDesc->notifyMutation(*this, pos);
}

void World::ensureBlockEntity(Pos pos, const BlockState &state) {
  const BlockEntityType beType = blockEntityTypeForBlock(state);
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(beType);
  if (!desc.autoEnsureOnPlace())
    return;
  if (pos.y < minY_ || pos.y >= maxY_)
    return;
  Chunk *chunk = findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk)
    return;
  if (auto it = chunk->blockEntities.find(pos);
      it != chunk->blockEntities.end() && it->second && !it->second->removed &&
      it->second->type == beType) {
    it->second->cachedState = state;
    if (desc.onBlockStateUpdated)
      desc.onBlockStateUpdated(*this, pos, state, it->second);
    return;
  }
  if (!desc.create)
    return;
  std::shared_ptr<BlockEntity> created = desc.create(pos, state);
  if (created)
    setBlockEntity(std::move(created));
}

void World::notifyBlockEntityUpdate(Pos pos) {
  if (!observers().blockEntitySyncObserver)
    return;
  const std::shared_ptr<BlockEntity> be = getBlockEntity(pos);
  if (!be || be->removed)
    return;
  observers().blockEntitySyncObserver(*be);
}

void World::tickGenericBlockEntities() {
  auto &tickers = blockEntityTickers();
  if (!tickers.pendingGenericBlockEntityTickers_.empty()) {
    tickers.genericBlockEntityTickers.reserve(
        tickers.genericBlockEntityTickers.size() +
        tickers.pendingGenericBlockEntityTickers_.size());
    for (auto &entry : tickers.pendingGenericBlockEntityTickers_)
      tickers.genericBlockEntityTickers.push_back(std::move(entry));
    tickers.pendingGenericBlockEntityTickers_.clear();
  }
  if (tickers.genericBlockEntityTickers.empty())
    return;
  struct PassGuard {
    bool &flag;
    explicit PassGuard(bool &value) : flag(value) { flag = true; }
    ~PassGuard() { flag = false; }
  } guard{tickers.tickingGenericBlockEntities_};

  const std::size_t count = tickers.genericBlockEntityTickers.size();
  for (std::size_t i = 0; i < count; ++i) {
    GenericBlockEntityTicker &entry = tickers.genericBlockEntityTickers[i];
    std::shared_ptr<BlockEntity> be = entry.entity.lock();
    if (!be || be->removed || !entry.tickServer) {
      entry.entity.reset();
      continue;
    }
    if (!isLoaded(entry.pos))
      continue;
    if (observers().blockTickPositionReady && !observers().blockTickPositionReady(entry.pos))
      continue;
    entry.tickServer(*this, entry.pos, getBlock(entry.pos), *be);
    if (be->removed)
      entry.entity.reset();
  }
  std::size_t kept = 0;
  for (std::size_t i = 0; i < tickers.genericBlockEntityTickers.size(); ++i) {
    if (tickers.genericBlockEntityTickers[i].entity.expired())
      continue;
    if (kept != i)
      tickers.genericBlockEntityTickers[kept] =
          std::move(tickers.genericBlockEntityTickers[i]);
    ++kept;
  }
  tickers.genericBlockEntityTickers.resize(kept);
}

std::size_t World::pistonEntityCount() const noexcept {
  return blockEntityTickers().pistonTickerSlots.size();
}
bool World::hasMovingPistons() const noexcept {
  return !blockEntityTickers().pistonTickerSlots.empty();
}
std::size_t World::pistonTickerCount() const {
  return blockEntityTickers().pistonTickers.size();
}
std::size_t World::pendingPistonTickerCount() const {
  return blockEntityTickers().pendingPistonTickers.size();
}

std::shared_ptr<PistonMovingBlockEntity>
World::pistonEntityAt(Pos pos) const {
  if (pos.y < minY_ || pos.y >= maxY_)
    return nullptr;
  const Chunk *chunk =
      findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk || chunk->blockEntities.empty())
    return nullptr;
  auto it = chunk->blockEntities.find(pos);
  if (it == chunk->blockEntities.end() || !it->second || it->second->removed)
    return nullptr;
  return blockEntityCast<PistonMovingBlockEntity>(it->second);
}

void World::setPistonEntity(Pos pos,
                            std::shared_ptr<PistonMovingBlockEntity> entity) {
  if (!entity) {
    removePistonEntity(pos, true);
    return;
  }
  entity->pos = pos;
  setBlockEntity(std::move(entity));
}
void World::removePistonEntity(Pos pos, bool notify) {
  Chunk *chunk = (pos.y >= minY_ && pos.y < maxY_)
                     ? findChunkForBlockEntity(chunkIndex(pos.x),
                                               chunkIndex(pos.z))
                     : nullptr;
  if (chunk && !chunk->blockEntities.empty()) {
    if (auto it = chunk->blockEntities.find(pos);
        it != chunk->blockEntities.end() && it->second &&
        it->second->type == BlockEntityType::Piston) {
      it->second->removed = true;
      chunk->blockEntities.erase(it);
    }
  }
  // removeBlockEntityTicker: rebind the ticker to nothing. The list slot stays
  // until sweepPistonTickers(), and it keeps owning the entity until then, so
  // a pass that already referenced it cannot see it freed.
  auto &tickers = blockEntityTickers();
  if (auto it = tickers.pistonTickerSlots.find(pos);
      it != tickers.pistonTickerSlots.end()) {
    it->second->removed = true;
    tickers.pistonTickerSlots.erase(it);
  }
  if (notify && observers().pistonEntityMutationObserver)
    observers().pistonEntityMutationObserver(pos);
}
void World::mergePendingPistonTickers() {
  auto &tickers = blockEntityTickers();
  if (tickers.pendingPistonTickers.empty())
    return;
  tickers.pistonTickers.reserve(tickers.pistonTickers.size() +
                                tickers.pendingPistonTickers.size());
  for (auto &slot : tickers.pendingPistonTickers)
    tickers.pistonTickers.push_back(std::move(slot));
  tickers.pendingPistonTickers.clear();
}
void World::sweepPistonTickers() {
  // Level.tickBlockEntities' iterator.remove(), as one compaction: surviving
  // tickers keep their relative registration order. Remove dead unified piston
  // references first so no raw PistonTickerSlot* dangles after freeing slots.
  auto &tickers = blockEntityTickers();
  auto sweepUnifiedPistons = [](std::vector<UnifiedBlockEntityTicker> &list) {
    std::erase_if(list, [](const UnifiedBlockEntityTicker &entry) {
      return entry.kind == BlockEntityTickerKind::Piston &&
             (!entry.piston || entry.piston->removed);
    });
  };
  sweepUnifiedPistons(tickers.unifiedBlockEntityTickers);
  sweepUnifiedPistons(tickers.pendingUnifiedBlockEntityTickers);
  std::size_t kept = 0;
  for (std::size_t i = 0; i < tickers.pistonTickers.size(); ++i) {
    if (tickers.pistonTickers[i]->removed)
      continue;
    if (kept != i)
      tickers.pistonTickers[kept] = std::move(tickers.pistonTickers[i]);
    ++kept;
  }
  tickers.pistonTickers.resize(kept);
}

void World::setContainerEntity(Pos pos,
                               std::shared_ptr<ContainerBlockEntity> entity,
                               bool registerTicker) {
  if (!entity) {
    removeContainerEntity(pos, false, true);
    return;
  }
  if (pos.y < minY_ || pos.y >= maxY_)
    return;
  Chunk *chunk = findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk)
    return;
  entity->pos = pos;
  entity->removed = false;
  auto &current = chunk->blockEntities[pos];
  if (current && current != entity) {
    const BlockEntityTypeDesc &prevDesc = blockEntityTypeDesc(current->type);
    current->removed = true;
    if (prevDesc.onDetach)
      prevDesc.onDetach(*this, *current);
    if (current->type != entity->type && prevDesc.unregisterTicker)
      prevDesc.unregisterTicker(*this, pos);
  }
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(entity->type);
  current = entity;
  if (registerTicker) {
    registerContainerTicker(pos, std::move(entity));
  } else if (desc.unregisterTicker) {
    desc.unregisterTicker(*this, pos);
  }
  if (desc.notifyMutation)
    desc.notifyMutation(*this, pos);
}

void World::registerContainerTicker(
    Pos pos, std::shared_ptr<ContainerBlockEntity> entity) {
  if (!entity)
    return;
  auto &tickers = blockEntityTickers();
  if (auto it = tickers.containerTickerSlots.find(pos);
      it != tickers.containerTickerSlots.end()) {
    if (it->second &&
        it->second->sleepMode == ContainerSleepMode::SleepIndefinite &&
        it->second->entity &&
        it->second->entity->type == BlockEntityType::Hopper) {
      unregisterHopperSleepWatchers(
          *this, pos,
          static_cast<const HopperBlockEntity *>(it->second->entity.get()));
    }
    it->second->entity = std::move(entity);
    it->second->sleepMode = ContainerSleepMode::Active;
    it->second->removed = false;
    return;
  }
  auto slot = std::make_unique<ContainerTickerSlot>();
  slot->pos = pos;
  slot->entity = std::move(entity);
  ContainerTickerSlot *raw = slot.get();
  tickers.containerTickerSlots[pos] = raw;
  const bool defer = tickers.tickingContainerBlockEntities ||
                     tickers.tickingUnifiedBlockEntities;
  (defer ? tickers.pendingContainerTickers : tickers.containerTickers)
      .push_back(std::move(slot));
  tickers.enqueueUnifiedTicker(UnifiedBlockEntityTicker{
      BlockEntityTickerKind::Container, nullptr, raw, {}});
}

void World::removeContainerEntity(Pos pos, bool dropContents, bool notify) {
  Chunk *chunk = (pos.y >= minY_ && pos.y < maxY_)
                     ? findChunkForBlockEntity(chunkIndex(pos.x),
                                               chunkIndex(pos.z))
                     : nullptr;
  std::shared_ptr<ContainerBlockEntity> existing;
  if (chunk && !chunk->blockEntities.empty()) {
    if (auto it = chunk->blockEntities.find(pos);
        it != chunk->blockEntities.end()) {
      existing = blockEntityCast<ContainerBlockEntity>(it->second);
      if (existing)
        chunk->blockEntities.erase(it);
    }
  }
  if (existing) {
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(existing->type);
    if (desc.unregisterTicker)
      desc.unregisterTicker(*this, pos);
    if (notify && desc.preRemoveSideEffects) {
      desc.preRemoveSideEffects(*this, pos, existing->cachedState, *existing,
                                dropContents);
    } else {
      if (dropContents)
        dropContainerContents(*this, pos, *existing);
      existing->removed = true;
      if (desc.onDetach)
        desc.onDetach(*this, *existing);
    }
    if (desc.notifyMutation)
      desc.notifyMutation(*this, pos);
    return;
  }
  auto &tickers = blockEntityTickers();
  if (auto it = tickers.containerTickerSlots.find(pos);
      it != tickers.containerTickerSlots.end()) {
    if (it->second && it->second->entity &&
        it->second->entity->type == BlockEntityType::Hopper) {
      unregisterHopperSleepWatchers(
          *this, pos,
          static_cast<const HopperBlockEntity *>(it->second->entity.get()));
    }
    it->second->removed = true;
    tickers.containerTickerSlots.erase(it);
  }
}

std::shared_ptr<ContainerBlockEntity> World::containerEntity(Pos pos) const {
  if (pos.y < minY_ || pos.y >= maxY_)
    return nullptr;
  const Chunk *chunk =
      findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk || chunk->blockEntities.empty())
    return nullptr;
  auto it = chunk->blockEntities.find(pos);
  if (it == chunk->blockEntities.end() || !it->second || it->second->removed)
    return nullptr;
  return blockEntityCast<ContainerBlockEntity>(it->second);
}

void World::mergePendingContainerTickers() {
  auto &tickers = blockEntityTickers();
  if (tickers.pendingContainerTickers.empty())
    return;
  tickers.containerTickers.reserve(tickers.containerTickers.size() +
                                   tickers.pendingContainerTickers.size());
  for (auto &slot : tickers.pendingContainerTickers)
    tickers.containerTickers.push_back(std::move(slot));
  tickers.pendingContainerTickers.clear();
}

void World::sweepContainerTickers() {
  auto &tickers = blockEntityTickers();
  auto sweepUnifiedContainers =
      [](std::vector<UnifiedBlockEntityTicker> &list) {
        std::erase_if(list, [](const UnifiedBlockEntityTicker &entry) {
          return entry.kind == BlockEntityTickerKind::Container &&
                 (!entry.container || entry.container->removed);
        });
      };
  sweepUnifiedContainers(tickers.unifiedBlockEntityTickers);
  sweepUnifiedContainers(tickers.pendingUnifiedBlockEntityTickers);
  std::size_t kept = 0;
  for (std::size_t i = 0; i < tickers.containerTickers.size(); ++i) {
    if (tickers.containerTickers[i]->removed)
      continue;
    if (kept != i)
      tickers.containerTickers[kept] = std::move(tickers.containerTickers[i]);
    ++kept;
  }
  tickers.containerTickers.resize(kept);
}

void World::watchHopperBlock(Pos pos,
                             const std::shared_ptr<HopperBlockEntity> &hopper) {
  if (!hopper || hopper->removed)
    return;
  auto &list = blockEntityTickers().hopperBlockWatchersByPos_[pos];
  std::erase_if(list, [](const std::weak_ptr<HopperBlockEntity> &w) {
    auto locked = w.lock();
    return !locked || locked->removed;
  });
  for (const auto &w : list) {
    if (w.lock().get() == hopper.get())
      return;
  }
  list.push_back(hopper);
}

void World::watchHopperItemSection(
    std::uint64_t sectionKey,
    const std::shared_ptr<HopperBlockEntity> &hopper) {
  if (!hopper || hopper->removed)
    return;
  auto &list = blockEntityTickers().hopperItemWatchersBySection_[sectionKey];
  std::erase_if(list, [](const std::weak_ptr<HopperBlockEntity> &w) {
    auto locked = w.lock();
    return !locked || locked->removed;
  });
  for (const auto &w : list) {
    if (w.lock().get() == hopper.get())
      return;
  }
  list.push_back(hopper);
}

void World::wakeHopperBlockWatchers(Pos pos) {
  auto &watchersByPos = blockEntityTickers().hopperBlockWatchersByPos_;
  auto it = watchersByPos.find(pos);
  if (it == watchersByPos.end())
    return;
  auto watchers = std::move(it->second);
  watchersByPos.erase(pos);
  for (const auto &weak : watchers) {
    if (auto h = weak.lock()) {
      if (!h->removed)
        h->wake(*this);
    }
  }
}

void World::wakeHopperItemWatchers(Vec3 pos) {
  const int sx = static_cast<int>(std::floor(pos.x)) >> 4;
  const int sy = static_cast<int>(std::floor(pos.y)) >> 4;
  const int sz = static_cast<int>(std::floor(pos.z)) >> 4;
  const std::uint64_t key = (static_cast<std::uint64_t>(sx) & 0x3FFFFFFull) << 38 |
                            (static_cast<std::uint64_t>(sz) & 0x3FFFFFFull) << 12 |
                            (static_cast<std::uint64_t>(sy) & 0xFFFull);
  auto &watchersBySection = blockEntityTickers().hopperItemWatchersBySection_;
  auto it = watchersBySection.find(key);
  if (it == watchersBySection.end())
    return;
  auto watchers = std::move(it->second);
  watchersBySection.erase(key);
  for (const auto &weak : watchers) {
    if (auto h = weak.lock()) {
      if (!h->removed)
        h->wake(*this);
    }
  }
}

struct WorldBlockMutationHooks {
  using Chunk = World::Chunk;
  using Section = World::Section;
  World &world;

  std::optional<BlockState> writeBlockState(Pos p, const BlockState &state) const {
    if (p.y < world.minY_ || p.y >= world.maxY_)
      return std::nullopt;
    const int targetCx = world.chunkIndex(p.x);
    const int targetCz = world.chunkIndex(p.z);
    Chunk *changedChunk = world.chunkAt(targetCx, targetCz);
    if (!changedChunk)
      return std::nullopt;
    const int targetSi = world.sectionIndex(p.y);
    Section &targetSection = changedChunk->sections[targetSi];
    const int localIndex =
        ((p.y & 15) << 8) | ((p.z & 15) << 4) | (p.x & 15);
    const BlockState old = targetSection.hasOnlyAir()
                               ? airState()
                               : BlockState::fromId(targetSection.get(localIndex));
    if (old == state)
      return std::nullopt;
    targetSection.set(localIndex, state.id(), /*compact=*/true,
                      world.directResizeMutex(*changedChunk));
    return old;
  }

  BlockState getBlock(Pos p) const { return world.getBlock(p); }

  void onBlockReplaced(Pos p, const BlockState &old, const BlockState &state,
                       int flags) const {
    const int targetCx = world.chunkIndex(p.x);
    const int targetCz = world.chunkIndex(p.z);
    Chunk *changedChunk = world.chunkAt(targetCx, targetCz);
    if (!changedChunk)
      return;
    const int targetSi = world.sectionIndex(p.y);
    Section &targetSection = changedChunk->sections[targetSi];
    world.noteClimbableBlockChange(old, state);
    const std::uint64_t changedKey = world.chunkKey(targetCx, targetCz);
    if (targetSection.storagePtr() != nullptr)
      world.markSectionDirtyForCompaction(*changedChunk, changedKey, targetSi);
    world.updateChunkRandomTickMask(*changedChunk, changedKey, targetSi,
                                    targetSection.isRandomlyTicking());
    if (world.poiStorage_ &&
        (fastPoiTypeForState(old.id()) != PoiTypeId::None ||
         fastPoiTypeForState(state.id()) != PoiTypeId::None)) {
      world.poiStorage_->onBlockStateChange(PoiPos{p.x, p.y, p.z}, old.id(),
                                            state.id());
    }
    if (world.observers().managedBlockMutationObserver) {
      world.observers().managedBlockMutationObserver(p, old, state);
      // 观察者回调可能改变区块表状态：重新查询并校验区块身份，防止悬空或写入被替换的新区块。
      Chunk *afterObserver = world.chunkAt(targetCx, targetCz);
      if (afterObserver != changedChunk)
        return;
    }
    if (!changedChunk->heightmaps.initialized())
      changedChunk->heightmaps.init(world.minY_, world.sectionCount() * 16);
    // The regular 16-aligned layout keeps section grouping and local indices in
    // a fixed relationship. Walk it once for all four maps: empty sections are
    // skipped by their header and non-empty sections expose only the target
    // column through Section::get. The unaligned contract keeps the existing
    // per-cell path because its y&15 local index does not match section bases.
    auto &heightmaps = changedChunk->heightmaps;
    if ((world.minY_ & 15) != 0) {
      const int chunkX = world.chunkIndex(p.x);
      const int chunkZ = world.chunkIndex(p.z);
      heightmaps.update(p.x & 15, p.y, p.z & 15, state,
                        [this, chunkX, chunkZ](int x, int y, int z) {
                          return world.getBlock(
                              {chunkX * 16 + x, y, chunkZ * 16 + z});
                        });
    } else {
      heightmaps.updateFromColumn(
          p.x & 15, p.y, p.z & 15, state,
          [this, changedChunk](int localX, int startY, int localZ,
                               const std::array<bool, 4> &needed) {
            std::array<int, 4> firstAvailable;
            firstAvailable.fill(world.minY_);
            std::array<bool, 4> pending = needed;
            int remaining = 0;
            for (bool value : pending)
              remaining += value ? 1 : 0;
            if (remaining == 0 || startY < world.minY_)
              return firstAvailable;

            auto &hmStats = world.diagnostics().heightmapScanStats;
            HeightmapScanStats *stats = hmStats.enabled ? &hmStats : nullptr;
            if (stats)
              ++stats->scans;
            const int column = ((localZ & 15) << 4) | (localX & 15);
            for (int sectionY = world.sectionIndex(startY);
                 sectionY >= 0 && startY >= world.minY_ && remaining != 0;
                 --sectionY) {
              if (stats)
                ++stats->visitedSections;
              const Section &section = changedChunk->sections[sectionY];
              const int sectionBase = world.minY_ + sectionY * 16;
              if (section.hasOnlyAir()) {
                if (stats)
                  ++stats->skippedSections;
                startY = sectionBase - 1;
                continue;
              }
              for (; startY >= sectionBase && startY >= world.minY_ &&
                     remaining != 0;
                   --startY) {
                if (stats)
                  ++stats->readCells;
                const BlockState below = BlockState::fromId(
                    section.get(((startY & 15) << 8) | column));
                const auto matches = ChunkHeightmaps::matchesFinalMaps(below);
                for (std::size_t i = 0; i < pending.size(); ++i) {
                  if (pending[i] && matches[i]) {
                    firstAvailable[i] = startY + 1;
                    pending[i] = false;
                    --remaining;
                  }
                }
              }
            }
            return firstAvailable;
          });
    }
    if (world.lightService_ &&
        world.lightOptical_->classForState(old.id()) !=
            world.lightOptical_->classForState(state.id())) {
      changedChunk->persistedLight.reset();
      const LightCellUpdate update{p.x, p.y, p.z, state.id()};
      if (world.inWorldTick_) {
        world.pendingLightCells_.push_back(update);
        if (!changedChunk->hasPendingLightCell) {
          changedChunk->hasPendingLightCell = true;
          world.pendingLightChunkKeys_.push_back(
              world.chunkKey(world.chunkIndex(p.x), world.chunkIndex(p.z)));
        }
      } else {
        const std::uint64_t seq = world.lightService_->reportBlockCell(update);
        if (seq > 0)
          changedChunk->requiredLightGeneration =
              std::max(changedChunk->requiredLightGeneration, seq);
      }
    }
    const auto isCopperChestBlock = [](const Block &b) noexcept {
      return b.is(Blocks::COPPER_CHEST) ||
             b.is(Blocks::EXPOSED_COPPER_CHEST) ||
             b.is(Blocks::WEATHERED_COPPER_CHEST) ||
             b.is(Blocks::OXIDIZED_COPPER_CHEST) ||
             b.is(Blocks::WAXED_COPPER_CHEST) ||
             b.is(Blocks::WAXED_EXPOSED_COPPER_CHEST) ||
             b.is(Blocks::WAXED_WEATHERED_COPPER_CHEST) ||
             b.is(Blocks::WAXED_OXIDIZED_COPPER_CHEST);
    };
    const bool keepBlockEntity =
        old.sameBlock(state) ||
        (isCopperChestBlock(old.block()) &&
         isCopperChestBlock(state.block())) ||
        (world.hasTag(state, BlockTag::CopperGolemStatues) &&
         world.hasTag(old, BlockTag::CopperGolemStatues));
    if (!keepBlockEntity && !changedChunk->blockEntities.empty()) {
      if (auto it = changedChunk->blockEntities.find(p);
          it != changedChunk->blockEntities.end()) {
        std::shared_ptr<BlockEntity> be = std::move(it->second);
        changedChunk->blockEntities.erase(it);
        if (be) {
          const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be->type);
          if (desc.unregisterTicker)
            desc.unregisterTicker(world, p);
          if (desc.preRemoveSideEffects)
            desc.preRemoveSideEffects(
                world, p, old, *be,
                !(flags & BlockUpdateFlags::kSkipBlockEntitySideEffects));
          be->removed = true;
          if (desc.onDetach)
            desc.onDetach(world, *be);
          if (desc.notifyMutation)
            desc.notifyMutation(world, p);
        }
      }
    }
  }

  void affectNeighborsAfterRemoval(Pos p, const BlockState &old,
                                   bool movedByPiston) const {
    old.block().affectNeighborsAfterRemoval(world, p, old, movedByPiston);
  }

  void onBlockWriteCommitted(Pos, const BlockState &, const BlockState &,
                             int) const {
    if (world.insideFluidTick_)
      ++world.fluidWrites_;
  }

  void onPlace(Pos p, const BlockState &state, const BlockState &old,
               bool movedByPiston) const {
    // LevelChunk.java:339-341: every write that survives the type check runs
    // onPlace, whatever the old block was. LiquidBlock.onPlace has no
    // same-type early return, so re-levelling water onto water (level 0 -> 1)
    // requests a fresh tick too; the sink's (pos, fluid) dedupe then decides.
    state.block().onPlace(world, p, state, old, movedByPiston);
  }

  void onPostPlace(Pos p, const BlockState &old, const BlockState &state,
                   int) const {
    // LevelChunk.java:344-356: 只要新状态带方块实体，原版就无条件创建
    // (if (state.hasBlockEntity()) { ... newBlockEntity ... })，与 flags 无关。
    // 这里按 AutoEnsureOnPlace 门控（Unknown 与未实现的类型不建空壳），
    // 并且只在「当前还没有同类型存活实体」时创建：既有容器族在自己的 onPlace
    // 里已经建过 BE（chestOnPlace / furnaceOnPlace / hopperOnPlace ...），
    // 重复走 ensureBlockEntity 的「已存在」分支会再次触发 onBlockStateUpdated
    // （漏斗会重新注册 ticker），那样会动到既有更新顺序，因此必须跳过。
    const BlockEntityType stateBeType = blockEntityTypeForBlock(state);
    if (blockEntityTypeDesc(stateBeType).autoEnsureOnPlace()) {
      bool alreadyPresent = false;
      if (p.y >= world.minY_ && p.y < world.maxY_) {
        Chunk *beChunk = world.findChunkForBlockEntity(
            world.chunkIndex(p.x), world.chunkIndex(p.z));
        if (beChunk && !beChunk->blockEntities.empty()) {
          auto beIt = beChunk->blockEntities.find(p);
          if (beIt != beChunk->blockEntities.end() && beIt->second &&
              !beIt->second->removed && beIt->second->type == stateBeType) {
            alreadyPresent = true;
            beIt->second->cachedState = state;
          }
        }
      }
      if (!alreadyPresent)
        world.ensureBlockEntity(p, state);
    }
    if (old != state)
      world.wakeHopperBlockWatchers(p);
  }

  void notifyBlockChanged(Pos p, const BlockState &state, int flags) const {
    if (world.observers().blockUpdateObserver)
      world.observers().blockUpdateObserver(p, state, flags);
  }

  void updateNeighborsAt(Pos p, const Block &block) const {
    world.updateNeighborsAt(p, block);
  }

  void updateNeighbourForOutputSignal(Pos p, const Block &block) const {
    world.updateNeighbourForOutputSignal(p, block);
  }

  void updateIndirectNeighbourShapes(Pos p, const BlockState &state, int flags,
                                     int limit) const {
    world.updateIndirectNeighbourShapes(p, state, flags, limit);
  }

  void updateNeighbourShapes(Pos p, const BlockState &state, int flags,
                             int limit) const {
    world.updateNeighbourShapes(p, state, flags, limit);
  }
};
static_assert(BlockMutationHooks<WorldBlockMutationHooks>);

bool World::setBlock(Pos p, BlockState state, int flags, int limit) {
  WorldBlockMutationHooks hooks{*this};
  return executeSetBlock(hooks, p, state, flags, limit);
}
std::optional<BlockState> World::coralPlacementState(Pos pos,
                                                     const BlockState &selected,
                                                     Direction clickedFace) {
  if (!isDeadCoralFan(selected) || clickedFace == Direction::Down)
    return std::nullopt;
  auto name = canonical(selected.name());
  const auto wall = name.find("_coral_wall_fan");
  if (wall != std::string::npos)
    name.replace(wall, 15, "_coral_fan");
  if (clickedFace != Direction::Up) {
    auto floor = name.find("_coral_fan");
    name.replace(floor, 10, "_coral_wall_fan");
  }
  // BaseCoralPlantTypeBlock.getStateForPlacement (which BaseCoralWallFanBlock
  // inherits) reads the fluid of the cell being filled and waterlogs the fan fo
  // FluidTags.WATER && isFull() -- BaseCoralPlantTypeBlock.java:57-62. That is a
  // TAG test, not the exact-source test the rails and the walls use: falling
  // water[level=8] decodes to the flowing identity with amount 8 and still
  // satisfies both halves (FluidState.java:57-58 only checks amount == 8).
  const FluidState replacedFluid = fluidStateOf(getBlock(pos));
  const bool wet =
      fluidHasTag(replacedFluid.getType(), FluidTag::Water) && replacedFluid.isFull();
  auto state =
      defaultState(name).with("waterlogged", wet ? "true" : "false");
  if (clickedFace != Direction::Up)
    state = state.with("facing", directionName(clickedFace));
  return coralCanSurvive(*this, pos, state) ? std::optional<BlockState>(state)
                                            : std::nullopt;
}
BlockState World::updateShapeState(Pos p, const BlockState &state,
                                   Direction direction, Pos neighborPos,
                                   const BlockState &neighbor) {
  if (state.isAir())
    return state;
  // SimpleWaterloggedBlock.updateShape schedules a water tick when waterlogged.
  if (state.block().isWaterloggedHost() && waterloggedOf(state))
    scheduleFluidTick(p, FluidRef(Fluids::water()),
                      Fluids::water().tickDelay());
  return state.block().updateShape(*this, p, state, direction, neighborPos,
                                   neighbor);
}
bool World::removeBlock(Pos p, bool movedByPiston) {
  // Level.java:276-280 reads the fluid BEFORE the write; for a waterlogged
  // host that is its own water source (SimpleWaterloggedBlock.getFluidState),
  // and for a liquid block it is the fluid the block already is.
  const FluidState fluidState = fluidStateOf(getBlock(p));
  return setBlock(p, fluidState.getType().createLegacyBlock(fluidState),
                  3 | (movedByPiston ? 64 : 0));
}
BlockState World::updateFromNeighbourShapes(Pos p, const BlockState &input) {
  auto state = input;
  for (auto d : shapeOrder) {
    auto neighborPos = p.relative(d);
    state = updateShapeState(p, state, d, neighborPos, getBlock(neighborPos));
  }
  return state;
}
struct WorldUpdateOrDestroyHooks {
  World &world;

  BlockState getBlock(Pos p) const { return world.getBlock(p); }

  void destroyBlockFromShape(Pos p, const BlockState &current, int flags,
                             int limit) const {
    if (!(flags & BlockUpdateFlags::kSuppressDrops)) {
      world.dropBlockLoot(p, current);
    }
    // TODO: experience drops.
    // Level.destroyBlock writes the position's fluid legacy block, not ai
    // (Level.java:288,298): a waterlogged host that fails its shape update
    // leaves its water behind, and a broken liquid leaves the same fluid.
    const FluidState fluidState = fluidStateOf(current);
    if (world.setBlock(p, fluidState.getType().createLegacyBlock(fluidState),
                       BlockUpdateFlags::kAll, limit)) {
      world.gameEvent(GameEventId::BlockDestroy, p,
                      GameEventContext::of(current));
    }
  }

  void setBlock(Pos p, const BlockState &state, int flags, int limit) const {
    world.setBlock(p, state, flags, limit);
  }
};
static_assert(UpdateOrDestroyHooks<WorldUpdateOrDestroyHooks>);

void World::updateOrDestroy(Pos p, const BlockState &oldState,
                            const BlockState &newState, int flags, int limit) {
  WorldUpdateOrDestroyHooks hooks{*this};
  executeUpdateOrDestroy(hooks, p, oldState, newState, flags, limit);
}
void World::neighborShapeChanged(Pos p, Direction d, Pos neighbor,
                                 const BlockState &state, int flags,
                                 int limit) {
  shapeUpdate(p, d, neighbor, state, flags, limit);
}
struct WorldNeighborHooks {
  World &world;

  void executeSimpleNeighbor(Pos pos, const BlockRef &source) const {
    world.executeNeighbor(pos, world.getBlock(pos), source, false);
  }

  void executeFullNeighbor(Pos pos, const BlockState &capturedState,
                           const BlockRef &source, bool movedByPiston) const {
    world.executeNeighbor(pos, capturedState, source, movedByPiston);
  }

  void executeShapeUpdate(Pos pos, Direction direction, Pos neighborPos,
                          const BlockState &neighborState, int flags,
                          int limit) const {
    const auto state = world.getBlock(pos);
    if (world.traceUpdates)
      world.log.push_back({"shape", pos, directionName(direction)});
    const auto next =
        world.updateShapeState(pos, state, direction, neighborPos, neighborState);
    world.updateOrDestroy(pos, state, next, flags, limit);
  }

  void onUpdateLimitExceeded(Pos pos) const {
    world.log.push_back({"neighbor_update_limit", pos, ""});
  }
};

void World::updateNeighbourShapes(Pos p, const BlockState &state, int flags,
                                  int limit) {
  WorldNeighborHooks hooks{*this};
  neighborUpdater_->updateNeighboursShape(hooks, p, state, flags, limit);
}
void World::updateIndirectNeighbourShapes(Pos p, const BlockState &state,
                                         int flags, int limit) {
  state.block().updateIndirectNeighbourShapes(*this, p, state, flags, limit);
}
void World::affectNeighborsAfterRemoval(Pos p, const BlockState &state,
                                        bool movedByPiston) {
  state.block().affectNeighborsAfterRemoval(*this, p, state, movedByPiston);
}
void World::NeighborUpdaterDeleter::operator()(
    CollectingNeighborUpdater *p) const noexcept {
  delete p;
}

std::unique_ptr<CollectingNeighborUpdater, World::NeighborUpdaterDeleter>
World::makeNeighborUpdater(int maxUpdates) {
  return std::unique_ptr<CollectingNeighborUpdater, NeighborUpdaterDeleter>(
      new CollectingNeighborUpdater(maxUpdates));
}

void World::neighborChanged(Pos p, const BlockRef &source) {
  WorldNeighborHooks hooks{*this};
  neighborUpdater_->simpleNeighborUpdate(hooks, p, source);
}
void World::neighborChanged(const BlockState &state, Pos p,
                            const BlockRef &source, bool movedByPiston) {
  WorldNeighborHooks hooks{*this};
  neighborUpdater_->fullNeighborUpdate(hooks, state, p, source, movedByPiston);
}
void World::updateNeighborsAt(Pos p, const BlockRef &source,
                              std::optional<Direction> skip) {
  WorldNeighborHooks hooks{*this};
  neighborUpdater_->multiNeighborUpdate(hooks, p, source, skip);
}
void World::shapeUpdate(Pos p, Direction d, Pos neighborPos,
                        const BlockState &neighbor, int flags, int limit) {
  WorldNeighborHooks hooks{*this};
  neighborUpdater_->shapeUpdate(hooks, p, d, neighborPos, neighbor, flags,
                                limit);
}
void World::executeNeighbor(Pos p, const BlockState &state,
                            const BlockRef &source, bool movedByPiston) {
  // TODO: orientation and movedByPiston for unsupported blocks.
  if (traceUpdates)
    log.push_back({"neighbor", p, source.str()});
  if (state.isAir())
    return;
  state.block().neighborChanged(*this, p, state, source, movedByPiston);
}
int World::getDirectSignal(Pos p, Direction d) const {
  return redstoneBlockDirectSignal(*this, p, getBlock(p), d);
}
int World::getDirectSignalTo(Pos p) const {
  int signal = 0;
  signal = std::max(signal, getDirectSignal(p.relative(Direction::Down),
                                            Direction::Down));
  if (signal >= 15)
    return signal;
  signal =
      std::max(signal, getDirectSignal(p.relative(Direction::Up), Direction::Up));
  if (signal >= 15)
    return signal;
  signal = std::max(
      signal, getDirectSignal(p.relative(Direction::North), Direction::North));
  if (signal >= 15)
    return signal;
  signal = std::max(
      signal, getDirectSignal(p.relative(Direction::South), Direction::South));
  if (signal >= 15)
    return signal;
  signal = std::max(
      signal, getDirectSignal(p.relative(Direction::West), Direction::West));
  if (signal >= 15)
    return signal;
  return std::max(
      signal, getDirectSignal(p.relative(Direction::East), Direction::East));
}
int World::getControlInputSignal(Pos p, Direction d, bool diodesOnly) const {
  const auto state = getBlock(p);
  if (diodesOnly)
    return isDiodeBlock(state) ? getDirectSignal(p, d) : 0;
  if (state.is(Blocks::REDSTONE_BLOCK))
    return 15;
  if (state.is(Blocks::REDSTONE_WIRE))
    return static_cast<int>(propertyValue(state, PropertyKind::Power));
  return isRedstoneSignalSource(*this, state)
             ? redstoneBlockDirectSignal(*this, p, state, d)
             : 0;
}
int World::getSignal(Pos p, Direction d) const {
  const auto s = getBlock(p);
  const int signal = redstoneBlockSignal(*this, p, s, d);
  return isRedstoneConductor(s) ? std::max(signal, getDirectSignalTo(p)) : signal;
}
int World::getBestNeighborSignal(Pos p) const {
  int best = 0;
  for (auto d : neighborOrder) {
    const int signal = getSignal(p.relative(d), d);
    if (signal >= 15)
      return 15;
    if (signal > best)
      best = signal;
  }
  return best;
}
bool World::hasSignal(Pos p, Direction d) const { return getSignal(p, d) > 0; }
bool World::hasNeighborSignal(Pos p) const {
  for (auto d : neighborOrder)
    if (getSignal(p.relative(d), d) > 0)
      return true;
  return false;
}
int World::comparatorOutput(Pos pos) const {
  if (pos.y < minY_ || pos.y >= maxY_)
    return 0;
  const Chunk *chunk =
      findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk || chunk->blockEntities.empty())
    return 0;
  auto it = chunk->blockEntities.find(pos);
  if (it == chunk->blockEntities.end() || !it->second || it->second->removed)
    return 0;
  const auto *comp = blockEntityCast<ComparatorBlockEntity>(it->second.get());
  return comp ? comp->outputSignal : 0;
}
void World::setComparatorOutput(Pos pos, int value) {
  if (pos.y < minY_ || pos.y >= maxY_)
    return;
  Chunk *chunk = findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk)
    return;
  if (auto it = chunk->blockEntities.find(pos);
      it != chunk->blockEntities.end() && it->second &&
      it->second->type == BlockEntityType::Comparator) {
    auto *comp = static_cast<ComparatorBlockEntity *>(it->second.get());
    const bool changed = it->second->removed || comp->outputSignal != value;
    it->second->removed = false;
    comp->outputSignal = value;
    if (changed && observers().blockEntityMutationObserver)
      observers().blockEntityMutationObserver(pos);
    return;
  }
  setBlockEntity(
      std::make_shared<ComparatorBlockEntity>(pos, getBlock(pos), value));
}

void World::updateNeighbourForOutputSignal(Pos pos,
                                           const BlockRef &changedBlock) {
  for (Direction d :
       {Direction::North, Direction::East, Direction::South, Direction::West}) {
    Pos rp = pos.relative(d);
    if (!isLoaded(rp))
      continue;
    BlockState rs = getBlock(rp);
    if (rs.is(Blocks::COMPARATOR)) {
      neighborChanged(rs, rp, changedBlock, false);
    } else if (isRedstoneConductor(rs)) {
      rp = rp.relative(d);
      if (isLoaded(rp)) {
        rs = getBlock(rp);
        if (rs.is(Blocks::COMPARATOR))
          neighborChanged(rs, rp, changedBlock, false);
      }
    }
  }
}

} // namespace tuff
