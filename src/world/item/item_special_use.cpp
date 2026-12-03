#include "tuff/world/item/item_special_use.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace tuff {
namespace {

constexpr int kSpyglassUseDurationTicks = 1200;
constexpr int kBrushUseDurationTicks = 200;
constexpr std::size_t kBookMaxPages = 100;
constexpr std::size_t kBookMaxPageLength = 1024;
constexpr std::size_t kBookMaxTitleLength = 32;

EquipmentSlot inferUsedHand(const ServerPlayer &player, const ItemStack &stack) {
  if (player.getItemBySlot(EquipmentSlot::OffHand) == stack &&
      !(player.getItemBySlot(EquipmentSlot::MainHand) == stack)) {
    return EquipmentSlot::OffHand;
  }
  return EquipmentSlot::MainHand;
}

Vec3 viewVectorFromAngles(float yaw, float pitch) {
  const double yawRad = -static_cast<double>(yaw) * (std::numbers::pi / 180.0);
  const double pitchRad =
      static_cast<double>(pitch) * (std::numbers::pi / 180.0);
  const double cosP = std::cos(pitchRad);
  return Vec3{std::sin(yawRad) * cosP, -std::sin(pitchRad),
              std::cos(yawRad) * cosP};
}

void giveOrDropItem(World &world, const ItemUseParams &params,
                    const ItemStack &given) {
  const Vec3 dropPos = params.player ? params.player->position : params.eyePos;
  if (params.player && params.player->onItemPickup) {
    if (params.player->onItemPickup(given) > 0)
      return;
  }
  world.spawnItemAt(dropPos, given);
}

std::string clampBookPageLength(std::string_view page) {
  if (page.size() <= kBookMaxPageLength)
    return std::string(page);
  std::size_t cut = kBookMaxPageLength;
  while (cut > 0 &&
         (static_cast<unsigned char>(page[cut]) & 0xC0u) == 0x80u) {
    --cut;
  }
  return std::string(page.substr(0, cut));
}

} // namespace

// ---------------------------------------------------------------------------
// 望远镜（SpyglassItem）
// ---------------------------------------------------------------------------

ItemUseResult spyglassUse(World &world, const Item &, ItemStack &stack,
                          const ItemUseParams &params) {
  const Vec3 pos = params.player ? params.player->position : params.eyePos;
  if (params.player) {
    params.player->startUsingItem(inferUsedHand(*params.player, stack), stack,
                                  kSpyglassUseDurationTicks);
  }
  world.playSound("minecraft:item.spyglass.use", SoundSource::Players, pos,
                  1.0f, 1.0f);
  world.gameEvent(GameEventId::ItemInteractStart, pos,
                  GameEventContext::of(params.player));
  return {InteractionOutcome::Consume, {}, {}};
}

ItemUseResult spyglassReleaseUsing(World &world, const Item &, ItemStack &,
                                   const ItemUseParams &params, int) {
  const Vec3 pos = params.player ? params.player->position : params.eyePos;
  world.playSound("minecraft:item.spyglass.stop_using", SoundSource::Players,
                  pos, 1.0f, 1.0f);
  return {InteractionOutcome::Success, {}, {}};
}

ItemUseResult spyglassFinishUsing(World &world, const Item &item,
                                  ItemStack &stack,
                                  const ItemUseParams &params) {
  return spyglassReleaseUsing(world, item, stack, params, 0);
}

// ---------------------------------------------------------------------------
// 山羊角（InstrumentItem）
// ---------------------------------------------------------------------------

const GoatHornDef *findGoatHornDef(std::string_view instrumentId) {
  if (instrumentId.empty())
    return &kGoatHorns[0];
  std::string normalized;
  if (instrumentId.find(':') == std::string_view::npos) {
    normalized = "minecraft:" + std::string(instrumentId);
    instrumentId = normalized;
  }
  for (const GoatHornDef &def : kGoatHorns) {
    if (def.id == instrumentId)
      return &def;
  }
  return nullptr;
}

