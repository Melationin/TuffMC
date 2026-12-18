#include "tuff/world/item/item_special_use.hpp"

#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <limits>
#include <utility>

namespace tuff {
namespace {

constexpr int kSpyglassUseDurationTicks = 1200;
constexpr int kBrushUseDurationTicks = 200;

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

std::size_t bookTextPrefix(std::string_view text, std::size_t unitsLeft) {
  std::size_t offset = 0;
  while (offset < text.size() && unitsLeft > 0) {
    const auto lead = static_cast<unsigned char>(text[offset]);
    const std::size_t expected = lead >= 0xF0u && lead <= 0xF4u ? 4
        : lead >= 0xE0u && lead <= 0xEFu ? 3
        : lead >= 0xC2u && lead <= 0xDFu ? 2 : 1;
    std::size_t width = 1;
    while (width < expected && width < text.size() - offset &&
           (static_cast<unsigned char>(text[offset + width]) & 0xC0u) == 0x80u)
      ++width;
    const std::size_t units = width == 4 ? 2 : 1;
    if (units > unitsLeft)
      break;
    unitsLeft -= units;
    offset += width;
  }
  return offset;
}

std::optional<std::vector<Entity *>>
bookSelector(std::string_view pattern, const command::Context &context,
             const command::Source &source) {
  command::StringReader reader(pattern);
  const auto selector = command::parseEntitySelector(reader, false, false);
  if (!selector || reader.canRead())
    return std::nullopt;
  return selector->findEntities(context, source);
}

nbt::Tag bookEntityName(const Entity &entity) {
  nbt::Tag name = nbt::Tag::makeCompound();
  if (entity.customName()) {
    name.put("text", nbt::Tag::makeString(*entity.customName()));
  } else if (const auto *player = dynamic_cast<const ServerPlayer *>(&entity)) {
    name.put("text", nbt::Tag::makeString(player->username));
  } else {
    std::string key = "entity." + entity.typeName();
    std::replace(key.begin(), key.end(), ':', '.');
    name.put("translate", nbt::Tag::makeString(key));
  }
  return name;
}

bool resolveBookComponent(nbt::Tag &tag, const command::Context &context,
                          const command::Source &source, int depth = 0) {
  if (depth > 100)
    return true;
  if (tag.isList()) {
    for (nbt::Tag &entry : tag.asList()) {
      if (!resolveBookComponent(entry, context, source, depth + 1))
        return false;
    }
    return true;
  }
  if (!tag.isCompound())
    return true;
  for (std::string_view key : {"extra", "with", ""}) {
    if (nbt::Tag *child = tag.get(key);
        child && !resolveBookComponent(*child, context, source, depth + 1))
      return false;
  }
  if (auto pattern = nbt_util::getString(tag, "selector")) {
    const auto entities = bookSelector(*pattern, context, source);
    if (!entities)
      return false;
    nbt::Tag separator = nbt::Tag::makeString(", ");
    if (const nbt::Tag *custom = tag.get("separator")) {
      separator = *custom;
      if (!resolveBookComponent(separator, context, source, depth + 1))
        return false;
    }
    tag.erase("selector");
    tag.erase("separator");
    tag.erase("type");
    if (entities->size() == 1) {
      const nbt::Tag name = bookEntityName(*entities->front());
      for (const auto &[key, value] : name.asCompound())
        tag.put(key, value);
      return true;
    }
    tag.put("text", nbt::Tag::makeString(""));
    if (entities->empty())
      return true;

    nbt::Tag extra = nbt::Tag::makeList(10);
    auto &parts = extra.asList();
    for (const Entity *entity : *entities) {
      if (!parts.empty()) {
        nbt::Tag part = nbt::Tag::makeCompound();
        part.put("", separator);
        parts.push_back(std::move(part));
      }
      parts.push_back(bookEntityName(*entity));
    }
    if (const nbt::Tag *siblings = tag.get("extra"); siblings && siblings->isList()) {
      for (const nbt::Tag &sibling : siblings->asList()) {
        if (sibling.isCompound()) {
          parts.push_back(sibling);
        } else {
          nbt::Tag part = nbt::Tag::makeCompound();
          part.put("", sibling);
          parts.push_back(std::move(part));
        }
      }
    }
    tag.put("extra", std::move(extra));
  } else if (const nbt::Tag *score = tag.get("score")) {
    const auto name = nbt_util::getString(*score, "name");
    const auto objective = nbt_util::getString(*score, "objective");
    if (!name || !objective)
      return false;
    std::string holder(*name);
    if (name->starts_with('@')) {
      const auto entities = bookSelector(*name, context, source);
      if (!entities || entities->size() > 1)
        return false;
      if (!entities->empty())
        holder = entityScoreboardName(*entities->front());
    } else if (*name == "*") {
      holder = entityScoreboardName(*source.entity);
    }
    const Score *value = context.scoreboard->getPlayerScoreInfo(holder, *objective);
    tag.erase("score");
    tag.erase("type");
    tag.put("text", nbt::Tag::makeString(value ? std::to_string(value->value) : ""));
  }
  return true;
}

} // namespace

bool bookEditTextFits(std::string_view text, std::size_t maxCodeUnits) {
  return bookTextPrefix(text, maxCodeUnits) == text.size();
}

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
  return {InteractionOutcome::Consume, {}, {}, kSpyglassUseDurationTicks};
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
  if (itemIsComponentRemoved(stack, "minecraft:instrument"))
    return {InteractionOutcome::Fail, {}, {}};

