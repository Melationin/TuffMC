#pragma once
// 物品交互分发接口：定义右键方块交互（useItemOnBlock）、手持右键使用（useItemInAir）、
// 进食消耗（consumeFoodItem）及对齐原版 UseOnContext 的参数与结果类型。
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"

#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

// 物品交互结果枚举（对应原版 InteractionResult）：用于决定服务端是否拦截后续放置/副手逻辑，
// 以及是否向客户端触发挥手动作。
enum class InteractionOutcome : std::uint8_t {
  Pass = 0,
  Consume = 1,
  Success = 2,
  Fail = 3,
  TryWithEmptyHand,
};

// 对齐原版 UseOnContext：封装玩家对着方块表面右键使用物品时的完整上下文。
struct ItemUseOnParams {
  Pos clickedPos{};
  Direction clickedFace = Direction::Up;
  Vec3 clickLocation{};
  bool inside = false;
  Direction horizontalFacing = Direction::North;
  float playerYaw = 0.0f;
  float playerPitch = 0.0f;
  bool creative = false;
  bool secondaryActive = false;
  bool mainHand = true;
  bool offhandBlocksAttacks = false;
  ServerPlayer *player = nullptr;
  bool callerTicksUse = false; // The caller advances this use each tick.
};

// 封装手持物品在空中/非指定方块上右键使用的玩家状态与射线参数。
struct ItemUseParams {
  Vec3 projectileOrigin(bool atEyeHeight = false) const;

  Vec3 eyePos{};
  float yaw = 0.0f;
  float pitch = 0.0f;
  bool creative = false;
  bool sneaking = false;
  bool mainHand = true;
  double reach = 5.0;
  ServerPlayer *player = nullptr;
  // 可选射线方块访问与交互权限谓词（如会话层的客户端区块可见性与交互范围校验）；为空时仅检查区块已加载。
  std::function<bool(Pos)> canVisitBlock;
  std::function<bool(Pos)> canInteract;
  // 可选创造模式装填容器物品发放回调（对应 ItemUtils.createFilledResult 创造分支）。
  std::function<void(const ItemStack &)> creativeGiveItem;
  // 可选弹射物查找与消耗回调（供弓/弩使用：consume=false 仅检查可用性，consume=true 消耗 1 支箭并返回 1 数量副本）。
  std::function<std::optional<ItemStack>(bool consume)> findOrConsumeProjectile;
  // 可选护甲快捷穿戴回调（供会话层交换 36..39 装备栏槽位）；为空且 player 非空时直接经 player->getItemBySlot/setItemSlot 交换。
  std::function<std::optional<ItemStack>(EquipSlotKind, const ItemStack &)>
      swapEquipment;
  // 可选目标方块坐标与朝向（供 BrushItem::onUseTick 等持续使用行为读取玩家指向方块）。
  bool callerTicksUse = false; // The caller advances this use each tick.
  int bundleSelectedIndex = -1;
  std::function<void()> stopUsing;
  Pos targetBlockPos{};
  Direction targetBlockFace = Direction::Up;
  bool hasTargetBlock = false;
};

// 物品交互执行结果：携带交互结果码、需通知客户端刷新的方块位置及新放置方块坐标。
struct ItemUseResult {
  InteractionOutcome outcome = InteractionOutcome::Pass;
  std::vector<Pos> updatedBlocks;
  std::optional<Pos> placedPos;
  int useDurationTicks = 0;
  bool serverSwing = false;

  // 对应原版 InteractionResult.consumesAction()：Success 与 Consume 均视为已消费本次输入。
  bool consumesAction() const noexcept {
    return outcome == InteractionOutcome::Success ||
           outcome == InteractionOutcome::Consume;
  }
};

/// 原版方块状态转换查找表，供 `AxeItem`（去皮/除锈）和 `HoneycombItem`（涂蜡）使用。
std::optional<BlockState> blockStateForAxeStrip(const BlockState &oldState);
std::optional<BlockState> blockStateForCopperScrape(const BlockState &oldState);
std::optional<BlockState> blockStateForCopperWaxOn(const BlockState &oldState);
std::optional<BlockState> blockStateForCopperWaxOff(const BlockState &oldState);

/// 将 `ItemStack` 上的 `DataComponents.BLOCK_STATE` 属性覆写到刚放置的 `BlockState` 上
///（对应原版 `BlockItem.updateBlockStateFromTag`）。
BlockState applyItemBlockStateComponent(const ItemStack &stack,
                                          BlockState placedState);

