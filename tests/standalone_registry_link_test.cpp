#include "tuff/core/allocator.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_nbt_codec.hpp"
#include "tuff/world/item/item.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>

using namespace tuff;

namespace {

int gBlockBindCount = 0;
int gItemBindCount = 0;

BlockState customStoneRotate(const BlockState &state, Rotation) {
  return state;
}

void customRedstoneOnUseTick(World &, const Item &, ItemStack &,
                             const ItemUseParams &, int) {}

constexpr auto kCustomBlockEntityType = static_cast<BlockEntityType>(16);

void customBlockBinder(Block &block) {
  ++gBlockBindCount;
  if (block.is(Blocks::STONE) || block.name() == "custom:placeholder_block") {
    block.mutableBehaviours().rotate = &customStoneRotate;
    block.setBlockEntityType(kCustomBlockEntityType);
  }
}

void customItemBinder(Item &item) {
  ++gItemBindCount;
  if (&item == &Items::REDSTONE || item.name() == "custom:placeholder_item") {
    item.mutableBehaviours().onUseTick = &customRedstoneOnUseTick;
  }
}

static_assert(std::is_const_v<decltype(Blocks::STONE)>);
static_assert(std::is_const_v<decltype(Items::STONE)>);
static_assert(!std::is_copy_constructible_v<Item>);
static_assert(!std::is_move_constructible_v<Item>);

const Item *replayedItem = nullptr;

void testDynamicItemLifetime() {
  const Item *registered = nullptr;
  {
    std::string material = "custom:temporary_repair_material";
    ItemMetadata meta{};
    meta.id = 60000;
    meta.repairMaterial = material;
    registered = &registerDynamicItem("custom:placeholder_item", meta);
    material.assign(material.size(), 'x');
  }
  assert(itemById(60000) == registered);
  assert(itemByName("custom:placeholder_item") == registered);
  assert(registered->behaviours().onUseTick == &customRedstoneOnUseTick);
  registerItemBinder([](Item &item) {
    if (item.id() == 60000)
      replayedItem = &item;
  });
  assert(replayedItem == registered);
  assert(replayedItem->repairMaterial() == "custom:temporary_repair_material");
}

bool failConstruction = true;
void testItemBinderThrowsRollback() {
  registerItemBinder([](Item &item) {
    if (item.name() == "custom:retry" && failConstruction)
      throw std::runtime_error("item construction");
  });
  const auto before = registeredItems();
  ItemMetadata meta{};
  meta.id = 60001;
  try {
    registerDynamicItem("custom:retry", meta);
    assert(false);
  } catch (const std::runtime_error &) {
  }
  assert(itemById(meta.id) == nullptr && itemByName("custom:retry") == nullptr);
  assert(registeredItems() == before);
  failConstruction = false;
  const Item &item = registerDynamicItem("custom:retry", meta);
  assert(itemById(meta.id) == &item && itemByName(item.name()) == &item);
  try {
    registerDynamicItem("custom:duplicate_id", meta);
    assert(false);
  } catch (const std::invalid_argument &) {
  }
  assert(itemById(meta.id) == &item && !itemByName("custom:duplicate_id"));
  meta.id = 60002;
  try {
    registerDynamicItem("stone", meta);
    assert(false);
  } catch (const std::invalid_argument &) {
  }
  assert(itemByName("stone") == &Items::STONE && !itemById(meta.id));
  assert(registeredItems().size() == before.size() + 1);
}

int blockReplay = 0;
int itemReplay = 0;

void testBinderReplayRetry() {
  const BlockBinderFn blockBinder = [](Block &) {
    if (++blockReplay == 2)
      throw std::runtime_error("block replay");
  };
  const ItemBinderFn itemBinder = [](Item &) {
    if (++itemReplay == 2)
      throw std::runtime_error("item replay");
  };
  try {
    registerBlockBinder(blockBinder);
    assert(false);
  } catch (const std::runtime_error &) {
  }
  try {
    registerItemBinder(itemBinder);
    assert(false);
  } catch (const std::runtime_error &) {
  }
  registerBlockBinder(blockBinder);
  registerItemBinder(itemBinder);
  assert(blockReplay == 2 + static_cast<int>(registeredBlocks().size()));
  assert(itemReplay == 2 + static_cast<int>(registeredItems().size()));
}

void testConcurrentCrossRegistryBinders() {
  std::thread blocks([] {
    registerBlockBinder([](Block &) {
      assert(itemByName("stone") == &Items::STONE);
    });
  });
  std::thread items([] {
    registerItemBinder([](Item &) {
      assert(findBlockByName("stone") == &Blocks::STONE);
    });
  });
  blocks.join();
  items.join();
}

void testDynamicCollisionRangeOverflow() {
  const auto maxCount = std::numeric_limits<std::uint32_t>::max();
  assert(detail::gCollisionKindCount > 2);
  const auto last = detail::gCollisionKindCount - 1;
  const auto previous = stateCollisionKindId(last - 1);
  assert(stateCollisionKindId(last) != BlockCollisionKind::Dynamic);
  detail::markDynamicCollisionStateRange(maxCount, maxCount);
  detail::markDynamicCollisionStateRange(last, maxCount);
  assert(stateCollisionKindId(last) == BlockCollisionKind::Dynamic);
  assert(stateCollisionKindId(last - 1) == previous);
}

} // namespace

