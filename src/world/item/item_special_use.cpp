#include "tuff/world/item/item_special_use.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table.hpp"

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

// ---------------------------------------------------------------------------
// 拴绳（LeadItem）
// ---------------------------------------------------------------------------

ItemUseResult leadUseOn(World &world, const Item &, ItemStack &,
                        const ItemUseOnParams &params) {
  const BlockState state = world.getBlock(params.clickedPos);
  const bool isFence =
      world.hasBlockTag(state, "minecraft:fences").value_or(false) ||
      state.block().isFence();
  if (!isFence || !params.player)
    return {InteractionOutcome::Pass, {}, {}};

  const Vec3 center{static_cast<double>(params.clickedPos.x) + 0.5,
                    static_cast<double>(params.clickedPos.y) + 0.5,
                    static_cast<double>(params.clickedPos.z) + 0.5};
  const Aabb area = Aabb::ofSize(center, 32.0, 32.0, 32.0);
  std::vector<Entity *> toAttach;
  for (Entity *ent : world.entitiesIn(area)) {
    if (ent && !ent->isRemoved() && ent->canBeLeashed() &&
        ent->getLeashHolder().get() == params.player) {
      toAttach.push_back(ent);
    }
  }
  if (toAttach.empty())
    return {InteractionOutcome::Pass, {}, {}};

  const Aabb knotScan{static_cast<double>(params.clickedPos.x) - 1.0,
                      static_cast<double>(params.clickedPos.y) - 1.0,
                      static_cast<double>(params.clickedPos.z) - 1.0,
                      static_cast<double>(params.clickedPos.x) + 2.0,
                      static_cast<double>(params.clickedPos.y) + 2.0,
                      static_cast<double>(params.clickedPos.z) + 2.0};
  Entity *knotPtr = nullptr;
  bool createdNew = false;
  for (Entity *ent : world.entitiesIn(knotScan)) {
    if (ent && !ent->isRemoved() &&
        ent->typeName() == "minecraft:leash_knot" &&
        ent->blockPosition() == params.clickedPos) {
      knotPtr = ent;
      break;
    }
  }
  if (!knotPtr) {
    auto created = createEntityById(
        world, "minecraft:leash_knot",
        Vec3{static_cast<double>(params.clickedPos.x) + 0.5,
             static_cast<double>(params.clickedPos.y) + 0.375,
             static_cast<double>(params.clickedPos.z) + 0.5});
    if (!created)
      return {InteractionOutcome::Pass, {}, {}};
    knotPtr = created.get();
    world.addEntity(std::move(created));
    createdNew = true;
  }

  bool anyLeashed = false;
  for (Entity *leashee : toAttach) {
    if (leashee->canHaveALeashAttachedTo(*knotPtr)) {
      leashee->setLeashedTo(*knotPtr, true);
      anyLeashed = true;
    }
  }
  if (anyLeashed) {
    world.playSound("minecraft:item.lead.tied", SoundSource::Blocks,
                    params.clickedPos, 1.0f, 1.0f);
    world.gameEvent(GameEventId::BlockAttach, params.clickedPos,
                    GameEventContext::of(params.player));
    return {InteractionOutcome::Success, {}, {}};
  }
  if (createdNew)
    knotPtr->discard();
  return {InteractionOutcome::Pass, {}, {}};
}

ItemUseResult leadInteractLivingEntity(World &world, const Item &,
                                       ItemStack &stack, ServerPlayer &player,
                                       LivingEntity &target, bool creative) {
  if (!target.isAlive() || !target.canBeLeashed())
    return {InteractionOutcome::Pass, {}, {}};

  if (target.getLeashHolder().get() == &player) {
    if (creative)
      target.removeLeash(world);
    else
      target.dropLeash(world);
    world.gameEvent(GameEventId::EntityInteract, target.position,
                    GameEventContext::of(&player));
    world.playSound("minecraft:item.lead.untied", SoundSource::Neutral,
                    target.position, 1.0f, 1.0f);
    return {InteractionOutcome::Success, {}, {}};
  }

  if (stack.is(Items::LEAD)) {
    auto curHolder = target.getLeashHolder();
    if (dynamic_cast<const ServerPlayer *>(curHolder.get()) != nullptr)
      return {InteractionOutcome::Pass, {}, {}};
    if (target.canHaveALeashAttachedTo(player)) {
      if (target.hasLeash())
        target.dropLeash(world, true, true);
      target.setLeashedTo(player, true);
      world.playSound("minecraft:item.lead.tied", SoundSource::Neutral,
                      target.position, 1.0f, 1.0f);
      if (!creative && !stack.empty()) {
        --stack.count;
        if (stack.count <= 0)
          stack = {};
      }
      return {InteractionOutcome::Success, {}, {}};
    }
  }
  return {InteractionOutcome::Pass, {}, {}};
}

