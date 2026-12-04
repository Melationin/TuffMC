#pragma once
/// @file item_stack.hpp
/// @brief 轻量物品堆叠定义（`ItemStack`）：直接持有不可变 `const Item *` 单例指针、
/// 堆叠数量及写时按值共享的数据组件（`ItemComponentData`）。
#include <cstdint>
#include <memory>
#include <string_view>

namespace tuff {
class BlockState;
class Item;
struct ItemComponentData;
class Random;
struct WorldTagBundle;

/// 表示世界与实体背包中的物品堆叠，附带数据组件（`ItemComponentData`）与工具/耐久查询。
struct ItemStack {
  int count = 0;
  std::shared_ptr<const ItemComponentData> components{};

  ItemStack() = default;
  ItemStack(const Item *item, int count = 1,
            std::shared_ptr<const ItemComponentData> components = {});
  ItemStack(const Item &item, int count = 1,
            std::shared_ptr<const ItemComponentData> components = {});

  bool empty() const noexcept { return item_ == nullptr || count <= 0; }
  const Item *item() const noexcept { return item_; }
  std::string_view id() const noexcept;
  bool is(const Item &other) const noexcept {
    return !empty() && item_ == &other;
  }
  bool is(const Item *other) const noexcept {
    return !empty() && other != nullptr && item_ == other;
  }
  bool is(std::string_view itemId) const;
  void setItem(const Item *item);

  int maxStackSize() const;
  int maxDamage() const;
  int damageValue() const;
  bool isDamaged() const;
  bool isDamageableItem() const;
  bool isUnbreakable() const;
  /// 扣除工具或护甲的耐久度（遵循不可破坏标签与创造模式规则；传入随机源时应用耐久附魔）。
  /// 若物品因耐久耗尽而损坏（数量归零）则返回 `true`。
  bool hurtAndBreak(int amount, bool instabuild = false);
  bool hurtAndBreak(int amount, bool instabuild, Random *random);
  bool isSameItem(const ItemStack &other) const;
  bool isSameItemSameComponents(const ItemStack &other) const;
  bool isValidRepairItem(const ItemStack &repairItem) const;
  float destroySpeed(const BlockState &state,
                     const WorldTagBundle *tags = nullptr) const;
  bool isCorrectToolForDrops(const BlockState &state,
                             const WorldTagBundle *tags = nullptr) const;
  int fuelBurnTime() const;
  float compostChance() const;
  int enchantmentLevel(std::string_view enchantmentId) const;
  bool hasNonEmptyComponents() const;
  bool operator==(const ItemStack &other) const;

private:
  const Item *item_ = nullptr;
};

ItemStack itemStack(std::string_view id, int count = 1);
ItemStack itemStack(const Item &item, int count = 1);
ItemStack itemStack(const Item *item, int count = 1);

} // namespace tuff
