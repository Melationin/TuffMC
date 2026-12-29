#include "world/block/placement_directions.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/mob/creaking.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/containers.hpp"

#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/core/json.hpp"
#include "tuff/core/codec.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block_drops.hpp"
#include "tuff/world/block/block_nbt_codec.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/decoration/display_entities.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "storage_entities_detail.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tuff {
using namespace storage_detail;


bool BeaconBlockEntity::hasCustomName() const {
  return customName && tagHasText(*customName);
}

bool BeaconBlockEntity::canUnlock(const ItemStack &held) const {
  return canUnlockContainer(lockKey, held);
}

bool BeaconBlockEntity::setDataValue(int id, int value, World *world) {
  switch (id) {
  case kDataLevels:
    levels = value;
    return true;
  case kDataPrimary:
    if (world && !beamSections.empty())
      world->playSound("minecraft:block.beacon.power_select",
                       SoundSource::Blocks, pos, 1.0f, 1.0f);
    primaryPower = decodeEffect(value);
    if (primaryPower && !isValidEffect(*primaryPower))
      primaryPower.reset();
    return true;
  case kDataSecondary:
    secondaryPower = decodeEffect(value);
    if (secondaryPower && !isValidEffect(*secondaryPower))
      secondaryPower.reset();
    return true;
  default:
    return false;
  }
}

// --- CreakingHeartBlockEntity 成员 ----------------------------------------
bool CreakingHeartBlockEntity::hasRequiredLogs(const World &world, Pos pos,
                                               const BlockState &state) const {
  // `CreakingHeartBlock.hasRequiredLogs`：axis 两端的邻居都必须是
  // `#minecraft:pale_oak_logs`，且邻居的 axis 属性与本方块一致。
  const std::string_view axis = state.getView("axis", "y");
  auto isMatchingLog = [&](Direction dir) {
    const BlockState neighbour = world.getBlock(pos.relative(dir));
    return world.hasBlockTag(neighbour, "minecraft:pale_oak_logs")
               .value_or(false) &&
           neighbour.getView("axis", "y") == axis;
  };
  if (axis == "x")
    return isMatchingLog(Direction::East) && isMatchingLog(Direction::West);
  if (axis == "z")
    return isMatchingLog(Direction::South) && isMatchingLog(Direction::North);
  return isMatchingLog(Direction::Up) && isMatchingLog(Direction::Down);
}

bool CreakingHeartBlockEntity::isCreakingActive(const World &world) const {
  return storage_detail::isCreakingHeartWorldActive(world);
}

Creaking *CreakingHeartBlockEntity::liveProtector(World &world) {
  if (!creakingUuid)
    return nullptr;
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved() || entity->uuid != *creakingUuid)
      continue;
    if (auto *creaking = dynamic_cast<Creaking *>(entity.get()))
      return creaking;
  }
  // `getCreakingProtector` 的宽限期：连续 30 刻找不到实体才清空绑定。
  if (ticksExisted >= kTicksGracePeriod) {
    creakingUuid.reset();
    storageSetChanged(world, pos, BlockEntityType::CreakingHeart);
  }
  return nullptr;
}

int CreakingHeartBlockEntity::computeAnalogOutputSignal(World &world) {
  if (!creakingUuid)
    return 0;
  auto *creaking = liveProtector(world);
  if (!creaking)
    return 0;
  const double distance = std::sqrt(creaking->distanceToSqr(
      Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5}));
  const double scaledDistance =
      std::clamp(distance, 0.0, static_cast<double>(kCreakingRoamingRadius)) /
      static_cast<double>(kCreakingRoamingRadius);
  return 15 - static_cast<int>(std::floor(scaledDistance * 15.0));
}

// ===========================================================================
// 方块交互（useItemOn / useWithoutItem）
// ===========================================================================
namespace {


const ItemStack *heldOf(const BlockUseContext &ctx) {
  return (ctx.heldItem && !ctx.heldItem->empty()) ? ctx.heldItem : nullptr;
}

// `SignBlock.getYRotationDegrees`（26.1）：
//   StandingSignBlock / CeilingHangingSignBlock → rotation(0..15) * 22.5F
//   WallSignBlock / WallHangingSignBlock        → facing.toYRot()
float signYRotation(const BlockState &state) {
  if (state.hasProperty("rotation")) {
    return static_cast<float>(propertyValue(state, PropertyKind::Rotation, 0)) *
           22.5f;
  }
  switch (directionOf(state, Direction::North)) {
  case Direction::South:
    return 0.0f;
  case Direction::West:
    return 90.0f;
  case Direction::North:
    return 180.0f;
  case Direction::East:
    return 270.0f;
  default:
    return 0.0f;
  }
}

// `SignBlock.getSignHitboxCenterPosition`（26.1）：
//   WallSignBlock：SHAPES = rotateHorizontal(boxZ(16, 4.5, 12.5, 14, 16)) 的包围盒中心；
//   StandingSignBlock / CeilingHangingSignBlock / WallHangingSignBlock：(0.5, 0.5, 0.5)。
Vec3 signHitboxCenterPosition(const BlockState &state) {
  if (!state.hasProperty("rotation") &&
      state.block().blockEntityType() == BlockEntityType::Sign) {
    constexpr double kWallY = 8.5 / 16.0;
    switch (directionOf(state, Direction::North)) {
    case Direction::North:
      return Vec3{0.5, kWallY, 15.0 / 16.0};
    case Direction::South:
      return Vec3{0.5, kWallY, 1.0 / 16.0};
    case Direction::West:
      return Vec3{15.0 / 16.0, kWallY, 0.5};
    case Direction::East:
      return Vec3{1.0 / 16.0, kWallY, 0.5};
    default:
      break;
    }
  }
  return Vec3{0.5, 0.5, 0.5};
}

// `SignBlockEntity.isFacingFrontText`：有玩家实体时按位置相对命中盒中心判定；
// 无实体单测上下文退回旧版朝向角接口。
bool signPlayerSeesFront(Pos pos, const BlockState &state,
                         const BlockUseContext &ctx) {
  if (ctx.sourceEntity)
    return signIsFacingFront(pos, state, ctx.sourceEntity->position);
  return signIsFacingFront(state, ctx.playerYaw);
}

bool inferUseContextOffHand(const BlockUseContext &ctx) {
  const auto *player = dynamic_cast<const ServerPlayer *>(ctx.sourceEntity);
  if (!player)
    return false;
  if (ctx.heldItem == &player->inventory[40])
    return true;
  if (ctx.heldItem && !ctx.heldItem->empty()) {
    const ItemStack &off = player->inventory[40];
    const int mainSlot = std::clamp(ctx.selectedHotbarSlot, 0, 8);
    const ItemStack &main =
        player->inventory[static_cast<std::size_t>(mainSlot)];
    if (!off.empty() && *ctx.heldItem == off && *ctx.heldItem != main)
      return true;
  }
  return false;
}

} // namespace

bool signIsFacingFront(Pos pos, const BlockState &state, Vec3 playerPos) {
  const Vec3 offset = signHitboxCenterPosition(state);
  const double xd = playerPos.x - (static_cast<double>(pos.x) + offset.x);
  const double zd = playerPos.z - (static_cast<double>(pos.z) + offset.z);
  const float signYRot = signYRotation(state);
  const float playerYRot =
      static_cast<float>(std::atan2(zd, xd) * 180.0 / std::numbers::pi) - 90.0f;
  float delta = playerYRot - signYRot;
  while (delta <= -180.0f)
    delta += 360.0f;
  while (delta > 180.0f)
    delta -= 360.0f;
  return std::fabs(delta) <= 90.0f;
}

bool signIsFacingFront(const BlockState &state, float playerYaw) {
  // 旧版兼容重载（仅在无玩家坐标的调用路径保留）：墙牌正面法线与玩家视线反向，差 180°。
  const float baseYRot =
      state.hasProperty("rotation") ? signYRotation(state)
                                    : (signYRotation(state) + 180.0f);
  float delta = playerYaw - baseYRot;
  while (delta <= -180.0f)
    delta += 360.0f;
  while (delta > 180.0f)
    delta -= 360.0f;
  return std::fabs(delta) <= 90.0f;
}

bool signHasClickCommands(const SignBlockEntity &sign, bool isFront,
                          bool filtered) {
  return sign.text(isFront).hasAnyClickCommands(filtered);
}

bool signExecuteClickCommandsIfPresent(World &world, SignBlockEntity &sign,
                                       Entity *player, Pos pos, bool isFront,
                                       bool filtered) {
  static const command::Dispatcher *const kSignDispatcher = []() {
    auto *d = new command::Dispatcher();
    command::registerVanillaCommands(*d);
    return d;
  }();

  const SignTextData &text = sign.text(isFront);
  const auto &lines = filtered ? text.filteredMessages : text.messages;
  bool hasAnyClickCommand = false;
  for (const nbt::Tag &line : lines) {
    const nbt::Tag *ce = signLineClickEvent(line);
    if (!ce)
      continue;
    const auto action = nbt_util::getString(*ce, "action");
    if (!action)
      continue;
    if (*action == "run_command") {
      std::optional<std::string_view> cmd = nbt_util::getString(*ce, "command");
      if (!cmd)
        cmd = nbt_util::getString(*ce, "value");
      if (cmd && !cmd->empty()) {
        std::string_view body =
            (!cmd->empty() && cmd->front() == '/') ? cmd->substr(1) : *cmd;
        command::Context context;
        context.world = &world;
        context.scoreboard = &world.scoreboard();
        context.gameRules = &world.rules;
        context.dataPacks = &world.dataPacks();
        context.dispatcher = kSignDispatcher;
        // TODO: 跨维度传送/全服聊天等服务端回调需从服务器层注入到 World 命令上下文。
        command::Source source;
        source.world = &world;
        source.entity = player;
        if (const auto *sp = dynamic_cast<const ServerPlayer *>(player)) {
          source.name = sp->username;
        } else if (player && player->customName()) {
          source.name = *player->customName();
        } else {
          source.name = "Sign";
        }
        source.position = Vec3{static_cast<double>(pos.x) + 0.5,
                               static_cast<double>(pos.y) + 0.5,
                               static_cast<double>(pos.z) + 0.5};
        source.yaw = 0.0f;
        source.pitch = 0.0f;
        source.permissionLevel = 2; // LevelBasedPermissionSet.GAMEMASTER
        source.silent = true;
        (void)kSignDispatcher->run(body, source, context);
        hasAnyClickCommand = true;
      }
    } else if (*action == "show_dialog") {
      // TODO: 接入 ServerPlayer.openDialog 对话框协议派发。
      hasAnyClickCommand = true;
    } else if (*action == "custom") {
      // TODO: 接入 MinecraftServer.handleCustomClickAction 自定义点击回调。
      hasAnyClickCommand = true;
    }
  }
  return hasAnyClickCommand;
}

void CreakingHeartBlockEntity::removeProtector(
    World &world, const DamageSource *damageSource) {
  storage_detail::creakingHeartRemoveProtector(world, *this, damageSource);
}

bool signHasEditableText(const SignBlockEntity &sign, bool isFront,
                         bool filtered) {
  const auto &lines =
      filtered ? sign.text(isFront).filteredMessages : sign.text(isFront).messages;
  for (const nbt::Tag &line : lines) {
    if (line.isEnd() || line.isString())
      continue;
    if (line.isCompound()) {
      const nbt::Tag *text = line.get("text");
      if (text && text->isString())
        continue;
    }
    return false;
  }
  return true;
}

bool wallHangingSignShouldChain(const World &world, Pos pos,
                                const BlockState &state, const Entity *player,
                                const ItemStack &heldItem,
                                Direction clickedFace,
                                bool textFilteringEnabled) {
  // Matches WallHangingSignBlock.useItemOn + shouldTryToChainAnotherHangingSign
  // (WallHangingSignBlock.java:61-87):
  // !signEntity.canExecuteClickCommands(isFacingFrontText(player), player)
  // && itemStack.getItem() instanceof HangingSignItem
  // && !isHittingEditableSide(hitResult, state).
  if (!state.nameView().ends_with("_wall_hanging_sign"))
    return false;
  if (heldItem.empty() || !heldItem.id().ends_with("_hanging_sign"))
    return false;
  const Direction facing = directionOf(state, Direction::North);
  const auto sameAxis = [](Direction a, Direction b) noexcept {
    return a == b || a == opposite(b);
  };
  if (sameAxis(clickedFace, facing))
    return false;
  const auto sign = signEntityAt(world, pos);
  if (!sign)
    return false;
  const bool isFront =
      player ? signIsFacingFront(pos, state, player->position) : true;
  const auto *sp = dynamic_cast<const ServerPlayer *>(player);
  const bool filtered =
      textFilteringEnabled || (sp && sp->isTextFilteringEnabled());
  const bool canExecuteClickCommands =
      sign->isWaxed && signHasClickCommands(*sign, isFront, filtered);
  return !canExecuteClickCommands;
}

