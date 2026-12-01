#pragma once
/// @file item_combat_use.hpp
/// @brief 战斗、弹射物与滑翔高级物品使用回调（盾牌格挡、激流/忠诚/引雷三叉戟、钓鱼竿、烟花火箭）。
///
/// 签名严格匹配 `ItemBehaviours::UseFn`、`ReleaseUsingFn` 与 `UseOnFn`，
/// 供物品行为注册表直接绑定。
#include "tuff/world/item/item_use.hpp"

namespace tuff {

ItemUseResult shieldUse(World &world, const Item &item, ItemStack &stack,
                        const ItemUseParams &params);

ItemUseResult tridentUseWithRiptide(World &world, const Item &item,
                                    ItemStack &stack,
                                    const ItemUseParams &params);

ItemUseResult tridentReleaseUsingFull(World &world, const Item &item,
                                      ItemStack &stack,
                                      const ItemUseParams &params,
                                      int useTicks);

ItemUseResult fishingRodUse(World &world, const Item &item, ItemStack &stack,
                            const ItemUseParams &params);

ItemUseResult fireworkRocketUse(World &world, const Item &item,
                                ItemStack &stack, const ItemUseParams &params);

ItemUseResult fireworkRocketUseOn(World &world, const Item &item,
                                  ItemStack &stack,
                                  const ItemUseOnParams &params);

} // namespace tuff
