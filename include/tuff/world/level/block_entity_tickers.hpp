#pragma once
// 方块实体刻与容器/活塞/漏斗监听器状态：从 `engine.hpp` 拆出，
// 使 `World` 以不透明指针持有，仅在真正调度/读写方块实体刻的编译单元包含。
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/simulation/block_entity_tick_pass.hpp"
#include "tuff/world/level/engine_types.hpp"
#include <cstddef>
#include <memory>
#include <vector>

namespace tuff {

using GenericBlockEntityTicker = sim::BlockEntityTicker<World, BlockEntity>;

enum class BlockEntityTickerKind : std::uint8_t { Piston, Container, Generic };

struct UnifiedBlockEntityTicker {
  BlockEntityTickerKind kind = BlockEntityTickerKind::Generic;
  PistonTickerSlot *piston = nullptr;
  ContainerTickerSlot *container = nullptr;
  GenericBlockEntityTicker generic{};
};

struct BlockEntityTickManager {
  std::vector<UnifiedBlockEntityTicker> unifiedBlockEntityTickers;
  std::vector<UnifiedBlockEntityTicker> pendingUnifiedBlockEntityTickers;
  bool tickingUnifiedBlockEntities = false;

  void enqueueUnifiedTicker(UnifiedBlockEntityTicker entry) {
    (tickingUnifiedBlockEntities ? pendingUnifiedBlockEntityTickers
                                 : unifiedBlockEntityTickers)
        .push_back(std::move(entry));
  }

  std::vector<GenericBlockEntityTicker> genericBlockEntityTickers;
  std::vector<GenericBlockEntityTicker> pendingGenericBlockEntityTickers_;
  bool tickingGenericBlockEntities_ = false;

  // 对应 `LevelChunk.tickersInLevel`：仅用于在已有 ticker 的位置重绑，保证同槽位替换后仍保持原列表槽位与顺序。
  PosMap<PistonTickerSlot *> pistonTickerSlots;
  // 对应 `Level.blockEntityTickers` / `pendingBlockEntityTickers`：按注册顺序遍历的扁平列表。
  // 遍历期间新创建的活塞 ticker 先追加到 `pendingPistonTickers`，并在下轮开始时合并；
  // 已移除的槽位在遍历时跳过，随后由 `sweepPistonTickers()` 清理。
  std::vector<std::unique_ptr<PistonTickerSlot>> pistonTickers;
  std::vector<std::unique_ptr<PistonTickerSlot>> pendingPistonTickers;
  bool tickingPistonBlockEntities = false;

  PosMap<ContainerTickerSlot *> containerTickerSlots;
  std::vector<std::unique_ptr<ContainerTickerSlot>> containerTickers;
  std::vector<std::unique_ptr<ContainerTickerSlot>> pendingContainerTickers;
  bool tickingContainerBlockEntities = false;
  std::size_t currentContainerTickerIndex_ = 0;
  struct HopperItemWatchList {
    std::vector<std::weak_ptr<HopperBlockEntity>> hoppers;
    // False after broadcasting, until a subscriber goes back to sleep.
    bool armed = false;
  };
  phmap::flat_hash_map<std::uint64_t, HopperItemWatchList, ChunkKeyHash>
      hopperItemWatchersBySection_;
  PosMap<std::vector<std::weak_ptr<HopperBlockEntity>>>
      hopperBlockWatchersByPos_;
};

} // namespace tuff