// ---------------------------------------------------------------------------
// 末影之眼（EnderEyeItem）
// ---------------------------------------------------------------------------

ItemUseResult enderEyeUseOn(World &world, const Item &, ItemStack &stack,
                            const ItemUseOnParams &params) {
  const BlockState state = world.getBlock(params.clickedPos);
  if (!state.is(Blocks::END_PORTAL_FRAME) || state.getView("eye") == "true")
    return {InteractionOutcome::Pass, {}, {}};

  bool consumed = false;
  BlockUseContext ctx;
  ctx.playerHorizontalFacing = params.horizontalFacing;
  ctx.playerYaw = params.playerYaw;
  ctx.playerPitch = params.playerPitch;
  ctx.clickedFace = params.clickedFace;
  ctx.hitX = params.clickLocation.x - static_cast<double>(params.clickedPos.x);
  ctx.hitY = params.clickLocation.y - static_cast<double>(params.clickedPos.y);
  ctx.hitZ = params.clickLocation.z - static_cast<double>(params.clickedPos.z);
  ctx.sneaking = params.secondaryActive;
  ctx.creative = params.creative;
  ctx.heldItem = &stack;
  ctx.consumeHeldItem = &consumed;
  ctx.sourceEntity = params.player;

  if (!state.block().useItemOn(world, params.clickedPos, state, ctx))
    return {InteractionOutcome::Pass, {}, {}};

  if (consumed && !params.creative && !stack.empty()) {
    --stack.count;
    if (stack.count <= 0)
      stack = {};
  }
  ItemUseResult result;
  result.outcome = InteractionOutcome::Success;
  result.updatedBlocks.push_back(params.clickedPos);
  return result;
}

ItemUseResult enderEyeUse(World &world, const Item &, ItemStack &stack,
                          const ItemUseParams &params) {
  const Vec3 look = viewVectorFromAngles(params.yaw, params.pitch);
  const BlockHitResult hit =
      world.clipBlock(params.eyePos, params.eyePos + look * params.reach, false);
  if (hit.hit && world.getBlock(hit.pos).is(Blocks::END_PORTAL_FRAME))
    return {InteractionOutcome::Pass, {}, {}};

  const Vec3 spawnPos =
      params.player
          ? Vec3{params.player->position.x,
                 params.player->position.y +
                     0.5 * static_cast<double>(
                               params.player->dimensions().height),
                 params.player->position.z}
          : params.eyePos;
  const Pos origin{static_cast<int>(std::floor(spawnPos.x)),
                   static_cast<int>(std::floor(spawnPos.y)),
                   static_cast<int>(std::floor(spawnPos.z))};
  const std::optional<Pos> stronghold = findNearestMapStructure(
      world, "minecraft:eye_of_ender_located", origin, 100, false);
  const Vec3 target =
      stronghold.has_value()
          ? Vec3{static_cast<double>(stronghold->x) + 0.5,
                 static_cast<double>(stronghold->y),
                 static_cast<double>(stronghold->z) + 0.5}
          : (spawnPos + Vec3{look.x * 32.0, 8.0, look.z * 32.0});

  auto eye = createEntityById(world, "minecraft:eye_of_ender", spawnPos);
  if (!eye)
    return {InteractionOutcome::Consume, {}, {}};

  eye->signalTo(target);
  Vec3 horiz{target.x - spawnPos.x, 0.0, target.z - spawnPos.z};
  if (const double hLen = horiz.length(); hLen > 1.0e-7) {
    eye->setDeltaMovement(horiz.x / hLen * 0.25, 0.2, horiz.z / hLen * 0.25);
  }
  world.addEntity(std::move(eye));
  world.gameEvent(GameEventId::ProjectileShoot, spawnPos,
                  GameEventContext::of(params.player));
  const float pitch = 0.33f + world.random.nextFloat() * (0.5f - 0.33f);
  world.playSound("minecraft:entity.ender_eye.launch", SoundSource::Neutral,
                  spawnPos, 1.0f, pitch);
  if (!params.creative && !stack.empty()) {
    --stack.count;
    if (stack.count <= 0)
      stack = {};
  }
  return {InteractionOutcome::Success, {}, {}};
}

