#pragma once
/// @file potion.hpp
/// @brief 原版 26.1 药水注册表（`Potions` 0..45）与药水效果应用接口。
///
/// 源码对照：`net.minecraft.world.item.alchemy.{Potions,PotionContents}`。

#include "redstone/world/entity/entity_data.hpp"
#include "redstone/world/entity/mob_effects.hpp"

#include <span>
#include <string_view>

namespace redstone {

class Entity;
class LivingEntity;
class World;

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

/// 将一组药水效果应用到生物实体（处理瞬发治疗/伤害的亡灵反转、时长缩放与 `addEffect`）。
void applyPotionEffects(World &world, LivingEntity &target,
                        std::span<const MobEffectInstance> effects,
                        Entity *source = nullptr,
                        Entity *indirectSource = nullptr,
                        double durationScale = 1.0);

} // namespace redstone
