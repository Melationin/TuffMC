#pragma once
// 独立固定三维网格世界（`FixedGridWorld<SizeX, SizeZ>`，零 World/Entity/ChunkMap/
// LightService/WorldGen/Storage/Protocol/tuff_core 依赖）：
// 组合 `BlockBehaviourTable`、`TickQueueOf<Block>`、`BlockEventQueue`、
// `CollectingNeighborUpdater` 与 `executeSetBlock` / `executeUpdateOrDestroy`，
// 以扁平连续数组提供与完整 `World` 一致的 26.1 红石更新顺序与信号语义。
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/block_event.hpp"
#include "tuff/simulation/block_event_queue.hpp"
#include "tuff/simulation/block_mutation.hpp"
#include "tuff/simulation/grid_entities.hpp"
#include "tuff/simulation/neighbor_updater.hpp"
#include "tuff/simulation/piston_core.hpp"
#include "tuff/simulation/scheduled_tick.hpp"
#include "tuff/simulation/tick_queue.hpp"
#include "tuff/world/block/block.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace tuff {

[[nodiscard]] int fixedGridWorldApiVersion() noexcept;

struct GridTraceEntry {
  std::string kind;
  Pos pos{};
  std::string detail;
  bool operator==(const GridTraceEntry &) const = default;
};