ItemUseResult goatHornUse(World &world, const Item &, ItemStack &stack,
                          const ItemUseParams &params) {
  if (params.player &&
      params.player->cooldowns.isOnCooldown("minecraft:goat_horn")) {
    return {InteractionOutcome::Fail, {}, {}};
  }
  const std::string_view instrumentId =
      (stack.components && stack.components->instrumentId &&
       !stack.components->instrumentId->empty())
          ? std::string_view(*stack.components->instrumentId)
          : std::string_view("minecraft:ponder_goat_horn");
  const GoatHornDef *def = findGoatHornDef(instrumentId);
  if (!def)
    return {InteractionOutcome::Fail, {}, {}};

  const Vec3 pos = params.player ? params.player->position : params.eyePos;
  const float volume = def->range / 16.0f;
  world.playSound(def->soundEvent, SoundSource::Records, pos, volume, 1.0f);
  world.gameEvent(GameEventId::InstrumentPlay, pos,
                  GameEventContext::of(params.player));
  if (params.player) {
    params.player->cooldowns.addCooldown("minecraft:goat_horn",
                                         def->useDurationTicks);
    params.player->startUsingItem(inferUsedHand(*params.player, stack), stack,
                                  def->useDurationTicks);
  }
  return {InteractionOutcome::Consume, {}, {}};
}

// ---------------------------------------------------------------------------
// 刷子（BrushItem）
// ---------------------------------------------------------------------------

ItemUseResult brushUseOn(World &, const Item &, ItemStack &stack,
                         const ItemUseOnParams &params) {
  if (params.player) {
    const EquipmentSlot hand =
        params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand;
    params.player->startUsingItem(hand, stack, kBrushUseDurationTicks);
  }
  return {InteractionOutcome::Consume, {}, {}};
}

