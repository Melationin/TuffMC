#include "world/level/internal.hpp"
#include "tuff/simulation/scheduled_dispatch.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/world_observers.hpp"

namespace tuff {

void World::scheduleTick(Pos p, const BlockRef &block, int delay,
                         int priority) {
  // LevelAccessor.createTick: trigger = gameTime + delay, subTickOrder from the
  // monotonic counter. Callers pass the Block object, so no name lookup runs.
  // when the caller already passes a canonical name.
  if (!isLoaded(p))
    return;
  scheduleTick(ScheduledTick{p, block, time_ + delay, priority,
                             nextSubTickCount()});
}
bool World::scheduleTick(const ScheduledTick &tick) {
  const auto key = chunkKey(chunkIndex(tick.pos.x), chunkIndex(tick.pos.z));
  const bool changed = tickQueue_->schedule(key, tick, tick.block.block());
  if (changed && observers().tickMutationObserver)
    observers().tickMutationObserver(tick.pos);
  return changed;
}
bool World::restoreScheduledTick(const ScheduledTick &tick) {
  const auto key = chunkKey(chunkIndex(tick.pos.x), chunkIndex(tick.pos.z));
  const bool changed = tickQueue_->restore(key, tick, tick.block.block());
  if (changed && observers().tickMutationObserver)
    observers().tickMutationObserver(tick.pos);
  return changed;
}
bool World::reservePendingBlockTick(Pos p, const BlockRef &block) {
  if (block.empty())
    return false;
  const auto key = chunkKey(chunkIndex(p.x), chunkIndex(p.z));
  return tickQueue_->reserveKey(key, p, block.block());
}
bool World::hasScheduledTick(Pos p, const BlockRef &block) const {
  const auto key = chunkKey(chunkIndex(p.x), chunkIndex(p.z));
  auto *container = tickQueue_->containers.find(key);
  return container && (*container)->has(p, block.block());
}
bool World::willTickThisTick(Pos p, const BlockRef &block) const {
  return tickQueue_->willTickThisTick(p, block.block());
}
std::size_t World::scheduledTickCount() const { return tickQueue_->count(); }
std::vector<ScheduledTick> World::scheduledTicks() const {
  // Deterministic snapshot: chunk order, then each chunk's own DRAIN_ORDER.
  std::vector<std::uint64_t> keys;
  keys.reserve(tickQueue_->containers.size());
  tickQueue_->containers.forEach(
      [&](std::uint64_t key, BlockTickQueue::ChunkTicks *) { keys.push_back(key); });
  std::sort(keys.begin(), keys.end());
  std::vector<ScheduledTick> ticks;
  for (auto key : keys) {
    auto ordered = (*tickQueue_->containers.find(key))->heap;
    std::sort(ordered.begin(), ordered.end(),
              [](const QueuedTick<Block> &x, const QueuedTick<Block> &y) {
                return std::tie(x.trigger, x.priority, x.order) <
                       std::tie(y.trigger, y.priority, y.order);
              });
    for (const auto &entry : ordered)
      ticks.push_back(entry.toBlockScheduledTick());
  }
  return ticks;
}
ChunkTickSnapshot World::snapshotChunkTicks(int chunkX,
                                                 int chunkZ) const {
  ChunkTickSnapshot result;
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  if (const auto *container = tickQueue_->containers.find(key)) {
    result.blockTicks.reserve((*container)->heap.size());
    for (const auto &entry : (*container)->heap)
      result.blockTicks.push_back(entry.toBlockScheduledTick());
    std::sort(result.blockTicks.begin(), result.blockTicks.end(),
              [](const ScheduledTick &a, const ScheduledTick &b) {
                return std::tie(a.trigger, a.priority, a.order) <
                       std::tie(b.trigger, b.priority, b.order);
              });
  }
  if (const auto *container = fluidTickQueue_->containers.find(key)) {
    result.fluidTicks.reserve((*container)->heap.size());
    for (const auto &entry : (*container)->heap)
      result.fluidTicks.emplace_back(entry.toFluidScheduledTick(),
                                     FluidRef(*entry.target));
    std::sort(result.fluidTicks.begin(), result.fluidTicks.end(),
              [](const auto &a, const auto &b) {
                return std::tie(a.first.trigger, a.first.priority,
                                a.first.order) <
                       std::tie(b.first.trigger, b.first.priority,
                                b.first.order);
              });
  }
  return result;
}

std::size_t World::chunkTickCount(int chunkX, int chunkZ) const {
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  std::size_t result = 0;
  if (const auto *container = tickQueue_->containers.find(key))
    result += (*container)->count();
  if (const auto *container = fluidTickQueue_->containers.find(key))
    result += (*container)->count();
  return result;
}

ChunkTickSnapshot World::takeChunkTicks(int chunkX, int chunkZ) {
  ChunkTickSnapshot result = snapshotChunkTicks(chunkX, chunkZ);
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  if (auto *container = tickQueue_->containers.find(key)) {
    (*container)->releaseStorage();
    tickQueue_->nextTickForContainer.erase(key);
  }
  if (auto *container = fluidTickQueue_->containers.find(key)) {
    (*container)->releaseStorage();
    fluidTickQueue_->nextTickForContainer.erase(key);
  }
  if (observers().tickMutationObserver)
    observers().tickMutationObserver({chunkX * 16, minY_, chunkZ * 16});
  return result;
}

// ---------------------------------------------------------------------------
// ServerLevel.fluidTicks: same LevelTicks structure, keyed on the Fluid
// identity instead of the Block identity.
// ---------------------------------------------------------------------------
bool World::scheduleFluidTick(Pos p, const FluidRef &fluid, int delay,
                              int priority) {
  // LevelAccessor.createTick: trigger = gameTime + delay and the same monotonic
  // subTickOrder counter the block queue uses (Level.nextSubTickCount).
  if (!isLoaded(p) || fluid.empty())
    return false;
  return scheduleFluidTick(ScheduledTick{p, BlockRef{}, time_ + delay, priority,
                                         nextSubTickCount()},
                           fluid);
}
bool World::scheduleFluidTick(const ScheduledTick &tick, const FluidRef &fluid) {
  // A default-constructed FluidRef has no identity; queueing it would leave a
  // null target for the snapshot and the dispatch to dereference. Note that
  // Fluids::empty() is a real identity, so only the null handle is rejected.
  if (fluid.empty())
    return false;
  const auto key = chunkKey(chunkIndex(tick.pos.x), chunkIndex(tick.pos.z));
  const bool changed = fluidTickQueue_->schedule(key, tick, fluid.fluid());
  if (changed && observers().tickMutationObserver)
    observers().tickMutationObserver(tick.pos);
  return changed;
}
bool World::restoreFluidTick(const ScheduledTick &tick, const FluidRef &fluid) {
  if (fluid.empty())
    return false;
  const auto key = chunkKey(chunkIndex(tick.pos.x), chunkIndex(tick.pos.z));
  const bool changed = fluidTickQueue_->restore(key, tick, fluid.fluid());
  if (changed && observers().tickMutationObserver)
    observers().tickMutationObserver(tick.pos);
  return changed;
}
bool World::reservePendingFluidTick(Pos p, const FluidRef &fluid) {
  if (fluid.empty())
    return false;
  const auto key = chunkKey(chunkIndex(p.x), chunkIndex(p.z));
  return fluidTickQueue_->reserveKey(key, p, fluid.fluid());
}
bool World::hasFluidTick(Pos p, const FluidRef &fluid) const {
  const auto key = chunkKey(chunkIndex(p.x), chunkIndex(p.z));
  auto *container = fluidTickQueue_->containers.find(key);
  return container && (*container)->has(p, fluid.fluid());
}
std::size_t World::fluidTickCount() const { return fluidTickQueue_->count(); }
std::vector<std::pair<ScheduledTick, FluidRef>> World::fluidTicks() const {
  std::vector<std::uint64_t> keys;
  keys.reserve(fluidTickQueue_->containers.size());
  fluidTickQueue_->containers.forEach(
      [&](std::uint64_t key, FluidTickQueue::ChunkTicks *) { keys.push_back(key); });
  std::sort(keys.begin(), keys.end());
  std::vector<std::pair<ScheduledTick, FluidRef>> ticks;
  for (auto key : keys) {
    auto ordered = (*fluidTickQueue_->containers.find(key))->heap;
    std::sort(ordered.begin(), ordered.end(),
              [](const QueuedTick<Fluid> &x, const QueuedTick<Fluid> &y) {
                return std::tie(x.trigger, x.priority, x.order) <
                       std::tie(y.trigger, y.priority, y.order);
              });
    for (const auto &entry : ordered)
      ticks.emplace_back(entry.toFluidScheduledTick(), FluidRef(*entry.target));
  }
  return ticks;
}
std::int64_t World::nextSubTickCount() {
  // Level.nextSubTickCount: subTickCount++ with Java long wraparound.
  const auto value = subTickCount_;
  subTickCount_ = nextSubTick(subTickCount_);
  return value;
}
void World::blockEvent(Pos p, const BlockRef &block, int type, int data) {
  // BlockEventData carries the Block identity; the interned name is our Block.
  blockEventQueue_->add({p, block, type, data});
}
std::size_t World::blockEventCount() const { return blockEventQueue_->size(); }
std::vector<BlockEvent> World::pendingBlockEvents() const {
  return blockEventQueue_->snapshot();
}
void World::clearBlockTicksAndEventsInBox(Pos minPos, Pos maxPos) {
  const int loY = std::min(minPos.y, maxPos.y);
  if (tickQueue_) {
    tickQueue_->clearInBox(
        minPos, maxPos,
        [this](int cx, int cz, auto &&reserve) {
          if (const Chunk *chunk = chunkAt(cx, cz)) {
            for (const terrain::SavedTick &pending :
                 chunk->pendingSavedBlockTicks) {
              const BlockRef block(pending.id);
              if (!block.empty())
                reserve(Pos{pending.x, pending.y, pending.z}, block.block());
            }
          }
        },
        [this, loY](int cx, int cz) {
          if (observers().tickMutationObserver)
            observers().tickMutationObserver({cx * 16, loY, cz * 16});
        });
  }

  if (blockEventQueue_)
    blockEventQueue_->eraseInBox(minPos, maxPos);
}
const RecipeRegistry &World::recipes() const {
  return recipeRegistry_ ? *recipeRegistry_ : defaultRecipeRegistry();
}
void World::setRecipes(std::shared_ptr<const RecipeRegistry> registry) {
  recipeRegistry_ = std::move(registry);
}
void World::observerNotify(Pos p, const BlockState &s) {
  tuff::redstone_core::observerNotify(*this, p, s);
}
// ServerLevel.tickBlock: re-read the position and only dispatch when the block
// identity still matches. A stale tick silently does nothing.
void World::tickBlockAt(Pos pos, const Block *expected) {
  if (observers().tickMutationObserver)
    observers().tickMutationObserver(pos);
  if (traceUpdates)
    log.push_back({"scheduled_tick", pos,
                   expected ? expected->name() : std::string{}});
  sim::dispatchBlockTick(*this, pos, expected, [&](const BlockState &state) {
    state.block().tick(*this, pos, state, random);
  });
}

void World::tickFluidAt(Pos pos, const Fluid *expected) {
  if (observers().tickMutationObserver)
    observers().tickMutationObserver(pos);
  ++fluidDispatches_;
  sim::dispatchFluidTick(
      *this, pos, expected,
      [&](bool match) {
        if (traceUpdates)
          log.push_back({match ? "fluid_tick" : "fluid_tick_skipped", pos,
                         expected->name()});
      },
      [&](const BlockState &state, const FluidState &fluid) {
        struct Restore {
          bool &flag;
          bool previous;
          ~Restore() { flag = previous; }
        } restore{insideFluidTick_, insideFluidTick_};
        insideFluidTick_ = true;
        fluidTick(*this, pos, state, fluid);
      });
}
void World::runEvents() {
  // ServerLevel.runBlockEvents (`ServerLevel.java:461-462,1242-1271`):
  // drain the insertion-ordered set, defer events for chunks outside
  // `shouldTickBlocksAt` (`inBlockTickingRange`), then re-add the deferred ones.
  // When `blockEventPositionReady` is not installed, fall back to
  // `blockTickPositionReady` (or allow all loaded chunks if neither is set).
  blockEventQueue_->runEvents(
      [this](Pos pos) {
        return isLoaded(pos) &&
               (observers().blockEventPositionReady
                    ? observers().blockEventPositionReady(pos)
                    : (!observers().blockTickPositionReady ||
                       observers().blockTickPositionReady(pos)));
      },
      [this](const BlockEvent &e) {
        if (traceUpdates)
          log.push_back({"block_event", e.pos, e.block.str()});
        return sim::dispatchBlockEvent(*this, e, [&](const BlockState &state) {
          return state.block().triggerEvent(*this, e.pos, state, e.type, e.data);
        });
      },
      [this](const BlockEvent &e) {
        if (observers().blockEventObserver)
          observers().blockEventObserver(e);
      });
}
} // namespace tuff