bool signCanPlayerEdit(const SignBlockEntity &sign, const Entity *player) {
  if (!sign.playerWhoMayEdit.has_value())
    return true;
  return player != nullptr && player->uuid == *sign.playerWhoMayEdit;
}

namespace {

void clearInvalidSignEditor(World &world, Pos pos, SignBlockEntity &sign) {
  if (!sign.playerWhoMayEdit)
    return;
  if (const auto *editor =
          storage_detail::playerByUuid(world, *sign.playerWhoMayEdit);
      editor && !editor->isRemoved()) {
    const Vec3 eye = editor->eyePosition();
    const double dx = std::max({pos.x - eye.x, eye.x - (pos.x + 1.0), 0.0});
    const double dy = std::max({pos.y - eye.y, eye.y - (pos.y + 1.0), 0.0});
    const double dz = std::max({pos.z - eye.z, eye.z - (pos.z + 1.0), 0.0});
    const double range = editor->blockInteractionRange() + 4.0;
    if (dx * dx + dy * dy + dz * dz < range * range)
      return;
  }
  sign.playerWhoMayEdit.reset();
}

// `SignBlock.useItemOn`：蜜脾 / 染料 / 发光墨囊 / 墨囊。
// `SignApplicator` 的四个实现（HoneycombItem / DyeItem / GlowInkSacItem / InkSacItem）
// 在这里按物品 id 分派——它们都只改 `SignText` 或 `isWaxed`，没有别的状态。
bool signUseItemOn(World &world, Pos pos, const BlockState &state,
                   const BlockUseContext &ctx) {
  auto sign = signEntityAt(world, pos);
  if (!sign)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held || !held->item())
    return false;
  const auto *sp = dynamic_cast<const ServerPlayer *>(ctx.sourceEntity);
  const bool filtered = sp && sp->isTextFilteringEnabled();
  // Matches WallHangingSignBlock.useItemOn (WallHangingSignBlock.java:71-74):
  // return PASS so hanging-sign placement proceeds.
  if (wallHangingSignShouldChain(world, pos, state, ctx.sourceEntity, *held,
                                 ctx.clickedFace, filtered)) {
    return false;
  }
  const std::string_view id = held->id();
  const bool isHoneycomb = id == "minecraft:honeycomb";
  const bool isGlowInk = id == "minecraft:glow_ink_sac";
  const bool isInk = id == "minecraft:ink_sac";
  const std::string dyeColor = dyeColorNameFromItem(id);
  if (!isHoneycomb && !isGlowInk && !isInk && dyeColor.empty())
    return false;
  clearInvalidSignEditor(world, pos, *sign);
  if (sign->isWaxed || !signCanPlayerEdit(*sign, ctx.sourceEntity))
    return false;
  if (sp && !sp->mayBuild)
    return false;

  const bool isFront = signPlayerSeesFront(pos, state, ctx);
  // `SignApplicator.canApplyToSign` 默认实现要求该面至少有一行文字。
  // 蜜脾覆写了 `tryApplyToSign` 但不覆写 `canApplyToSign`，所以**同样**要求有文字。
  if (!sign->text(isFront).hasMessage(filtered))
    return false;

  bool changed = false;
  if (isHoneycomb) {
    // `HoneycombItem implements SignApplicator.tryApplyToSign`：`sign.setWaxed(true)`。
    changed = sign->setWaxed(true);
  } else if (isGlowInk) {
    // `GlowInkSacItem.tryApplyToSign`：`text.setHasGlowingText(true)`。
    SignTextData &text = sign->text(isFront);
    if (!text.hasGlowingText) {
      text.hasGlowingText = true;
      text.hasExplicitGlowing = true;
      changed = true;
    }
  } else if (isInk) {
    // `InkSacItem.tryApplyToSign`：`text.setHasGlowingText(false)`。
    SignTextData &text = sign->text(isFront);
    if (text.hasGlowingText) {
      text.hasGlowingText = false;
      text.hasExplicitGlowing = true;
      changed = true;
    }
  } else {
    // `DyeItem.tryApplyToSign`：`text.setColor(dye)`（颜色不变时返回 false，不消耗物品）。
    SignTextData &text = sign->text(isFront);
    if (text.color != dyeColor) {
      text.color = dyeColor;
      text.hasExplicitColor = true;
      changed = true;
    }
  }
  if (!changed)
    return false;
  if (isHoneycomb) {
    world.levelEvent(LevelEvents::PARTICLES_AND_SOUND_WAX_ON, pos, 0);
  } else if (isGlowInk) {
    world.playSound("minecraft:item.glow_ink_sac.use", SoundSource::Blocks, pos,
                    1.0f, 1.0f);
  } else if (isInk) {
    world.playSound("minecraft:item.ink_sac.use", SoundSource::Blocks, pos,
                    1.0f, 1.0f);
  } else {
    world.playSound("minecraft:item.dye.use", SoundSource::Blocks, pos, 1.0f,
                    1.0f);
  }
  storageSetChanged(world, pos, sign->type);
  (void)signExecuteClickCommandsIfPresent(world, *sign, ctx.sourceEntity, pos,
                                          isFront, filtered);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, state));
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

// `SignBlock.useWithoutItem`：先执行该面点击事件；蜡封播失败音；若未执行点击命令再进入编辑。
bool signUseWithoutItem(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  auto sign = signEntityAt(world, pos);
  if (!sign)
    return false;
  clearInvalidSignEditor(world, pos, *sign);
  const auto *sp = dynamic_cast<const ServerPlayer *>(ctx.sourceEntity);
  const bool filtered = sp && sp->isTextFilteringEnabled();
  const bool isFront = signPlayerSeesFront(pos, state, ctx);
  const bool executedClickCommand = signExecuteClickCommandsIfPresent(
      world, *sign, ctx.sourceEntity, pos, isFront, filtered);
  if (sign->isWaxed) {
    world.playSound(sign->type == BlockEntityType::HangingSign
                        ? "minecraft:block.hanging_sign.waxed_interact_fail"
                        : "minecraft:block.sign.waxed_interact_fail",
                    SoundSource::Blocks, pos, 1.0f, 1.0f);
    return true;
  }
  if (executedClickCommand)
    return true;
  if (sp && !sp->mayBuild)
    return false;
  // `hasEditableText`：4 行必须全是空文本或纯文本 Component。
  if (!signHasEditableText(*sign, isFront, filtered))
    return false;
  if (!signCanPlayerEdit(*sign, ctx.sourceEntity))
    return false;
  return true;
}

// -------------------------------------------------------------------------
// `JukeboxBlock.useItemOn` / `useWithoutItem`
// -------------------------------------------------------------------------
// 对应 `JukeboxBlockEntity.notifyItemChangedInJukebox` + `setTheItem`：
// 统一维护 HAS_RECORD、状态上下文 BLOCK_CHANGE 与播/停事件。
void jukeboxSetItem(World &world, Pos pos, const BlockState &state,
                    JukeboxBlockEntity &jukebox, ItemStack newItem) {
  storage_detail::jukeboxApplyItemChange(world, pos, state, jukebox,
                                         std::move(newItem),
                                         /*forRemoval=*/false);
}

// TODO(S3D-P1-7): Datapack-synchronized `jukebox_song` registry resolution is
// not yet wired; jukeboxUseItemOn currently resolves songs via built-in and
// programmatically registered definitions in findJukeboxSongDefinition.
bool jukeboxUseItemOn(World &world, Pos pos, const BlockState &state,
                      const BlockUseContext &ctx) {
  auto jukebox = jukeboxEntityAt(world, pos);
  if (!jukebox)
    return false;
  if (propertyValue(state, PropertyKind::HasRecord, 0) != 0)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held)
    return false;
  // `JukeboxPlayable.tryInsertIntoJukebox`：物品必须带有效 `JUKEBOX_PLAYABLE` 组件。
  const std::string songId = jukeboxSongIdForStack(world, *held);
  if (songId.empty())
    return false;
  ItemStack inserted = *held;
  inserted.count = 1;
  // `jukebox.setTheItem(inserted)`：先发状态上下文 `BLOCK_CHANGE` 并开播，
  // 再按 `JukeboxPlayable.tryInsertIntoJukebox` 发玩家上下文 `BLOCK_CHANGE`。
  jukeboxSetItem(world, pos, state, *jukebox, std::move(inserted));
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, state));
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

bool jukeboxUseWithoutItem(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &) {
  auto jukebox = jukeboxEntityAt(world, pos);
  if (!jukebox)
    return false;
  if (propertyValue(state, PropertyKind::HasRecord, 0) == 0 ||
      jukebox->item.empty())
    return false;
  // `popOutTheItem()`：`removeTheItem()` -> `setTheItem(EMPTY)` -> 弹出掉落物 -> `onSongChanged()`。
  const Vec3 dropPos{pos.x + 0.5, pos.y + 1.01, pos.z + 0.5};
  const ItemStack popped = jukebox->item;
  jukeboxSetItem(world, pos, state, *jukebox, ItemStack{});
  world.spawnItemAt(dropPos, popped);
  world.updateNeighborsAt(pos, BlockRef(state.block()));
  storageSetChanged(world, pos, BlockEntityType::Jukebox);
  return true;
}

// -------------------------------------------------------------------------
// `LecternBlock`（放置 / 翻页 2-tick 脉冲 / 交互 / 菜单）
// -------------------------------------------------------------------------
void lecternChangePowered(World &world, Pos pos, const BlockState &state,
                          bool powered) {
  const BlockState next =
      state.with(PropertyKind::Powered, static_cast<std::uint8_t>(powered ? 1 : 0));
  world.setBlock(pos, next, 3);
  world.updateNeighborsAt(pos.relative(Direction::Down),
                          BlockRef(state.block()));
}

} // namespace

bool lecternResetBookState(World &world, Pos pos, const BlockState &state,
                           Entity *sourceEntity, bool hasBook) {
  const BlockState next =
      state.with(PropertyKind::Powered, std::uint8_t{0})
          .with(PropertyKind::HasBook,
                static_cast<std::uint8_t>(hasBook ? 1 : 0));
  world.setBlock(pos, next, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(sourceEntity, next));
  world.updateNeighborsAt(pos.relative(Direction::Down),
                          BlockRef(state.block()));
  return true;
}

void lecternSignalPageChange(World &world, Pos pos, const BlockState &state) {
  lecternChangePowered(world, pos, state, true);
  world.scheduleTick(pos, state.block(), 2);
  world.levelEvent(LevelEvents::SOUND_PAGE_TURN, pos, 0);
}

