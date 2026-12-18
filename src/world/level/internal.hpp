#pragma once
// 模拟引擎内部共享头文件：定义分区块计划刻队列（TickQueueOf / ChunkTicksOf）、开放寻址哈希容器、方块事件队列与原版更新顺序常量，仅由 src/engine/*.cpp 包含。
#include "tuff/world/level/world.hpp"
#include "tuff/simulation/block_event_queue.hpp"
#include "tuff/simulation/block_mutation.hpp"
#include "tuff/simulation/neighbor_updater.hpp"
#include "tuff/simulation/tick_queue.hpp"
#include "tuff/core/periodic_cleanup.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/spawning/custom_spawners.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/light/light.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/block/rail.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/core/shapes.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <utility>


namespace tuff {
static_assert(sizeof(QueuedTick<Fluid>) == 40);
namespace engine_internal {
// 严格复刻原版 NeighborUpdater.UPDATE_ORDER（西、东、下、上、北、南）与 BlockBehaviour.UPDATE_SHAPE_ORDER（西、东、北、南、下、上）。
constexpr std::array<Direction, 6> neighborOrder = kNeighborUpdateOrder;
constexpr std::array<Direction, 6> shapeOrder = kShapeUpdateOrder;
inline std::string canonical(std::string n) { return canonicalName(std::move(n)); }
// 校验活塞头是否匹配相邻的已伸出活塞底座（类型与朝向均需一致），供活塞破坏/移动回调使用。
inline bool fittingBase(const BlockState &head, const BlockState &base) {
  return (pistonTypeOf(head) == PistonType::Sticky ? base.is(Blocks::STICKY_PISTON)
                                                   : base.is(Blocks::PISTON)) &&
         extendedOf(base) && facingOf(base) == facingOf(head);
}
inline bool piston(const BlockState &s) {
  return s.block().isPiston();
}
} // namespace engine_internal
using namespace engine_internal;

struct World::CleanupRegistryHandle {
  std::shared_ptr<PeriodicCleanupManager> manager;
  bool autoAdvance = true;
  PeriodicCleanupManager::TaskId blockTickTaskId = 0;
  PeriodicCleanupManager::TaskId fluidTickTaskId = 0;
  PeriodicCleanupManager::TaskId entitySectionTaskId = 0;
  PeriodicCleanupManager::TaskId chunkSectionTaskId = 0;
  PeriodicCleanupManager::TaskId lightTaskId = 0;
  ~CleanupRegistryHandle();
  CleanupRegistryHandle() = default;
  CleanupRegistryHandle(const CleanupRegistryHandle &) = delete;
  CleanupRegistryHandle &operator=(const CleanupRegistryHandle &) = delete;
  CleanupRegistryHandle(CleanupRegistryHandle &&) noexcept = default;
  CleanupRegistryHandle &operator=(CleanupRegistryHandle &&other) noexcept;
  void unregisterAll();
};

} // namespace tuff