/// 若目标位置为受支持的铁轨方块，则在该铁轨上生成对应变种的矿车实体。
bool placeMinecartOnRail(World &world, Pos railPos, std::string_view itemId);

struct ItemToolUse {
  int damagePerBlock = 0;
  bool canDestroyInCreative = true;
};

ItemToolUse itemToolUse(const ItemStack &stack);
EquipSlotKind itemEquipmentSlot(const ItemStack &stack);
bool itemCanEquipOn(const ItemStack &stack, const Entity &entity,
                    const World &world);

inline constexpr int kBundleUseTicks = 200;
void bundleOnUseTick(World &world, const Item &, ItemStack &stack,
                     const ItemUseParams &params, int remainingUseTicks);
inline constexpr int kCrossbowUseTicks = 72000;

/// 将染料物品 ID（如 `"minecraft:red_dye"` 或 `"red_dye"`）映射为原版 26.1 `DyeColor` 序号（0=white..15=black）。
std::optional<std::uint8_t> dyeColorIdFromItemName(std::string_view itemId);

/// 评估对齐原版 26.1 的方块右键物品交互（涵盖 `AxeItem`、`ShovelItem`、`HoeItem`、
/// `HoneycombItem`、`FlintAndSteelItem`、`FireChargeItem`、`BoneMealItem`、
/// `SolidBucketItem`、`MinecartItem`、`ArmorStandItem`、`ItemFrameItem`、`EndCrystalItem`、
/// `SpawnEggItem`、`ShearsItem`）。
/// 通用 `BlockItem` 放置（如 `SolidBucket` 以外的方块）在返回 `outcome == Pass` 时
/// 仍由调用方（如协议会话层）协同完成放置状态计算与方块设置。
ItemUseResult useItemOnBlock(World &world, ItemStack &stack,
                             const ItemUseOnParams &params);

/// 评估对齐原版 26.1 的手持右键物品使用（`use_item`）：涵盖 `BoatItem`、
/// `PlaceOnWaterBlockItem`、`BucketItem`、`MobBucketItem`、`MilkBucketItem`、`BottleItem`、
/// `PotionItem`/`SplashPotionItem`、`SpawnEggItem`（水上生成）、`BowItem`/`CrossbowItem`/`TridentItem`、
/// 可投掷投射物（`snowball`、`egg`、`ender_pearl`、`experience_bottle`、`wind_charge`）、
/// 护甲快捷穿戴，以及 `Food`/`Consumable` 的进食与饮用逻辑。
ItemUseResult useItemInAir(World &world, ItemStack &stack,
                           const ItemUseParams &params);

/// 评估对齐原版 26.1 的物品对生物实体右键交互（`interactLivingEntity`）：
/// 涵盖 `SpawnEggItem`（生成幼体）、`DyeItem`（绵羊染色）、`NameTagItem`（命名）与 `ShearsItem`（剪毛/剪南瓜）。
ItemUseResult interactItemOnLivingEntity(World &world, ItemStack &stack,
                                         ServerPlayer &player,
                                         LivingEntity &target,
                                         bool creative = false,
                                         bool mainHand = true);

/// 评估对齐原版 26.1 的松开蓄力物品逻辑（`releaseUsing`）：
/// 涵盖 `BowItem`、`CrossbowItem` 与 `TridentItem`。
ItemUseResult releaseUsingItem(World &world, ItemStack &stack,
                               const ItemUseParams &params, int useTicks);

/// 评估对齐原版 26.1 的持续使用逐刻回调（`onUseTick`）。
void onUseTickItem(World &world, ItemStack &stack, const ItemUseParams &params,
                   int remainingUseTicks);

/// 评估对齐原版 26.1 的持续使用完成回调（`finishUsingItem`）。
ItemUseResult finishUsingItem(World &world, ItemStack &stack,
                              const ItemUseParams &params);

/// 应用即时或蓄力完成后的食物消耗效果（更新 `FoodData` 并处理 `use_remainder` 返还容器）。
InteractionOutcome consumeFoodItem(World &world, ItemStack &stack,
                                   ServerPlayer *player,
                                   bool creative = false);

/// 若物品堆叠带有 `use_cooldown` 组件或物品固有冷却时间，则按原版 26.1 `UseCooldown.apply` 施加冷却。
void applyItemUseCooldown(const ItemStack &stack, ServerPlayer *player);

} // namespace tuff