template <std::size_t SizeX, std::size_t SizeZ> class FixedGridWorld {
  static_assert(SizeX > 0 && SizeZ > 0,
                "FixedGridWorld SizeX and SizeZ must be positive");

public:
  // 对齐 MC 26/12 位打包坐标域（`packTickPos`/`unpackTickPos` 无损往返，且任意界内坐标
  // 邻接偏移 `p.relative(d)` 距 `INT_MIN`/`INT_MAX` 有极大余量，永不发生有符号溢出）。
  static constexpr std::int64_t kMinPackableXZ = -(std::int64_t{1} << 25);
  static constexpr std::int64_t kMaxPackableXZ = (std::int64_t{1} << 25) - 1;
  static constexpr std::int64_t kMinPackableY = -(std::int64_t{1} << 11);
  static constexpr std::int64_t kMaxPackableY = (std::int64_t{1} << 11) - 1;

  explicit FixedGridWorld(int minY = -64, int maxY = 320, int originX = 0,
                          int originZ = 0, int maxNeighborUpdates = 1000000)
      : minY_(minY), maxY_(maxY), originX_(originX), originZ_(originZ),
        neighborUpdater_(maxNeighborUpdates) {
    const std::int64_t spanY =
        static_cast<std::int64_t>(maxY_) - static_cast<std::int64_t>(minY_);
    if (spanY <= 0) {
      throw std::invalid_argument(
          "FixedGridWorld: maxY must be greater than minY");
    }
    const std::int64_t minX = static_cast<std::int64_t>(originX_);
    const std::int64_t maxX =
        minX + static_cast<std::int64_t>(SizeX) - 1;
    const std::int64_t minZ = static_cast<std::int64_t>(originZ_);
    const std::int64_t maxZ =
        minZ + static_cast<std::int64_t>(SizeZ) - 1;
    const std::int64_t minY64 = static_cast<std::int64_t>(minY_);
    const std::int64_t maxYInclusive = static_cast<std::int64_t>(maxY_) - 1;
    if (SizeX > static_cast<std::size_t>(kMaxPackableXZ - kMinPackableXZ + 1) ||
        SizeZ > static_cast<std::size_t>(kMaxPackableXZ - kMinPackableXZ + 1) ||
        minX < kMinPackableXZ || maxX > kMaxPackableXZ ||
        minZ < kMinPackableXZ || maxZ > kMaxPackableXZ ||
        minY64 < kMinPackableY || maxYInclusive > kMaxPackableY) {
      throw std::invalid_argument(
          "FixedGridWorld: coordinate domain exceeds packable 26/12-bit range");
    }
    const std::uint64_t heightU64 = static_cast<std::uint64_t>(spanY);
    constexpr std::size_t kMaxSize = std::numeric_limits<std::size_t>::max();
    if (heightU64 > kMaxSize) {
      throw std::invalid_argument(
          "FixedGridWorld: world height exceeds size_t");
    }
    height_ = static_cast<std::size_t>(heightU64);
    if (SizeX > kMaxSize / SizeZ) {
      throw std::invalid_argument(
          "FixedGridWorld: SizeX * SizeZ overflows size_t");
    }
    const std::size_t xzArea = SizeX * SizeZ;
    const std::size_t allocatedHeight =
        ((SizeX % 16 == 0) && (SizeZ % 16 == 0))
            ? (((height_ + 15u) / 16u) * 16u)
            : height_;
    sectionsY_ = (height_ + 15u) / 16u;
    if (allocatedHeight > kMaxSize / xzArea) {
      throw std::invalid_argument(
          "FixedGridWorld: grid volume overflows size_t");
    }
    const std::size_t totalCells = xzArea * allocatedHeight;
    if (totalCells > cells_.max_size()) {
      throw std::invalid_argument(
          "FixedGridWorld: grid volume exceeds vector::max_size()");
    }
    cells_.assign(totalCells, airState().id());
  }

  FixedGridWorld(const FixedGridWorld &) = delete;
  FixedGridWorld &operator=(const FixedGridWorld &) = delete;
  FixedGridWorld(FixedGridWorld &&) = delete;
  FixedGridWorld &operator=(FixedGridWorld &&) = delete;

  [[nodiscard]] static constexpr std::size_t sizeX() noexcept { return SizeX; }
  [[nodiscard]] static constexpr std::size_t sizeZ() noexcept { return SizeZ; }
  [[nodiscard]] int minY() const noexcept { return minY_; }
  [[nodiscard]] int maxY() const noexcept { return maxY_; }
  [[nodiscard]] int originX() const noexcept { return originX_; }
  [[nodiscard]] int originZ() const noexcept { return originZ_; }
  [[nodiscard]] std::size_t height() const noexcept { return height_; }

  [[nodiscard]] bool inBounds(Pos p) const noexcept {
    if (p.y < minY_ || p.y >= maxY_) {
      return false;
    }
    const std::int64_t dx =
        static_cast<std::int64_t>(p.x) - static_cast<std::int64_t>(originX_);
    const std::int64_t dz =
        static_cast<std::int64_t>(p.z) - static_cast<std::int64_t>(originZ_);
    if (dx < 0 || dz < 0) {
      return false;
    }
    return static_cast<std::uint64_t>(dx) < SizeX &&
           static_cast<std::uint64_t>(dz) < SizeZ;
  }

  [[nodiscard]] bool isLoaded(Pos p) const noexcept { return inBounds(p); }

  [[nodiscard]] BlockState getBlock(Pos p) const noexcept {
    if (!inBounds(p)) {
      return airState();
    }
    return BlockState::fromId(cells_[cellIndex(p)]);
  }

  bool rawSetBlock(Pos p, BlockState state) {
    if (!inBounds(p)) {
      return false;
    }
    cells_[cellIndex(p)] = state.id();
    return true;
  }

  bool setBlock(Pos p, BlockState state, int flags = BlockUpdateFlags::kAll,
                int limit = 512) {
    MutationHooks hooks{*this};
    static_assert(BlockMutationHooks<MutationHooks>);
    return executeSetBlock(hooks, p, state, flags, limit);
  }

  [[nodiscard]] bool isHandlingTick() const noexcept { return handlingTick_; }

  [[nodiscard]] bool hasTag(const BlockState &s, BlockTag tag) const noexcept {
    switch (tag) {
    case BlockTag::Rails:
      return isRailBlock(s);
    case BlockTag::Fire:
      return s.is(Blocks::FIRE) || s.is(Blocks::SOUL_FIRE);
    case BlockTag::WallPostOverride:
      return s.block().isSign() || s.block().isBanner() ||
             s.block().isPressurePlate() || s.is(Blocks::TORCH) ||
             s.is(Blocks::WALL_TORCH) || s.is(Blocks::REDSTONE_TORCH) ||
             s.is(Blocks::REDSTONE_WALL_TORCH) || s.is(Blocks::SOUL_TORCH) ||
             s.is(Blocks::SOUL_WALL_TORCH) || s.is(Blocks::TRIPWIRE);
    default:
      return false;
    }
  }

  [[nodiscard]] bool isSignalSource(const BlockState &s) const {
    return behaviours_.isSignalSource(*this, s, unavailablePolicy_);
  }

  void affectNeighborsAfterRemoval(Pos p, const BlockState &old,
                                   bool movedByPiston) {
    behaviours_.affectNeighborsAfterRemoval(*this, p, old, movedByPiston,
                                            unavailablePolicy_);
  }

  BlockState updateFromNeighbourShapes(Pos p, const BlockState &input) {
    BlockState state = input;
    for (const Direction d : kShapeUpdateOrder) {
      const Pos neighborPos = p.relative(d);
      state = updateShapeState(p, state, d, neighborPos, getBlock(neighborPos));
    }
    return state;
  }

  // ---- Moving Piston Block Entities ----
  [[nodiscard]] std::shared_ptr<GridPistonEntity>
  pistonEntityAt(Pos p) const {
    if (auto it = pistonEntities_.find(p); it != pistonEntities_.end()) {
      return it->second;
    }
    return nullptr;
  }

  void emplacePistonEntity(Pos p, BlockState s, Direction d, bool extending,
                           bool source) {
    auto entity = std::make_shared<GridPistonEntity>(
        GridPistonEntity{p, std::move(s), d, extending, source});
    if (auto it = pistonEntities_.find(p); it != pistonEntities_.end()) {
      if (it->second) {
        it->second->removed = true;
      }
      it->second = entity;
    } else {
      pistonEntities_.emplace(p, entity);
    }
    auto &tickers = blockEntityTickers_;
    if (auto sit = tickers.pistonTickerSlots.find(p);
        sit != tickers.pistonTickerSlots.end()) {
      sit->second->entity = std::move(entity);
      sit->second->removed = false;
      return;
    }
    auto slot = std::make_unique<GridPistonTickerSlot>();
    slot->pos = p;
    slot->entity = std::move(entity);
    GridPistonTickerSlot *raw = slot.get();
    tickers.pistonTickerSlots[p] = raw;
    (tickers.tickingPistonBlockEntities ? tickers.pendingPistonTickers
                                        : tickers.pistonTickers)
        .push_back(std::move(slot));
  }

  void removePistonEntity(Pos p) {
    if (auto it = pistonEntities_.find(p); it != pistonEntities_.end()) {
      if (it->second) {
        it->second->removed = true;
      }
      pistonEntities_.erase(it);
    }
    auto &tickers = blockEntityTickers_;
    if (auto sit = tickers.pistonTickerSlots.find(p);
        sit != tickers.pistonTickerSlots.end()) {
      sit->second->removed = true;
      tickers.pistonTickerSlots.erase(sit);
    }
  }

  void mergePendingPistonTickers() {
    auto &tickers = blockEntityTickers_;
    if (tickers.pendingPistonTickers.empty()) {
      return;
    }
    tickers.pistonTickers.reserve(tickers.pistonTickers.size() +
                                  tickers.pendingPistonTickers.size());
    for (auto &slot : tickers.pendingPistonTickers) {
      tickers.pistonTickers.push_back(std::move(slot));
    }
    tickers.pendingPistonTickers.clear();
  }

  void sweepPistonTickers() {
    auto &tickers = blockEntityTickers_;
    std::erase_if(tickers.pistonTickers,
                  [](const std::unique_ptr<GridPistonTickerSlot> &slot) {
                    return !slot || slot->removed;
                  });
  }

  [[nodiscard]] GridBlockEntityTickerManager &blockEntityTickers() noexcept {
    return blockEntityTickers_;
  }

  [[nodiscard]] std::size_t pistonEntityCount() const noexcept {
    return pistonEntities_.size();
  }

  [[nodiscard]] const PosMap<std::shared_ptr<GridPistonEntity>> &
  pistonEntities() const noexcept {
    return pistonEntities_;
  }

  // ---- Lightweight Grid Entities (E1 EntityTickList + E3 EntitySpatialIndex) ----
  GridEntity *addGridEntity(GridEntity entity) {
    auto ptr = std::make_unique<GridEntity>(std::move(entity));
    ptr->id = nextEntityId_++;
    GridEntity *raw = ptr.get();
    entities_.push_back(std::move(ptr));
    activeEntities_.add(raw->id, raw);
    const std::uint64_t secKey = entitySectionKey(raw->position);
    entitySpatial_.setChunkVisibility(sectionKeyX(secKey), sectionKeyZ(secKey),
                                      EntitySectionVisibility::Ticking);
    entitySpatial_.addEntity(*raw, secKey);
    return raw;
  }

  void synchronizeEntityAfterMove(GridEntity &entity, const Vec3 &) {
    if (entity.removed) {
      detachEntitySpatial(entity);
      return;
    }
    const std::uint64_t newKey = entitySectionKey(entity.position);
    if (entity.spatialBucket != nullptr && entity.spatialSectionKey == newKey) {
      const std::size_t idx = entity.spatialSlotIndex;
      if (idx < entity.spatialBucket->boxes.size() &&
          entity.spatialBucket->entities[idx] == &entity) {
        entity.spatialBucket->boxes[idx] = entity.boundingBox();
        entity.spatialBucket->posXZ[idx] = {entity.position.x,
                                            entity.position.z};
      }
      return;
    }
    detachEntitySpatial(entity);
    entitySpatial_.setChunkVisibility(sectionKeyX(newKey), sectionKeyZ(newKey),
                                      EntitySectionVisibility::Ticking);
    entitySpatial_.addEntity(entity, newKey);
  }

  [[nodiscard]] std::vector<GridEntity *> entitiesIn(const Aabb &box) {
    std::vector<GridEntity *> out;
    if (activeEntities_.empty()) {
      return out;
    }
    entitySpatial_.forEachAccessibleNonEmptySection(
        box, [&](const GridEntityBucket &bucket) {
          for (std::size_t i = 0; i < bucket.entities.size(); ++i) {
            GridEntity *e = bucket.entities[i];
            if (e && !e->removed && bucket.boxes[i].intersects(box)) {
              out.push_back(e);
            }
          }
        });
    return out;
  }

  bool primeTntBlock(Pos pos) {
    if (!rules.tntExplodes) {
      return false;
    }
    const Vec3 spawnPos{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5};
    const double rot = random.nextDouble() * std::numbers::pi * 2.0;
    const Vec3 motion{-std::sin(rot) * 0.02, 0.2, -std::cos(rot) * 0.02};
    addGridEntity(GridEntity::makePrimedTnt(spawnPos, motion, 80));
    setBlock(pos, airState(), 3);
    return true;
  }

  void spawnFallingBlock(Pos pos, const BlockState &s) {
    BlockState fallen = s;
    if (waterloggedOf(fallen)) {
      fallen = fallen.with(PropertyKind::Waterlogged, std::uint8_t{0});
    }
    setBlock(pos, airState(), 3);
    addGridEntity(GridEntity::makeFallingBlock(
        {pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5},
        std::move(fallen)));
  }

  void explodeGrid(GridEntity *source, Vec3 center, float radius) {
    explodeGridT(*this, source, center, radius);
  }

  [[nodiscard]] std::size_t gridEntityCount() const noexcept {
    return activeEntities_.size();
  }

  [[nodiscard]] const std::vector<std::unique_ptr<GridEntity>> &
  gridEntities() const noexcept {
    return entities_;
  }

  bool removeBlock(Pos p, bool movedByPiston = false) {
    return setBlock(p, airState(),
                    BlockUpdateFlags::kAll |
                        (movedByPiston ? BlockUpdateFlags::kMovedByPiston : 0));
  }

  void updateOrDestroy(Pos p, const BlockState &oldState,
                       const BlockState &newState, int flags, int limit) {
    UpdateOrDestroyHooksAdapter hooks{*this};
    static_assert(UpdateOrDestroyHooks<UpdateOrDestroyHooksAdapter>);
    executeUpdateOrDestroy(hooks, p, oldState, newState, flags, limit);
  }

  void neighborChanged(Pos p, const BlockRef &source) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.simpleNeighborUpdate(hooks, p, source);
  }

  void neighborChanged(const BlockState &state, Pos p, const BlockRef &source,
                       bool movedByPiston = false) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.fullNeighborUpdate(hooks, state, p, source,
                                        movedByPiston);
  }

  void updateNeighborsAt(Pos p, const BlockRef &source,
                         std::optional<Direction> skip = std::nullopt) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.multiNeighborUpdate(hooks, p, source, skip);
  }

  void updateNeighborsAtExceptFromFacing(Pos p, const BlockRef &source,
                                         Direction skip) {
    updateNeighborsAt(p, source, skip);
  }

  void shapeUpdate(Pos p, Direction d, Pos neighborPos,
                   const BlockState &neighbor, int flags, int limit) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.shapeUpdate(hooks, p, d, neighborPos, neighbor, flags,
                                 limit);
  }

  void updateNeighbourShapes(Pos p, const BlockState &state, int flags,
                             int limit) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.updateNeighboursShape(hooks, p, state, flags, limit);
  }

  void updateIndirectNeighbourShapes(Pos p, const BlockState &state, int flags,
                                     int limit) {
    behaviours_.updateIndirectNeighbourShapes(*this, p, state, flags, limit,
                                              unavailablePolicy_);
  }

  void scheduleTick(Pos p, const BlockRef &block, int delay,
                    int priority = 0) {
    if (!inBounds(p) || block.empty()) {
      return;
    }
    const std::int64_t delay64 = static_cast<std::int64_t>(delay);
    std::int64_t triggerTime = time_;
    if (delay64 > 0) {
      if (time_ > std::numeric_limits<std::int64_t>::max() - delay64) {
        triggerTime = std::numeric_limits<std::int64_t>::max();
      } else {
        triggerTime = time_ + delay64;
      }
    } else if (delay64 < 0) {
      if (time_ < std::numeric_limits<std::int64_t>::min() - delay64) {
        triggerTime = std::numeric_limits<std::int64_t>::min();
      } else {
        triggerTime = time_ + delay64;
      }
    }
    const std::uint64_t key = chunkKeyForPos(p);
    if (!blockTicks_.hasContainer(key)) {
      blockTicks_.addContainer(key);
    }
    blockTicks_.schedule(
        key,
        ScheduledTick{p, block, triggerTime, priority, nextSubTickCount()},
        block.block());
  }

  [[nodiscard]] bool hasScheduledTick(Pos p, const BlockRef &block) const {
    if (!inBounds(p)) {
      return false;
    }
    return blockTicks_.has(chunkKeyForPos(p), p, block.block());
  }

  [[nodiscard]] bool willTickThisTick(Pos p, const BlockRef &block) const {
    return blockTicks_.willTickThisTick(p, block.block());
  }

  [[nodiscard]] std::size_t scheduledTickCount() const {
    return blockTicks_.count();
  }

  [[nodiscard]] std::vector<ScheduledTick> scheduledTicks() const {
    std::vector<ScheduledTick> out;
    out.reserve(blockTicks_.count());
    blockTicks_.containers.forEach(
        [&](std::uint64_t, const ChunkTicksOf<Block> *chunk) {
          if (!chunk) {
            return;
          }
          for (const auto &e : chunk->heap) {
            out.push_back(ScheduledTick{
                unpackTickPos(e.packedPos),
                e.target ? BlockRef{*e.target} : BlockRef{},
                e.trigger,
                e.priority,
                e.order,
            });
          }
        });
    return out;
  }

  void blockEvent(Pos p, const BlockRef &block, int type, int data) {
    if (!inBounds(p) || block.empty()) {
      return;
    }
    blockEvents_.add(BlockEvent{p, block, type, data});
  }

  [[nodiscard]] std::size_t blockEventCount() const noexcept {
    return blockEvents_.size();
  }

  [[nodiscard]] std::vector<BlockEvent> pendingBlockEvents() const {
    return blockEvents_.snapshot();
  }

  void runEvents() {
    blockEvents_.runEvents(
        [this](Pos pos) { return inBounds(pos); },
        [this](const BlockEvent &e) {
          if (traceUpdates) {
            log.push_back({"block_event", e.pos, e.block.str()});
          }
          const BlockState s = getBlock(e.pos);
          if (e.block.block() != s.blockOrNull()) {
            return false;
          }
          return behaviours_.triggerEvent(*this, e.pos, s, e.type, e.data,
                                          unavailablePolicy_);
        },
        [this](const BlockEvent &e) {
          if (blockEventAcceptedObserver) {
            blockEventAcceptedObserver(e);
          }
        });
  }

  void tick() {
    if (ticking_) {
      throw std::logic_error("nested FixedGridWorld::tick");
    }
    if (time_ == std::numeric_limits<std::int64_t>::max()) {
      throw std::overflow_error("FixedGridWorld::tick gameTime overflow");
    }
    ticking_ = true;
    handlingTick_ = true;
    struct TickGuard {
      bool &tickFlag;
      bool &handlingFlag;
      ~TickGuard() noexcept {
        tickFlag = false;
        handlingFlag = false;
      }
    } guard{ticking_, handlingTick_};
    ++time_;
    auto readyPred = [this](Pos headPos) -> TickReadyStatus {
      return inBounds(headPos) ? TickReadyStatus::Ready
                               : TickReadyStatus::NotLoaded;
    };
    blockTicks_.tick(
        time_, 65536, readyPred,
        [this](Pos pos, const Block *expected) { tickBlockAt(pos, expected); });
    runEvents();
    handlingTick_ = false;
    tickGridEntities();
    if (!blockEntityTickers_.pistonTickers.empty() ||
        !blockEntityTickers_.pendingPistonTickers.empty()) {
      piston_core::pistonTickBlockEntitiesT(*this);
    }
  }

  [[nodiscard]] std::int64_t gameTime() const noexcept { return time_; }
  void setGameTime(std::int64_t value) noexcept { time_ = value; }

  [[nodiscard]] int getDirectSignal(Pos p, Direction d) const {
    const BlockState s = getBlock(p);
    return behaviours_.getDirectSignal(*this, p, s, d, unavailablePolicy_);
  }

  [[nodiscard]] int getDirectSignalTo(Pos p) const {
    static constexpr std::array<Direction, 6> kDirectOrder{
        Direction::Down,  Direction::Up,   Direction::North,
        Direction::South, Direction::West, Direction::East};
    int signal = 0;
    for (const Direction d : kDirectOrder) {
      if (const auto adj = relativeNoOverflow(p, d)) {
        signal = std::max(signal, getDirectSignal(*adj, d));
        if (signal >= 15) {
          return signal;
        }
      }
    }
    return signal;
  }

  [[nodiscard]] int getSignal(Pos p, Direction d) const {
    const BlockState s = getBlock(p);
    const int signal = behaviours_.getSignal(*this, p, s, d, unavailablePolicy_);
    return isRedstoneConductor(s) ? std::max(signal, getDirectSignalTo(p))
                                  : signal;
  }

  [[nodiscard]] int getBestNeighborSignal(Pos p) const {
    int best = 0;
    for (const Direction d : kNeighborUpdateOrder) {
      const auto adj = relativeNoOverflow(p, d);
      if (!adj) {
        continue;
      }
      const int signal = getSignal(*adj, d);
      if (signal >= 15) {
        return 15;
      }
      if (signal > best) {
        best = signal;
      }
    }
    return best;
  }

  [[nodiscard]] bool hasSignal(Pos p, Direction d) const {
    return getSignal(p, d) > 0;
  }

  [[nodiscard]] bool hasNeighborSignal(Pos p) const {
    for (const Direction d : kNeighborUpdateOrder) {
      const auto adj = relativeNoOverflow(p, d);
      if (adj && getSignal(*adj, d) > 0) {
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] BlockBehaviourTable<FixedGridWorld> &behaviours() noexcept {
    return behaviours_;
  }
  [[nodiscard]] const BlockBehaviourTable<FixedGridWorld> &
  behaviours() const noexcept {
    return behaviours_;
  }
  void finalizeBehaviours() noexcept { behaviours_.finalize(); }

  [[nodiscard]] UnavailableBehaviourPolicy
  unavailablePolicy() const noexcept {
    return unavailablePolicy_;
  }
  void setUnavailablePolicy(UnavailableBehaviourPolicy policy) noexcept {
    unavailablePolicy_ = policy;
  }

  [[nodiscard]] int maxNeighborUpdates() const noexcept {
    return neighborUpdater_.maxUpdates();
  }
  void setMaxNeighborUpdates(int maxUpdates) {
    neighborUpdater_.setMaxUpdates(maxUpdates);
  }

  struct Rules {
    bool tntExplodes = true;
    bool blockDrops = true;
  } rules;
  GridRandom random;
  std::optional<Direction> pistonNoClip;
  std::function<void(const BlockEvent &)> blockEventAcceptedObserver;
  bool traceUpdates = false;
  std::vector<GridTraceEntry> log;

private:
  struct MutationHooks {
    FixedGridWorld &world;

    std::optional<BlockState> writeBlockState(Pos pos,
                                              const BlockState &state) const {
      if (!world.inBounds(pos)) {
        return std::nullopt;
      }
      const std::size_t idx = world.cellIndex(pos);
      const BlockState old = BlockState::fromId(world.cells_[idx]);
      if (world.unavailablePolicy_ == UnavailableBehaviourPolicy::Throw) {
        world.behaviours_.requireSupported(state.block());
        if (old != state && !old.isAir()) {
          world.behaviours_.requireSupported(old.block());
        }
      }
      if (old == state) {
        return std::nullopt;
      }
      world.cells_[idx] = state.id();
      return old;
    }

    BlockState getBlock(Pos pos) const { return world.getBlock(pos); }

    void onBlockReplaced(Pos pos, const BlockState &old,
                         const BlockState &state, int flags) const {
      if (!old.sameBlock(state) && old.is(Blocks::MOVING_PISTON)) {
        auto be = world.pistonEntityAt(pos);
        if (be) {
          world.removePistonEntity(pos);
          const bool runSideEffects =
              !(flags & BlockUpdateFlags::kSkipBlockEntitySideEffects);
          if (runSideEffects && be->progressO < 1.0f) {
            be->progress = be->progressO = 1.0f;
            if (world.getBlock(pos).is(Blocks::MOVING_PISTON)) {
              const BlockState s =
                  be->source
                      ? airState()
                      : world.updateFromNeighbourShapes(pos, be->movedState);
              world.setBlock(pos, s, 3);
              world.neighborChanged(pos, s.block());
            }
          }
          be->removed = true;
        }
      }
    }

    void affectNeighborsAfterRemoval(Pos pos, const BlockState &old,
                                     bool movedByPiston) const {
      world.behaviours_.affectNeighborsAfterRemoval(
          world, pos, old, movedByPiston, world.unavailablePolicy_);
    }

    void onBlockWriteCommitted(Pos, const BlockState &, const BlockState &,
                               int) const {}

    void onPlace(Pos pos, const BlockState &state, const BlockState &old,
                 bool movedByPiston) const {
      world.behaviours_.onPlace(world, pos, state, old, movedByPiston,
                                world.unavailablePolicy_);
    }

    void onPostPlace(Pos, const BlockState &, const BlockState &, int) const {}

    void notifyBlockChanged(Pos, const BlockState &, int) const {}

    void updateNeighborsAt(Pos pos, const Block &block) const {
      world.updateNeighborsAt(pos, BlockRef(block));
    }

    void updateNeighbourForOutputSignal(Pos, const Block &) const {}

    void updateIndirectNeighbourShapes(Pos pos, const BlockState &state,
                                       int flags, int limit) const {
      world.updateIndirectNeighbourShapes(pos, state, flags, limit);
    }

    void updateNeighbourShapes(Pos pos, const BlockState &state, int flags,
                               int limit) const {
      world.updateNeighbourShapes(pos, state, flags, limit);
    }
  };

  struct UpdateOrDestroyHooksAdapter {
    FixedGridWorld &world;

    BlockState getBlock(Pos pos) const { return world.getBlock(pos); }

    void destroyBlockFromShape(Pos pos, const BlockState &, int,
                               int limit) const {
      world.setBlock(pos, airState(), BlockUpdateFlags::kAll, limit);
    }

    void setBlock(Pos pos, const BlockState &state, int flags,
                  int limit) const {
      world.setBlock(pos, state, flags, limit);
    }
  };

  struct NeighborHooks {
    FixedGridWorld &world;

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
      const BlockState state = world.getBlock(pos);
      if (world.traceUpdates) {
        world.log.push_back({"shape", pos, directionName(direction)});
      }
      const BlockState next = world.updateShapeState(
          pos, state, direction, neighborPos, neighborState);
      world.updateOrDestroy(pos, state, next, flags, limit);
    }

    void onUpdateLimitExceeded(Pos pos) const {
      world.log.push_back({"neighbor_update_limit", pos, ""});
    }
  };

  [[nodiscard]] static std::optional<Pos>
  relativeNoOverflow(Pos p, Direction d) noexcept {
    std::int64_t nx = p.x;
    std::int64_t ny = p.y;
    std::int64_t nz = p.z;
    switch (d) {
    case Direction::Down:
      --ny;
      break;
    case Direction::Up:
      ++ny;
      break;
    case Direction::North:
      --nz;
      break;
    case Direction::South:
      ++nz;
      break;
    case Direction::West:
      --nx;
      break;
    case Direction::East:
      ++nx;
      break;
    }
    constexpr std::int64_t kMin = std::numeric_limits<int>::min();
    constexpr std::int64_t kMax = std::numeric_limits<int>::max();
    if (nx < kMin || nx > kMax || ny < kMin || ny > kMax || nz < kMin ||
        nz > kMax) {
      return std::nullopt;
    }
    return Pos{static_cast<int>(nx), static_cast<int>(ny),
               static_cast<int>(nz)};
  }

  [[nodiscard]] std::size_t cellIndex(Pos p) const noexcept {
    const std::size_t lx = static_cast<std::size_t>(
        static_cast<std::int64_t>(p.x) - static_cast<std::int64_t>(originX_));
    const std::size_t ly = static_cast<std::size_t>(
        static_cast<std::int64_t>(p.y) - static_cast<std::int64_t>(minY_));
    const std::size_t lz = static_cast<std::size_t>(
        static_cast<std::int64_t>(p.z) - static_cast<std::int64_t>(originZ_));
    if constexpr ((SizeX % 16 == 0) && (SizeZ % 16 == 0)) {
      constexpr std::size_t kChunksZ = SizeZ >> 4u;
      const std::size_t cx = lx >> 4u;
      const std::size_t cz = lz >> 4u;
      const std::size_t sy = ly >> 4u;
      const std::size_t tile = (cx * kChunksZ + cz) * sectionsY_ + sy;
      return (tile << 12u) | ((ly & 15u) << 8u) | ((lz & 15u) << 4u) |
             (lx & 15u);
    } else {
      return (ly * SizeZ + lz) * SizeX + lx;
    }
  }

  std::int64_t nextSubTickCount() noexcept {
    const std::int64_t value = nextSubTick_;
    nextSubTick_ = tuff::nextSubTick(nextSubTick_);
    return value;
  }

  void executeNeighbor(Pos p, const BlockState &state, const BlockRef &source,
                       bool movedByPiston) {
    if (traceUpdates) {
      log.push_back({"neighbor", p, source.str()});
    }
    if (state.isAir()) {
      return;
    }
    behaviours_.neighborChanged(*this, p, state, source, movedByPiston,
                                unavailablePolicy_);
  }

  BlockState updateShapeState(Pos p, const BlockState &state,
                              Direction direction, Pos neighborPos,
                              const BlockState &neighbor) {
    if (state.isAir()) {
      return state;
    }
    return behaviours_.updateShape(*this, p, state, direction, neighborPos,
                                   neighbor, unavailablePolicy_);
  }

  void tickBlockAt(Pos pos, const Block *expected) {
    if (traceUpdates) {
      log.push_back({"scheduled_tick", pos,
                     expected ? expected->name() : std::string{}});
    }
    const BlockState s = getBlock(pos);
    if (s.blockOrNull() != expected) {
      return;
    }
    if (s.isAir()) {
      return;
    }
    behaviours_.tick(*this, pos, s, unavailablePolicy_);
  }

  void detachEntitySpatial(GridEntity &entity) noexcept {
    if (entity.spatialBucket != nullptr) {
      entitySpatial_.removeFromBucket(entity, entity.spatialSectionKey,
                                      entity.spatialBucket);
    }
  }

  void tickGridEntities() {
    if (activeEntities_.empty()) {
      return;
    }
    bool anyRemoved = false;
    activeEntities_.forEach([&](GridEntity &entity) {
      if (entity.removed) {
        return;
      }
      const Vec3 prevPos = entity.position;
      entity.tick(*this);
      if (entity.removed) {
        anyRemoved = true;
        activeEntities_.remove(entity.id);
        detachEntitySpatial(entity);
      } else {
        synchronizeEntityAfterMove(entity, prevPos);
      }
    });
    if (anyRemoved) {
      std::erase_if(entities_, [](const std::unique_ptr<GridEntity> &e) {
        return !e || e->removed;
      });
    }
  }

  int minY_ = -64;
  int maxY_ = 320;
  int originX_ = 0;
  int originZ_ = 0;
  std::size_t height_ = 0;
  std::size_t sectionsY_ = 0;
  std::int64_t time_ = 0;
  std::int64_t nextSubTick_ = 0;
  bool ticking_ = false;
  bool handlingTick_ = false;
  UnavailableBehaviourPolicy unavailablePolicy_ =
      UnavailableBehaviourPolicy::Throw;
  std::vector<BlockState::Id> cells_;
  BlockBehaviourTable<FixedGridWorld> behaviours_;
  BlockTickQueue blockTicks_;
  BlockEventQueue blockEvents_;
  CollectingNeighborUpdater neighborUpdater_;
  PosMap<std::shared_ptr<GridPistonEntity>> pistonEntities_;
  GridBlockEntityTickerManager blockEntityTickers_;
  int nextEntityId_ = 1;
  std::vector<std::unique_ptr<GridEntity>> entities_;
  EntityTickListOf<GridEntity> activeEntities_;
  GridEntitySpatialStorage entitySpatial_;
};

} // namespace tuff