  std::string_view id = "minecraft:ponder_goat_horn";
  GoatHornDef inlineDef{};
  const GoatHornDef *def = nullptr;
  if (stack.components) {
    if (const auto *instId = stack.components->get<ComponentId::Instrument>())
      id = *instId;
    if (const nbt::Tag *instTag = stack.components->getExtra(ComponentId::Instrument)) {
      if (instTag->isString()) {
        id = instTag->asStringView();
      } else {
        const auto *sound = instTag->get("sound_event");
        const auto seconds = nbt_util::getReal(*instTag, "use_duration");
        const auto range = nbt_util::getReal(*instTag, "range");
        if (!sound || !seconds || !range || !std::isfinite(*seconds) ||
            !std::isfinite(*range) || *seconds <= 0 || *range <= 0)
          return {InteractionOutcome::Fail, {}, {}};
        const auto soundId = sound->isString()
                                 ? sound->asStringView()
                                 : nbt_util::getString(*sound, "sound_id").value_or("");
        if (soundId.empty())
          return {InteractionOutcome::Fail, {}, {}};
        const auto ticks = static_cast<int>(std::min(
            static_cast<double>(static_cast<float>(*seconds) * 20.0f),
            static_cast<double>(std::numeric_limits<int>::max())));
        inlineDef = {id, soundId, ticks, static_cast<float>(*range)};
        def = &inlineDef;
      }
    }
  }
  if (!def)
    def = findGoatHornDef(id);
  if (!def)
    return {InteractionOutcome::Fail, {}, {}};

  const Vec3 pos = params.player ? params.player->position : params.eyePos;
  if (params.player) {
    params.player->startUsingItem(
        params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand,
        stack, def->useDurationTicks);
    if (def->useDurationTicks > 0)
      params.player->cooldowns.addCooldown(stack, def->useDurationTicks);
  }
  world.playSound(def->soundEvent, SoundSource::Records, pos, def->range / 16.0f, 1.0f);
  world.gameEvent(GameEventId::InstrumentPlay, pos,
                  GameEventContext::of(params.player));
  return {InteractionOutcome::Consume, {}, {}, def->useDurationTicks};
}

// ---------------------------------------------------------------------------
// 刷子（BrushItem）
// ---------------------------------------------------------------------------

ItemUseResult brushUseOn(World &, const Item &, ItemStack &stack,
                         const ItemUseOnParams &params) {
  if (params.player && !params.callerTicksUse) {
    const EquipmentSlot hand =
        params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand;
    params.player->startUsingItem(hand, stack, kBrushUseDurationTicks);
  }
  return {InteractionOutcome::Consume, {}, {}, kBrushUseDurationTicks};
}