void brushOnUseTick(World &world, const Item &, ItemStack &stack,
                    const ItemUseParams &params, int remainingUseTicks) {
  if (remainingUseTicks < 0 || remainingUseTicks > kBrushUseDurationTicks) {
    if (params.player)
      params.player->stopUsingItem();
    return;
  }

  Pos targetPos{};
  Direction targetFace = Direction::Up;
  bool hasHit = false;
  if (params.hasTargetBlock) {
    targetPos = params.targetBlockPos;
    targetFace = params.targetBlockFace;
    hasHit = true;
  } else {
    const Vec3 from = params.eyePos;
    const Vec3 to =
        from + viewVectorFromAngles(params.yaw, params.pitch) * params.reach;
    const BlockHitResult hit = world.clipBlock(from, to, false);
    if (hit.hit && (!params.canVisitBlock || params.canVisitBlock(hit.pos))) {
      targetPos = hit.pos;
      targetFace = hit.direction;
      hasHit = true;
    }
  }

  if (!hasHit) {
    if (params.player)
      params.player->stopUsingItem();
    return;
  }

  const int elapsed = kBrushUseDurationTicks - remainingUseTicks;
  if (elapsed % 10 != 5)
    return;

  const BlockState state = world.getBlock(targetPos);
  std::string_view brushSound = "minecraft:item.brush.brushing.generic";
  if (state.is(Blocks::SUSPICIOUS_SAND))
    brushSound = "minecraft:item.brush.brushing.sand";
  else if (state.is(Blocks::SUSPICIOUS_GRAVEL))
    brushSound = "minecraft:item.brush.brushing.gravel";
  world.playSound(brushSound, SoundSource::Blocks, targetPos, 1.0f, 1.0f);

  if (auto brushable = brushableEntityAt(world, targetPos)) {
    const bool completed =
        params.player
            ? brushable->brush(world, targetPos, *params.player, targetFace,
                               stack)
            : brushable->brush(world, targetPos, nullptr, targetFace, stack);
    if (completed) {
      if (stack.hurtAndBreak(1, params.creative, &world.random) && params.player) {
        params.player->broadcastBreakEvent(
            world,
            params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// 收纳袋（BundleItem）
// ---------------------------------------------------------------------------

ItemUseResult bundleUse(World &world, const Item &, ItemStack &stack,
                        const ItemUseParams &params) {
  std::vector<ItemStack> dropped = bundleDropAll(stack);
  if (dropped.empty())
    return {InteractionOutcome::Fail, {}, {}};

  const Vec3 dropPos = params.player ? params.player->position : params.eyePos;
  for (const ItemStack &entry : dropped)
    world.spawnItemAt(dropPos, entry);

  const float pitch = 0.8f + world.random.nextFloat() * 0.4f;
  world.playSound("minecraft:item.bundle.drop_contents", SoundSource::Players,
                  dropPos, 0.8f, pitch);
  if (params.player) {
    world.gameEvent(GameEventId::ItemInteractFinish, dropPos,
                    GameEventContext::of(params.player));
  }
  return {InteractionOutcome::Success, {}, {}};
}

// ---------------------------------------------------------------------------
// 书与笔 / 成书（WritableBookItem / WrittenBookItem）
// ---------------------------------------------------------------------------

ItemUseResult writableBookUse(World &, const Item &, ItemStack &,
                              const ItemUseParams &) {
  return {InteractionOutcome::Success, {}, {}};
}

ItemUseResult writtenBookUse(World &, const Item &, ItemStack &stack,
                             const ItemUseParams &) {
  if (stack.components && stack.components->writtenBookContent &&
      !stack.components->writtenBookContent->resolved) {
    WrittenBookContent content = *stack.components->writtenBookContent;
    content.resolved = true;
    stack = withItemWrittenBook(std::move(stack), std::move(content));
  }
  return {InteractionOutcome::Success, {}, {}};
}

bool editBookItem(ItemStack &stack, const std::vector<std::string> &pages,
                  const std::optional<std::string> &title,
                  std::string_view author) {
  if (!stack.is(Items::WRITABLE_BOOK))
    return false;

  std::vector<std::string> sanitizedPages;
  const std::size_t pageCount = std::min(pages.size(), kBookMaxPages);
  sanitizedPages.reserve(pageCount);
  for (std::size_t i = 0; i < pageCount; ++i)
    sanitizedPages.push_back(clampBookPageLength(pages[i]));

  if (title.has_value() && !title->empty() &&
      title->size() <= kBookMaxTitleLength) {
    ItemComponentData comp =
        stack.components ? *stack.components : ItemComponentData{};
    comp.writableBookPages.clear();
    comp.writtenBookContent = WrittenBookContent{
        *title, std::string(author), 0, std::move(sanitizedPages), false};
    stack.setItem(&Items::WRITTEN_BOOK);
    stack = withItemComponents(std::move(stack), std::move(comp));
    return true;
  }

  stack = withItemWritableBook(std::move(stack), std::move(sanitizedPages));
  return true;
}

// ---------------------------------------------------------------------------
// 地图与磁石指南针（EmptyMapItem / MapItem / CompassItem）
// ---------------------------------------------------------------------------

ItemUseResult emptyMapUse(World &world, const Item &, ItemStack &stack,
                          const ItemUseParams &params) {
  const Vec3 origin = params.player ? params.player->position : params.eyePos;
  const Pos blockPos{static_cast<int>(std::floor(origin.x)),
                     static_cast<int>(std::floor(origin.y)),
                     static_cast<int>(std::floor(origin.z))};
  MapItemSavedData data = MapItemSavedData::createFresh(
      origin.x, origin.z, 0, true, false, world.dimensionId());
  data.sampleWorldColors(world, blockPos, 0);
  const int mapId = world.allocateMapId(std::move(data));
  ItemStack filledMap = withItemMapId(itemStack(Items::FILLED_MAP, 1), mapId);

  world.playSound("minecraft:ui.cartography_table.take_result",
                  SoundSource::Players, origin, 1.0f, 1.0f);

  if (params.creative) {
    if (params.creativeGiveItem)
      params.creativeGiveItem(filledMap);
    else
      giveOrDropItem(world, params, filledMap);
  } else {
    --stack.count;
    if (stack.count <= 0)
      stack = std::move(filledMap);
    else
      giveOrDropItem(world, params, filledMap);
  }
  return {InteractionOutcome::Success, {}, {}};
}

bool updateHeldMap(World &world, const ServerPlayer &player, ItemStack &stack) {
  if (!stack.is(Items::FILLED_MAP) || !stack.components ||
      !stack.components->mapId) {
    return false;
  }
  MapItemSavedData *data = world.getMapData(*stack.components->mapId);
  if (!data || data->locked)
    return false;
  if (!data->dimension.empty() && data->dimension != world.dimensionId())
    return false;

  const Pos blockPos{static_cast<int>(std::floor(player.position.x)),
                     static_cast<int>(std::floor(player.position.y)),
                     static_cast<int>(std::floor(player.position.z))};
  data->sampleWorldColors(world, blockPos, 0);
  return true;
}

ItemUseResult compassUseOn(World &world, const Item &, ItemStack &stack,
                           const ItemUseOnParams &params) {
  if (!world.getBlock(params.clickedPos).is(Blocks::LODESTONE))
    return {InteractionOutcome::Pass, {}, {}};

  world.playSound("minecraft:item.lodestone_compass.lock", SoundSource::Players,
                  params.clickedPos, 1.0f, 1.0f);

  LodestoneTracker tracker;
  tracker.target =
      LodestoneTracker::GlobalPos{world.dimensionId(), params.clickedPos};
  tracker.tracked = true;

  if (!params.creative && stack.count == 1) {
    stack = withItemLodestoneTracker(std::move(stack), std::move(tracker));
    return {InteractionOutcome::Success, {}, {}};
  }

  ItemStack lockedCompass = stack;
  lockedCompass.count = 1;
  lockedCompass =
      withItemLodestoneTracker(std::move(lockedCompass), std::move(tracker));

  if (!params.creative) {
    --stack.count;
    if (stack.count <= 0)
      stack = {};
  }

  if (params.player) {
    const int accepted = params.player->onItemPickup
                             ? params.player->onItemPickup(lockedCompass)
                             : 0;
    if (accepted <= 0)
      world.spawnItemAt(params.player->position, lockedCompass);
  } else {
    world.spawnItemAt(Vec3{static_cast<double>(params.clickedPos.x) + 0.5,
                           static_cast<double>(params.clickedPos.y) + 1.0,
                           static_cast<double>(params.clickedPos.z) + 0.5},
                      lockedCompass);
  }
  return {InteractionOutcome::Success, {}, {}};
}

void tickLodestoneCompass(World &world, ItemStack &stack) {
  if (stack.empty() || !stack.components || !stack.components->lodestoneTracker)
    return;
  const LodestoneTracker &lt = *stack.components->lodestoneTracker;
  if (!lt.tracked || !lt.target)
    return;
  if (!lt.target->dimension.empty() &&
      lt.target->dimension != world.dimensionId()) {
    return;
  }

  const Pos targetPos = lt.target->pos;
  if (targetPos.y < world.minY() || targetPos.y >= world.maxY()) {
    LodestoneTracker updated = lt;
    updated.target.reset();
    stack = withItemLodestoneTracker(std::move(stack), std::move(updated));
    return;
  }

  if (!world.isLoaded(targetPos))
    return;

  if (!world.getBlock(targetPos).is(Blocks::LODESTONE)) {
    LodestoneTracker updated = lt;
    updated.target.reset();
    stack = withItemLodestoneTracker(std::move(stack), std::move(updated));
  }
}

} // namespace tuff