namespace {

bool lecternUseItemOn(World &world, Pos pos, const BlockState &state,
                      const BlockUseContext &ctx) {
  auto lectern = lecternEntityAt(world, pos);
  if (!lectern)
    return false;
  if (propertyValue(state, PropertyKind::HasBook, 0) != 0)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held || !held->item())
    return false;
  // `itemStack.is(ItemTags.LECTERN_BOOKS)`
  if (!itemHasTag(*held->item(), "minecraft:lectern_books").value_or(false))
    return false;
  // `placeBook`：`lectern.setBook(book.consumeAndReturn(1, sourceEntity), sourceEntity)`
  ItemStack book = *held;
  book.count = 1;
  lectern->setBook(world, pos, book, ctx.sourceEntity);
  lecternResetBookState(world, pos, state, ctx.sourceEntity, true);
  world.playSound("minecraft:item.book.put", SoundSource::Blocks, pos, 1.0f,
                  1.0f);
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

bool lecternUseWithoutItem(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &ctx) {
  auto lectern = lecternEntityAt(world, pos);
  if (!lectern)
    return false;
  if (propertyValue(state, PropertyKind::HasBook, 0) == 0)
    return true; // 原版返回 CONSUME（消耗交互但不做事）。
  lectern->resolveBookInWorld(world, pos, nullptr);
  if (ctx.openContainer)
    ctx.openContainer(ctx.userData, pos, state);
  return true;
}

void lecternTick(World &world, Pos pos, const BlockState &state, Random &) {
  lecternChangePowered(world, pos, state, false);
}

void lecternAffectNeighborsAfterRemoval(World &world, Pos pos,
                                        const BlockState &state, bool) {
  if (propertyValue(state, PropertyKind::Powered, 0) != 0) {
    world.updateNeighborsAt(pos.relative(Direction::Down),
                            BlockRef(state.block()));
  }
}

std::optional<BlockState>
lecternGetStateForPlacement(World &, const Block &block,
                            const BlockPlaceContext &ctx) {
  bool hasBook = false;
  if (const auto *player = dynamic_cast<const ServerPlayer *>(ctx.sourceEntity);
      player && player->creative && ctx.heldItem && ctx.heldItem->components) {
    if (const nbt::Tag *bed =
            ctx.heldItem->components->getExtra(ComponentId::BlockEntityData);
        bed && bed->isCompound() && bed->get("Book") != nullptr) {
      hasBook = true;
    }
  }
  return block.defaultState()
      .with("facing", directionName(opposite(ctx.horizontalFacing)))
      .with(PropertyKind::HasBook,
            static_cast<std::uint8_t>(hasBook ? 1 : 0));
}

// -------------------------------------------------------------------------
// `SelectableSlotContainer.getHitSlot(hitResult, blockFacing)`
// -------------------------------------------------------------------------
int hitSlotOf(const BlockUseContext &ctx, const BlockState &state, int rows,
              int columns) {
  const Direction blockFacing = directionOf(state, Direction::North);
  if (blockFacing != ctx.clickedFace)
    return -1;
  // `hitResult.getLocation().subtract(hitBlockPos)`：`BlockUseContext` 的命中点
  // 已经是相对该方块 0..1 的坐标，因此直接使用。
  double rx = 0.0, ry = 0.0;
  switch (ctx.clickedFace) {
  case Direction::North:
    rx = 1.0 - ctx.hitX;
    ry = ctx.hitY;
    break;
  case Direction::South:
    rx = ctx.hitX;
    ry = ctx.hitY;
    break;
  case Direction::West:
    rx = ctx.hitZ;
    ry = ctx.hitY;
    break;
  case Direction::East:
    rx = 1.0 - ctx.hitZ;
    ry = ctx.hitY;
    break;
  case Direction::Down:
  case Direction::Up:
    return -1;
  }
  // `getSection`：`floor(relative * 16 / (16 / maxSections))` clamp 到 [0, max-1]。
  auto section = [](double relative, int maxSections) {
    const double sectionSize = 16.0 / static_cast<double>(maxSections);
    const int value =
        static_cast<int>(std::floor(relative * 16.0 / sectionSize));
    return std::clamp(value, 0, maxSections - 1);
  };
  const int row = section(1.0 - ry, rows);
  const int column = section(rx, columns);
  return column + row * columns;
}

// `ChiseledBookShelfBlockEntity.updateState(slot)`：把 6 个 `*_slot_occupied` 属性
// 同步成「槽位非空」，并记录 `last_interacted_slot`。
void chiseledBookshelfUpdateState(World &world, Pos pos, BlockState state,
                                  ChiseledBookShelfBlockEntity &shelf,
                                  int interactedSlot) {
  if (interactedSlot < 0 || interactedSlot >= ChiseledBookShelfBlockEntity::kSlots)
    return;
  shelf.lastInteractedSlot = interactedSlot;
  for (int slot = 0; slot < ChiseledBookShelfBlockEntity::kSlots; ++slot) {
    const bool occupied = !shelf.items[static_cast<std::size_t>(slot)].empty();
    state = state.with(kBookshelfSlotProps[static_cast<std::size_t>(slot)],
                       static_cast<std::uint8_t>(occupied ? 1 : 0));
  }
  world.setBlock(pos, state, 3);
  world.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(state));
}

bool chiseledBookshelfUseItemOn(World &world, Pos pos, const BlockState &state,
                                const BlockUseContext &ctx) {
  auto shelf = chiseledBookshelfEntityAt(world, pos);
  if (!shelf)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held || !held->item())
    return false;
  // `itemStack.is(ItemTags.BOOKSHELF_BOOKS)`
  if (!itemHasTag(*held->item(), "minecraft:bookshelf_books").value_or(false))
    return false;
  // rows = 2, columns = 3（`ChiseledBookShelfBlock.getRows/getColumns`）。
  const int slot = hitSlotOf(ctx, state, 2, 3);
  if (slot < 0 || slot >= ChiseledBookShelfBlockEntity::kSlots)
    return false;
  // 对应 `ChiseledBookShelfBlock.useItemOn`：按方块状态 `SLOT_OCCUPIED_PROPERTIES` 门控。
  if (propertyValue(state, kBookshelfSlotProps[static_cast<std::size_t>(slot)],
                    0) != 0)
    return false;
  // `addBook`：`bookshelfBlock.setItem(slot, itemStack.consumeAndReturn(1, player))`
  ItemStack book = *held;
  book.count = 1;
  const bool enchanted = book.is(Items::ENCHANTED_BOOK);
  shelf->items[static_cast<std::size_t>(slot)] = book;
  chiseledBookshelfUpdateState(world, pos, state, *shelf, slot);
  world.playSound(enchanted
                      ? "minecraft:block.chiseled_bookshelf.insert.enchanted"
                      : "minecraft:block.chiseled_bookshelf.insert",
                  SoundSource::Blocks, pos, 1.0f, 1.0f);
  storageSetChanged(world, pos, BlockEntityType::ChiseledBookshelf);
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

bool chiseledBookshelfUseWithoutItem(World &world, Pos pos,
                                     const BlockState &state,
                                     const BlockUseContext &ctx) {
  auto shelf = chiseledBookshelfEntityAt(world, pos);
  if (!shelf)
    return false;
  const int slot = hitSlotOf(ctx, state, 2, 3);
  if (slot < 0 || slot >= ChiseledBookShelfBlockEntity::kSlots)
    return false;
  // 对应 `ChiseledBookShelfBlock.useWithoutItem`：按方块状态 `SLOT_OCCUPIED_PROPERTIES` 门控。
  if (propertyValue(state, kBookshelfSlotProps[static_cast<std::size_t>(slot)],
                    0) == 0)
    return true; // 原版返回 CONSUME。
  const ItemStack retrieved = shelf->items[static_cast<std::size_t>(slot)];
  const bool enchanted = retrieved.is(Items::ENCHANTED_BOOK);
  shelf->items[static_cast<std::size_t>(slot)] = {};
  chiseledBookshelfUpdateState(world, pos, state, *shelf, slot);
  if (!retrieved.empty()) {
    if (!ctx.giveItem || !ctx.giveItem(retrieved))
      world.spawnItem(pos, retrieved);
  }
  world.playSound(enchanted
                      ? "minecraft:block.chiseled_bookshelf.pickup.enchanted"
                      : "minecraft:block.chiseled_bookshelf.pickup",
                  SoundSource::Blocks, pos, 1.0f, 1.0f);
  storageSetChanged(world, pos, BlockEntityType::ChiseledBookshelf);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity));
  return true;
}

// -------------------------------------------------------------------------
// `ShelfBlock` 侧链状态机与交互（`ShelfBlock.java` / `SideChainPartBlock.java`）
// -------------------------------------------------------------------------
enum class SideChainPart : std::uint8_t {
  Unconnected = 0,
  Right = 1,
  Center = 2,
  Left = 3,
};

constexpr int kMaxShelfChainLength = 3;

Direction shelfClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

Direction shelfCounterClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::West;
  case Direction::West:
    return Direction::South;
  case Direction::South:
    return Direction::East;
  case Direction::East:
    return Direction::North;
  default:
    return d;
  }
}

bool isShelfConnectable(const BlockState &state) {
  return state.block().blockEntityType() == BlockEntityType::Shelf &&
         state.hasProperty("powered") &&
         propertyValue(state, PropertyKind::Powered, 0) != 0;
}

SideChainPart shelfSideChainPart(const BlockState &state) {
  const auto val = propertyValue(state, PropertyKind::SideChain, 0);
  return val <= 3 ? static_cast<SideChainPart>(val) : SideChainPart::Unconnected;
}

bool sideChainIsConnected(SideChainPart p) noexcept {
  return p != SideChainPart::Unconnected;
}

bool sideChainConnectsTowards(SideChainPart p, SideChainPart endPart) noexcept {
  return p == SideChainPart::Center || p == endPart;
}

bool sideChainIsChainEnd(SideChainPart p) noexcept {
  return p != SideChainPart::Center;
}

SideChainPart sideChainWhenConnectedToRight(SideChainPart p) noexcept {
  switch (p) {
  case SideChainPart::Unconnected:
  case SideChainPart::Left:
    return SideChainPart::Left;
  case SideChainPart::Right:
  case SideChainPart::Center:
    return SideChainPart::Center;
  }
  return p;
}

SideChainPart sideChainWhenConnectedToLeft(SideChainPart p) noexcept {
  switch (p) {
  case SideChainPart::Unconnected:
  case SideChainPart::Right:
    return SideChainPart::Right;
  case SideChainPart::Center:
  case SideChainPart::Left:
    return SideChainPart::Center;
  }
  return p;
}

SideChainPart sideChainWhenDisconnectedFromRight(SideChainPart p) noexcept {
  switch (p) {
  case SideChainPart::Unconnected:
  case SideChainPart::Left:
    return SideChainPart::Unconnected;
  case SideChainPart::Right:
  case SideChainPart::Center:
    return SideChainPart::Right;
  }
  return p;
}

SideChainPart sideChainWhenDisconnectedFromLeft(SideChainPart p) noexcept {
  switch (p) {
  case SideChainPart::Unconnected:
  case SideChainPart::Right:
    return SideChainPart::Unconnected;
  case SideChainPart::Center:
  case SideChainPart::Left:
    return SideChainPart::Left;
  }
  return p;
}

void setShelfPart(World &world, Pos pos, SideChainPart newPart) {
  const BlockState state = world.getBlock(pos);
  if (state.block().blockEntityType() != BlockEntityType::Shelf)
    return;
  if (shelfSideChainPart(state) != newPart) {
    world.setBlock(
        pos,
        state.with(PropertyKind::SideChain, static_cast<std::uint8_t>(newPart)),
        3);
  }
}

std::vector<Pos> getAllShelvesConnectedTo(const World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  if (!isShelfConnectable(state))
    return {};
  const Direction facing = directionOf(state, Direction::North);
  const Direction leftDir = shelfClockWise(facing);
  const Direction rightDir = shelfCounterClockWise(facing);

  std::vector<Pos> leftList;
  for (int steps = 1; steps < kMaxShelfChainLength; ++steps) {
    const Pos step = Pos{0, 0, 0}.relative(leftDir);
    const Pos np{pos.x + step.x * steps, pos.y, pos.z + step.z * steps};
    const BlockState ns = world.getBlock(np);
    if (!isShelfConnectable(ns) || directionOf(ns, Direction::North) != facing)
      break;
    const SideChainPart part = shelfSideChainPart(ns);
    if (sideChainConnectsTowards(part, SideChainPart::Left))
      leftList.push_back(np);
    if (sideChainIsChainEnd(part))
      break;
  }

  std::vector<Pos> results;
  for (auto it = leftList.rbegin(); it != leftList.rend(); ++it)
    results.push_back(*it);
  results.push_back(pos);

  for (int steps = 1; steps < kMaxShelfChainLength; ++steps) {
    const Pos step = Pos{0, 0, 0}.relative(rightDir);
    const Pos np{pos.x + step.x * steps, pos.y, pos.z + step.z * steps};
    const BlockState ns = world.getBlock(np);
    if (!isShelfConnectable(ns) || directionOf(ns, Direction::North) != facing)
      break;
    const SideChainPart part = shelfSideChainPart(ns);
    if (sideChainConnectsTowards(part, SideChainPart::Right))
      results.push_back(np);
    if (sideChainIsChainEnd(part))
      break;
  }
  return results;
}

