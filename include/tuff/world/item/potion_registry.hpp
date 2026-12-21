#pragma once

#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <span>
#include <string_view>

namespace tuff {

/// 原版 26.1 药水静态定义（对应 `net.minecraft.world.item.alchemy.Potion`）。
struct PotionDef {
  int registryId = 0;
  std::string_view name;
  std::span<const MobEffectInstance> effects;

  bool isWater() const noexcept { return name == "minecraft:water"; }
};

/// 按名称查找药水定义（支持 `"minecraft:healing"` 与 `"healing"`）。
const PotionDef *potionByName(std::string_view name);

/// 按 `BuiltInRegistries.POTION` 注册表 ID（`0..45`）查找药水定义。
const PotionDef *potionByRegistryId(int id);

/// 返回按 `BuiltInRegistries.POTION` 顺序排列的全部 46 种原版药水。
std::span<const PotionDef> allPotions();

/// 构造携带 `minecraft:potion_contents`（`potionId`）组件的药水类物品栈。
ItemStack makePotionStack(std::string_view itemId, std::string_view potionId,
                          int count = 1);

} // namespace tuff
