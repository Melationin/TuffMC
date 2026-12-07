#pragma once
/// @file potion.hpp
/// @brief 原版 26.1 药水注册表（`Potions` 0..45）与药水效果应用接口。
///
/// 源码对照：`net.minecraft.world.item.alchemy.{Potions,PotionContents}`。

#include "tuff/world/entity/entity_data.hpp"
#include "tuff/world/entity/mob_effects.hpp"

#include <span>
#include <string_view>
#include <vector>

namespace tuff {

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

/// 收集 `ItemStack` 的全部药水效果（基础 `potionId` 效果 + `potionCustomEffects`）。
std::vector<MobEffectInstance> collectPotionEffects(const ItemStack &stack);

/// 返回 26.1 `PotionContents.getColorOptional` 按可见效果叠加权重（`amplifier + 1`）加权平均的 ARGB 颜色。
std::optional<std::int32_t>
potionContentsColorOptional(std::span<const MobEffectInstance> effects);

/// 返回 26.1 `PotionContents.getColor()`（自定义颜色优先，否则效果加权 RGB，否则默认水颜色 `-13083194`）。
std::int32_t potionContentsColor(const ItemStack &stack);

/// 判定物品是否仅包含纯水瓶/水溅药水效果（无自定义效果且 `potionId` 为 `minecraft:water`）。
bool potionIsWaterOnly(const ItemStack &stack);

float potionDurationScale(const ItemStack &stack, float defaultScale = 1.0f);
void applyDrinkingPotionEffects(World &world, LivingEntity &drinker,
                               const ItemStack &stack);

/// 将一组药水效果应用到生物实体（处理瞬发治疗/伤害的亡灵反转、时长缩放与 `addEffect`）。
void applyPotionEffects(World &world, LivingEntity &target,
                        std::span<const MobEffectInstance> effects,
                        Entity *source = nullptr,
                        Entity *indirectSource = nullptr,
                        double durationScale = 1.0);

} // namespace tuff
