#include "world/level/internal.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/world_observers.hpp"

namespace tuff {
bool ScheduledTickDrainOrder::operator()(const ScheduledTick &a,
                                         const ScheduledTick &b) const {
  if (a.trigger != b.trigger)
    return a.trigger > b.trigger;
  if (a.priority != b.priority)
    return a.priority > b.priority;
  return a.order > b.order;
}
bool ScheduledTickIntraOrder::operator()(const ScheduledTick &a,
                                         const ScheduledTick &b) const {
  if (a.priority != b.priority)
    return a.priority > b.priority;
  return a.order > b.order;
}
std::size_t BlockEventHash::operator()(const BlockEvent &event) const {
  const auto posHash =
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(event.pos.x)) *
       0x9E3779B97F4A7C15ull) ^
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(event.pos.y)) *
       0xC2B2AE3D27D4EB4Full) ^
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(event.pos.z)) *
       0x165667B19E3779F9ull);
  std::size_t hash =
      static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(event.block.block()));
  hash ^= static_cast<std::size_t>(posHash ^ (posHash >> 32));
  hash ^= static_cast<std::size_t>(event.type) * 0x9E3779B1u;
  hash ^= static_cast<std::size_t>(event.data) * 0x85EBCA6Bu;
  return hash;
}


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
  const int loX = std::min(minPos.x, maxPos.x);
  const int loY = std::min(minPos.y, maxPos.y);
  const int loZ = std::min(minPos.z, maxPos.z);
  const int hiX = std::max(minPos.x, maxPos.x);
  const int hiY = std::max(minPos.y, maxPos.y);
  const int hiZ = std::max(minPos.z, maxPos.z);
  const auto isInside = [&](Pos p) noexcept {
    return p.x >= loX && p.x <= hiX && p.y >= loY && p.y <= hiY &&
           p.z >= loZ && p.z <= hiZ;
  };

  if (tickQueue_) {
    const int minCx = chunkIndex(loX);
    const int maxCx = chunkIndex(hiX);
    const int minCz = chunkIndex(loZ);
    const int maxCz = chunkIndex(hiZ);
    for (int cx = minCx; cx <= maxCx; ++cx) {
      for (int cz = minCz; cz <= maxCz; ++cz) {
        const std::uint64_t key = chunkKey(cx, cz);
        auto *containerPtr = tickQueue_->containers.find(key);
        if (!containerPtr || !*containerPtr)
          continue;
        auto &container = **containerPtr;
        const std::size_t before = container.heap.size();
        if (before == 0)
          continue;
        std::erase_if(container.heap, [&](const QueuedTick<Block> &entry) {
          return isInside(unpackTickPos(entry.packedPos));
        });
        if (container.heap.size() != before) {
          std::make_heap(container.heap.begin(), container.heap.end(),
                         QueuedDrainOrder<Block>{});
          container.ticksPerPosition.clear();
          for (const auto &entry : container.heap) {
            container.ticksPerPosition.insert(
                TickKey<Block>{entry.packedPos, entry.target});
          }
          if (const Chunk *chunk = chunkAt(cx, cz)) {
            for (const terrain::SavedTick &pending :
                 chunk->pendingSavedBlockTicks) {
              const BlockRef block(pending.id);
              if (!block.empty()) {
                container.ticksPerPosition.insert(TickKey<Block>{
                    packTickPos({pending.x, pending.y, pending.z}),
                    block.block()});
              }
            }
          }
          if (const auto *newTop = container.peek()) {
            tickQueue_->updateContainerScheduling(key, newTop->trigger);
          } else {
            tickQueue_->nextTickForContainer.erase(key);
          }
          if (observers().tickMutationObserver)
            observers().tickMutationObserver({cx * 16, loY, cz * 16});
        }
      }
    }
    const std::size_t beforeRun = tickQueue_->toRunThisTick.size();
    std::erase_if(tickQueue_->toRunThisTick,
                  [&](const QueuedTick<Block> &entry) {
                    return isInside(unpackTickPos(entry.packedPos));
                  });
    if (tickQueue_->toRunThisTick.size() != beforeRun &&
        tickQueue_->toRunSetBuilt) {
      tickQueue_->toRunSetBuilt = false;
      tickQueue_->toRunThisTickSet.clear();
    }
  }

  if (blockEventQueue_) {
    for (auto it = blockEventQueue_->order.begin();
         it != blockEventQueue_->order.end();) {
      if (isInside(it->pos)) {
        blockEventQueue_->index.erase(*it);
        it = blockEventQueue_->order.erase(it);
      } else {
        ++it;
      }
    }
  }
  std::erase_if(blockEventsToReschedule_,
                [&](const BlockEvent &e) { return isInside(e.pos); });
}
const RecipeRegistry &World::recipes() const {
  return recipeRegistry_ ? *recipeRegistry_ : defaultRecipeRegistry();
}
void World::setRecipes(std::shared_ptr<const RecipeRegistry> registry) {
  recipeRegistry_ = std::move(registry);
}
void World::observerNotify(Pos p, const BlockState &s) {
  auto d = directionOf(s, Direction::South);
  auto q = p.relative(opposite(d));
  neighborChanged(q, s.block());
  updateNeighborsAt(q, s.block(), d);
}
// ServerLevel.tickBlock: re-read the position and only dispatch when the block
// identity still matches. A stale tick silently does nothing.
void World::tickBlockAt(Pos pos, const Block *expected) {
  if (observers().tickMutationObserver)
    observers().tickMutationObserver(pos);
  if (traceUpdates)
    log.push_back({"scheduled_tick", pos,
                   expected ? expected->name() : std::string{}});
  const auto s = getBlock(pos);
  if (s.blockOrNull() != expected)
    return;
  if (s.isAir())
    return;
  // `ServerLevel.tickBlock` 把 `this.random`（服务端世界随机源）交给方块。
  // 本引擎的 `World::random` 就是该世界唯一的 `ServerLevel.random` 等价物：
  // 既有绑定（观察者、红石火把、中继器、比较器、按钮、压力板、绊线、
  // 红石矿、漏斗/发射器/投掷器、堆肥桶、火、紫颂、铁轨、浮冰、下落方块）
  // 早已直接读取 `world.random`，因此把同一个对象显式传入不会新增或跳过任何
  // 随机数消耗——每条既有 tick 路径的 `nextInt`/`nextFloat` 调用序列逐字节不变。
  s.block().tick(*this, pos, s, random);
}
// ServerLevel.tickFluid: `fluidState.is(type)` is the exact identity test, not
// the "is a source" test, so a flowing tick must not run source logic and vice
// versa. Flow behaviour itself is task F-3; until then a due tick only records
// itself so the queue can be exercised.
void World::tickFluidAt(Pos pos, const Fluid *expected) {
  if (observers().tickMutationObserver)
    observers().tickMutationObserver(pos);
  ++fluidDispatches_;
  if (!expected)
    return;
  const auto state = getBlock(pos);
  const FluidState fluidState = fluidStateOf(state);
  // An empty fluid has an empty tick (Fluid.java:61-62). A tick registered for
  // minecraft:empty -- which the queue accepts, since it is a real identity --
  // must be consumed without touching the block, otherwise the recompute would
  // see "no neighbours" and write air over whatever is there.
  //
  // Both inert cases are still traced: an entry that reached dispatch and did
  // nothing must be distinguishable from an entry that never existed, and the
  // trace is the only place that distinction survives.
  if (expected->isEmpty() || fluidState.isEmpty()) {
    if (traceUpdates)
      log.push_back({fluidState.is(*expected) ? "fluid_tick"
                                             : "fluid_tick_skipped",
                     pos, expected->name()});
    return;
  }
  // The queue dispatched an entry; only the identity check decides whether the
  // fluid's tick logic runs, so trace both outcomes distinctly.
  if (traceUpdates)
    log.push_back({fluidState.is(*expected) ? "fluid_tick" : "fluid_tick_skipped",
                   pos, expected->name()});
  if (!fluidState.is(*expected))
    return;
  // FlowingFluid.tick: recompute a non-source level, then spread.
  insideFluidTick_ = true;
  try {
    fluidTick(*this, pos, state, fluidState);
  } catch (...) {
    insideFluidTick_ = false;
    throw;
  }
  insideFluidTick_ = false;
}
void World::runEvents() {
  // ServerLevel.runBlockEvents (`ServerLevel.java:461-462,1242-1271`):
  // drain the insertion-ordered set, defer events for chunks outside
  // `shouldTickBlocksAt` (`inBlockTickingRange`), then re-add the deferred ones.
  // When `blockEventPositionReady` is not installed, fall back to
  // `blockTickPositionReady` (or allow all loaded chunks if neither is set).
  blockEventsToReschedule_.clear();
  while (!blockEventQueue_->empty()) {
    BlockEvent e;
    blockEventQueue_->removeFirst(e);
    const bool ready =
        isLoaded(e.pos) &&
        (observers().blockEventPositionReady
             ? observers().blockEventPositionReady(e.pos)
             : (!observers().blockTickPositionReady ||
                observers().blockTickPositionReady(e.pos)));
    if (!ready) {
      blockEventsToReschedule_.push_back(std::move(e));
      continue;
    }
    if (traceUpdates)
      log.push_back({"block_event", e.pos, e.block.str()});
    const auto s = getBlock(e.pos);
    if (e.block.block() != s.blockOrNull())
      continue;
    const bool accepted =
        s.block().triggerEvent(*this, e.pos, s, e.type, e.data);
    if (accepted && observers().blockEventObserver)
      observers().blockEventObserver(e);
  }
  for (auto &e : blockEventsToReschedule_)
    blockEventQueue_->add(e);
}
} // namespace tuff