void updateShelfNeighborsAfterPoweringDown(World &world, Pos pos,
                                           const BlockState &state) {
  const Direction facing = directionOf(state, Direction::North);
  const Pos leftPos = pos.relative(shelfClockWise(facing));
  const Pos rightPos = pos.relative(shelfCounterClockWise(facing));
  const BlockState leftState = world.getBlock(leftPos);
  if (isShelfConnectable(leftState) &&
      directionOf(leftState, Direction::North) == facing) {
    setShelfPart(
        world, leftPos,
        sideChainWhenDisconnectedFromRight(shelfSideChainPart(leftState)));
  }
  const BlockState rightState = world.getBlock(rightPos);
  if (isShelfConnectable(rightState) &&
      directionOf(rightState, Direction::North) == facing) {
    setShelfPart(
        world, rightPos,
        sideChainWhenDisconnectedFromLeft(shelfSideChainPart(rightState)));
  }
}

void updateShelfSelfAndNeighborsOnPoweringUp(World &world, Pos pos,
                                             const BlockState &state,
                                             const BlockState &oldState) {
  if (!isShelfConnectable(state))
    return;
  const bool isGettingConnected = sideChainIsConnected(shelfSideChainPart(state));
  const bool hasBeenConnectedBefore =
      isShelfConnectable(oldState) &&
      sideChainIsConnected(shelfSideChainPart(oldState));
  if (isGettingConnected || hasBeenConnectedBefore)
    return;

  const Direction facing = directionOf(state, Direction::North);
  const Pos leftPos = pos.relative(shelfClockWise(facing));
  const Pos rightPos = pos.relative(shelfCounterClockWise(facing));
  const BlockState leftState = world.getBlock(leftPos);
  const BlockState rightState = world.getBlock(rightPos);

  const bool leftConnectable =
      isShelfConnectable(leftState) &&
      directionOf(leftState, Direction::North) == facing;
  const bool rightConnectable =
      isShelfConnectable(rightState) &&
      directionOf(rightState, Direction::North) == facing;

  const int existingChainOnLeft =
      leftConnectable
          ? static_cast<int>(getAllShelvesConnectedTo(world, leftPos).size())
          : 0;
  const int existingChainOnRight =
      rightConnectable
          ? static_cast<int>(getAllShelvesConnectedTo(world, rightPos).size())
          : 0;

  SideChainPart newPartForSelf = SideChainPart::Unconnected;
  int currentChainLength = 1;
  if (existingChainOnLeft > 0 &&
      currentChainLength + existingChainOnLeft <= kMaxShelfChainLength) {
    newPartForSelf = sideChainWhenConnectedToLeft(newPartForSelf);
    setShelfPart(world, leftPos,
                 sideChainWhenConnectedToRight(shelfSideChainPart(leftState)));
    currentChainLength += existingChainOnLeft;
  }
  if (existingChainOnRight > 0 &&
      currentChainLength + existingChainOnRight <= kMaxShelfChainLength) {
    newPartForSelf = sideChainWhenConnectedToRight(newPartForSelf);
    setShelfPart(world, rightPos,
                 sideChainWhenConnectedToLeft(shelfSideChainPart(rightState)));
  }
  setShelfPart(world, pos, newPartForSelf);
}

std::optional<BlockState> shelfGetStateForPlacement(World &world,
                                                    const Block &block,
                                                    const BlockPlaceContext &ctx) {
  BlockState placed =
      block.defaultState()
          .with("facing", directionName(opposite(ctx.horizontalFacing)))
          .with(PropertyKind::Powered,
                world.hasNeighborSignal(ctx.targetPos) ? std::uint8_t{1}
                                                       : std::uint8_t{0});
  if (block.isWaterloggedHost()) {
    const bool wet =
        fluidStateOf(world.getBlock(ctx.targetPos)).is(Fluids::water());
    placed = placed.with(PropertyKind::Waterlogged,
                         wet ? std::uint8_t{1} : std::uint8_t{0});
  }
  return placed;
}

void shelfOnPlace(World &world, Pos pos, const BlockState &state,
                  const BlockState &oldState, bool) {
  if (propertyValue(state, PropertyKind::Powered, 0) != 0) {
    updateShelfSelfAndNeighborsOnPoweringUp(world, pos, state, oldState);
  } else {
    updateShelfNeighborsAfterPoweringDown(world, pos, state);
  }
}

void shelfAffectNeighborsAfterRemoval(World &world, Pos pos,
                                      const BlockState &state, bool) {
  world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
  updateShelfNeighborsAfterPoweringDown(world, pos, state);
}

void shelfNeighborChanged(World &world, Pos pos, const BlockState &state,
                          const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(pos);
  const bool currentlyPowered =
      propertyValue(state, PropertyKind::Powered, 0) != 0;
  if (currentlyPowered != signal) {
    BlockState newState = state.with(
        PropertyKind::Powered, signal ? std::uint8_t{1} : std::uint8_t{0});
    if (!signal) {
      newState = newState.with(
          PropertyKind::SideChain,
          static_cast<std::uint8_t>(SideChainPart::Unconnected));
    }
    world.setBlock(pos, newState, 3);
    world.playSound(signal ? "minecraft:block.shelf.activate"
                           : "minecraft:block.shelf.deactivate",
                    SoundSource::Blocks, pos, 1.0f, 1.0f);
    world.gameEvent(
        signal ? GameEventId::BlockActivate : GameEventId::BlockDeactivate,
        pos, GameEventContext::of(newState));
  }
}

BlockState shelfUpdateShape(World &world, Pos pos, const BlockState &state,
                            Direction, Pos, const BlockState &) {
  if (state.hasProperty("waterlogged") &&
      propertyValue(state, PropertyKind::Waterlogged, 0) != 0) {
    world.scheduleFluidTick(pos, Fluids::water(), 5);
  }
  return state;
}

bool shelfItemEmitsInteractVibration(const ItemStack &stack) {
  if (stack.empty() || !stack.components)
    return true;
  if (const nbt::Tag *ue = stack.components->getExtra(ComponentId::UseEffects);
      ue && ue->isCompound()) {
    return nbt_util::getBool(*ue, "interact_vibrations").value_or(true);
  }
  return true;
}

// 对应 `Container.getMaxStackSize(ItemStack)`（`Container.java:35-41`）：
// 默认上限 99，按 `min(99, itemStack.maxStackSize())` 截断。
ItemStack clampShelfStack(ItemStack stack) {
  if (stack.empty())
    return {};
  const int limit = std::min(99, std::max(1, stack.maxStackSize()));
  if (stack.count > limit)
    stack.count = limit;
  return stack;
}

// 对应 `ShelfBlockEntity.setChanged(@Nullable Holder.Reference<GameEvent> event)`。
void shelfSetChanged(World &world, Pos pos, std::optional<GameEventId> event) {
  storageSetChanged(world, pos, BlockEntityType::Shelf);
  if (event) {
    world.gameEvent(*event, pos, GameEventContext::of(world.getBlock(pos)));
  }
}

} // namespace

bool shelfUseItemOnHand(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx, bool isOffHand) {
  auto shelf = shelfEntityAt(world, pos);
  if (!shelf || isOffHand)
    return false;
  // `ShelfBlock.getRows() == 1, getColumns() == 3`
  const int slot = hitSlotOf(ctx, state, 1, 3);
  if (slot < 0 || slot >= ShelfBlockEntity::kSlots)
    return false;
  auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity);
  const auto getHotbar = [&](int hotbarIdx) -> ItemStack {
    if (ctx.getHotbarSlot)
      return ctx.getHotbarSlot(hotbarIdx);
    if (player && hotbarIdx >= 0 && hotbarIdx <= 8)
      return player->getInventoryItem(hotbarIdx);
    return {};
  };
  const auto setHotbar = [&](int hotbarIdx, ItemStack stack) {
    if (ctx.setHotbarSlot) {
      ctx.setHotbarSlot(hotbarIdx, std::move(stack));
    } else if (player && hotbarIdx >= 0 && hotbarIdx <= 8) {
      player->setInventoryItem(hotbarIdx, std::move(stack));
    }
  };
  const bool hasHotbarAccess =
      (ctx.getHotbarSlot && ctx.setHotbarSlot) || player != nullptr;

  if (propertyValue(state, PropertyKind::Powered, 0) != 0) {
    if (!hasHotbarAccess)
      return true;
    const std::vector<Pos> connectedBlocks = getAllShelvesConnectedTo(world, pos);
    if (connectedBlocks.empty())
      return true;
    bool anySwapped = false;
    const int connectedCount = static_cast<int>(connectedBlocks.size());
    for (int shelfPartIndex = 0; shelfPartIndex < connectedCount;
         ++shelfPartIndex) {
      const Pos partPos =
          connectedBlocks[static_cast<std::size_t>(shelfPartIndex)];
      auto shelfPart = shelfEntityAt(world, partPos);
      if (!shelfPart)
        continue;
      for (int s = 0; s < ShelfBlockEntity::kSlots; ++s) {
        const int inventorySlot =
            9 - (connectedCount - shelfPartIndex) * ShelfBlockEntity::kSlots + s;
        if (inventorySlot < 0 || inventorySlot >= 9)
          continue;
        ItemStack hotbarStack = getHotbar(inventorySlot);
        ItemStack &shelfStack = shelfPart->items[static_cast<std::size_t>(s)];
        ItemStack removedShelfItem = std::move(shelfStack);
        shelfStack = clampShelfStack(hotbarStack);
        if (!hotbarStack.empty() || !removedShelfItem.empty()) {
          setHotbar(inventorySlot, std::move(removedShelfItem));
          anySwapped = true;
        }
      }
      // 对应 `ShelfBlock.swapHotbar`：`shelfPart.setChanged(GameEvent.ENTITY_INTERACT)`
      shelfSetChanged(world, partPos, GameEventId::EntityInteract);
    }
    if (anySwapped) {
      world.playSound("minecraft:block.shelf.multi_swap", SoundSource::Blocks,
                      pos, 1.0f, 1.0f);
    }
    return true;
  }

  // `ShelfBlock.swapSingleItem`（未通电）：整组按容器堆叠上限写入展示架，
  // 换出的物品放回当前选中快捷栏槽位；创造模式对空展示架格保留原手持堆叠副本。
  const ItemStack *held = heldOf(ctx);
  const ItemStack heldStack = held ? *held : ItemStack{};
  ItemStack &slotStack = shelf->items[static_cast<std::size_t>(slot)];
  ItemStack removedItem = std::move(slotStack);
  slotStack = clampShelfStack(heldStack);
  const ItemStack newInventoryItem =
      (ctx.creative && removedItem.empty()) ? heldStack : removedItem;

  const int selectedSlot =
      (ctx.selectedHotbarSlot >= 0 && ctx.selectedHotbarSlot <= 8)
          ? ctx.selectedHotbarSlot
          : (player ? std::clamp(player->selectedSlot, 0, 8) : 0);
  if (ctx.setHotbarSlot) {
    ctx.setHotbarSlot(selectedSlot, newInventoryItem);
  } else if (player) {
    player->setInventoryItem(selectedSlot, newInventoryItem);
  } else if (!newInventoryItem.empty() && ctx.giveItem) {
    (void)ctx.giveItem(newInventoryItem);
  }

  shelfSetChanged(
      world, pos,
      shelfItemEmitsInteractVibration(newInventoryItem)
          ? std::optional<GameEventId>(GameEventId::ItemInteractFinish)
          : std::nullopt);

  const bool itemRemoved = !removedItem.empty();
  if (itemRemoved) {
    world.playSound(heldStack.empty() ? "minecraft:block.shelf.take_item"
                                      : "minecraft:block.shelf.single_swap",
                    SoundSource::Blocks, pos, 1.0f, 1.0f);
    return true;
  }
  if (heldStack.empty())
    return false;
  world.playSound("minecraft:block.shelf.place_item", SoundSource::Blocks, pos,
                  1.0f, 1.0f);
  return true;
}