void brushOnUseTick(World &world, const Item &, ItemStack &stack,
                    const ItemUseParams &params, int remainingUseTicks) {
  const auto stop = [&]() {
    if (params.stopUsing)
      params.stopUsing();
    else if (params.player)
      params.player->stopUsingItem();
  };
  if (remainingUseTicks < 0 || remainingUseTicks > kBrushUseDurationTicks) {
    stop();
    return;
  }

  const Vec3 from = params.eyePos;
  const double reach = params.player ? params.player->blockInteractionRange()
                                     : params.reach;
  const Vec3 view = viewVectorFromAngles(params.yaw, params.pitch) * reach;
  const BlockHitResult hit = world.clipBlock(from, from + view, false);
  if (!hit.hit || (params.canVisitBlock && !params.canVisitBlock(hit.pos)) ||
      (params.canInteract && !params.canInteract(hit.pos))) {
    stop();
    return;
  }
  if (params.player &&
      world.clipEntity(params.player, from, hit.location,
                       params.player->boundingBox().expandTowards(view).inflate(1.0),
                       [](const Entity &entity) { return entity.isPickable(); })) {
    stop();
    return;
  }
  const Pos targetPos = hit.pos;
  const Direction targetFace = hit.direction;
  const int elapsed = kBrushUseDurationTicks - remainingUseTicks + 1;
  if (elapsed % 10 != 5)
    return;

  const BlockState state = world.getBlock(targetPos);
  std::string_view brushSound = "minecraft:item.brush.brushing.generic";
  if (state.is(Blocks::SUSPICIOUS_SAND))
    brushSound = "minecraft:item.brush.brushing.sand";
  else if (state.is(Blocks::SUSPICIOUS_GRAVEL))
    brushSound = "minecraft:item.brush.brushing.gravel";
  world.playSound(brushSound, SoundSource::Blocks, targetPos, 1.0f, 1.0f);

  const auto brushable = brushableEntityAt(world, targetPos);
  if (!brushable)
    return;
  const bool completed =
      params.player
          ? brushable->brush(world, targetPos, *params.player, targetFace, stack)
          : brushable->brush(world, targetPos, nullptr, targetFace, stack);
  if (completed) {
    const bool livingTick = params.player && &stack == &params.player->useItem();
    const EquipmentSlot hand = (livingTick ? params.player->isUsingOffHand()
                                           : !params.mainHand)
                                   ? EquipmentSlot::OffHand : EquipmentSlot::MainHand;
    const bool broken = stack.hurtAndBreak(1, params.creative, &world.random);
    if (params.player && broken)
      params.player->broadcastBreakEvent(world, hand);
    if (livingTick)
      params.player->setItemSlot(hand, stack);
  }
}

// ---------------------------------------------------------------------------
// 收纳袋（BundleItem）
// ---------------------------------------------------------------------------

ItemUseResult bundleUse(World &, const Item &, ItemStack &stack,
                        const ItemUseParams &params) {
  if (params.player && !params.callerTicksUse) {
    params.player->startUsingItem(
        params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand,
        stack, kBundleUseTicks);
  }
  return {InteractionOutcome::Success, {}, {}, kBundleUseTicks};
}

void bundleOnUseTick(World &world, const Item &, ItemStack &stack,
                     const ItemUseParams &params, int remainingUseTicks) {
  if (!params.player || remainingUseTicks <= 0 ||
      (remainingUseTicks != kBundleUseTicks &&
       (remainingUseTicks >= kBundleUseTicks - 10 || remainingUseTicks % 2 != 0)) ||
      !itemHasComponent(stack, "minecraft:bundle_contents"))
    return;

  ItemStack dropped = bundleRemoveOne(stack, params.bundleSelectedIndex);
  if (dropped.empty())
    return;
  if (&stack == &params.player->useItem()) {
    const auto hand = params.player->isUsingOffHand() ? EquipmentSlot::OffHand
                                                     : EquipmentSlot::MainHand;
    params.player->setItemSlot(hand, stack);
  }
  world.spawnItemAt(params.player->eyePosition() - Vec3{0.0, 0.3, 0.0}, dropped);
  world.playSound("minecraft:item.bundle.drop_contents", SoundSource::Players,
                  params.player->position, 0.8f, 0.8f + world.random.nextFloat() * 0.4f);
}

