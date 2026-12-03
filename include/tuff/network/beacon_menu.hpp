#pragma once
// BeaconMenu（协议 775）：1 个付款槽 + 36 个玩家物品栏槽，3 个 ContainerData。
// 严格对照 26.1 `net/minecraft/world/inventory/BeaconMenu.java`：
//   * 付款槽只接受 `#minecraft:beacon_payment_items` 且最大堆叠为 1；
//   * data 0 = levels，data 1/2 = `BeaconMenu.encodeEffect`（注册表 ID + 1）；
//   * `updateEffects` 只在付款槽有物品时写入效果并移除 1 个付款物、标记 BE 变更。
// 本头只属于网络层，绝不从 `tuff_core` 包含。
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <array>
#include <optional>

namespace tuff::net {

struct BeaconMenu {
  static constexpr int kPaymentSlot = 0;
  static constexpr int kSlotCount = 1;
  static constexpr int kInventorySlotStart = 1;
  static constexpr int kInventorySlotEnd = 37;
  static constexpr int kDataLevels = 0;
  static constexpr int kDataPrimary = 1;
  static constexpr int kDataSecondary = 2;
  static constexpr int kDataCount = 3;
  static constexpr int kNoEffect = 0;
  static constexpr std::string_view kPaymentTag =
      "minecraft:beacon_payment_items";

  // 付款槽内容（`BeaconMenu.beacon` 的 SimpleContainer(1)）。
  ItemStack payment;
  std::array<int, kDataCount> data{};

  // 对应 `BeaconMenu.encodeEffect` / `decodeEffect`。
  static int encodeEffect(std::optional<MobEffectId> effect) noexcept {
    return BeaconBlockEntity::encodeEffect(effect);
  }
  static std::optional<MobEffectId> decodeEffect(int id) noexcept {
    return BeaconBlockEntity::decodeEffect(id);
  }
  // `itemStack.is(ItemTags.BEACON_PAYMENT_ITEMS)`
  static bool isPaymentItem(const ItemStack &stack);

  int levels() const noexcept { return data[kDataLevels]; }
  std::optional<MobEffectId> primaryEffect() const noexcept {
    return decodeEffect(data[kDataPrimary]);
  }
  std::optional<MobEffectId> secondaryEffect() const noexcept {
    return decodeEffect(data[kDataSecondary]);
  }
  bool hasPayment() const noexcept { return !payment.empty(); }
  bool canPlacePayment(const ItemStack &stack) const {
    return isPaymentItem(stack);
  }
  // 对应 `BeaconMenu.updateEffects` + `ContainerData.set`：
  // 有付款物时写入效果、消耗 1 个付款物并把 BE 标记为已变更。
  bool updateEffects(std::optional<MobEffectId> primary,
                     std::optional<MobEffectId> secondary,
                     BeaconBlockEntity &beacon, World &world);
};

} // namespace tuff::net
