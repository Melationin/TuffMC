#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/physics.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/mechanisms.hpp"
#endif
#include "world/level/internal.hpp"
#include "world/block/redstone/world_traits.hpp"
#include "tuff/simulation/block_entity_lifecycle.hpp"
#include "tuff/simulation/containers/hopper_core.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/navigation/navigation_collision.hpp"

#include <array>
#include <cmath>

namespace tuff {

void World::setNavigationTracked(Entity &entity, bool tracked) {
  if (!tracked) {
    navigatingMobs_.erase(&entity);
  } else if (dynamic_cast<Mob *>(&entity)) {
    navigatingMobs_.insert_or_assign(&entity, entity.weak_from_this());
  }
}

void World::notifyNavigationBlockChanged(Pos pos, BlockState old,
                                         BlockState state) {
  if (navigatingMobs_.empty())
    return;
  // Match ServerLevel.sendBlockUpdated: both shapes are queried AFTER the
  // write, using the empty collision context, including moving pistons.
  if (!navigation_detail::collisionShapesDiffer(
          collisionShape(*this, pos, old), collisionShape(*this, pos, state)))
    return;

  struct Candidate {
    std::shared_ptr<Entity> owner;
    PathNavigation *navigation;
  };
  std::vector<Candidate> candidates;
  for (const auto &entry : navigatingMobs_) {
    const auto &weak = entry.second;
    auto owner = weak.lock();
    if (!owner || owner->isRemoved())
      continue;
    auto &mob = static_cast<Mob &>(*owner);
    // No navigation/path exists yet; do not initialize idle mobs' entire AI
    // merely because a nearby redstone device updated a block.
    if (!mob.isAiInitialized())
      continue;
    auto &navigation = mob.navigation();
    if (navigation.shouldRecomputePath(pos))
      candidates.push_back({std::move(owner), &navigation});
  }
  // No registry iterator survives a callback. Each invocation owns its own
  // snapshot, so recursive block writes cannot corrupt outer iteration. Keep
  // owners alive, but skip removal, hiding, transfer, or navigation replacement
  // performed by an earlier callback before dereferencing its saved pointer.
  for (const auto &candidate : candidates) {
    auto &mob = static_cast<Mob &>(*candidate.owner);
    if (!mob.isRemoved() && navigatingMobs_.contains(&mob) &&
        &mob.navigation() == candidate.navigation)
      candidate.navigation->recomputePath(*this);
  }
}

// Sleeping hoppers already subscribe to both chest halves. Recheck them
// when a comparator appears, without registering eight more listeners.
void wakeChestHoppersNearComparator(World &world, Pos pos) {
  if (world.blockEntityTickers().hopperBlockWatchersByPos_.empty())
    return;
  for (Pos p : sim::hopper_detail::comparatorPositions(pos)) {
    if (world.isLoaded(p) && isAnyChestBlock(world.getBlock(p))) {
      if (auto chest = world.containerEntity(p))
        chest->wakeWatchers(world);
    }
  }
}

// A block change can replace either inventory, change the output direction,
// or change whether item pickup is possible. Inventory changes alone cannot.
void invalidateHopperBlockWatchers(World &world, Pos pos) {
  auto &byPos = world.blockEntityTickers().hopperBlockWatchersByPos_;
  auto it = byPos.find(pos);
  if (it == byPos.end())
    return;
  auto previous = std::move(it->second);
  byPos.erase(it);
  for (const auto &weak : previous) {
    if (auto h = weak.lock(); h && !h->removed) {
      h->wakeFromWatcher(world);
      h->detachSleepWatchers(world);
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
  // A newly loaded inventory can appear without a block state change.
  if (entity)
    invalidateHopperBlockWatchers(*this, entity->pos);
  sim::registerBlockEntityTicker(*this, entity, blockEntityTypeDesc,
                                 [this](GenericBlockEntityTicker entry) {
    auto &tickers = blockEntityTickers();
    auto &target = (tickers.tickingGenericBlockEntities_ ||
                    tickers.tickingUnifiedBlockEntities)
                       ? tickers.pendingGenericBlockEntityTickers_
                       : tickers.genericBlockEntityTickers;
    target.push_back(entry);
    tickers.enqueueUnifiedTicker(UnifiedBlockEntityTicker{
        BlockEntityTickerKind::Generic, nullptr, nullptr, std::move(entry)});
  });
}

void World::installLoadedBlockEntity(Chunk &chunk,
                                     std::shared_ptr<BlockEntity> entity) {
  if (!entity)
    return;
  sim::installBlockEntity(
      *this, chunk.blockEntities[entity->pos], entity, blockEntityTypeDesc,
      sim::BlockEntityInstall::Loaded, false,
      [this](const auto &be) { registerBlockEntityForTicking(be); });
  if (entity->type == BlockEntityType::Comparator)
    wakeChestHoppersNearComparator(*this, entity->pos);
}

void World::clearChunkBlockEntities(Chunk &chunk) {
  if (chunk.blockEntities.empty())
    return;
  if (sim::unloadBlockEntities(*this, chunk.blockEntities, blockEntityTypeDesc)) {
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
  sim::installBlockEntity(
      *this, chunk->blockEntities[pos], std::move(entity), blockEntityTypeDesc,
      sim::BlockEntityInstall::Placed, chunk->loaded,
      [this](const auto &be) { registerBlockEntityForTicking(be); });
}

void World::removeBlockEntity(Pos pos) {
  if (pos.y < minY_ || pos.y >= maxY_)
    return;
  Chunk *chunk = findChunkForBlockEntity(chunkIndex(pos.x), chunkIndex(pos.z));
  if (!chunk || !sim::removeBlockEntity(*this, chunk->blockEntities, pos,
                                        blockEntityTypeDesc)) {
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
        static_cast<HopperBlockEntity *>(cit->second->entity.get())
            ->detachSleepWatchers(*this);
      }
      cit->second->removed = true;
      tickers.containerTickerSlots.erase(cit);
    }
  }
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
  sim::ensureBlockEntity(
      *this, chunk->blockEntities, pos, state, beType, desc,
      [this, chunk, pos](auto &&created) {
        // The factory creates at pos without accessing the world. Reuse the
        // chunk resolved above, but keep the normal placement callbacks.
        sim::installBlockEntity(
            *this, chunk->blockEntities[pos], std::move(created),
            blockEntityTypeDesc, sim::BlockEntityInstall::Placed, chunk->loaded,
            [this](const auto &be) { registerBlockEntityForTicking(be); });
      });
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
  sim::mergePendingTickers(tickers.genericBlockEntityTickers,
                           tickers.pendingGenericBlockEntityTickers_);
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
    sim::tickBlockEntity(*this, entry, [&](Pos pos) {
      return isLoaded(pos) && (!observers().blockTickPositionReady ||
                               observers().blockTickPositionReady(pos));
    });
  }
  std::erase_if(tickers.genericBlockEntityTickers, [](const auto &entry) {
    return entry.entity.expired();
  });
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
  sim::mergePendingTickers(tickers.pistonTickers, tickers.pendingPistonTickers);
}
void World::sweepPistonTickers() {
  // Level.tickBlockEntities' iterator.remove(), as one compaction: surviving
  // tickers keep their relative registration order. Remove dead unified piston
  // references first so no raw PistonTickerSlot* dangles after freeing slots.
  auto &tickers = blockEntityTickers();
  sim::sweepTickers(tickers.unifiedBlockEntityTickers,
                    tickers.pendingUnifiedBlockEntityTickers,
                    [](const UnifiedBlockEntityTicker &entry) {
                      return entry.kind == BlockEntityTickerKind::Piston &&
                             (!entry.piston || entry.piston->removed);
                    });
  sim::sweepTickerSlots(tickers.pistonTickers, tickers.pendingPistonTickers);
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
  sim::detachReplaced(*this, current, entity, blockEntityTypeDesc);
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(entity->type);
  current = entity;
  invalidateHopperBlockWatchers(*this, pos);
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
    if (it->second && it->second->entity &&
        it->second->entity->type == BlockEntityType::Hopper) {
      static_cast<HopperBlockEntity *>(it->second->entity.get())
          ->detachSleepWatchers(*this);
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
      static_cast<HopperBlockEntity *>(it->second->entity.get())
          ->detachSleepWatchers(*this);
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
  sim::mergePendingTickers(tickers.containerTickers, tickers.pendingContainerTickers);
}

void World::sweepContainerTickers() {
  auto &tickers = blockEntityTickers();
  sim::sweepTickers(tickers.unifiedBlockEntityTickers,
                    tickers.pendingUnifiedBlockEntityTickers,
                    [](const UnifiedBlockEntityTicker &entry) {
                      return entry.kind == BlockEntityTickerKind::Container &&
                             (!entry.container || entry.container->removed);
                    });
  sim::sweepTickerSlots(tickers.containerTickers, tickers.pendingContainerTickers);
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
  auto &section = blockEntityTickers().hopperItemWatchersBySection_[sectionKey];
  // The owning hopper registers each key once per layout.
  section.hoppers.push_back(hopper);
  section.armed = true;
}

void World::wakeHopperBlockWatchers(Pos pos) {
  auto &byPos = blockEntityTickers().hopperBlockWatchersByPos_;
  if (auto it = byPos.find(pos); it != byPos.end()) {
    for (const auto &weak : it->second) {
      if (auto h = weak.lock(); h && !h->removed)
        h->wakeFromWatcher(*this);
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
  auto &bySection = blockEntityTickers().hopperItemWatchersBySection_;
  auto it = bySection.find(key);
  if (it == bySection.end() || !it->second.armed)
    return;
  it->second.armed = false;
  for (const auto &weak : it->second.hoppers) {
    if (auto h = weak.lock(); h && !h->removed)
      h->wakeFromWatcher(*this);
  }
}

// TRIGGERED and CRAFTING do not change the sided inventory or the suction
// volume. Keep this whitelist narrow: even a rotation must rebuild the links.
static bool sameHopperInventoryLayout(BlockState old, BlockState state) {
  if (!old.sameBlock(state))
    return false;
  if (state.is(Blocks::CRAFTER))
    return old.getView("orientation") == state.getView("orientation");
  return (state.is(Blocks::DROPPER) || state.is(Blocks::DISPENSER)) &&
         old.getView("facing") == state.getView("facing");
}

struct WorldBlockMutationHooks {
  using Chunk = World::Chunk;
  using Section = World::Section;
  World &world;
  std::weak_ptr<BlockEntity> previousInventory{};
  mutable BlockState previousState{};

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
    previousState = old;
    targetSection.set(localIndex, state.id(), /*compact=*/true,
                      world.directResizeMutex(*changedChunk));
    return old;
  }

  BlockState getBlock(Pos p) const { return world.getBlock(p); }

  void onBlockReplaced(Pos p, const BlockState &old, const BlockState &state,
                       int flags) {
    const int targetCx = world.chunkIndex(p.x);
    const int targetCz = world.chunkIndex(p.z);
    Chunk *changedChunk = world.chunkAt(targetCx, targetCz);
    if (!changedChunk)
      return;
    const int targetSi = world.sectionIndex(p.y);
    Section &targetSection = changedChunk->sections[targetSi];
    // Observers and onPlace can replace the entity reentrantly. Capture its
    // identity before invoking them without extending its lifetime.
    if (!(flags & BlockUpdateFlags::kMovedByPiston) &&
        sameHopperInventoryLayout(old, state)) {
      const auto it = changedChunk->blockEntities.find(p);
      if (it != changedChunk->blockEntities.end() && it->second &&
          !it->second->removed)
        previousInventory = it->second;
    }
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
          sim::removeForBlockChange(
              world, p, old, *be, desc,
              !(flags & BlockUpdateFlags::kSkipBlockEntitySideEffects));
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
    bool retainedInventory = false;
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
            retainedInventory = previousInventory.lock() == beIt->second;
            beIt->second->cachedState = state;
          }
        }
      }
      if (!alreadyPresent)
        world.ensureBlockEntity(p, state);
    }
    if (old == state)
      return;
    if (state.is(Blocks::COMPARATOR) && !old.sameBlock(state))
      wakeChestHoppersNearComparator(world, p);
    // Hopper states have only FACING and ENABLED. Power changes neither
    // the inventory at this position nor the positions watched by the hopper.
    // Still deliver the ordinary wake (including writes without neighbor
    // updates). wakeFromWatcher preserves the current-tick cooldown skip.
    if (retainedInventory ||
        (state.is(Blocks::HOPPER) && old.sameBlock(state) &&
         old.getView("facing", "down") == state.getView("facing", "down"))) {
      world.wakeHopperBlockWatchers(p);
    } else {
      invalidateHopperBlockWatchers(world, p);
    }
  }

  void notifyBlockChanged(Pos p, const BlockState &state, int flags) const {
    if (world.observers().blockUpdateObserver)
      world.observers().blockUpdateObserver(p, state, flags);
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action changed(world, nullptr, TP_BLOCK_CHANGE);
    if (changed) {
      changed.pos = p;
      changed.text = state.name();
      changed.data = previousState.name();
      changed.flags = flags;
      changed.finish(true);
    }
#endif
    world.notifyNavigationBlockChanged(p, previousState, state);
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

#ifdef TUFF_PLUGIN_LOADER
namespace {
bool prepareSet(plugin::Action &a, Pos p, BlockState old, BlockState state,
                int flags) {
  a.pos = p;
  a.text = state.name();
  a.data = old.name();
  a.flags = flags;
  a.value = state.id();
  if (!a.allow())
    return false;
  if (a.world.isLoaded(p) && a.world.getBlock(p) == old)
    return true;
  a.finish(false);
  return false;
}

bool signalTransition(BlockState old, BlockState state, PropertyKind &kind,
                      int &from, int &to) {
  if (!old.sameBlock(state))
    return false;
  kind = PropertyKind::Power;
  from = propertyValue(old, kind);
  to = propertyValue(state, kind);
  // Sculk phase changes and other compound transitions have independent
  // scheduling and cannot safely be reduced to a power edit here.
  if (from != to)
    return old.with(kind, static_cast<uint8_t>(to)) == state;
  if (state.is(Blocks::LEVER) || state.block().isButton() ||
      state.block().isPressurePlate() || state.is(Blocks::REPEATER))
    kind = PropertyKind::Powered;
  else if (state.is(Blocks::REDSTONE_TORCH) ||
           state.is(Blocks::REDSTONE_WALL_TORCH))
    kind = PropertyKind::Lit;
  else
    return false;
  from = propertyValue(old, kind) * 15;
  to = propertyValue(state, kind) * 15;
  return from != to && old.with(kind, static_cast<uint8_t>(to != 0)) == state;
}
// Keep native setBlock's result separate from listener rejection. Vanilla
// signal callers also perform follow-up work on some no-op writes.
bool setWithEvents(World &world, Pos p, BlockState state, int flags, int limit,
                   bool &accepted, int *strength) {
  WorldBlockMutationHooks hooks{world};
  plugin::Action signal(world, nullptr, TP_REDSTONE);
  plugin::Action set(world, nullptr, TP_BLOCK_SET);
  const bool outer = !plugin::PhysicsCommit::active(world);
  if ((signal || (outer && set)) && world.isLoaded(p)) {
    const BlockState old = world.getBlock(p);
    if (old == state) {
      accepted = true;
      return false;
    }
    PropertyKind kind{};
    int from{}, to{};
    const bool redstone = signal && signalTransition(old, state, kind, from, to);
    if (redstone) {
      signal.pos = p;
      signal.text = state.name();
      signal.flags = from;
      signal.value = to;
      signal.minValue = 0;
      signal.maxValue = 15;
      signal.mutableFields = TP_EDIT_VALUE;
      if (!signal.allow())
        return false;
      const double n = signal.value;
      if (!(n >= 0 && n <= 15) || n != std::trunc(n) ||
          (kind != PropertyKind::Power && n != 0 && n != 15) ||
          !world.isLoaded(p) || world.getBlock(p) != old) {
        signal.finish(false);
        return false;
      }
      state = state.with(kind, static_cast<uint8_t>(
                                   kind == PropertyKind::Power ? n : n != 0));
      if (old == state) {
        signal.finish(false);
        return false;
      }
    }
    if (outer && set && !prepareSet(set, p, old, state, flags)) {
      if (redstone)
        signal.finish(false);
      return false;
    }
    accepted = true;
    if (strength && redstone)
      *strength = static_cast<int>(signal.value);
    plugin::PhysicsCommit commit(world);
    const bool written = executeSetBlock(hooks, p, state, flags, limit);
    if (outer && set)
      set.finish(written);
    if (redstone)
      signal.finish(written);
    return written;
  }
  accepted = true;
  return executeSetBlock(hooks, p, state, flags, limit);
}
} // namespace
#endif

bool World::setBlock(Pos p, BlockState state, int flags, int limit) {
#ifdef TUFF_PLUGIN_LOADER
  bool accepted = false;
  return setWithEvents(*this, p, state, flags, limit, accepted, nullptr);
#else
  WorldBlockMutationHooks hooks{*this};
  return executeSetBlock(hooks, p, state, flags, limit);
#endif
}

void redstone_sim::RedstoneWorldTraits<World>::dropAndRemove(
    World &world, Pos pos, const BlockState &state) {
#ifdef TUFF_PLUGIN_LOADER
  // Loss of support is a single forced removal, never a veto after loot.
  plugin::PhysicsCommit commit(world);
#endif
  world.dropBlockLoot(pos, state);
  world.removeBlock(pos, false);
}

bool redstone_sim::RedstoneWorldTraits<World>::writeSignal(
    World &world, Pos p, BlockState state, int flags, int *strength) {
#ifdef TUFF_PLUGIN_LOADER
  bool accepted = false;
  setWithEvents(world, p, state, flags, 512, accepted, strength);
  return accepted;
#else
  (void)strength;
  world.setBlock(p, state, flags);
  return true;
#endif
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

bool World::destroyBlock(Pos p, bool dropResources, Entity *breaker,
                         int updateLimit) {
  // Level.destroyBlock captures both states before drops and neighbor updates.
  const BlockState state = getBlock(p);
  if (state.isAir())
    return false;
  const FluidState fluid = fluidStateOf(state);
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action set(*this, breaker, TP_BLOCK_SET);
  const bool notify = set && !plugin::PhysicsCommit::active(*this);
  if (notify && !prepareSet(set, p, state, fluid.getType().createLegacyBlock(fluid),
                            BlockUpdateFlags::kAll))
    return false;
  plugin::PhysicsCommit commit(*this);
#endif
  if (!state.is(Blocks::FIRE) && !state.is(Blocks::SOUL_FIRE))
    levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, p, state);
  if (dropResources) {
    BlockLootOptions opts;
    opts.breaker = breaker;
    dropBlockLoot(p, state, opts);
  }
  const bool written = setBlock(p, fluid.getType().createLegacyBlock(fluid),
                                BlockUpdateFlags::kAll, updateLimit);
#ifdef TUFF_PLUGIN_LOADER
  if (notify)
    set.finish(written);
#endif
  if (!written)
    return false;
  gameEvent(GameEventId::BlockDestroy, p, GameEventContext::of(breaker, state));
  return true;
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
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action set(world, nullptr, TP_BLOCK_SET);
    const bool notify = set && !plugin::PhysicsCommit::active(world);
    if (notify) {
      const FluidState fluid = fluidStateOf(current);
      if (!prepareSet(set, p, current, fluid.getType().createLegacyBlock(fluid),
                      BlockUpdateFlags::kAll))
        return;
    }
    plugin::PhysicsCommit commit(world);
#endif
    if (!(flags & BlockUpdateFlags::kSuppressDrops)) {
      world.dropBlockLoot(p, current);
    }
    // TODO: experience drops.
    // Level.destroyBlock writes the position's fluid legacy block, not ai
    // (Level.java:288,298): a waterlogged host that fails its shape update
    // leaves its water behind, and a broken liquid leaves the same fluid.
    const FluidState fluidState = fluidStateOf(current);
    const bool written = world.setBlock(
        p, fluidState.getType().createLegacyBlock(fluidState),
        BlockUpdateFlags::kAll, limit);
#ifdef TUFF_PLUGIN_LOADER
    if (notify)
      set.finish(written);
#endif
    if (written) {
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
#ifdef TUFF_CARPET
  // BarrierBlock_updateSuppressionBlockMixin does not filter the source.
  if (state.is(Blocks::BARRIER) && carpet::updateSuppressionBlock >= 0) {
    const auto rail = getBlock(p.relative(Direction::Up));
    if (rail.is(Blocks::ACTIVATOR_RAIL) && !poweredOf(rail)) {
      scheduleTick(p, Blocks::BARRIER, 1);
      neighborUpdater_->setRemainingUpdates(carpet::updateSuppressionBlock);
    }
  }
#endif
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
