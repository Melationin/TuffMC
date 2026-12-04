#pragma once
/// @file piglin_bartering.hpp
/// @brief 26.1 猪灵以物易物战利品表（`VanillaPiglinBarterLoot`）与物品/方块标签判定辅助函数。
///
/// 源码对照：`net.minecraft.data.loot.packs.VanillaPiglinBarterLoot`、
/// `net.minecraft.tags.ItemTags` 与 `net.minecraft.tags.BlockTags`。

#include "tuff/world/entity/entity_data.hpp"

#include <vector>

namespace tuff {

class BlockState;
class Entity;
class Item;
class LivingEntity;
class Random;
class World;
struct WorldTagBundle;

/// 按原版 26.1 战利品表 `minecraft:gameplay/piglin_bartering` 随机抽取一次猪灵交易产出物品
///（直接传入显式 `Random` 覆盖，保留与早期离线夹具及 `piglin_ai_tests` 兼容的入口）。
ItemStack rollPiglinBarterLoot(Random &random);

/// 按原版 26.1 `PiglinAi.getBarterResponseItems` 从 `world.lootTables()` 评估
/// `minecraft:gameplay/piglin_bartering`（使用 `world.randomSequences()` 确定性随机序列）。
std::vector<ItemStack> rollPiglinBarterLoot(World &world,
                                            Entity *piglin = nullptr);

/// 是否为猪灵以物易物通货（`minecraft:gold_ingot`）。
bool isPiglinBarterCurrency(const ItemStack &stack);

/// 是否属于 `#minecraft:piglin_loved` 标签物品。
bool isPiglinLoved(const ItemStack &stack);

/// 是否属于 `#minecraft:piglin_food` 标签物品（生/熟猪排）。
bool isPiglinFood(const ItemStack &stack);

/// 是否属于 `#minecraft:piglin_safe_armor` 金质防具。
bool isPiglinSafeArmor(const ItemStack &stack);

/// 判断生物是否穿戴了任意件 `#minecraft:piglin_safe_armor` 防具（头/胸/腿/脚）。
bool isWearingGold(const LivingEntity &entity);

/// 是否为猪灵畏惧的灵魂火方块（`#minecraft:piglin_repellents`，且灵魂营火需处于点燃状态）。
bool isPiglinRepellent(const WorldTagBundle &tags, const BlockState &state);
bool isPiglinRepellent(const World &world, const BlockState &state);
bool isPiglinRepellent(const BlockState &state);

/// 是否为受猪灵守卫的方块或容器（`#minecraft:guarded_by_piglins`）。
bool isGuardedByPiglins(const WorldTagBundle &tags, const BlockState &state);
bool isGuardedByPiglins(const World &world, const BlockState &state);
bool isGuardedByPiglins(const BlockState &state);

/// 是否为可装备到主手的武器物品。
bool isPiglinWeaponItem(const Item &item) noexcept;

} // namespace tuff