// ---------------------------------------------------------------------------
// 书与笔 / 成书（WritableBookItem / WrittenBookItem）
// ---------------------------------------------------------------------------

ItemUseResult writableBookUse(World &, const Item &, ItemStack &,
                              const ItemUseParams &) {
  return {InteractionOutcome::Success, {}, {}};
}

ItemUseResult writtenBookUse(World &world, const Item &, ItemStack &stack,
                             const ItemUseParams &params) {
  if (const auto *wb = stack.components
                           ? stack.components->get<ComponentId::WrittenBookContent>()
                           : nullptr;
      wb && !wb->resolved) {
    WrittenBookContent content = *wb;
    if (params.player) {
      command::Context context;
      context.world = &world;
      context.scoreboard = &world.scoreboard();
      command::Source source;
      source.world = &world;
      source.entity = params.player;
      source.name = params.player->username;
      source.position = params.player->position;
      source.yaw = params.player->yaw;
      source.pitch = params.player->pitch;
      source.permissionLevel = params.player->permissionLevel;
      const auto resolve = [&](std::vector<std::optional<nbt::Tag>> &pages,
                               bool raw) {
        for (std::size_t i = 0; i < pages.size(); ++i) {
          if (!pages[i])
            continue;
          nbt::Tag page = *pages[i];
          if (resolveBookComponent(page, context, source)) {
            if (raw && i < content.pages.size())
              content.pages[i] = detail::itemTextComponentPlainText(page);
            pages[i] = std::move(page);
          }
        }
      };
      resolve(content.rawPageTags, true);
      resolve(content.filteredPageTags, false);
    }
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
  const std::size_t pageCount = std::min(pages.size(), kBookEditMaxPages);
  sanitizedPages.reserve(pageCount);
  for (std::size_t i = 0; i < pageCount; ++i)
    sanitizedPages.push_back(pages[i].substr(
        0, bookTextPrefix(pages[i], kBookEditMaxPageLength)));

  if (title && bookEditTextFits(*title, kBookEditMaxTitleLength)) {
    ItemComponentData comp =
        stack.components ? *stack.components : ItemComponentData{};
    comp.clear(ComponentId::WritableBookContent);
    comp.set<ComponentId::WrittenBookContent>(WrittenBookContent{
        *title, std::string(author), 0, std::move(sanitizedPages), false});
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
  const auto *mapId =
      stack.components ? stack.components->get<ComponentId::MapId>() : nullptr;
  if (!stack.is(Items::FILLED_MAP) || !mapId) {
    return false;
  }
  MapItemSavedData *data = world.getMapData(*mapId);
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
  const auto *ltPtr =
      stack.components ? stack.components->get<ComponentId::LodestoneTracker>()
                       : nullptr;
  if (!stack.is(Items::COMPASS) || !ltPtr ||
      itemIsComponentRemoved(stack, "minecraft:lodestone_tracker"))
    return;
  const LodestoneTracker &lt = *ltPtr;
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
    ItemUseResult result;
    result.outcome = InteractionOutcome::Success;
    result.serverSwing = true;
    return result;
  }
  if (createdNew)
    knotPtr->discard();
  return {InteractionOutcome::Pass, {}, {}};
}

ItemUseResult leadInteractLivingEntity(World &world, const Item &,
                                       ItemStack &stack, ServerPlayer &player,
                                       LivingEntity &target, bool creative,
                                       bool) {
  if (!target.isAlive() || !target.canBeLeashed())
    return {InteractionOutcome::Pass, {}, {}};

  if (target.getLeashHolder().get() == &player) {
    if (creative)
      target.removeLeash(world);
    else
      target.dropLeash(world);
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
  if (const nbt::Tag *ds = comp.getExtra(ComponentId::DebugStickState);
      ds && ds->isCompound()) {
    stickState = *ds;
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
      comp.setExtra(ComponentId::DebugStickState, std::move(stickState));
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
  comp.setExtra(ComponentId::DebugStickState, std::move(stickState));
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