namespace {

bool shelfUseItemOn(World &world, Pos pos, const BlockState &state,
                    const BlockUseContext &ctx) {
  return shelfUseItemOnHand(world, pos, state, ctx, inferUseContextOffHand(ctx));
}

// -------------------------------------------------------------------------
// `DecoratedPotBlock.useItemOn` / `useWithoutItem`
// -------------------------------------------------------------------------
bool decoratedPotUseItemOn(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &ctx) {
  auto pot = decoratedPotEntityAt(world, pos);
  if (!pot)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held)
    return false;
  unpackDecoratedPotLoot(world, pos, *pot);
  // `!itemStack.isEmpty() && (potItem.isEmpty() ||
  //   ItemStack.isSameItemSameComponents(potItem, itemStack) &&
  //   potItem.getCount() < potItem.getMaxStackSize())`
  const ItemStack &potItem = pot->item;
  const bool canInsert =
      potItem.empty() ||
      (sameStack(potItem, *held) && potItem.count < potItem.maxStackSize());
  if (!canInsert)
    return false;
  if (potItem.empty()) {
    // `decoratedPot.setTheItem(awardedItem)`（`consumeAndReturn(1, player)`）
    ItemStack awarded = *held;
    awarded.count = 1;
    pot->item = awarded;
  } else {
    // `potItem.grow(1)`
    ++pot->item.count;
  }
  pot->wobble(world, pos, state, DecoratedPotWobbleStyle::Positive);
  const float pitchBend =
      static_cast<float>(pot->item.count) /
      static_cast<float>(std::max(1, pot->item.maxStackSize()));
  world.playSound("minecraft:block.decorated_pot.insert", SoundSource::Blocks,
                  pos, 1.0f, 0.7f + 0.5f * pitchBend);
  storageSetChanged(world, pos, BlockEntityType::DecoratedPot);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity));
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

bool decoratedPotUseWithoutItem(World &world, Pos pos, const BlockState &state,
                                const BlockUseContext &ctx) {
  if (auto pot = decoratedPotEntityAt(world, pos)) {
    world.playSound("minecraft:block.decorated_pot.insert_fail",
                    SoundSource::Blocks, pos, 1.0f, 1.0f);
    pot->wobble(world, pos, state, DecoratedPotWobbleStyle::Negative);
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(ctx.sourceEntity));
  }
  return true;
}

std::optional<BlockState>
decoratedPotGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  const bool wet = fluidStateOf(world.getBlock(ctx.targetPos)).is(Fluids::water());
  return block.defaultState()
      .with("facing", directionName(ctx.horizontalFacing))
      .with(PropertyKind::Waterlogged, static_cast<std::uint8_t>(wet ? 1 : 0))
      .with(PropertyKind::Cracked, std::uint8_t{0});
}

// -------------------------------------------------------------------------
// `EnderChestBlock.useWithoutItem`
// -------------------------------------------------------------------------
bool enderChestUseWithoutItem(World &world, Pos pos, const BlockState &state,
                              const BlockUseContext &ctx) {
  if (!enderChestEntityAt(world, pos))
    return false;
  const Pos abovePos = pos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);
  if (isRedstoneConductor(aboveState))
    return true;
  if (ctx.openContainer)
    ctx.openContainer(ctx.userData, pos, state);
  // 对应 `EnderChestBlock.useWithoutItem`：`PiglinAi.angerNearbyPiglins(serverLevel, player, true)`。
  if (auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity)) {
    PiglinAi::angerNearbyPiglins(world, *player, true);
  }
  return true;
}

// -------------------------------------------------------------------------
// `BellBlock`（放置 / 存活 / 形状更新 / 交互）
// -------------------------------------------------------------------------
Direction bellSupportDirection(const BlockState &state) {
  const std::string_view attachment = state.getView("attachment", "floor");
  if (attachment == "floor")
    return Direction::Down;
  if (attachment == "ceiling")
    return Direction::Up;
  return directionOf(state, Direction::North);
}

bool bellCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction connectionDir = bellSupportDirection(state);
  const Pos supportPos = pos.relative(connectionDir);
  const BlockState supportState = world.getBlock(supportPos);
  if (connectionDir == Direction::Up) {
    return faceSturdy(world, supportPos, supportState, Direction::Down,
                      SupportType::Center);
  }
  return faceSturdy(world, supportPos, supportState, opposite(connectionDir),
                    SupportType::Full);
}

std::optional<BlockState>
bellGetStateForPlacement(World &world, const Block &block,
                         const BlockPlaceContext &ctx) {
  const Direction clickedFace = ctx.clickedFace;
  const Pos pos = ctx.targetPos;
  const bool axisY =
      (clickedFace == Direction::Up || clickedFace == Direction::Down);
  if (axisY) {
    const BlockState state =
        block.defaultState()
            .with("attachment",
                  clickedFace == Direction::Down ? "ceiling" : "floor")
            .with("facing", directionName(ctx.horizontalFacing));
    if (bellCanSurvive(world, pos, state))
      return state;
  } else {
    const bool axisX =
        (clickedFace == Direction::East || clickedFace == Direction::West);
    const Pos westPos = pos.relative(Direction::West);
    const Pos eastPos = pos.relative(Direction::East);
    const Pos northPos = pos.relative(Direction::North);
    const Pos southPos = pos.relative(Direction::South);
    const bool doubleAttached =
        (axisX &&
         faceSturdy(world, westPos, world.getBlock(westPos), Direction::East,
                    SupportType::Full) &&
         faceSturdy(world, eastPos, world.getBlock(eastPos), Direction::West,
                    SupportType::Full)) ||
        (!axisX &&
         faceSturdy(world, northPos, world.getBlock(northPos),
                    Direction::South, SupportType::Full) &&
         faceSturdy(world, southPos, world.getBlock(southPos),
                    Direction::North, SupportType::Full));
    BlockState state =
        block.defaultState()
            .with("facing", directionName(opposite(clickedFace)))
            .with("attachment", doubleAttached ? "double_wall" : "single_wall");
    if (bellCanSurvive(world, pos, state))
      return state;
    const Pos belowPos = pos.relative(Direction::Down);
    const bool canAttachBelow = faceSturdy(
        world, belowPos, world.getBlock(belowPos), Direction::Up,
        SupportType::Full);
    state = state.with("attachment", canAttachBelow ? "floor" : "ceiling");
    if (bellCanSurvive(world, pos, state))
      return state;
  }
  return std::nullopt;
}

BlockState bellUpdateShape(World &world, Pos pos, const BlockState &state,
                           Direction directionToNeighbour, Pos neighbourPos,
                           const BlockState &neighbourState) {
  const std::string_view attachment = state.getView("attachment", "floor");
  const Direction connectedDirection = bellSupportDirection(state);
  if (connectedDirection == directionToNeighbour &&
      !bellCanSurvive(world, pos, state) && attachment != "double_wall") {
    return airState();
  }
  const Direction facing = directionOf(state, Direction::North);
  const auto axisOf = [](Direction d) {
    if (d == Direction::East || d == Direction::West)
      return 0;
    if (d == Direction::North || d == Direction::South)
      return 1;
    return 2;
  };
  if (axisOf(directionToNeighbour) == axisOf(facing)) {
    if (attachment == "double_wall" &&
        !faceSturdy(world, neighbourPos, neighbourState, directionToNeighbour,
                    SupportType::Full)) {
      return state.with("attachment", "single_wall")
          .with("facing", directionName(opposite(directionToNeighbour)));
    }
    if (attachment == "single_wall" &&
        opposite(connectedDirection) == directionToNeighbour &&
        faceSturdy(world, neighbourPos, neighbourState, facing,
                   SupportType::Full)) {
      return state.with("attachment", "double_wall");
    }
  }
  return state;
}

} // namespace

bool bellIsProperHit(const BlockState &state, Direction clickedFace,
                     double clickY) {
  if (clickedFace == Direction::Up || clickedFace == Direction::Down ||
      clickY > static_cast<double>(0.8124f)) {
    return false;
  }
  const Direction facing = directionOf(state);
  const auto sameAxis = [](Direction a, Direction b) {
    return (a == Direction::North || a == Direction::South) ==
           (b == Direction::North || b == Direction::South);
  };
  const std::string_view attachment = state.getView("attachment", "floor");
  if (attachment == "floor")
    return sameAxis(facing, clickedFace);
  if (attachment == "single_wall" || attachment == "double_wall")
    return !sameAxis(facing, clickedFace);
  if (attachment == "ceiling")
    return true;
  return false;
}

namespace {

bool bellUseWithoutItem(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  if (!bellIsProperHit(state, ctx.clickedFace, ctx.hitY))
    return false;
  return bellAttemptToRing(world, pos, state, ctx.clickedFace,
                           ctx.sourceEntity);
}

// -------------------------------------------------------------------------
// `CampfireBlock`（放置 / 形状更新 / 含水熄灭 / 交互 / 实体受伤）
// -------------------------------------------------------------------------
std::optional<BlockState>
campfireGetStateForPlacement(World &world, const Block &block,
                             const BlockPlaceContext &ctx) {
  const bool replacedWater =
      fluidStateOf(world.getBlock(ctx.targetPos)).is(Fluids::water());
  const bool signalFire =
      world.getBlock(ctx.targetPos.relative(Direction::Down))
          .is(Blocks::HAY_BLOCK);
  return block.defaultState()
      .with(PropertyKind::Waterlogged,
            static_cast<std::uint8_t>(replacedWater ? 1 : 0))
      .with(PropertyKind::SignalFire,
            static_cast<std::uint8_t>(signalFire ? 1 : 0))
      .with(PropertyKind::Lit, static_cast<std::uint8_t>(replacedWater ? 0 : 1))
      .with("facing", directionName(ctx.horizontalFacing));
}

BlockState campfireUpdateShape(World &world, Pos pos, const BlockState &state,
                               Direction direction, Pos,
                               const BlockState &neighbour) {
  if (propertyValue(state, PropertyKind::Waterlogged, 0) != 0)
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  if (direction == Direction::Down) {
    return state.with(
        PropertyKind::SignalFire,
        static_cast<std::uint8_t>(neighbour.is(Blocks::HAY_BLOCK) ? 1 : 0));
  }
  return state;
}

void campfireOnPlace(World &world, Pos pos, const BlockState &state,
                     const BlockState &oldState, bool) {
  if (propertyValue(state, PropertyKind::Waterlogged, 0) != 0 &&
      litOf(state)) {
    if (!oldState.sameBlock(state) ||
        propertyValue(oldState, PropertyKind::Waterlogged, 0) == 0 ||
        litOf(oldState)) {
      world.playSound("minecraft:entity.generic.extinguish_fire",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
    }
    world.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(state));
    world.setBlock(pos, state.with(PropertyKind::Lit, std::uint8_t{0}), 3);
  }
}

template <int Damage>
void campfireLivingEntityInside(World &world, Pos, const BlockState &state,
                                Entity &entity, InsideBlockEffectApplier &,
                                bool) {
  if (litOf(state) && entity.isLiving())
    entity.hurt(world, DamageKind::Fire, static_cast<float>(Damage));
}

// -------------------------------------------------------------------------
// `CampfireBlock.useItemOn`
// -------------------------------------------------------------------------
bool campfireUseItemOn(World &world, Pos pos, const BlockState &,
                       const BlockUseContext &ctx) {
  auto campfire = campfireEntityAt(world, pos);
  if (!campfire)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held || !held->item())
    return false;
  if (!world.recipes().matchCooking(RecipeKind::CampfireCooking, *held))
    return false;
  ItemStack stack = *held;
  if (campfire->placeFood(world, pos, stack, ctx.creative, ctx.sourceEntity)) {
    if (!ctx.creative && ctx.consumeHeldItem)
      *ctx.consumeHeldItem = true;
    return true;
  }
  // 有效烤制输入但营火已满 4 格：对应原版 InteractionResult.CONSUME（不放置方块也不消耗物品）。
  return true;
}