int main() {
  // 1. 纯静态数据与注册表查询（不链接 tuff_core、不装配 Stage B）
  const BlockState stone = Blocks::STONE.defaultState();
  assert(stone.is(Blocks::STONE));
  assert(stone.name() == "minecraft:stone");

  const BlockState wire = Blocks::REDSTONE_WIRE.defaultState().with("power", "12");
  assert(wire.is(Blocks::REDSTONE_WIRE));
  assert(wire.getView("power") == "12");
  assert(isRedstoneConductor(stone));

  assert(findBlockByName("stone") == &Blocks::STONE);
  assert(findBlockByName("minecraft:redstone_wire") == &Blocks::REDSTONE_WIRE);
  assert(findBlockByName("custom:placeholder_block") == nullptr);

  assert(Items::STONE.name() == "minecraft:stone");
  assert(Items::REDSTONE.name() == "minecraft:redstone");
  assert(itemByName("stone") == &Items::STONE);
  assert(itemByName("minecraft:redstone") == &Items::REDSTONE);
  assert(itemForBlock(Blocks::REDSTONE_WIRE) == &Items::REDSTONE);

  const ItemStack stack(Items::REDSTONE, 16);
  assert(!stack.empty());
  assert(stack.count == 16);
  assert(stack.is("minecraft:redstone"));

  const nbt::Tag encoded = codec::encodeNbt(wire);
  const auto decoded = codec::decodeNbt<BlockState>(encoded);
  assert(decoded && decoded.value() == wire);

  // 2. 未注册 Stage B binder 时，所有玩法槽位均保持空状态
  assert(Blocks::STONE.behaviours().rotate == nullptr);
  assert(Blocks::OAK_STAIRS.behaviours().rotate == nullptr);
  assert(Blocks::CHEST.blockEntityType() == BlockEntityType{});
  assert(Blocks::REDSTONE_BLOCK.signalBehaviours().getSignal == nullptr);
  assert(Items::IRON_AXE.behaviours().useOn == nullptr);
  assert(Items::REDSTONE.behaviours().use == nullptr);
  assert(stateCollisionKindId(Blocks::MOVING_PISTON.defaultState().id()) !=
         BlockCollisionKind::Dynamic);

  // 3. 注册自定义极简 Block/Item binder：验证立即回放、幂等性与动态占位自动装配
  const std::size_t initialBlockCount = registeredBlocks().size();
  assert(initialBlockCount >= 1168);

  registerBlockBinder(&customBlockBinder);
  assert(gBlockBindCount == static_cast<int>(initialBlockCount));
  assert(Blocks::STONE.behaviours().rotate == &customStoneRotate);
  assert(Blocks::STONE.blockEntityType() == kCustomBlockEntityType);
  assert(Blocks::REDSTONE_WIRE.behaviours().rotate == nullptr);

  // 幂等性：重复注册同一个 binder 不得重复执行
  registerBlockBinder(&customBlockBinder);
  assert(gBlockBindCount == static_cast<int>(initialBlockCount));

  // 动态创建的占位方块必须自动应用已注册的 binder
  const Block &placeholder = blockByName("custom:placeholder_block");
  assert(placeholder.name() == "custom:placeholder_block");
  assert(!placeholder.supported());
  assert(gBlockBindCount == static_cast<int>(initialBlockCount) + 1);
  assert(placeholder.behaviours().rotate == &customStoneRotate);
  assert(placeholder.blockEntityType() == kCustomBlockEntityType);

  // 遍历接口验证
  std::size_t visitedBlocks = 0;
  forEachRegisteredBlock([&](const Block &) { ++visitedBlocks; });
  assert(visitedBlocks == initialBlockCount + 1);

  const std::size_t initialItemCount = registeredItems().size();
  assert(initialItemCount == 1506);

  registerItemBinder(&customItemBinder);
  assert(gItemBindCount == static_cast<int>(initialItemCount));
  assert(Items::REDSTONE.behaviours().onUseTick == &customRedstoneOnUseTick);
  assert(Items::STONE.behaviours().onUseTick == nullptr);

  // 幂等性：重复注册同一个 Item binder 不得重复执行
  registerItemBinder(&customItemBinder);
  assert(gItemBindCount == static_cast<int>(initialItemCount));

  testDynamicItemLifetime();
  assert(gItemBindCount == static_cast<int>(initialItemCount) + 1);

  std::size_t visitedItems = 0;
  forEachRegisteredItem([&](const Item &) { ++visitedItems; });
  assert(visitedItems == initialItemCount + 1);

  testItemBinderThrowsRollback();
  testBinderReplayRetry();
  testConcurrentCrossRegistryBinders();
  testDynamicCollisionRangeOverflow();

  std::cout << "standalone_registry_link_test passed\n";
  return 0;
}
