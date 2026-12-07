#pragma once
/// @file bundle.hpp
/// @brief 26.1 收纳袋（`BundleContents` / `BundleItem`）容量计算、LIFO 存取与容器槽位交互。

#include "tuff/world/item/item_stack.hpp"

#include <vector>

namespace tuff {

/// 26.1 收纳袋总容量上限（单位：1/64 格，即 64 个普通可堆叠物）。
inline constexpr int kBundleMaxWeight = 64;

/// 嵌套收纳袋自身额外占用的基础重量（对应 26.1 `BUNDLE_IN_BUNDLE_WEIGHT = 1/16 = 4/64`）。
inline constexpr int kBundleNestingWeight = 4;

/// True for bundle items with an effective bundle_contents component.
bool isBundleItem(const ItemStack &stack);

/// 返回单个该物品（`count == 1`）在收纳袋中占用的重量（单位：1/64）。
/// Display units are rounded down. Insertion uses exact fractional weights.
int bundleItemWeight(const ItemStack &stack);

/// 返回收纳袋当前已占用的总重量（单位：1/64）。
/// 超出容量时返回 `kBundleMaxWeight`。
int bundleOccupancy(const ItemStack &bundle);

/// 判定物品是否允许放入收纳袋（非空且非潜影盒 `*_shulker_box`）。
bool bundleCanInsertItem(const ItemStack &item);

/// 按 26.1 `BundleContents.Mutable.tryInsert` 语义尝试向 `bundle` 插入 `inserted`：
/// 合并同类项或插入至索引 0（LIFO），按剩余容量截断并扣减 `inserted.count`，返回实际插入数量。
int bundleTryInsert(ItemStack &bundle, ItemStack &inserted);

/// 按 26.1 `BundleContents.Mutable.removeOne` 语义从 `bundle` 取出 1 组物品
/// （`selectedIndex` 有效时取该索引，否则取索引 0），并更新 `bundleContents`。
ItemStack bundleRemoveOne(ItemStack &bundle, int selectedIndex = -1);

/// 清空并返回收纳袋中的全部物品（用于手持右键倾倒内容物）。
std::vector<ItemStack> bundleDropAll(ItemStack &bundle);

/// 处理容器界面的收纳袋槽位点击（对应 `BundleItem.overrideStackedOnOther` 与
/// `BundleItem.overrideOtherStackedOnMe`）；返回 `true` 表示事件已消费。
/// Primary inserts from the other stack. Secondary extracts to an empty stack.
bool bundleHandleSlotClick(ItemStack &carried, ItemStack &slotStack,
                           bool rightClick, int selectedIndex = -1);

} // namespace tuff