// -------------------------------------------------------------------------
// `BeehiveBlock`：取蜜/剪蜜脾交互与火邻接驱散
// -------------------------------------------------------------------------
void beehiveDropHoneycomb(World &world, Pos pos, const BlockState &state,
                          const ItemStack &tool, Entity *sourceEntity) {
  if (const LootTable *table =
          world.lootTables().find("minecraft:harvest/beehive")) {
    LootParams params;
    params.world = &world;
    params.origin = Vec3{static_cast<double>(pos.x) + 0.5,
                         static_cast<double>(pos.y) + 0.5,
                         static_cast<double>(pos.z) + 0.5};
    params.blockState = state;
    params.blockEntity = world.getBlockEntity(pos).get();
    params.interactingEntity = sourceEntity;
    params.thisEntity = sourceEntity;
    params.tool = &tool;
    if (const auto *player = dynamic_cast<const ServerPlayer *>(sourceEntity)) {
      params.luck = static_cast<float>(
          player->attributes().getValue(AttributeId::Luck));
    }
    for (const ItemStack &drop : table->getRandomItems(params)) {
      if (!drop.empty())
        world.spawnItem(pos, drop);
    }
  } else if (world.lootTables().empty()) {
    // 离线单测未加载 `assets/loot26_1/` 时的原版默认等价回退（3 个蜜脾）。
    world.spawnItem(pos, itemStack(Items::HONEYCOMB, 3));
  }
}

} // namespace

bool beehiveUseItemOnHand(World &world, Pos pos, const BlockState &state,
                          const BlockUseContext &ctx, bool isOffHand) {
  const int honeyLevel = propertyValue(state, PropertyKind::HoneyLevel, 0);
  if (honeyLevel < 5)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held || !held->item())
    return false;

  auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity);
  const int mainSlot =
      (ctx.selectedHotbarSlot >= 0 && ctx.selectedHotbarSlot <= 8)
          ? ctx.selectedHotbarSlot
          : (player ? std::clamp(player->selectedSlot, 0, 8) : 0);
  const bool canMutateHand =
      isOffHand ? (player != nullptr)
                : ((ctx.getHotbarSlot && ctx.setHotbarSlot) ||
                   player != nullptr);
  const auto readHand = [&]() -> ItemStack {
    if (isOffHand)
      return player ? player->getInventoryItem(40) : ItemStack{};
    if (ctx.getHotbarSlot)
      return ctx.getHotbarSlot(mainSlot);
    return player ? player->getInventoryItem(mainSlot) : ItemStack{};
  };
  const auto writeHand = [&](ItemStack next) {
    if (isOffHand) {
      if (player)
        player->setInventoryItem(40, std::move(next));
      return;
    }
    if (ctx.setHotbarSlot) {
      ctx.setHotbarSlot(mainSlot, std::move(next));
    } else if (player) {
      player->setInventoryItem(mainSlot, std::move(next));
    }
  };

  bool hiveEmptied = false;
  if (held->is(Items::SHEARS)) {
    beehiveDropHoneycomb(world, pos, state, *held, ctx.sourceEntity);
    world.playSound("minecraft:block.beehive.shear", SoundSource::Blocks, pos,
                    1.0f, 1.0f);
    if (!ctx.creative && canMutateHand) {
      ItemStack shears = readHand();
      if (!shears.empty() && shears.is(Items::SHEARS)) {
        shears.hurtAndBreak(1, false, &world.random);
        writeHand(std::move(shears));
      }
    }
    world.gameEvent(GameEventId::Shear, pos,
                    GameEventContext::of(ctx.sourceEntity, state));
    hiveEmptied = true;
  } else if (held->is(Items::GLASS_BOTTLE)) {
    const ItemStack honeyBottle = itemStack(Items::HONEY_BOTTLE, 1);
    auto giveOrDropHoney = [&](const ItemStack &stack) {
      if (ctx.giveItem) {
        if (ctx.giveItem(stack))
          return;
      } else if (player) {
        for (int i = 0; i <= 35; ++i) {
          const ItemStack &slot = player->getInventoryItem(i);
          if (!slot.empty() && slot.isSameItemSameComponents(stack) &&
              slot.count + stack.count <= slot.maxStackSize()) {
            ItemStack merged = slot;
            merged.count += stack.count;
            player->setInventoryItem(i, std::move(merged));
            return;
          }
        }
        for (int i = 0; i <= 35; ++i) {
          if (player->getInventoryItem(i).empty()) {
            player->setInventoryItem(i, stack);
            return;
          }
        }
      }
      if (player) {
        world.spawnItemAt(
            Vec3{player->position.x,
                 player->position.y + player->eyeHeight() - 0.3,
                 player->position.z},
            stack);
      } else {
        world.spawnItem(pos, stack);
      }
    };
    if (canMutateHand) {
      ItemStack bottleStack = readHand();
      if (bottleStack.empty() || !bottleStack.is(Items::GLASS_BOTTLE))
        bottleStack = *held;
      --bottleStack.count;
      if (bottleStack.count <= 0) {
        // 对应 `BeehiveBlock.useItemOn`：`itemStack.isEmpty()` 时直接把当前交互手槽位替换为蜂蜜瓶。
        writeHand(honeyBottle);
      } else {
        writeHand(std::move(bottleStack));
        giveOrDropHoney(honeyBottle);
      }
    } else {
      giveOrDropHoney(honeyBottle);
      if (ctx.consumeHeldItem)
        *ctx.consumeHeldItem = true;
    }
    world.playSound("minecraft:item.bottle.fill", SoundSource::Blocks, pos,
                    1.0f, 1.0f);
    world.gameEvent(GameEventId::FluidPickup, pos,
                    GameEventContext::of(ctx.sourceEntity, state));
    hiveEmptied = true;
  }

  if (!hiveEmptied)
    return false;

  const BlockState resetState =
      state.with(PropertyKind::HoneyLevel, std::uint8_t{0});
  world.setBlock(pos, resetState, 3);
  if (!BeehiveBlockEntity::isSedated(world, pos)) {
    if (auto hive = beehiveEntityAt(world, pos)) {
      auto *attacker = dynamic_cast<LivingEntity *>(ctx.sourceEntity);
      if (!hive->isEmpty()) {
        hive->angerNearbyBees(world, pos, nullptr);
      }
      hive->emptyAllLivingFromHive(world, pos, resetState, attacker,
                                   BeeReleaseStatus::Emergency);
    }
  }
  return true;
}

namespace {

bool beehiveUseItemOn(World &world, Pos pos, const BlockState &state,
                      const BlockUseContext &ctx) {
  return beehiveUseItemOnHand(world, pos, state, ctx,
                              inferUseContextOffHand(ctx));
}

BlockState beehiveUpdateShape(World &world, Pos pos, const BlockState &state,
                              Direction, Pos neighborPos,
                              const BlockState &) {
  if (isHiveFireBlock(world.getBlock(neighborPos))) {
    if (auto hive = beehiveEntityAt(world, pos)) {
      hive->emptyAllLivingFromHive(world, pos, state, nullptr,
                                   BeeReleaseStatus::Emergency);
    }
  }
  return state;
}

bool isBeehiveEmergencyExplosionSource(const Entity *source) noexcept {
  if (!source)
    return false;
  const std::string_view id = source->typeName();
  return id == "minecraft:tnt" || id == "minecraft:creeper" ||
         id == "minecraft:wither_skull" || id == "minecraft:wither" ||
         id == "minecraft:tnt_minecart";
}

void beehiveOnExplosionHit(World &world, Pos pos, const BlockState &state,
                           const ExplosionHitContext &ctx) {
  auto hive = beehiveEntityAt(world, pos);
  if (hive && !state.isAir() &&
      ctx.interaction == ExplosionBlockInteraction::Destroy &&
      isBeehiveEmergencyExplosionSource(ctx.sourceEntity)) {
    hive->emptyAllLivingFromHive(world, pos, state, nullptr,
                                 BeeReleaseStatus::Emergency);
  }
  defaultExplosionDestroy(world, pos, state, ctx);
  if (hive) {
    hive->angerNearbyBees(world, pos, nullptr);
  }
}

// -------------------------------------------------------------------------

// `SpawnEggItem.useOn` 的刷怪笼分支（`level.getBlockEntity(pos) instanceof Spawner`）：
// 把 `SpawnData.entity.id` 换成刷怪蛋的实体类型，非创造模式消耗 1 个，并标脏。
std::string spawnerEggEntityType(const ItemStack &stack) {
  if (stack.empty() || stack.item()->spawnEntityType().empty() ||
      itemIsComponentRemoved(stack, "minecraft:entity_data"))
    return {};
  if (stack.components) {
    if (const nbt::Tag *ed = stack.components->getExtra(ComponentId::EntityData)) {
      const auto id = nbt_util::getString(*ed, "id");
      if (!id || id->empty())
        return {};
      const std::string typeId = canonicalName(std::string(*id));
      return findEntityTypeIndex(typeId) ? typeId : std::string{};
    }
  }
  return std::string(stack.item()->spawnEntityType());
}

bool spawnerUseItemOn(World &world, Pos pos, const BlockState &,
                      const BlockUseContext &ctx) {
  auto spawner = spawnerEntityAt(world, pos);
  if (!spawner)
    return false;
  const ItemStack *held = heldOf(ctx);
  const std::string typeId = held ? spawnerEggEntityType(*held) : std::string{};
  if (typeId.empty())
    return false;
  // `SpawnEggItem.useOn`：`!serverLevel.isSpawnerBlockEnabled()` 时直接 FAIL，
  // 不改写刷怪笼也不消耗物品。
  if (!world.rules.spawnerBlocksWork)
    return false;
  spawner->setEntityId(typeId);
  storageSetChanged(world, pos, BlockEntityType::MobSpawner);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity));
  if (!ctx.creative && ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

// `TrialSpawnerBlockEntity` 的刷怪蛋交互（`SpawnEggItem.useOn` 的
// `instanceof Spawner` 分支 + `TrialSpawner.overrideEntityToSpawn`）。
bool trialSpawnerUseItemOn(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &ctx) {
  auto spawner = trialSpawnerEntityAt(world, pos);
  if (!spawner)
    return false;
  const ItemStack *held = heldOf(ctx);
  const std::string typeId = held ? spawnerEggEntityType(*held) : std::string{};
  if (typeId.empty())
    return false;
  // `SpawnEggItem.useOn`：`!serverLevel.isSpawnerBlockEnabled()` 时 FAIL。
  if (!world.rules.spawnerBlocksWork)
    return false;
  spawner->overrideEntityToSpawn(typeId);
  // 对应 `TrialSpawner.overrideEntityToSpawn`：先置为 `inactive`，由下一次
  // 状态机刻自行转入 `waiting_for_players`。
  BlockState updated =
      state.with(PropertyKind::TrialSpawnerState,
                 static_cast<std::uint8_t>(TrialSpawnerState::Inactive));
  world.setBlock(pos, updated, 3);
  spawner->cachedState = updated;
  storageSetChanged(world, pos, BlockEntityType::TrialSpawner);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity));
  if (!ctx.creative && ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

// `BrushableBlock`：刷子交互与重置/下落计划刻
// -------------------------------------------------------------------------
bool brushableUseItemOn(World &world, Pos pos, const BlockState &,
                        const BlockUseContext &ctx) {
  auto brushable = brushableEntityAt(world, pos);
  if (!brushable)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held || !held->item() ||
      held->item()->behavior() != ItemBehaviorKind::Brush)
    return false;
  brushable->brush(world, pos, dynamic_cast<ServerPlayer *>(ctx.sourceEntity),
                   ctx.clickedFace, *held);
  return true;
}

void brushableBlockOnPlace(World &world, Pos pos, const BlockState &state,
                           const BlockState &, bool) {
  world.scheduleTick(pos, state.block(), 2);
}

BlockState brushableBlockUpdateShape(World &world, Pos pos,
                                     const BlockState &state, Direction, Pos,
                                     const BlockState &) {
  world.scheduleTick(pos, state.block(), 2);
  return state;
}

bool brushableBelowIsFree(const World &world, const BlockState &below) {
  return below.isAir() ||
         world.hasBlockTag(below, "minecraft:fire").value_or(false) ||
         below.block().isLiquid() || below.block().metadata().replaceable;
}

void brushableBlockTick(World &world, Pos pos, const BlockState &state,
                        Random &) {
  if (auto brushable = brushableEntityAt(world, pos))
    brushable->checkReset(world, pos);
  if (pos.y >= world.minY() &&
      brushableBelowIsFree(world, world.getBlock(pos.relative(Direction::Down)))) {
    if (FallingBlockEntity *falling =
            FallingBlockEntity::fall(world, pos, state)) {
      falling->cancelDrop = true;
    }
  }
}

} // namespace

