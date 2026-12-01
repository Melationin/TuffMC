#pragma once
/// @file item_special_use.hpp
/// @brief 26.1 特殊工具与容器物品交互回调（望远镜、山羊角、刷子、收纳袋、书与笔/成书、地图与磁石指南针）。
///
/// 签名与 `ItemBehaviours` 槽位完全对齐，供 `item_use.cpp` 绑定与会话层调用，
/// 严禁引入任何网络层头文件。

#include "tuff/world/item/item_use.hpp"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

class ServerPlayer;
class World;

// ---------------------------------------------------------------------------
// 望远镜（SpyglassItem）
// ---------------------------------------------------------------------------

ItemUseResult spyglassUse(World &world, const Item &item, ItemStack &stack,
                          const ItemUseParams &params);
ItemUseResult spyglassReleaseUsing(World &world, const Item &item,
                                   ItemStack &stack,
                                   const ItemUseParams &params, int useTicks);
ItemUseResult spyglassFinishUsing(World &world, const Item &item,
                                  ItemStack &stack,
                                  const ItemUseParams &params);

// ---------------------------------------------------------------------------
// 山羊角（InstrumentItem / Instruments）
// ---------------------------------------------------------------------------

struct GoatHornDef {
  std::string_view id;
  std::string_view soundEvent;
  int useDurationTicks = 140;
  float range = 256.0f;
};

/// 26.1 原版 `Instruments.java` 全部 8 种山羊角定义（顺序与 `GOAT_HORN_SOUND_VARIANTS` 一致）。
inline constexpr std::array<GoatHornDef, 8> kGoatHorns{{
    {"minecraft:ponder_goat_horn", "minecraft:item.goat_horn.sound.0", 140,
     256.0f},
    {"minecraft:sing_goat_horn", "minecraft:item.goat_horn.sound.1", 140,
     256.0f},
    {"minecraft:seek_goat_horn", "minecraft:item.goat_horn.sound.2", 140,
     256.0f},
    {"minecraft:feel_goat_horn", "minecraft:item.goat_horn.sound.3", 140,
     256.0f},
    {"minecraft:admire_goat_horn", "minecraft:item.goat_horn.sound.4", 140,
     256.0f},
    {"minecraft:call_goat_horn", "minecraft:item.goat_horn.sound.5", 140,
     256.0f},
    {"minecraft:yearn_goat_horn", "minecraft:item.goat_horn.sound.6", 140,
     256.0f},
    {"minecraft:dream_goat_horn", "minecraft:item.goat_horn.sound.7", 140,
     256.0f},
}};

const GoatHornDef *findGoatHornDef(std::string_view instrumentId);

ItemUseResult goatHornUse(World &world, const Item &item, ItemStack &stack,
                          const ItemUseParams &params);

// ---------------------------------------------------------------------------
// 刷子（BrushItem）
// ---------------------------------------------------------------------------

ItemUseResult brushUseOn(World &world, const Item &item, ItemStack &stack,
                         const ItemUseOnParams &params);
void brushOnUseTick(World &world, const Item &item, ItemStack &stack,
                    const ItemUseParams &params, int remainingUseTicks);

// ---------------------------------------------------------------------------
// 收纳袋（BundleItem）
// ---------------------------------------------------------------------------

ItemUseResult bundleUse(World &world, const Item &item, ItemStack &stack,
                        const ItemUseParams &params);

// ---------------------------------------------------------------------------
// 书与笔 / 成书（WritableBookItem / WrittenBookItem）
// ---------------------------------------------------------------------------

ItemUseResult writableBookUse(World &world, const Item &item, ItemStack &stack,
                              const ItemUseParams &params);
ItemUseResult writtenBookUse(World &world, const Item &item, ItemStack &stack,
                             const ItemUseParams &params);

/// 编辑或签署 `minecraft:writable_book`（限制最多 100 页、每页最多 1024 字符；
/// 若提供非空且长度 <= 32 的 `title`，则签署转换为 `minecraft:written_book`）。
bool editBookItem(ItemStack &stack, const std::vector<std::string> &pages,
                  const std::optional<std::string> &title,
                  std::string_view author);

// ---------------------------------------------------------------------------
// 地图与磁石指南针（EmptyMapItem / MapItem / CompassItem）
// ---------------------------------------------------------------------------

ItemUseResult emptyMapUse(World &world, const Item &item, ItemStack &stack,
                          const ItemUseParams &params);
bool updateHeldMap(World &world, const ServerPlayer &player, ItemStack &stack);
ItemUseResult compassUseOn(World &world, const Item &item, ItemStack &stack,
                           const ItemUseOnParams &params);
void tickLodestoneCompass(World &world, ItemStack &stack);

} // namespace tuff
