#include "world/gameplay_bindings.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"

#include <mutex>

namespace tuff {
namespace detail {
void registerLavaRandomTickHandler() noexcept;
} // namespace detail

namespace {

void bindMovingPistonDynamicCollision(Block &block) {
  if (block.name() == "minecraft:moving_piston")
    detail::markDynamicCollisionStateRange(block.firstState(),
                                           block.stateCount());
}

} // namespace

void registerGameplayBehaviours() {
  // Take the same lock as binder replay before checking initialization.
  // Only recursive calls on this thread can observe an unfinished install.
  std::scoped_lock lock(detail::tablesMutex());
  static bool registered = false;
  if (registered)
    return;
  registered = true;
  try {
    registerBlockBinder(&bindMovingPistonDynamicCollision);
    registerBlockBinder(&detail::bindBlockEntityType);
    registerBlockBinder(&detail::bindBlockBehaviours);
    registerBlockBinder(&detail::bindRandomTickBehaviour);
    registerBlockBinder(&detail::bindRedstoneBehaviours);
    registerBlockBinder(&detail::bindEntityBlockBehaviours);
    registerBlockBinder(&detail::bindInteractionBehaviours);
    // 形状覆写槽位放在 `shapes.hpp` 的 `BlockShapeBehaviours` 里（`block.hpp` 不能
    // 依赖 `VoxelShape`），因此必须在所有 `bind*` 之后单独绑定。
    registerBlockBinder(&detail::bindBlockShapeBehaviours);
    registerItemBinder(&detail::bindItemBehaviours);
    detail::registerItemCustomDataParser(&detail::parseItemCustomData);
    detail::registerLavaRandomTickHandler();
  } catch (...) {
    registered = false;
    throw;
  }
}

} // namespace tuff