namespace {

bool isCommandBlockBlock(const Block &block) {
  return &block == &Blocks::COMMAND_BLOCK ||
         &block == &Blocks::REPEATING_COMMAND_BLOCK ||
         &block == &Blocks::CHAIN_COMMAND_BLOCK;
}

CommandBlockMode commandBlockModeOf(const BlockState &state) {
  if (state.is(Blocks::REPEATING_COMMAND_BLOCK))
    return CommandBlockMode::Auto;
  if (state.is(Blocks::CHAIN_COMMAND_BLOCK))
    return CommandBlockMode::Sequence;
  return CommandBlockMode::Redstone;
}

float commandBlockYaw(Direction direction) {
  // 对应 Direction.toYRot()：南 0 / 西 90 / 北 180 / 东 -90；竖直朝向取 0。
  switch (direction) {
  case Direction::South:
    return 0.0f;
  case Direction::West:
    return 90.0f;
  case Direction::North:
    return 180.0f;
  case Direction::East:
    return -90.0f;
  default:
    return 0.0f;
  }
}

void executeCommandChain(World &world, Pos start, Direction direction);

void executeCommandBlock(World &world, Pos pos, const BlockState &state,
                         CommandBlockEntity &be, bool commandSet) {
  if (commandSet)
    be.performCommand(world);
  else
    be.successCount = 0;
  executeCommandChain(world, pos, directionOf(state));
}

// CommandBlock.executeChain：沿 facing 逐格前进，最多 maxCommandChainLength 步。
void executeCommandChain(World &world, Pos start, Direction direction) {
  Pos pos = start;
  int maxIterations = world.rules.maxCommandChainLength;
  while (maxIterations-- > 0) {
    pos = pos.relative(direction);
    const BlockState state = world.getBlock(pos);
    if (!state.is(Blocks::CHAIN_COMMAND_BLOCK))
      break;
    auto be = commandBlockEntityAt(world, pos);
    if (!be || be->mode(world, pos) != CommandBlockMode::Sequence)
      break;
    if (be->powered || be->automatic) {
      if (be->markConditionMet(world, pos)) {
        if (!be->performCommand(world))
          break;
        world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
      } else if (be->isConditional(world, pos)) {
        be->successCount = 0;
      }
    }
    direction = directionOf(state);
  }
}

} // namespace

CommandBlockMode CommandBlockEntity::mode(const World &world, Pos pos) const {
  return commandBlockModeOf(world.getBlock(pos));
}

bool CommandBlockEntity::isConditional(const World &world, Pos pos) const {
  const BlockState state = world.getBlock(pos);
  return propertyValue(state, PropertyKind::Conditional, 0) != 0;
}

bool CommandBlockEntity::markConditionMet(World &world, Pos worldPos) {
  conditionMet = true;
  if (!isConditional(world, worldPos))
    return conditionMet;
  const Direction facing = directionOf(world.getBlock(worldPos));
  const Pos back = worldPos.relative(opposite(facing));
  const BlockState backState = world.getBlock(back);
  if (isCommandBlockBlock(backState.block())) {
    auto other = commandBlockEntityAt(world, back);
    conditionMet = other && other->successCount > 0;
  } else {
    conditionMet = false;
  }
  return conditionMet;
}

bool CommandBlockEntity::performCommand(World &world) {
  // BaseCommandBlock.performCommand 的同刻去重（先于命令方块开关判断）。
  if (world.gameTime() == lastExecution)
    return false;
  // 原版彩蛋：命令文本恰为 "Searge"（忽略大小写），不依赖 command_blocks_work。
  {
    constexpr std::string_view kSearge = "Searge";
    bool isSearge = command.size() == kSearge.size();
    for (std::size_t i = 0; isSearge && i < command.size(); ++i) {
      char c = command[i];
      if (c >= 'A' && c <= 'Z')
        c = static_cast<char>(c - 'A' + 'a');
      char d = kSearge[i];
      if (d >= 'A' && d <= 'Z')
        d = static_cast<char>(d - 'A' + 'a');
      isSearge = c == d;
    }
    if (isSearge) {
      lastOutput = nbt::Tag::makeString("#itzlipofutzli");
      successCount = 1;
      return true;
    }
  }
  successCount = 0;
  // 对齐 `BaseCommandBlock.performCommand`：仅常规命令分派受 `command_blocks_work` 门控，
  // 关闭时仍清零 `successCount`、更新 `lastExecution` 并返回 true 以继续遍历后续链式方块。
  if (world.rules.commandBlocksWork && !command.empty()) {
    lastOutput.reset();
    if (world.commandBlockExecutor) {
      CommandBlockExecution out;
      const Vec3 center{pos.x + 0.5,
                        static_cast<double>(pos.y) + 0.5,
                        pos.z + 0.5};
      const Direction facing = directionOf(world.getBlock(pos));
      if (world.commandBlockExecutor(world, center, commandBlockYaw(facing),
                                     command, 2, out)) {
        successCount = out.successCount;
        if (trackOutput && out.hasLastOutput)
          lastOutput = nbt::Tag::makeString(out.lastOutput);
      }
    }
  }
  if (updateLastExecution)
    lastExecution = world.gameTime();
  else
    lastExecution = -1;
  return true;
}

void CommandBlockEntity::setAutomatic(World &world, Pos pos, bool value) {
  const bool previous = automatic;
  automatic = value;
  if (!previous && value && !powered &&
      mode(world, pos) != CommandBlockMode::Sequence) {
    markConditionMet(world, pos);
    world.scheduleTick(pos, BlockRef(world.getBlock(pos).block()), 1);
  }
}

void CommandBlockEntity::onModeSwitch(World &world, Pos pos) {
  // Matches CommandBlockEntity.onModeSwitch (CommandBlockEntity.java:115-128).
  const CommandBlockMode newMode = mode(world, pos);
  if (newMode == CommandBlockMode::Auto && (powered || automatic)) {
    const BlockState state = world.getBlock(pos);
    if (isCommandBlockBlock(state.block())) {
      markConditionMet(world, pos);
      world.scheduleTick(pos, BlockRef(state.block()), 1);
    }
  }
}

namespace storage_detail {

void jukeboxApplyItemChange(World &world, Pos pos, const BlockState &state,
                            JukeboxBlockEntity &jukebox, ItemStack newItem,
                            bool forRemoval) {
  const bool wasPlaying = jukebox.isPlaying();
  jukebox.item = std::move(newItem);
  const bool itemWasInserted = !jukebox.item.empty();
  const std::string songId =
      itemWasInserted ? JukeboxBlockEntity::songIdOf(jukebox.item)
                      : std::string{};
  const auto song =
      songId.empty() ? std::nullopt : findJukeboxSongDefinition(songId);

  BlockState updatedState = state;
  if (forRemoval) {
    updatedState = state.with(PropertyKind::HasRecord,
                              static_cast<std::uint8_t>(itemWasInserted ? 1 : 0));
    jukebox.cachedState = updatedState;
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(updatedState));
  } else if (world.getBlock(pos) == state) {
    updatedState = state.with(PropertyKind::HasRecord,
                              static_cast<std::uint8_t>(itemWasInserted ? 1 : 0));
    world.setBlock(pos, updatedState, 2);
    jukebox.cachedState = updatedState;
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(updatedState));
  }

  if (itemWasInserted && song) {
    jukebox.playSong();
    if (song->registryId >= 0) {
      world.levelEvent(LevelEvents::SOUND_PLAY_JUKEBOX_SONG, pos,
                       song->registryId);
    }
    world.updateNeighborsAt(pos, BlockRef(updatedState.block()));
    storageSetChanged(world, pos, BlockEntityType::Jukebox);
  } else {
    jukebox.stopSong();
    if (wasPlaying) {
      world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                      GameEventContext::of(updatedState));
      world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
      world.updateNeighborsAt(pos, BlockRef(updatedState.block()));
      if (!forRemoval)
        storageSetChanged(world, pos, BlockEntityType::Jukebox);
    }
  }
}

void commandBlockOnAttach(World &world, BlockEntity &be) {
  auto &cmd = static_cast<CommandBlockEntity &>(be);
  // 对应 loadAdditional / newBlockEntity 里的 setAutomatic(...)：false -> true
  // 且未通电时调用 scheduleTick()，后者先 markConditionMet()。
  if (!cmd.automatic || cmd.powered)
    return;
  cmd.markConditionMet(world, be.pos);
  world.scheduleTick(be.pos, BlockRef(world.getBlock(be.pos).block()), 1);
}

void commandBlockOnPlace(World &world, Pos pos, const BlockState &state,
                         const BlockState &oldState, bool) {
  if (oldState.sameBlock(state))
    return;
  // World::setBlock 先回调 onPlace、之后才 ensureBlockEntity，因此放置循环
  // 命令方块时这里通常还没有 BE：先按方块状态排刻，BE 创建后首刻即可执行。
  if (state.is(Blocks::REPEATING_COMMAND_BLOCK))
    world.scheduleTick(pos, BlockRef(state.block()), 1);
  auto be = commandBlockEntityAt(world, pos);
  if (!be)
    return;
  // CommandBlock.setPlacedBy：setAutomatic(this.automatic) + setPoweredAndUpdate(...)。
  if (!be->automatic)
    be->setAutomatic(world, pos, state.is(Blocks::REPEATING_COMMAND_BLOCK));
  commandBlockNeighborChanged(world, pos, state, BlockRef(state.block()), false);
}

void commandBlockNeighborChanged(World &world, Pos pos, const BlockState &state,
                                 const BlockRef &, bool) {
  auto be = commandBlockEntityAt(world, pos);
  if (!be)
    return;
  const bool powered = world.hasNeighborSignal(pos);
  if (powered == be->powered)
    return;
  be->powered = powered;
  if (!powered)
    return;
  // CommandBlock.setPoweredAndUpdate：自动（循环）或链式方块在上升沿不排刻。
  if (be->automatic || be->mode(world, pos) == CommandBlockMode::Sequence)
    return;
  be->markConditionMet(world, pos);
  world.scheduleTick(pos, BlockRef(state.block()), 1);
}

void commandBlockTick(World &world, Pos pos, const BlockState &state,
                      Random &) {
  auto be = commandBlockEntityAt(world, pos);
  if (!be)
    return;
  const bool commandSet = !be->command.empty();
  const CommandBlockMode mode = be->mode(world, pos);
  const bool wasConditionMet = be->conditionMet;
  if (mode == CommandBlockMode::Auto) {
    be->markConditionMet(world, pos);
    if (wasConditionMet)
      executeCommandBlock(world, pos, state, *be, commandSet);
    else if (be->isConditional(world, pos))
      be->successCount = 0;
    if (be->powered || be->automatic)
      world.scheduleTick(pos, BlockRef(state.block()), 1);
  } else if (mode == CommandBlockMode::Redstone) {
    if (wasConditionMet)
      executeCommandBlock(world, pos, state, *be, commandSet);
    else if (be->isConditional(world, pos))
      be->successCount = 0;
  }
  world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
}

std::optional<BlockState>
commandBlockGetStateForPlacement(World &, const Block &block,
                                 const BlockPlaceContext &ctx) {
  const Direction facing =
      opposite(placementDirections(ctx)[0]);
  return block.defaultState().with("facing", directionName(facing));
}

void commandBlockSetPlacedBy(World &world, Pos pos, const BlockState &state) {
  auto be = commandBlockEntityAt(world, pos);
  if (!be)
    return;
  be->trackOutput = world.rules.sendCommandFeedback;
  be->setAutomatic(world, pos, state.is(Blocks::REPEATING_COMMAND_BLOCK));
  const bool powered = world.hasNeighborSignal(pos);
  if (powered != be->powered) {
    be->powered = powered;
    if (powered && !be->automatic &&
        be->mode(world, pos) != CommandBlockMode::Sequence) {
      be->markConditionMet(world, pos);
      world.scheduleTick(pos, BlockRef(state.block()), 1);
    }
  }
}

std::optional<BlockState> jigsawGetStateForPlacement(World &,
                                                     const Block &block,
                                                     const BlockPlaceContext &ctx) {
  const Direction front = ctx.clickedFace;
  const Direction top = (front == Direction::Up || front == Direction::Down)
                            ? opposite(ctx.horizontalFacing)
                            : Direction::Up;
  const std::string orientation =
      (front == Direction::Up || front == Direction::Down)
          ? (std::string(directionName(front)) + "_" +
             std::string(directionName(top)))
          : (std::string(directionName(front)) + "_up");
  return block.defaultState().with("orientation", orientation);
}