// ---------------------------------------------------------------------------
// 调试棒（DebugStickItem）
// ---------------------------------------------------------------------------

namespace {

bool handleDebugStickInteraction(World &world, ServerPlayer *player,
                                 bool creativeFlag, const BlockState &state,
                                 Pos pos, bool cycle, bool backward,
                                 ItemStack &stack) {
  const bool allowed = player ? (player->canUseGameMasterBlocks() && creativeFlag)
                              : creativeFlag;
  if (!allowed)
    return false;

  const StateDefinition &def = state.block().stateDefinition();
  const auto &props = def.properties();
  if (props.empty())
    return false;

  ItemComponentData comp =
      stack.components ? *stack.components : ItemComponentData{};
  nbt::Tag stickState = nbt::Tag::makeCompound();
  if (auto it = comp.extraComponents.find("minecraft:debug_stick_state");
      it != comp.extraComponents.end() && it->second.isCompound()) {
    stickState = it->second;
  }

  std::size_t propIdx = 0;
  bool foundSelected = false;
  if (auto selName = nbt_util::getString(stickState, state.name())) {
    for (std::size_t i = 0; i < props.size(); ++i) {
      if (props[i].name() == *selName) {
        propIdx = i;
        foundSelected = true;
        break;
      }
    }
  }

  if (cycle) {
    const Property &prop = props[propIdx];
    const auto &vals = prop.values();
    if (vals.empty())
      return false;
    const std::string_view curVal = state.getView(prop.name());
    std::size_t valIdx = 0;
    for (std::size_t i = 0; i < vals.size(); ++i) {
      if (vals[i] == curVal) {
        valIdx = i;
        break;
      }
    }
    const std::size_t nextValIdx =
        backward ? ((valIdx + vals.size() - 1) % vals.size())
                 : ((valIdx + 1) % vals.size());
    const BlockState newState = state.with(prop.name(), vals[nextValIdx]);
    world.setBlock(pos, newState, 18);
    if (!foundSelected) {
      nbt_util::putTag(stickState, state.name(), nbt_util::strTag(prop.name()));
      comp.extraComponents["minecraft:debug_stick_state"] = std::move(stickState);
      stack = withItemComponents(std::move(stack), std::move(comp));
    }
    return true;
  }

  const std::size_t nextPropIdx =
      foundSelected
          ? (backward ? ((propIdx + props.size() - 1) % props.size())
                      : ((propIdx + 1) % props.size()))
          : (backward ? (props.size() - 1) : 0);
  nbt_util::putTag(stickState, state.name(),
                   nbt_util::strTag(props[nextPropIdx].name()));
  comp.extraComponents["minecraft:debug_stick_state"] = std::move(stickState);
  stack = withItemComponents(std::move(stack), std::move(comp));
  return true;
}

} // namespace

ItemUseResult debugStickUseOn(World &world, const Item &, ItemStack &stack,
                              const ItemUseOnParams &params) {
  const BlockState state = world.getBlock(params.clickedPos);
  if (!handleDebugStickInteraction(world, params.player, params.creative, state,
                                   params.clickedPos, true,
                                   params.secondaryActive, stack)) {
    return {InteractionOutcome::Fail, {}, {}};
  }
  ItemUseResult result;
  result.outcome = InteractionOutcome::Success;
  result.updatedBlocks.push_back(params.clickedPos);
  return result;
}

bool debugStickSelectProperty(World &world, ServerPlayer &player,
                              ItemStack &stack, Pos pos, const BlockState &state,
                              bool backward) {
  return handleDebugStickInteraction(world, &player, player.creative, state,
                                     pos, false, backward, stack);
}

} // namespace tuff