bool gameMasterUseWithoutItem(World &world, Pos pos, const BlockState &,
                              const BlockUseContext &ctx) {
  return ctx.creative && world.getBlockEntity(pos) != nullptr;
}

} // namespace storage_detail

void tickBrushableBlock(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  if (state.is(Blocks::SUSPICIOUS_SAND) || state.is(Blocks::SUSPICIOUS_GRAVEL))
    brushableBlockTick(world, pos, state, world.random);
}


// Editor reservations are transient and start when the session opens a sign.
void trackSignEditor(World &world, const std::shared_ptr<SignBlockEntity> &sign) {
  if (!sign->playerWhoMayEdit)
    return;
  auto &manager = world.blockEntityTickers();
  const auto matches = [&sign](const GenericBlockEntityTicker &ticker) {
    return ticker.entity.lock() == sign;
  };
  if (std::ranges::any_of(manager.genericBlockEntityTickers, matches) ||
      std::ranges::any_of(manager.pendingGenericBlockEntityTickers_, matches))
    return;
  auto &tickers = manager.tickingGenericBlockEntities_
                      ? manager.pendingGenericBlockEntityTickers_
                      : manager.genericBlockEntityTickers;
  tickers.push_back({sign, sign->pos,
                     [](World &level, Pos pos, const BlockState &, BlockEntity &be) {
                       clearInvalidSignEditor(level, pos,
                                              static_cast<SignBlockEntity &>(be));
                     }});
}



// ===========================================================================
// 注册期绑定：把上面这些回调挂到 Block 行为表
// ===========================================================================
namespace detail {

void bindStorageBlockInteractions(Block &block) {
  auto &i = block.interactionBehaviours_;
  const std::string_view name = block.name();
  auto endsWith = [](std::string_view value, std::string_view suffix) {
    return value.size() >= suffix.size() &&
           value.substr(value.size() - suffix.size()) == suffix;
  };
  const BlockEntityType type = block.blockEntityType();
  switch (type) {
  case BlockEntityType::Sign:
  case BlockEntityType::HangingSign:
    i.useItemOn = &signUseItemOn;
    i.useWithoutItem = &signUseWithoutItem;
    break;
  case BlockEntityType::Jukebox:
    i.useItemOn = &jukeboxUseItemOn;
    i.useWithoutItem = &jukeboxUseWithoutItem;
    block.behaviours_.affectNeighborsAfterRemoval =
        [](World &world, Pos pos, const BlockState &state, bool) {
          world.updateNeighbourForOutputSignal(pos, state.block());
        };
    break;
  case BlockEntityType::Lectern:
    i.useItemOn = &lecternUseItemOn;
    i.useWithoutItem = &lecternUseWithoutItem;
    i.getStateForPlacement = &lecternGetStateForPlacement;
    block.behaviours_.tick = &lecternTick;
    block.behaviours_.affectNeighborsAfterRemoval =
        &lecternAffectNeighborsAfterRemoval;
    break;
  case BlockEntityType::ChiseledBookshelf:
    i.useItemOn = &chiseledBookshelfUseItemOn;
    i.useWithoutItem = &chiseledBookshelfUseWithoutItem;
    block.behaviours_.affectNeighborsAfterRemoval =
        [](World &world, Pos pos, const BlockState &state, bool) {
          world.updateNeighbourForOutputSignal(pos, state.block());
        };
    break;
  case BlockEntityType::Shelf:
    if (endsWith(name, "_shelf")) {
      i.useItemOn = &shelfUseItemOn;
      i.getStateForPlacement = &shelfGetStateForPlacement;
      block.behaviours_.onPlace = &shelfOnPlace;
      block.behaviours_.affectNeighborsAfterRemoval =
          &shelfAffectNeighborsAfterRemoval;
      block.behaviours_.neighborChanged = &shelfNeighborChanged;
      block.behaviours_.updateShape = &shelfUpdateShape;
    }
    break;
  case BlockEntityType::DecoratedPot:
    i.useItemOn = &decoratedPotUseItemOn;
    i.useWithoutItem = &decoratedPotUseWithoutItem;
    i.getStateForPlacement = &decoratedPotGetStateForPlacement;
    block.behaviours_.affectNeighborsAfterRemoval =
        [](World &world, Pos pos, const BlockState &state, bool) {
          world.updateNeighbourForOutputSignal(pos, state.block());
        };
    break;
  case BlockEntityType::EnderChest:
    i.useWithoutItem = &enderChestUseWithoutItem;
    break;
  case BlockEntityType::Bell:
    i.useWithoutItem = &bellUseWithoutItem;
    i.getStateForPlacement = &bellGetStateForPlacement;
    i.canSurvive = &bellCanSurvive;
    block.behaviours_.updateShape = &bellUpdateShape;
    break;
  case BlockEntityType::Campfire:
    i.useItemOn = &campfireUseItemOn;
    i.getStateForPlacement = &campfireGetStateForPlacement;
    block.behaviours_.updateShape = &campfireUpdateShape;
    block.behaviours_.onPlace = &campfireOnPlace;
    block.entityBehaviours_.entityInside =
        (&block == &Blocks::SOUL_CAMPFIRE)
            ? &campfireLivingEntityInside<2>
            : &campfireLivingEntityInside<1>;
    break;
  case BlockEntityType::Beehive:
    i.useItemOn = &beehiveUseItemOn;
    block.behaviours_.updateShape = &beehiveUpdateShape;
    block.entityBehaviours_.onExplosionHit = &beehiveOnExplosionHit;
    break;
  case BlockEntityType::MobSpawner:
    i.useItemOn = &spawnerUseItemOn;
    break;
  case BlockEntityType::TrialSpawner:
    i.useItemOn = &trialSpawnerUseItemOn;
    break;
  case BlockEntityType::Vault:
    i.useItemOn = &storage_detail::vaultUseItemOn;
    break;
  case BlockEntityType::BrushableBlock:
    i.useItemOn = &brushableUseItemOn;
    block.behaviours_.onPlace = &brushableBlockOnPlace;
    block.behaviours_.updateShape = &brushableBlockUpdateShape;
    block.behaviours_.tick = &brushableBlockTick;
    break;
  case BlockEntityType::CreakingHeart:
    i.getStateForPlacement = &storage_detail::creakingHeartGetStateForPlacement;
    i.playerWillDestroy = &storage_detail::creakingHeartPlayerWillDestroy;
    block.behaviours_.updateShape = &storage_detail::creakingHeartUpdateShape;
    block.behaviours_.tick = &storage_detail::creakingHeartTick;
    block.behaviours_.affectNeighborsAfterRemoval =
        &storage_detail::creakingHeartAffectNeighborsAfterRemoval;
    block.entityBehaviours_.onExplosionHit =
        &storage_detail::creakingHeartOnExplosionHit;
    break;
  case BlockEntityType::CommandBlock:
    i.useWithoutItem = &storage_detail::gameMasterUseWithoutItem;
    i.getStateForPlacement = &storage_detail::commandBlockGetStateForPlacement;
    i.setPlacedBy = &storage_detail::commandBlockSetPlacedBy;
    break;
  case BlockEntityType::StructureBlock:
    i.useWithoutItem = &storage_detail::gameMasterUseWithoutItem;
    break;
  case BlockEntityType::Jigsaw:
    i.useWithoutItem = &storage_detail::gameMasterUseWithoutItem;
    i.getStateForPlacement = &storage_detail::jigsawGetStateForPlacement;
    break;
  case BlockEntityType::TestBlock:
  case BlockEntityType::TestInstanceBlock:
    i.useWithoutItem = &storage_detail::gameMasterUseWithoutItem;
    break;
  default:
    break;
  }
}

// 方块侧槽位的签名是 `(World&, Pos, const BlockState&, Direction)`（对应原版
// `Block.getAnalogOutputSignal(state, level, pos, direction)`），与描述表里的
// `analogOutput`（多一个 `const BlockEntity&`）不同，因此这里各包一层。
namespace {

int lecternBlockAnalogOutput(World &world, Pos pos, const BlockState &state,
                             Direction) {
  const auto be = world.getBlockEntity(pos);
  return be ? storage_detail::lecternAnalogOutput(world, pos, state, *be) : 0;
}

int jukeboxBlockSignal(const World &world, Pos pos, const BlockState &,
                       Direction) {
  auto jukebox = jukeboxEntityAt(world, pos);
  return (jukebox && jukebox->isPlaying()) ? 15 : 0;
}

int jukeboxBlockAnalogOutput(World &world, Pos pos, const BlockState &state,
                             Direction) {
  const auto be = world.getBlockEntity(pos);
  return be ? storage_detail::jukeboxAnalogOutput(world, pos, state, *be) : 0;
}

int chiseledBookshelfBlockAnalogOutput(World &world, Pos pos,
                                       const BlockState &state, Direction) {
  const auto be = world.getBlockEntity(pos);
  return be ? storage_detail::chiseledBookshelfAnalogOutput(world, pos, state,
                                                            *be)
            : 0;
}

int decoratedPotBlockAnalogOutput(World &world, Pos pos, const BlockState &state,
                                  Direction) {
  const auto be = world.getBlockEntity(pos);
  return be ? storage_detail::decoratedPotAnalogOutput(world, pos, state, *be)
            : 0;
}

int commandBlockBlockAnalogOutput(World &world, Pos pos, const BlockState &state,
                                 Direction) {
  auto be = commandBlockEntityAt(world, pos);
  return be ? storage_detail::commandBlockAnalogOutput(world, pos, state, *be)
            : 0;
}

int beehiveBlockAnalogOutput(World &world, Pos pos, const BlockState &state,
                             Direction) {
  const auto be = world.getBlockEntity(pos);
  if (be)
    return storage_detail::beehiveAnalogOutput(world, pos, state, *be);
  return propertyValue(state, PropertyKind::HoneyLevel, 0);
}

int creakingHeartBlockAnalogOutput(World &world, Pos pos,
                                   const BlockState &state, Direction) {
  const auto be = world.getBlockEntity(pos);
  return be ? storage_detail::creakingHeartAnalogOutput(world, pos, state, *be)
            : 0;
}

} // namespace

void bindStorageAnalogOutput(Block &block) {
  auto &s = block.signalBehaviours_;
  switch (block.blockEntityType()) {
  case BlockEntityType::Lectern:
    s.getAnalogOutputSignal = &lecternBlockAnalogOutput;
    break;
  case BlockEntityType::Jukebox:
    s.isSignalSource = [](const World &, const BlockState &) { return true; };
    s.getSignal = &jukeboxBlockSignal;
    s.getAnalogOutputSignal = &jukeboxBlockAnalogOutput;
    break;
  case BlockEntityType::ChiseledBookshelf:
    s.getAnalogOutputSignal = &chiseledBookshelfBlockAnalogOutput;
    break;
  case BlockEntityType::DecoratedPot:
    s.getAnalogOutputSignal = &decoratedPotBlockAnalogOutput;
    break;
  case BlockEntityType::Beehive:
    s.getAnalogOutputSignal = &beehiveBlockAnalogOutput;
    break;
  case BlockEntityType::CommandBlock:
    s.getAnalogOutputSignal = &commandBlockBlockAnalogOutput;
    break;
  case BlockEntityType::CreakingHeart:
    s.getAnalogOutputSignal = &creakingHeartBlockAnalogOutput;
    break;
  default:
    break;
  }
}

void bindStorageCommandBlockBehaviours(Block &block) {
  if (block.blockEntityType() != BlockEntityType::CommandBlock)
    return;
  block.behaviours_.onPlace = &storage_detail::commandBlockOnPlace;
  block.behaviours_.neighborChanged =
      &storage_detail::commandBlockNeighborChanged;
  block.behaviours_.tick = &storage_detail::commandBlockTick;
}

void bindStorageStructureBlockBehaviours(Block &block) {
  if (block.blockEntityType() != BlockEntityType::StructureBlock)
    return;
  block.behaviours_.neighborChanged =
      &storage_detail::structureBlockNeighborChanged;
}

} // namespace detail
} // namespace tuff
