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
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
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

LivingEntity *explosionBlockIndirectSource(World &world,
                                           const ExplosionHitContext &ctx);
void defaultExplosionDestroy(World &world, Pos pos, const BlockState &state,
                             const ExplosionHitContext &ctx);
namespace {

// ItemStack.CODEC 的 MAP_CODEC（id + count + components）由 item_nbt_codec 提供。
nbt::Tag encodeItem(const ItemStack &stack) {
  return encodeItemStackNbt(stack, true);
}

ItemStack decodeItem(const nbt::Tag &tag) {
  if (auto decoded = decodeItemStackNbt(tag); decoded)
    return *decoded;
  return {};
}

// 对应 `SignText.getMessage(index, shouldFilter)` 的"是否有内容"判定。
// Component 在 NBT 里：纯文本是 TAG_String；带样式是 TAG_Compound（含 text/translate/...）。
bool tagHasText(const nbt::Tag &tag) {
  switch (tag.type()) {
  case 0:
    return false;
  case 8:
    return !tag.asStringView().empty();
  case 10: {
    const nbt::Tag *text = tag.get("text");
    if (text && text->isString())
      return !text->asStringView().empty();
    for (std::string_view key :
         {"translate", "keybind", "nbt", "selector", "score", "entity"}) {
      if (tag.contains(key))
        return true;
    }
    return false;
  }
  default:
    return false;
  }
}

// 对应 `ItemStack.isSameItemSameComponents`：**只比物品与组件，不比数量**。
bool sameStack(const ItemStack &a, const ItemStack &b) {
  return a.isSameItemSameComponents(b);
}

// 覆盖模型的 `DyeItem` 反查：`minecraft:red_dye` → `red`。
std::string dyeColorNameFromItem(std::string_view itemId) {
  constexpr std::string_view kPrefix = "minecraft:";
  constexpr std::string_view kSuffix = "_dye";
  if (itemId.starts_with(kPrefix))
    itemId.remove_prefix(kPrefix.size());
  if (itemId.size() <= kSuffix.size())
    return {};
  if (itemId.substr(itemId.size() - kSuffix.size()) != kSuffix)
    return {};
  return std::string(itemId.substr(0, itemId.size() - kSuffix.size()));
}

// 26.1 `JukeboxSongs.bootstrap` 的 21 首曲子：长度（秒）与比较器输出。
// 逐条抄自 JukeboxSongs.java:54-74 的 register(..., lengthInSeconds, comparatorOutput)。
struct JukeboxSongInfo {
  std::string_view id;
  float lengthInSeconds;
  int comparatorOutput;
  int registryId;
};
constexpr std::array<JukeboxSongInfo, 21> kJukeboxSongs{{
    {"minecraft:13", 178.0f, 1, 1},
    {"minecraft:cat", 185.0f, 2, 4},
    {"minecraft:blocks", 345.0f, 3, 3},
    {"minecraft:chirp", 185.0f, 4, 5},
    {"minecraft:far", 174.0f, 5, 8},
    {"minecraft:mall", 197.0f, 6, 10},
    {"minecraft:mellohi", 96.0f, 7, 11},
    {"minecraft:stal", 150.0f, 8, 16},
    {"minecraft:strad", 188.0f, 9, 17},
    {"minecraft:ward", 251.0f, 10, 20},
    {"minecraft:11", 71.0f, 11, 0},
    {"minecraft:wait", 238.0f, 12, 19},
    {"minecraft:pigstep", 149.0f, 13, 13},
    {"minecraft:otherside", 195.0f, 14, 12},
    {"minecraft:5", 178.0f, 15, 2},
    {"minecraft:relic", 218.0f, 14, 15},
    {"minecraft:precipice", 299.0f, 13, 14},
    {"minecraft:creator", 176.0f, 12, 6},
    {"minecraft:creator_music_box", 73.0f, 11, 7},
    {"minecraft:tears", 175.0f, 10, 18},
    {"minecraft:lava_chicken", 134.0f, 9, 9},
}};

std::mutex &customJukeboxSongMutex() {
  static std::mutex m;
  return m;
}

std::unordered_map<std::string, JukeboxSongDefinition> &customJukeboxSongs() {
  static std::unordered_map<std::string, JukeboxSongDefinition> map;
  return map;
}

// `JukeboxSong.lengthInTicks()` = Mth.ceil(lengthInSeconds * 20.0F)。
int jukeboxLengthInTicks(const JukeboxSongDefinition &song) {
  return static_cast<int>(std::ceil(song.lengthInSeconds * 20.0f));
}

// `JukeboxSong.hasFinished(ticks)` = ticks >= lengthInTicks() + 20。
int jukeboxSongEndTicks(const JukeboxSongDefinition &song) {
  return jukeboxLengthInTicks(song) + 20;
}

// 对应 `Style.Serializer.MAP_CODEC`（26.1）的样式键集合（含旧版兼容键名）。
constexpr std::array<std::string_view, 13> kComponentStyleKeys{
    "color",        "shadow_color", "bold",          "italic",
    "underlined",   "strikethrough", "obfuscated",   "click_event",
    "hover_event",  "insertion",    "font",          "clickEvent",
    "hoverEvent",
};

nbt::Tag applySignLineStyle(const nbt::Tag &existingLine,
                            const std::string &newText) {
  if (!existingLine.isCompound())
    return nbt::Tag::makeString(newText);
  bool hasStyle = false;
  for (std::string_view key : kComponentStyleKeys) {
    if (existingLine.get(key) != nullptr) {
      hasStyle = true;
      break;
    }
  }
  if (!hasStyle)
    return nbt::Tag::makeString(newText);
  nbt::Tag styled = nbt::Tag::makeCompound();
  nbt_util::putTag(styled, "text", nbt::Tag::makeString(newText));
  for (std::string_view key : kComponentStyleKeys) {
    if (const nbt::Tag *val = existingLine.get(key))
      nbt_util::putTag(styled, std::string(key), *val);
  }
  return styled;
}

const nbt::Tag *signLineClickEvent(const nbt::Tag &line) {
  if (!line.isCompound())
    return nullptr;
  if (const nbt::Tag *ce = line.get("click_event"); ce && ce->isCompound())
    return ce;
  if (const nbt::Tag *ce = line.get("clickEvent"); ce && ce->isCompound())
    return ce;
  return nullptr;
}

// 对应 `SignText.hasAnyClickCommands` / `SignBlockEntity.executeClickCommandsIfPresent`
// 的点击动作分类。
bool clickEventIsExecutable(const nbt::Tag &clickEvent) {
  const auto action = nbt_util::getString(clickEvent, "action");
  if (!action)
    return false;
  return *action == "run_command" || *action == "show_dialog" ||
         *action == "custom";
}

constexpr std::array<PropertyKind, 6> kBookshelfSlotProps{
    PropertyKind::Slot0Occupied, PropertyKind::Slot1Occupied,
    PropertyKind::Slot2Occupied, PropertyKind::Slot3Occupied,
    PropertyKind::Slot4Occupied, PropertyKind::Slot5Occupied};

} // namespace

void storageDropItem(World &world, Pos pos, const ItemStack &stack) {
  if (stack.empty())
    return;
  world.spawnItem(pos, stack);
}

void storageSetChanged(World &world, Pos pos, BlockEntityType type) {
  (void)type;
  if (world.observers().blockEntityMutationObserver)
    world.observers().blockEntityMutationObserver(pos);
  const BlockState state = world.getBlock(pos);
  if (!state.isAir())
    world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
  world.wakeHopperBlockWatchers(pos);
  world.notifyBlockEntityUpdate(pos);
}

void unpackDecoratedPotLoot(World &world, Pos pos,
                            DecoratedPotBlockEntity &pot) {
  if (!pot.lootTable)
    return;
  const std::string key = *pot.lootTable;
  const std::int64_t seed = pot.lootTableSeed;
  pot.lootTable.reset();
  pot.lootTableSeed = 0;
  if (key.empty())
    return;
  if (const LootTable *table = world.lootTables().find(key)) {
    // Matches DecoratedPotBlockEntity / RandomizableContainer.unpackLootTable
    // -> LootTable.fill(Container, LootParams, long) for a 1-slot container
    // (LootTable.java:144-198): shuffles/splits with 1 available slot and seed.
    struct SingleSlotLootContainer final : ContainerBlockEntity {
      explicit SingleSlotLootContainer(Pos p)
          : ContainerBlockEntity(BlockEntityType::DecoratedPot, p, 1) {}
    };
    SingleSlotLootContainer container(pos);
    container.setItem(0, pot.item);
    LootParams params;
    params.world = &world;
    params.origin = {pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
    table->fill(container, params, seed);
    pot.item = container.getItem(0);
  }
  if (world.observers().blockEntityMutationObserver)
    world.observers().blockEntityMutationObserver(pos);
  world.notifyBlockEntityUpdate(pos);
}

nbt::Tag encodeItemsList(const std::vector<ItemStack> &items) {
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &elems = list.asList();
  for (std::size_t slot = 0; slot < items.size(); ++slot) {
    const ItemStack &stack = items[slot];
    if (stack.empty())
      continue;
    nbt::Tag entry = encodeItemStackNbt(stack, true);
    // ItemStackWithSlot.CODEC：Slot 是 UNSIGNED_BYTE，缺省 0。
    if (!entry.isCompound())
      entry = nbt::Tag::makeCompound();
    entry.put("Slot", nbt::Tag::makeByte(static_cast<std::int8_t>(slot)));
    elems.push_back(std::move(entry));
  }
  return list;
}

void decodeItemsList(const nbt::Tag &in, std::vector<ItemStack> &items) {
  for (ItemStack &stack : items)
    stack = {};
  const nbt::Tag *list = in.get("Items");
  if (!list || !list->isList())
    return;
  for (const nbt::Tag &entry : list->asList()) {
    if (!entry.isCompound())
      continue;
    int slot = 0;
    if (const nbt::Tag *slotTag = entry.get("Slot")) {
      if (!slotTag->isInteger())
        continue;
      slot = slotTag->isByte()
                 ? static_cast<int>(
                       static_cast<std::uint8_t>(slotTag->asNumber()))
                 : static_cast<int>(slotTag->asNumber());
    }
    if (slot < 0 || slot >= static_cast<int>(items.size()))
      continue;
    if (auto decoded = decodeItemStackNbt(entry); decoded && !decoded->empty())
      items[static_cast<std::size_t>(slot)] = std::move(*decoded);
  }
}

nbt::Tag encodeItemStackField(const ItemStack &stack) {
  return encodeItemStackNbt(stack, true);
}

std::optional<ItemStack> decodeItemStackField(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  auto decoded = decodeItemStackNbt(tag);
  if (!decoded || decoded->empty())
    return std::nullopt;
  return decoded;
}

// ===========================================================================
// SignTextData
// ===========================================================================
SignTextData::SignTextData() { reset(); }

void SignTextData::reset() {
  for (int i = 0; i < kLines; ++i) {
    // `CommonComponents.EMPTY` 是 `Component.empty()`，序列化成空字符串。
    nbt::Tag line = nbt::Tag::makeString();
    messages[static_cast<std::size_t>(i)] = line;
    filteredMessages[static_cast<std::size_t>(i)] = std::move(line);
  }
  color = "black";
  hasGlowingText = false;
  hasExplicitColor = false;
  hasExplicitGlowing = false;
  present = true;
  rawFallback.reset();
}

bool SignTextData::filteredDiffers() const {
  // `SignText.filteredMessages()`：只要有一行 filtered != raw 就写出 filtered_messages。
  for (int i = 0; i < kLines; ++i) {
    const nbt::Tag &raw = messages[static_cast<std::size_t>(i)];
    const nbt::Tag &filtered = filteredMessages[static_cast<std::size_t>(i)];
    if (!nbt_util::tagsEqual(raw, filtered))
      return true;
  }
  return false;
}

bool SignTextData::hasMessage(bool filtered) const {
  const auto &lines = filtered ? filteredMessages : messages;
  for (const nbt::Tag &line : lines) {
    if (tagHasText(line))
      return true;
  }
  return false;
}

SignTextData SignTextData::fromTag(const nbt::Tag &tag) {
  SignTextData text;
  if (!tag.isCompound()) {
    text.rawFallback = tag;
    return text;
  }
  text.present = true;
  const nbt::Tag *messagesTag = tag.get("messages");
  // `LINES_CODEC` 用 `Util.fixedSize(input, 4)`：不足或超出 4 项时整个 Codec 失败。
  // 原版会因此丢弃该方块实体；本实现不丢数据，整棵保留并原样回写。
  if (!messagesTag || !messagesTag->isList() ||
      messagesTag->asList().size() != 4) {
    text.rawFallback = tag;
    return text;
  }
  auto unwrapListElem = [](const nbt::Tag &elem) -> nbt::Tag {
    if (elem.isCompound() && elem.asCompound().size() == 1) {
      if (const nbt::Tag *inner = elem.get(""))
        return *inner;
    }
    return elem;
  };
  const auto &msgList = messagesTag->asList();
  for (int i = 0; i < kLines; ++i)
    text.messages[static_cast<std::size_t>(i)] =
        unwrapListElem(msgList[static_cast<std::size_t>(i)]);
  if (const nbt::Tag *filtered = tag.get("filtered_messages");
      filtered && filtered->isList() && filtered->asList().size() == 4) {
    const auto &filtList = filtered->asList();
    for (int i = 0; i < kLines; ++i)
      text.filteredMessages[static_cast<std::size_t>(i)] =
          unwrapListElem(filtList[static_cast<std::size_t>(i)]);
  } else {
    text.filteredMessages = text.messages;
  }
  if (const nbt::Tag *color = tag.get("color");
      color && color->isString() && !color->asStringView().empty()) {
    text.color = color->asString();
    text.hasExplicitColor = true;
  }
  text.hasExplicitGlowing = tag.get("has_glowing_text") != nullptr;
  text.hasGlowingText = nbt_util::getBool(tag, "has_glowing_text").value_or(false);
  return text;
}

nbt::Tag SignTextData::toTag() const {
  if (rawFallback)
    return *rawFallback;
  nbt::Tag out = nbt::Tag::makeCompound();
  // 对应 26.1 `SignText.DIRECT_CODEC` + `ListTag.identifyRawElementType` /
  // `wrapIfNeeded`：messages 与 filtered_messages 独立编码；异构列表以
  // TAG_Compound(10) 写出，非 compound 或已包装元素按 `{"": value}` 封装。
  auto encodeLines = [](const std::array<nbt::Tag, kLines> &lines) {
    auto isWrapperCompound = [](const nbt::Tag &t) -> bool {
      return t.isCompound() && t.asCompound().size() == 1 &&
             t.get("") != nullptr;
    };
    std::uint8_t elementType = 0;
    for (const nbt::Tag &raw : lines) {
      const std::uint8_t t = raw.isEnd() ? 8 : raw.type();
      if (elementType == 0) {
        elementType = t;
      } else if (elementType != t) {
        elementType = 10;
        break;
      }
    }
    if (elementType == 0)
      elementType = 8;
    nbt::Tag list = nbt::Tag::makeList(elementType);
    auto &elems = list.asList();
    elems.reserve(lines.size());
    for (const nbt::Tag &raw : lines) {
      nbt::Tag elem = raw.isEnd() ? nbt::Tag::makeString() : raw;
      if (elementType == 10 && (!elem.isCompound() || isWrapperCompound(elem))) {
        nbt::Tag wrapped = nbt::Tag::makeCompound();
        wrapped.put("", std::move(elem));
        elems.push_back(std::move(wrapped));
      } else {
        elems.push_back(std::move(elem));
      }
    }
    return list;
  };
  nbt_util::putTag(out, "messages", encodeLines(messages));
  if (filteredDiffers())
    nbt_util::putTag(out, "filtered_messages", encodeLines(filteredMessages));
  nbt_util::putTag(out, "color", nbt_util::strTag(color));
  nbt_util::putTag(out, "has_glowing_text",
                   nbt_util::intTag(1, hasGlowingText ? 1 : 0));
  return out;
}

void SignTextData::updateMessages(
    const std::array<std::string, kLines> &rawLines,
    const std::array<std::string, kLines> &filteredLines,
    bool textFilteringEnabled) {
  rawFallback.reset();
  present = true;
  for (int i = 0; i < kLines; ++i) {
    const std::size_t idx = static_cast<std::size_t>(i);
    const nbt::Tag existing =
        textFilteringEnabled ? filteredMessages[idx] : messages[idx];
    if (textFilteringEnabled) {
      nbt::Tag updated = applySignLineStyle(existing, filteredLines[idx]);
      messages[idx] = updated;
      filteredMessages[idx] = std::move(updated);
    } else {
      messages[idx] = applySignLineStyle(existing, rawLines[idx]);
      filteredMessages[idx] = applySignLineStyle(existing, filteredLines[idx]);
    }
  }
}

void SignTextData::setLiteralMessages(
    const std::array<std::string, kLines> &lines) {
  updateMessages(lines, lines, false);
}

bool SignTextData::hasAnyClickCommands(bool filtered) const {
  const auto &lines = filtered ? filteredMessages : messages;
  for (const nbt::Tag &line : lines) {
    if (const nbt::Tag *ce = signLineClickEvent(line);
        ce && clickEventIsExecutable(*ce)) {
      return true;
    }
  }
  return false;
}

bool SignBlockEntity::setWaxed(bool waxed) {
  if (isWaxed == waxed)
    return false;
  isWaxed = waxed;
  return true;
}

// ===========================================================================
// BannerBlockEntity
// ===========================================================================
void BannerBlockEntity::setPatterns(std::vector<BannerPatternLayer> layers) {
  rawPatterns.reset();
  if (layers.size() > static_cast<std::size_t>(kMaxPatterns))
    layers.resize(static_cast<std::size_t>(kMaxPatterns));
  patterns = std::move(layers);
}

// ===========================================================================
// BedBlockEntity
// ===========================================================================
std::string BedBlockEntity::getColor() const {
  // 原版 `BedBlock.getColor()` 由 `BedBlock` 的子类常量给出，与方块名一一对应。
  std::string_view name = cachedState.nameView();
  constexpr std::string_view kPrefix = "minecraft:";
  if (name.starts_with(kPrefix))
    name.remove_prefix(kPrefix.size());
  constexpr std::string_view kSuffix = "_bed";
  if (name.size() > kSuffix.size() &&
      name.substr(name.size() - kSuffix.size()) == kSuffix)
    name = name.substr(0, name.size() - kSuffix.size());
  return std::string(name);
}

// ===========================================================================
// CampfireBlockEntity
// ===========================================================================
bool CampfireBlockEntity::cooldownTick() {
  // `cooldownTick`：`cookingProgress[slot] = Mth.clamp(x - 2, 0, cookingTime[slot])`
  bool changed = false;
  for (int slot = 0; slot < kSlots; ++slot) {
    int &progress = cookingProgress[static_cast<std::size_t>(slot)];
    if (progress <= 0)
      continue;
    changed = true;
    const int upper =
        std::max(0, cookingTime[static_cast<std::size_t>(slot)]);
    progress = std::clamp(progress - 2, 0, upper);
  }
  return changed;
}

bool CampfireBlockEntity::placeFood(World &world, Pos pos, ItemStack &stack,
                                    bool creative, Entity *sourceEntity) {
  if (stack.empty())
    return false;
  for (int slot = 0; slot < kSlots; ++slot) {
    ItemStack &slotStack = items[static_cast<std::size_t>(slot)];
    if (!slotStack.empty())
      continue;
    const CookingRecipe *recipe =
        world.recipes().matchCooking(RecipeKind::CampfireCooking, stack);
    if (!recipe)
      return false;
    cookingTime[static_cast<std::size_t>(slot)] = recipe->cookingTime;
    cookingProgress[static_cast<std::size_t>(slot)] = 0;
    ItemStack placed = stack;
    placed.count = 1;
    slotStack = std::move(placed);
    if (!creative) {
      --stack.count;
      if (stack.count <= 0)
        stack = {};
    }
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(sourceEntity, world.getBlock(pos)));
    storageSetChanged(world, pos, BlockEntityType::Campfire);
    return true;
  }
  return false;
}

bool CampfireBlockEntity::cookTick(World &world, Pos pos,
                                   const BlockState &state) {
  if (!litOf(state))
    return false;
  bool anyProgressed = false;
  bool anyFinished = false;
  for (int slot = 0; slot < kSlots; ++slot) {
    ItemStack &slotStack = items[static_cast<std::size_t>(slot)];
    if (slotStack.empty())
      continue;
    anyProgressed = true;
    int &progress = cookingProgress[static_cast<std::size_t>(slot)];
    const int total = cookingTime[static_cast<std::size_t>(slot)];
    ++progress;
    if (progress >= total) {
      const CookingRecipe *recipe =
          world.recipes().matchCooking(RecipeKind::CampfireCooking,
                                       slotStack);
      ItemStack result = recipe ? recipe->result : slotStack;
      world.spawnItemAt(Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}, result);
      // 对应 `CampfireBlockEntity.cookTick`（CampfireBlockEntity.java:62-76）：
      // 仅清空物品槽，保留 `cookingProgress` / `cookingTime`（由 `placeFood` 重置，
      // 熄灭时由 `cooldownTick` 递减）。
      slotStack = {};
      anyFinished = true;
      world.gameEvent(GameEventId::BlockChange, pos,
                      GameEventContext::of(state));
    }
  }
  if (anyFinished) {
    storageSetChanged(world, pos, BlockEntityType::Campfire);
  } else if (anyProgressed) {
    if (world.observers().blockEntityMutationObserver)
      world.observers().blockEntityMutationObserver(pos);
  }
  return anyProgressed;
}

// ===========================================================================
// BeehiveBlockEntity
// ===========================================================================
namespace {

constexpr std::array<std::string_view, 27> kIgnoredBeeTags{
    "Air",
    "drop_chances",
    "equipment",
    "Brain",
    "CanPickUpLoot",
    "DeathTime",
    "fall_distance",
    "FallDistance",
    "FallFlying",
    "Fire",
    "HurtByTimestamp",
    "HurtTime",
    "LeftHanded",
    "Motion",
    "NoGravity",
    "OnGround",
    "PortalCooldown",
    "Pos",
    "Rotation",
    "sleeping_pos",
    "CannotEnterHiveTicks",
    "TicksSincePollination",
    "CropsGrownSincePollination",
    "hive_pos",
    "Passengers",
    "leash",
    "UUID",
};

void stripIgnoredBeeTags(nbt::Tag &tag) {
  if (!tag.isCompound())
    return;
  for (std::string_view key : kIgnoredBeeTags) {
    tag.erase(key);
  }
}

void injectMissingEntityPositions(nbt::Tag &compound, Vec3 pos) {
  if (!compound.isCompound())
    return;
  if (!compound.get("Pos")) {
    nbt::Tag list = nbt::Tag::makeList(6);
    auto &elems = list.asList();
    elems.push_back(nbt::Tag::makeDouble(pos.x));
    elems.push_back(nbt::Tag::makeDouble(pos.y));
    elems.push_back(nbt::Tag::makeDouble(pos.z));
    nbt_util::putTag(compound, "Pos", std::move(list));
  }
  if (nbt::Tag *passengers = compound.get("Passengers");
      passengers && passengers->isList()) {
    for (nbt::Tag &passenger : passengers->asList())
      injectMissingEntityPositions(passenger, pos);
  }
}

const nbt::Tag *extractSpawnEntityTag(const nbt::Tag &spawnData) {
  if (!spawnData.isCompound())
    return nullptr;
  if (const nbt::Tag *entity = spawnData.get("entity");
      entity && entity->isCompound()) {
    return entity;
  }
  if (const nbt::Tag *id = spawnData.get("id"); id && id->isString())
    return &spawnData;
  return nullptr;
}

struct LoadedSpawnerEntity {
  std::shared_ptr<Entity> entity;
  // 保持解码得到的骑乘乘客保活，直到 addEntityTreeToWorld 注册进 World。
  std::vector<std::shared_ptr<Entity>> owned;
  bool hasNoConfiguration = false;
};

LoadedSpawnerEntity loadSpawnedEntity(World &world,
                                      const nbt::Tag &spawnData,
                                      std::string_view entityId,
                                      Vec3 spawnPos) {
  LoadedSpawnerEntity out;
  const nbt::Tag *rawEntity = extractSpawnEntityTag(spawnData);
  out.hasNoConfiguration =
      rawEntity != nullptr && rawEntity->isCompound() &&
      rawEntity->asCompound().size() == 1 &&
      rawEntity->get("id") != nullptr && rawEntity->get("id")->isString();

  if (rawEntity == nullptr)
    return out;

  nbt::Tag entityTag = *rawEntity;
  if (!entityTag.get("id") && !entityId.empty())
    nbt_util::putTag(entityTag, "id", nbt_util::strTag(entityId));
  injectMissingEntityPositions(entityTag, spawnPos);
  auto decoded = entity_codec::decodeEntityNbt(world, entityTag);
  if (decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity) {
    out.entity = std::move(decoded.entity);
    out.owned = std::move(decoded.entities);
  }
  return out;
}

// 对应 `EquipmentTable.CODEC` + `Mob.equip(EquipmentTable)` + `EquipmentUser.equip`。
void applySpawnDataEquipment(World &world, Mob &mob,
                             const nbt::Tag &spawnData) {
  if (!spawnData.isCompound())
    return;
  const nbt::Tag *equipmentTag = spawnData.get("equipment");
  if (!equipmentTag || !equipmentTag->isCompound())
    return;
  const nbt::Tag *lootTableTag = equipmentTag->get("loot_table");
  if (!lootTableTag || !lootTableTag->isString() ||
      lootTableTag->asStringView().empty()) {
    return;
  }
  std::string tableId(lootTableTag->asStringView());
  const LootTable *table = world.lootTables().find(tableId);
  if (!table && tableId.find(':') == std::string::npos)
    table = world.lootTables().find("minecraft:" + tableId);
  if (!table)
    return;

  std::array<std::optional<float>,
             static_cast<std::size_t>(EquipmentSlot::Count)>
      dropChances{};
  if (const nbt::Tag *chancesTag = equipmentTag->get("slot_drop_chances")) {
    if (chancesTag->isNumeric()) {
      const float value = chancesTag->isInteger()
                              ? static_cast<float>(chancesTag->asNumber())
                              : static_cast<float>(chancesTag->asReal());
      dropChances.fill(value);
    } else if (chancesTag->isCompound()) {
      auto parseSlot = [](std::string_view name) -> std::optional<EquipmentSlot> {
        if (name == "mainhand")
          return EquipmentSlot::MainHand;
        if (name == "offhand")
          return EquipmentSlot::OffHand;
        if (name == "feet")
          return EquipmentSlot::Feet;
        if (name == "legs")
          return EquipmentSlot::Legs;
        if (name == "chest")
          return EquipmentSlot::Chest;
        if (name == "head")
          return EquipmentSlot::Head;
        if (name == "body")
          return EquipmentSlot::Body;
        if (name == "saddle")
          return EquipmentSlot::Saddle;
        return std::nullopt;
      };
      for (const auto &[slotName, valTag] : chancesTag->asCompound()) {
        if (!valTag.isNumeric())
          continue;
        if (const auto slot = parseSlot(slotName)) {
          const float value = valTag.isInteger()
                                  ? static_cast<float>(valTag.asNumber())
                                  : static_cast<float>(valTag.asReal());
          dropChances[static_cast<std::size_t>(*slot)] = value;
        }
      }
    }
  }

  LootParams params;
  params.world = &world;
  params.origin = mob.position;
  params.thisEntity = &mob;
  std::vector<ItemStack> possibleEquipment = table->getRandomItems(params);
  std::array<bool, static_cast<std::size_t>(EquipmentSlot::Count)> inserted{};
  for (ItemStack &toEquip : possibleEquipment) {
    if (toEquip.empty())
      continue;
    std::optional<EquipmentSlot> targetSlot;
    const EquipSlotKind kind = itemEquipmentSlot(toEquip);
    if (kind != EquipSlotKind::None) {
      EquipmentSlot mapped = EquipmentSlot::MainHand;
      switch (kind) {
      case EquipSlotKind::MainHand:
        mapped = EquipmentSlot::MainHand;
        break;
      case EquipSlotKind::OffHand:
        mapped = EquipmentSlot::OffHand;
        break;
      case EquipSlotKind::Feet:
        mapped = EquipmentSlot::Feet;
        break;
      case EquipSlotKind::Legs:
        mapped = EquipmentSlot::Legs;
        break;
      case EquipSlotKind::Chest:
        mapped = EquipmentSlot::Chest;
        break;
      case EquipSlotKind::Head:
        mapped = EquipmentSlot::Head;
        break;
      case EquipSlotKind::Body:
        mapped = EquipmentSlot::Body;
        break;
      case EquipSlotKind::Saddle:
        mapped = EquipmentSlot::Saddle;
        break;
      case EquipSlotKind::None:
        break;
      }
      if (!inserted[static_cast<std::size_t>(mapped)])
        targetSlot = mapped;
    } else if (!inserted[static_cast<std::size_t>(EquipmentSlot::MainHand)]) {
      targetSlot = EquipmentSlot::MainHand;
    }
    if (!targetSlot)
      continue;
    ItemStack equipped = toEquip;
    if (*targetSlot != EquipmentSlot::MainHand &&
        *targetSlot != EquipmentSlot::OffHand && equipped.count > 1) {
      equipped.count = 1;
    }
    mob.setItemSlot(*targetSlot, std::move(equipped));
    const std::size_t slotIdx = static_cast<std::size_t>(*targetSlot);
    if (dropChances[slotIdx].has_value())
      mob.setDropChance(*targetSlot, *dropChances[slotIdx]);
    inserted[slotIdx] = true;
  }
}

bool isLitCampfireBlock(const World &world, const BlockState &state) {
  if (!state.hasProperty("lit") || propertyValue(state, PropertyKind::Lit, 0) == 0)
    return false;
  return world.hasBlockTag(state, "minecraft:campfires")
      .value_or(state.is(Blocks::CAMPFIRE) || state.is(Blocks::SOUL_CAMPFIRE));
}

// 对应 `BeehiveBlockEntity.isFireNearby` / `BeehiveBlock.updateShape`：
// Java 明确判定 `getBlock() instanceof FireBlock`（仅普通火，不含灵魂火与熔岩）。
bool isHiveFireBlock(const BlockState &state) {
  return state.is(Blocks::FIRE);
}

} // namespace

bool BeehiveBlockEntity::isSedated(const World &world, Pos pos) {
  // `CampfireBlock.isSmokeyPos`: SHAPE_VIRTUAL_POST = Block.column(4.0, 0.0, 16.0)
  // in 0..16 pixel coords -> [6, 0, 6] .. [10, 16, 10].
  for (int i = 1; i <= 5; ++i) {
    const Pos posToCheck{pos.x, pos.y - i, pos.z};
    const BlockState state = world.getBlock(posToCheck);
    if (isLitCampfireBlock(world, state))
      return true;
    const VoxelShape &shape = collisionShape(state);
    bool smokeBlocked = false;
    for (const ShapeBox &box : shape) {
      if (box.x0 < 10.0 && box.x1 > 6.0 && box.y0 < 16.0 && box.y1 > 0.0 &&
          box.z0 < 10.0 && box.z1 > 6.0) {
        smokeBlocked = true;
        break;
      }
    }
    if (smokeBlocked) {
      const BlockState belowState = world.getBlock(posToCheck.relative(Direction::Down));
      return isLitCampfireBlock(world, belowState);
    }
  }
  return false;
}

bool BeehiveBlockEntity::isFireNearby(const World &world, Pos pos) {
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        const Pos checkPos{pos.x + dx, pos.y + dy, pos.z + dz};
        if (isHiveFireBlock(world.getBlock(checkPos)))
          return true;
      }
    }
  }
  return false;
}

void BeehiveBlockEntity::setChanged(World &world, Pos pos) {
  if (isFireNearby(world, pos) && !bees.empty()) {
    emptyAllLivingFromHive(world, pos, world.getBlock(pos), nullptr,
                           BeeReleaseStatus::Emergency);
  }
  storageSetChanged(world, pos, BlockEntityType::Beehive);
}

bool BeehiveBlockEntity::addOccupant(World &world, Pos pos, Entity &beeEntity,
                                     bool hasNectar) {
  if (isFull())
    return false;
  std::string err;
  nbt::Tag entityData = entity_codec::encodeEntityNbt(beeEntity, err);
  if (!entityData.isCompound()) {
    entityData = nbt::Tag::makeCompound();
    nbt_util::putTag(entityData, "id", nbt_util::strTag(beeEntity.typeName()));
    beeEntity.addAdditionalSaveData(entityData);
  }
  stripIgnoredBeeTags(entityData);
  nbt_util::putTag(entityData, "HasNectar",
                   nbt_util::intTag(1, hasNectar ? 1 : 0));

  if (const nbt::Tag *fp = entityData.get("flower_pos");
      fp && fp->isIntArray() && fp->asInts().size() >= 3 &&
      (!flowerPos || world.random.nextInt(2) == 0)) {
    const auto &ints = fp->asInts();
    flowerPos = std::array<int, 3>{ints[0], ints[1], ints[2]};
  }

  nbt::Tag occupant = nbt::Tag::makeCompound();
  nbt_util::putTag(occupant, "entity_data", std::move(entityData));
  nbt_util::putTag(occupant, "ticks_in_hive", nbt_util::intTag(3, 0));
  nbt_util::putTag(occupant, "min_ticks_in_hive",
                   nbt_util::intTag(3, hasNectar ? 2400 : 600));
  bees.push_back(std::move(occupant));

  beeEntity.discard();
  world.playSound("minecraft:block.beehive.enter", SoundSource::Blocks, pos,
                  1.0f, 1.0f);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(&beeEntity, world.getBlock(pos)));
  storageSetChanged(world, pos, BlockEntityType::Beehive);
  return true;
}

bool BeehiveBlockEntity::releaseOccupant(
    World &world, Pos pos, const BlockState &state, const nbt::Tag &occupant,
    BeeReleaseStatus status,
    std::vector<std::shared_ptr<Entity>> *releasedOut) {
  if (status != BeeReleaseStatus::Emergency) {
    const std::int64_t timeOfDay =
        ((world.dayTime() % 24000) + 24000) % 24000;
    const bool isNight =
        (timeOfDay >= 12542 && timeOfDay < 23460) || world.skyDarken >= 4;
    if (world.weather().raining || world.isRaining() || isNight)
      return false;
  }

  const Direction facing = directionOf(state, Direction::North);
  const Pos facingPos = pos.relative(facing);
  const BlockState facingState = world.getBlock(facingPos);
  const bool frontBlocked =
      !collisionShape(world, facingPos, facingState).empty();
  if (frontBlocked && status != BeeReleaseStatus::Emergency)
    return false;

  const nbt::Tag *entityDataTag = occupant.get("entity_data");
  if (!entityDataTag || !entityDataTag->isCompound())
    return false;
  std::string typeId = "minecraft:bee";
  if (const nbt::Tag *idTag = entityDataTag->get("id");
      idTag && idTag->isString() && !idTag->asStringView().empty()) {
    typeId = idTag->asString();
  }
  // Matches BeehiveBlockEntity.Occupant.createEntity (BeehiveBlockEntity.java:409):
  // validate EntityTypeTags.BEEHIVE_INHABITORS before mutating honey_level,
  // emitting exit events, or adding the entity; retain occupant on rejection.
  const std::string canonicalTypeId = canonicalName(typeId);
  const auto isInhabitor =
      world.hasEntityTypeTag(canonicalTypeId, "minecraft:beehive_inhabitors");
  if (!(isInhabitor.has_value() ? *isInhabitor
                                : (canonicalTypeId == "minecraft:bee"))) {
    return false;
  }

  const int ticksInHive =
      static_cast<int>(nbt_util::getInt(occupant, "ticks_in_hive").value_or(0));
  nbt::Tag entityData = *entityDataTag;
  stripIgnoredBeeTags(entityData);
  const bool hadNectar =
      nbt_util::getBool(entityData, "HasNectar").value_or(false);

  nbt_util::putTag(entityData, "CannotEnterHiveTicks", nbt_util::intTag(3, 400));
  {
    nbt_util::putTag(entityData, "hive_pos",
                     nbt::Tag::makeIntArray({pos.x, pos.y, pos.z}));
  }
  if (flowerPos && !entityData.get("flower_pos") &&
      world.random.nextFloat() < 0.9f) {
    nbt_util::putTag(
        entityData, "flower_pos",
        nbt::Tag::makeIntArray(
            {(*flowerPos)[0], (*flowerPos)[1], (*flowerPos)[2]}));
  }

  if (status == BeeReleaseStatus::HoneyDelivered && hadNectar) {
    nbt_util::putTag(entityData, "HasNectar", nbt_util::intTag(1, 0));
    nbt_util::putTag(entityData, "TicksSincePollination", nbt_util::intTag(3, 0));
    nbt_util::putTag(entityData, "CropsGrownSincePollination",
                     nbt_util::intTag(3, 0));
    if (state.hasProperty("honey_level")) {
      const int honeyLevel = propertyValue(state, PropertyKind::HoneyLevel, 0);
      if (honeyLevel < 5) {
        int levelIncrease = (world.random.nextInt(100) == 0) ? 2 : 1;
        if (honeyLevel + levelIncrease > 5)
          --levelIncrease;
        world.setBlock(
            pos,
            state.with(PropertyKind::HoneyLevel,
                       static_cast<std::uint8_t>(honeyLevel + levelIncrease)),
            3);
      }
    }
  }

  if (ticksInHive > 0) {
    const bool ageLocked =
        nbt_util::getBool(entityData, "AgeLocked").value_or(false);
    if (!ageLocked) {
      if (auto age = nbt_util::getInt(entityData, "Age")) {
        if (*age < 0) {
          nbt_util::putTag(
              entityData, "Age",
              nbt_util::intTag(3, std::min<std::int64_t>(0, *age + ticksInHive)));
        } else if (*age > 0) {
          nbt_util::putTag(
              entityData, "Age",
              nbt_util::intTag(3, std::max<std::int64_t>(0, *age - ticksInHive)));
        }
      }
    }
    if (auto inLove = nbt_util::getInt(entityData, "InLove")) {
      nbt_util::putTag(
          entityData, "InLove",
          nbt_util::intTag(3, std::max<std::int64_t>(0, *inLove - ticksInHive)));
    }
  }

  const Pos step = Pos{0, 0, 0}.relative(facing);
  const Vec3 initialPos{pos.x + 0.5 + 0.6 * step.x, pos.y + 0.5,
                        pos.z + 0.5 + 0.6 * step.z};
  if (!entityData.get("id"))
    nbt_util::putTag(entityData, "id", nbt_util::strTag(typeId));
  injectMissingEntityPositions(entityData, initialPos);
  auto decoded = entity_codec::decodeEntityNbt(world, entityData);
  std::shared_ptr<Entity> ent =
      (decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity)
          ? std::move(decoded.entity)
          : createEntityById(world, typeId, initialPos, false);
  if (!ent)
    return false;
  if (decoded.status != entity_codec::DecodeStatus::Ok)
    ent->readAdditionalSaveData(entityData);
  ent->setNoGravity(true);
  ent->syncDataFields();

  const EntityDimensions dims = ent->dimensions();
  const double delta =
      frontBlocked ? 0.0 : (0.55 + static_cast<double>(dims.width) / 2.0);
  const Vec3 spawnPos{pos.x + 0.5 + delta * step.x,
                      pos.y + 0.5 - static_cast<double>(dims.height) / 2.0,
                      pos.z + 0.5 + delta * step.z};
  ent->setPos(spawnPos);
  ent->oldPosition = spawnPos;

  world.playSound("minecraft:block.beehive.exit", SoundSource::Blocks, pos,
                  1.0f, 1.0f);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ent.get(), world.getBlock(pos)));
  if (releasedOut)
    releasedOut->push_back(ent);
  world.addEntity(ent);
  storageSetChanged(world, pos, BlockEntityType::Beehive);
  return true;
}

std::vector<std::shared_ptr<Entity>> BeehiveBlockEntity::emptyAllLivingFromHive(
    World &world, Pos pos, const BlockState &state, LivingEntity *attacker,
    BeeReleaseStatus status) {
  std::vector<std::shared_ptr<Entity>> released;
  for (auto it = bees.begin(); it != bees.end();) {
    if (releaseOccupant(world, pos, state, *it, status, &released)) {
      it = bees.erase(it);
    } else {
      ++it;
    }
  }
  if (!released.empty()) {
    storageSetChanged(world, pos, BlockEntityType::Beehive);
  }
  if (attacker) {
    const bool sedated = isSedated(world, pos);
    for (const auto &ent : released) {
      if (!ent || ent->typeName() != "minecraft:bee")
        continue;
      if (attacker->distanceToSqr(*ent) <= 16.0) {
        if (!sedated) {
          // Matches BeehiveBlockEntity.emptyAllLivingFromHive (BeehiveBlockEntity.java:130-136)
          // -> bee.setTarget(player) (Mob.asValidTarget validates Creative/Spectator).
          if (auto *mob = dynamic_cast<Mob *>(ent.get())) {
            if (auto sharedAttacker = std::dynamic_pointer_cast<LivingEntity>(
                    attacker->weak_from_this().lock())) {
              mob->setTarget(std::move(sharedAttacker));
            }
          }
        } else if (auto *bee = dynamic_cast<Bee *>(ent.get())) {
          bee->setStayOutOfHiveCountdown(400);
        }
      }
    }
  }
  return released;
}

void BeehiveBlockEntity::angerNearbyBees(World &world, Pos pos,
                                         LivingEntity *) {
  // Matches BeehiveBlock.angerNearbyBees (BeehiveBlock.java:114-129) +
  // EntityGetter.getEntitiesOfClass (EntitySelector.NO_SPECTATORS) +
  // Mob.setTarget (Mob.java:242-258): exclude Spectators per NO_SPECTATORS,
  // include Creative players in the random draw, then let setTarget validate.
  const Aabb area{pos.x - 8.0, pos.y - 6.0, pos.z - 8.0,
                  pos.x + 9.0, pos.y + 7.0, pos.z + 9.0};
  const std::vector<Entity *> nearby = world.entitiesIn(area);
  std::vector<LivingEntity *> targets;
  for (Entity *e : nearby) {
    if (!e || e->isRemoved())
      continue;
    if (auto *player = dynamic_cast<ServerPlayer *>(e)) {
      if (!player->spectator)
        targets.push_back(player);
    }
  }
  if (targets.empty())
    return;
  for (Entity *e : nearby) {
    if (!e || e->isRemoved() || e->typeName() != "minecraft:bee")
      continue;
    auto *mob = dynamic_cast<Mob *>(e);
    if (!mob || mob->getTarget() != nullptr)
      continue;
    LivingEntity *chosen =
        targets[static_cast<std::size_t>(
            world.random.nextInt(static_cast<int>(targets.size())))];
    if (auto sharedChosen = std::dynamic_pointer_cast<LivingEntity>(
            chosen->weak_from_this().lock())) {
      mob->setTarget(std::move(sharedChosen));
    }
  }
}

// ===========================================================================
// LecternBlockEntity
// ===========================================================================
bool LecternBlockEntity::hasBook() const {
  // `hasBook()`：`book.has(WRITTEN_BOOK_CONTENT) || book.has(WRITABLE_BOOK_CONTENT)`，
  // 对原版 `writable_book` / `written_book` 物品也返回 true（默认空书组件兜底）。
  if (book.empty())
    return false;
  if (book.components) {
    if (book.components->writtenBookContent ||
        !book.components->writableBookPages.empty()) {
      return true;
    }
    const auto &extra = book.components->extraComponents;
    if (extra.contains("minecraft:written_book_content") ||
        extra.contains("minecraft:writable_book_content")) {
      return true;
    }
  }
  return book.is(Items::WRITABLE_BOOK) || book.is(Items::WRITTEN_BOOK);
}

int LecternBlockEntity::pageCountOf(const ItemStack &stack) {
  // `getPageCount`：优先 `written_book_content.pages.size()`，否则 `writable_book_content`。
  if (stack.empty() || !stack.components)
    return 0;
  if (stack.components->writtenBookContent)
    return static_cast<int>(stack.components->writtenBookContent->pages.size());
  if (!stack.components->writableBookPages.empty())
    return static_cast<int>(stack.components->writableBookPages.size());
  const auto &extra = stack.components->extraComponents;
  for (std::string_view key :
       {"minecraft:written_book_content", "minecraft:writable_book_content"}) {
    auto it = extra.find(std::string(key));
    if (it == extra.end())
      continue;
    if (const nbt::Tag *pages = it->second.get("pages");
        pages && pages->isList())
      return static_cast<int>(pages->asList().size());
    return 0;
  }
  return 0;
}

bool LecternBlockEntity::setPage(World &world, Pos pos, int newPage) {
  const int pageCount = this->pageCount();
  // `Mth.clamp(page, 0, pageCount - 1)`：pageCount == 0 时上限为 -1，clamp 到 0。
  const int clamped = std::clamp(newPage, 0, std::max(0, pageCount - 1));
  if (clamped == page)
    return false;
  page = clamped;
  storageSetChanged(world, pos, BlockEntityType::Lectern);
  const BlockState cur = world.getBlock(pos);
  if (cur.is(Blocks::LECTERN))
    lecternSignalPageChange(world, pos, cur);
  return true;
}

namespace {

std::optional<std::vector<Entity *>>
lecternBookSelector(std::string_view pattern, const command::Context &context,
                    const command::Source &source) {
  command::StringReader reader(pattern);
  const auto selector = command::parseEntitySelector(reader, false, false);
  if (!selector || reader.canRead())
    return std::nullopt;
  return selector->findEntities(context, source);
}

nbt::Tag lecternBookEntityName(const Entity &entity) {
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

// 对应 `WrittenBookContent.resolvePage` + `ComponentUtils.resolve`：
// 解析 `selector` 与 `score` 动态组件，递归处理 `extra`/`with`/`""`。
// TODO: `nbt` 文本组件解析尚未在指令上下文中建模，当前保持原样。
bool resolveLecternBookComponent(nbt::Tag &tag, const command::Context &context,
                                 const command::Source &source, int depth = 0) {
  if (depth > 100)
    return true;
  if (tag.isList()) {
    for (nbt::Tag &entry : tag.asList()) {
      if (!resolveLecternBookComponent(entry, context, source, depth + 1))
        return false;
    }
    return true;
  }
  if (!tag.isCompound())
    return true;
  for (std::string_view key : {"extra", "with", ""}) {
    if (nbt::Tag *child = tag.get(key);
        child &&
        !resolveLecternBookComponent(*child, context, source, depth + 1)) {
      return false;
    }
  }
  if (auto pattern = nbt_util::getString(tag, "selector")) {
    const auto entities = lecternBookSelector(*pattern, context, source);
    if (!entities)
      return false;
    nbt::Tag separator = nbt::Tag::makeString(", ");
    if (const nbt::Tag *custom = tag.get("separator")) {
      separator = *custom;
      if (!resolveLecternBookComponent(separator, context, source, depth + 1))
        return false;
    }
    tag.erase("selector");
    tag.erase("separator");
    tag.erase("type");
    if (entities->size() == 1) {
      const nbt::Tag name = lecternBookEntityName(*entities->front());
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
      parts.push_back(lecternBookEntityName(*entity));
    }
    if (const nbt::Tag *siblings = tag.get("extra");
        siblings && siblings->isList()) {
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
    if (!name || !objective || !context.scoreboard)
      return false;
    std::string holder(*name);
    if (name->starts_with('@')) {
      const auto entities = lecternBookSelector(*name, context, source);
      if (!entities || entities->size() > 1)
        return false;
      if (!entities->empty())
        holder = entityScoreboardName(*entities->front());
    } else if (*name == "*") {
      if (!source.entity)
        return false;
      holder = entityScoreboardName(*source.entity);
    }
    const Score *value =
        context.scoreboard->getPlayerScoreInfo(holder, *objective);
    tag.erase("score");
    tag.erase("type");
    tag.put("text",
            nbt::Tag::makeString(value ? std::to_string(value->value) : ""));
  }
  return true;
}

ItemStack resolveWrittenBookForLectern(World &world, Pos pos, ItemStack stack,
                                       Entity *resolutionContext) {
  if (stack.empty() || !stack.components)
    return stack;
  command::Context context;
  context.world = &world;
  context.scoreboard = &world.scoreboard();
  context.gameRules = &world.rules;
  context.dataPacks = &world.dataPacks();

  command::Source source;
  source.world = &world;
  source.entity = resolutionContext;
  if (const auto *player = dynamic_cast<const ServerPlayer *>(resolutionContext)) {
    source.name = player->username;
  } else if (resolutionContext && resolutionContext->customName()) {
    source.name = *resolutionContext->customName();
  } else {
    source.name = "Lectern";
  }
  source.position = Vec3{static_cast<double>(pos.x) + 0.5,
                         static_cast<double>(pos.y) + 0.5,
                         static_cast<double>(pos.z) + 0.5};
  source.yaw = 0.0f;
  source.pitch = 0.0f;
  source.permissionLevel = 2; // LevelBasedPermissionSet.GAMEMASTER
  source.silent = true;

  if (stack.components->writtenBookContent &&
      !stack.components->writtenBookContent->resolved) {
    WrittenBookContent content = *stack.components->writtenBookContent;
    const auto resolveList = [&](std::vector<std::optional<nbt::Tag>> &pages,
                                 bool raw) {
      for (std::size_t i = 0; i < pages.size(); ++i) {
        if (!pages[i])
          continue;
        nbt::Tag page = *pages[i];
        if (resolveLecternBookComponent(page, context, source)) {
          if (raw && i < content.pages.size())
            content.pages[i] = detail::itemTextComponentPlainText(page);
          pages[i] = std::move(page);
        }
      }
    };
    resolveList(content.rawPageTags, true);
    resolveList(content.filteredPageTags, false);
    content.resolved = true;
    return withItemWrittenBook(std::move(stack), std::move(content));
  }
  return stack;
}

} // namespace

void LecternBlockEntity::setBook(const ItemStack &stack) {
  book = stack;
  page = 0;
}

void LecternBlockEntity::setBook(World &world, Pos pos, const ItemStack &stack,
                                 Entity *resolutionContext) {
  book = resolveWrittenBookForLectern(world, pos, stack, resolutionContext);
  page = 0;
  storageSetChanged(world, pos, BlockEntityType::Lectern);
}

void LecternBlockEntity::resolveBookInWorld(World &world, Pos pos,
                                            Entity *resolutionContext) {
  if (book.empty() || !book.components ||
      !book.components->writtenBookContent ||
      book.components->writtenBookContent->resolved) {
    return;
  }
  book = resolveWrittenBookForLectern(world, pos, std::move(book),
                                      resolutionContext);
}

int LecternBlockEntity::getRedstoneSignal() const {
  // `getRedstoneSignal`：
  //   float pageProgress = pageCount > 1 ? page / (pageCount - 1.0F) : 1.0F;
  //   return Mth.floor(pageProgress * 14.0F) + (hasBook ? 1 : 0);
  const int pageCount = this->pageCount();
  const float pageProgress =
      pageCount > 1
          ? static_cast<float>(page) / static_cast<float>(pageCount - 1)
          : 1.0f;
  return static_cast<int>(std::floor(pageProgress * 14.0f)) +
         (hasBook() ? 1 : 0);
}

// ===========================================================================
// JukeboxBlockEntity & JukeboxSong registry
// ===========================================================================
void registerCustomJukeboxSong(JukeboxSongDefinition song) {
  if (song.id.empty())
    return;
  song.id = canonicalName(std::move(song.id));
  std::lock_guard<std::mutex> lock(customJukeboxSongMutex());
  customJukeboxSongs()[song.id] = std::move(song);
}

void clearCustomJukeboxSongs() {
  std::lock_guard<std::mutex> lock(customJukeboxSongMutex());
  customJukeboxSongs().clear();
}

// TODO(S3D-P1-7): Datapack-synchronized `jukebox_song` registry resolution
// (loading custom songs from world datapacks / RegistryAccess) is not yet wired;
// lookup currently resolves built-in 26.1 songs and programmatically registered custom songs.
std::optional<JukeboxSongDefinition>
findJukeboxSongDefinition(std::string_view id) {
  if (id.empty())
    return std::nullopt;
  const std::string normalized = canonicalName(std::string(id));
  {
    std::lock_guard<std::mutex> lock(customJukeboxSongMutex());
    const auto &custom = customJukeboxSongs();
    if (auto it = custom.find(normalized); it != custom.end())
      return it->second;
  }
  for (const JukeboxSongInfo &song : kJukeboxSongs) {
    if (song.id == normalized) {
      return JukeboxSongDefinition{std::string(song.id), song.lengthInSeconds,
                                   song.comparatorOutput, song.registryId};
    }
  }
  return std::nullopt;
}

std::string jukeboxSongIdForStack(const World &, const ItemStack &stack) {
  return JukeboxBlockEntity::songIdOf(stack);
}

std::string JukeboxBlockEntity::songIdOf(const ItemStack &stack) {
  if (stack.empty() ||
      itemIsComponentRemoved(stack, "minecraft:jukebox_playable"))
    return {};
  if (stack.components) {
    const auto &extra = stack.components->extraComponents;
    if (auto it = extra.find("minecraft:jukebox_playable"); it != extra.end()) {
      // `JukeboxSong.CODEC` 是 `RegistryFixedCodec`：写盘直接是资源位置字符串。
      std::string rawId;
      if (it->second.isString()) {
        rawId = it->second.asString();
      } else if (const nbt::Tag *song = it->second.get("song");
                 song && song->isString()) {
        // 兼容 `{song: "..."}` 形态。
        rawId = song->asString();
      }
      if (rawId.empty())
        return {};
      const std::string normalized = canonicalName(std::move(rawId));
      return findJukeboxSongDefinition(normalized) ? normalized : std::string{};
    }
  }
  // TODO: use the item prototype registry once it models jukebox_playable.
  constexpr std::string_view kDiscPrefix = "minecraft:music_disc_";
  const std::string_view itemId = stack.id();
  if (itemId.starts_with(kDiscPrefix)) {
    const std::string candidate =
        "minecraft:" + std::string(itemId.substr(kDiscPrefix.size()));
    if (findJukeboxSongDefinition(candidate))
      return candidate;
  }
  return {};
}

bool JukeboxBlockEntity::isPlaying() const {
  // JukeboxSongPlayer.isPlaying() 就是 this.song != null；tick 里一旦
  // hasFinished 就 stop()（song 置 null）。songActive 是唯一真值源。
  return songActive;
}

void JukeboxBlockEntity::playSong() {
  // JukeboxSongPlayer.play：this.song = song; this.ticksSinceSongStarted = 0L;
  const std::string id = songIdOf(item);
  songActive = !id.empty() && findJukeboxSongDefinition(id).has_value();
  ticksSinceSongStarted = 0;
}

int JukeboxBlockEntity::getComparatorOutput() const {
  // getComparatorOutput()：只看唱片对应的歌曲注册表项，不看播放进度（原版如此）。
  const std::string id = songIdOf(item);
  if (id.empty())
    return 0;
  const auto song = findJukeboxSongDefinition(id);
  return song ? song->comparatorOutput : 0;
}

bool JukeboxBlockEntity::tickSong() {
  // JukeboxSongPlayer.tick：if (this.song != null) { ... }
  if (!songActive)
    return false;
  const std::string id = songIdOf(item);
  const auto song = id.empty() ? std::nullopt : findJukeboxSongDefinition(id);
  if (!song) {
    // 唱片被换掉/移除而歌还没停：原版 setTheItem 会 stop，这里同样收尾。
    stopSong();
    return true;
  }
  if (ticksSinceSongStarted >=
      static_cast<std::int64_t>(jukeboxSongEndTicks(*song))) {
    stopSong();
    return true;
  }
  ++ticksSinceSongStarted;
  return false;
}

void JukeboxBlockEntity::stopSong() {
  // JukeboxSongPlayer.stop：this.song = null; this.ticksSinceSongStarted = 0L;
  songActive = false;
  ticksSinceSongStarted = 0;
}

// ===========================================================================
// DecoratedPotBlockEntity
// ===========================================================================
bool DecoratedPotBlockEntity::decorationsEmpty() const {
  // `PotDecorations.EMPTY`：四面全部为空（写盘时对应 `minecraft:brick`）。
  if (!hasSherds)
    return true;
  for (const std::string &sherd : sherds) {
    if (!sherd.empty() && sherd != "minecraft:brick")
      return false;
  }
  return true;
}

bool DecoratedPotBlockEntity::tryLoadLootTable(const nbt::Tag &in) {
  // `RandomizableContainer.tryLoadLootTable`：读到 LootTable 就返回 true（item 被忽略）。
  lootTable.reset();
  lootTableSeed = 0;
  if (auto id = nbt_util::getString(in, "LootTable"); id && !id->empty())
    lootTable = std::string(*id);
  if (const nbt::Tag *seed = in.get("LootTableSeed");
      seed && seed->isInteger())
    lootTableSeed = seed->asNumber();
  return lootTable.has_value();
}

bool DecoratedPotBlockEntity::trySaveLootTable(nbt::Tag &out) const {
  // `trySaveLootTable`：没有 lootTable 返回 false；种子为 0 时不写 LootTableSeed。
  if (!lootTable || lootTable->empty())
    return false;
  nbt_util::putTag(out, "LootTable", nbt_util::strTag(*lootTable));
  if (lootTableSeed != 0)
    nbt_util::putTag(out, "LootTableSeed",
                     nbt_util::intTag(4, lootTableSeed));
  return true;
}

int DecoratedPotBlockEntity::comparatorSignal() const {
  // `AbstractContainerMenu.getRedstoneSignalFromContainer` 对 1 格容器：
  //   totalPercent = (count / maxStackSize) / 1; return Mth.lerpDiscrete(totalPercent, 0, 15);
  // `Mth.lerpDiscrete(alpha, 0, 15) == 0 + floor(alpha * 14) + (alpha > 0 ? 1 : 0)`
  if (item.empty())
    return 0;
  const float totalPercent = static_cast<float>(item.count) /
                             static_cast<float>(std::max(1, item.maxStackSize()));
  return static_cast<int>(std::floor(totalPercent * 14.0f)) +
         (totalPercent > 0.0f ? 1 : 0);
}

void DecoratedPotBlockEntity::wobble(World &world, Pos pos,
                                     const BlockState &state,
                                     DecoratedPotWobbleStyle style) const {
  world.blockEvent(pos, state.block(), 1, static_cast<int>(style));
}

void BellBlockEntity::onHit(World &world, Pos pos, const BlockState &state,
                            Direction dir) {
  clickDirection = dir;
  if (shaking)
    ticks = 0;
  else
    shaking = true;
  world.blockEvent(pos, state.block(), 1, static_cast<int>(dir));
}

// ===========================================================================
// ChiseledBookShelfBlockEntity / ShelfBlockEntity / BrushableBlockEntity
// ===========================================================================
int ChiseledBookShelfBlockEntity::occupiedCount() const {
  int count = 0;
  for (const ItemStack &stack : items) {
    if (!stack.empty())
      ++count;
  }
  return count;
}

int BrushableBlockEntity::completionState() const noexcept {
  if (brushCount == 0)
    return 0;
  if (brushCount < 3)
    return 1;
  return brushCount < 6 ? 2 : 3;
}

bool BrushableBlockEntity::tryLoadLootTable(const nbt::Tag &in) {
  lootTable.reset();
  lootTableSeed = 0;
  if (auto id = nbt_util::getString(in, "LootTable"); id && !id->empty())
    lootTable = std::string(*id);
  if (const nbt::Tag *seed = in.get("LootTableSeed");
      seed && seed->isInteger())
    lootTableSeed = seed->asNumber();
  return lootTable.has_value();
}

bool BrushableBlockEntity::trySaveLootTable(nbt::Tag &out) const {
  if (!lootTable || lootTable->empty())
    return false;
  nbt_util::putTag(out, "LootTable", nbt_util::strTag(*lootTable));
  if (lootTableSeed != 0)
    nbt_util::putTag(out, "LootTableSeed",
                     nbt_util::intTag(4, lootTableSeed));
  return true;
}

bool BrushableBlockEntity::brush(World &world, Pos pos, ServerPlayer &player,
                                 Direction hitDir, ItemStack &brushStack) {
  return brush(world, pos, &player, hitDir, brushStack);
}

bool BrushableBlockEntity::brush(World &world, Pos pos, ServerPlayer *player,
                                 Direction hitDir,
                                 const ItemStack &brushStack) {
  if (!hitDirection)
    hitDirection = hitDir;
  const std::int64_t gameTime = world.gameTime();
  brushCountResetsAtTick = gameTime + 40;
  if (gameTime < coolDownEndsAtTick)
    return false;
  coolDownEndsAtTick = gameTime + 10;

  if (lootTable && !lootTable->empty() && item.empty()) {
    const std::string tableId = *lootTable;
    const std::int64_t seed = lootTableSeed;
    lootTable.reset();
    lootTableSeed = 0;
    if (const LootTable *table = world.lootTables().find(tableId)) {
      LootParams params;
      params.world = &world;
      params.origin = Vec3{static_cast<double>(pos.x) + 0.5,
                           static_cast<double>(pos.y) + 0.5,
                           static_cast<double>(pos.z) + 0.5};
      params.thisEntity = player;
      params.tool = &brushStack;
      if (player) {
        params.luck = static_cast<float>(
            player->attributes().getValue(AttributeId::Luck));
      }
      std::vector<ItemStack> loot = table->getRandomItems(params, seed);
      item = loot.empty() ? ItemStack{} : std::move(loot.front());
    } else {
      item = {};
    }
    storageSetChanged(world, pos, BlockEntityType::BrushableBlock);
  }

  const int prevCompletionState = completionState();
  ++brushCount;
  if (brushCount >= 10) {
    if (!item.empty()) {
      const Direction dropDir = hitDirection.value_or(Direction::Up);
      const Pos dropPos = pos.relative(dropDir);
      constexpr double kItemWidth = 0.25;
      constexpr double kItemHeight = 0.25;
      constexpr double kCenterRange = 1.0 - kItemWidth;
      constexpr double kHalfSize = kItemWidth / 2.0;
      const Vec3 dropVec{
          static_cast<double>(dropPos.x) + 0.5 * kCenterRange + kHalfSize,
          static_cast<double>(dropPos.y) + 0.5 + kItemHeight / 2.0,
          static_cast<double>(dropPos.z) + 0.5 * kCenterRange + kHalfSize};
      const int roll = world.random.nextInt(21) + 10;
      const int splitCount = std::min(item.count, roll);
      ItemStack dropped = item;
      dropped.count = splitCount;
      auto itemEntity = std::make_shared<ItemEntity>(
          world, dropVec, dropped, Vec3{0.0, 0.0, 0.0});
      itemEntity->pickupDelay = 10;
      world.addEntity(itemEntity);
      world.log.push_back(
          {"entity_spawn", dropPos,
           "minecraft:item:" + std::string(dropped.id())});
      item = {};
    }

    const BlockState curState = world.getBlock(pos);
    world.levelEventBlockState(
        LevelEvents::PARTICLES_AND_SOUND_BRUSH_BLOCK_COMPLETE, pos, curState);
    if (curState.is(Blocks::SUSPICIOUS_SAND)) {
      world.playSound("minecraft:block.suspicious_sand.break",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
    } else if (curState.is(Blocks::SUSPICIOUS_GRAVEL)) {
      world.playSound("minecraft:block.suspicious_gravel.break",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
    }

    BlockState turnsInto = Blocks::AIR.defaultState();
    if (curState.is(Blocks::SUSPICIOUS_SAND))
      turnsInto = Blocks::SAND.defaultState();
    else if (curState.is(Blocks::SUSPICIOUS_GRAVEL))
      turnsInto = Blocks::GRAVEL.defaultState();
    world.setBlock(pos, turnsInto, 3);
    return true;
  }

  const BlockState curState = world.getBlock(pos);
  world.scheduleTick(pos, curState.block(), 2);
  const int nextCompletionState = completionState();
  if (prevCompletionState != nextCompletionState &&
      curState.hasProperty("dusted")) {
    world.setBlock(
        pos,
        curState.with(PropertyKind::Dusted,
                      static_cast<std::uint8_t>(nextCompletionState)),
        3);
  }
  return false;
}

void BrushableBlockEntity::checkReset(World &world, Pos pos) {
  const BlockState curState = world.getBlock(pos);
  if (brushCount != 0 && world.gameTime() >= brushCountResetsAtTick) {
    const int prevCompletionState = completionState();
    brushCount = std::max(0, brushCount - 2);
    const int nextCompletionState = completionState();
    if (prevCompletionState != nextCompletionState &&
        curState.hasProperty("dusted")) {
      world.setBlock(
          pos,
          curState.with(PropertyKind::Dusted,
                        static_cast<std::uint8_t>(nextCompletionState)),
          3);
    }
    brushCountResetsAtTick = world.gameTime() + 4;
  }

  if (brushCount == 0) {
    hitDirection.reset();
    brushCountResetsAtTick = 0;
    coolDownEndsAtTick = 0;
  } else {
    world.scheduleTick(pos, curState.block(), 2);
  }
}

// ===========================================================================
// NBT 编解码：逐条对照各类的 saveAdditional / loadAdditional
// ===========================================================================
namespace storage_detail {

// --- Sign -----------------------------------------------------------------
void signSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &sign = static_cast<const SignBlockEntity &>(be);
  // `SignBlockEntity.saveAdditional`：front_text / back_text / is_waxed。
  nbt_util::putTag(out, "front_text", sign.frontText.toTag());
  nbt_util::putTag(out, "back_text", sign.backText.toTag());
  nbt_util::putTag(out, "is_waxed",
                   nbt_util::intTag(1, sign.isWaxed ? 1 : 0));
}

void signLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &sign = static_cast<SignBlockEntity &>(be);
  // `this.frontText = input.read("front_text", ...).map(...).orElseGet(SignText::new)`
  // 缺键时是**默认构造的 SignText**（4 行空文本），不是"不存在"。
  sign.frontText = SignTextData{};
  if (const nbt::Tag *front = in.get("front_text"))
    sign.frontText = SignTextData::fromTag(*front);
  sign.backText = SignTextData{};
  if (const nbt::Tag *back = in.get("back_text"))
    sign.backText = SignTextData::fromTag(*back);
  sign.isWaxed = nbt_util::getBool(in, "is_waxed").value_or(false);
}

// --- Banner ---------------------------------------------------------------
void bannerSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &banner = static_cast<const BannerBlockEntity &>(be);
  // `BannerBlockEntity.saveAdditional`：
  //   if (!patterns.equals(EMPTY)) output.store("patterns", ...);
  //   output.storeNullable("CustomName", ...);
  if (banner.rawPatterns) {
    nbt_util::putTag(out, "patterns", *banner.rawPatterns);
  } else if (!banner.patterns.empty()) {
    nbt::Tag list = nbt::Tag::makeList(10);
    auto &items = list.asList();
    items.reserve(banner.patterns.size());
    for (const BannerPatternLayer &layer : banner.patterns) {
      nbt::Tag entry = nbt::Tag::makeCompound();
      // `BannerPatternLayers.Layer.CODEC`：pattern 是 holder（资源位置字符串），
      // color 是 DyeColor 名。
      nbt_util::putTag(entry, "pattern", nbt_util::strTag(layer.patternId));
      nbt_util::putTag(entry, "color", nbt_util::strTag(layer.color));
      items.push_back(std::move(entry));
    }
    nbt_util::putTag(out, "patterns", std::move(list));
  }
  if (banner.customName)
    nbt_util::putTag(out, "CustomName", *banner.customName);
}

void bannerLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &banner = static_cast<BannerBlockEntity &>(be);
  banner.patterns.clear();
  banner.rawPatterns.reset();
  if (const nbt::Tag *patterns = in.get("patterns")) {
    bool parsed = patterns->isList() && patterns->listElementType() == 10;
    if (parsed) {
      std::vector<BannerPatternLayer> layers;
      for (const nbt::Tag &entry : patterns->asList()) {
        if (!entry.isCompound()) {
          parsed = false;
          break;
        }
        BannerPatternLayer layer;
        if (const nbt::Tag *pattern = entry.get("pattern")) {
          if (pattern->isString())
            layer.patternId = pattern->asString();
          else if (const nbt::Tag *id = pattern->get("id");
                   id && id->isString())
            layer.patternId = id->asString(); // `Holder` 的 `{id: ...}` 编码。
        }
        if (const nbt::Tag *color = entry.get("color");
            color && color->isString())
          layer.color = color->asString();
        if (layer.patternId.empty()) {
          parsed = false;
          break;
        }
        layers.push_back(std::move(layer));
      }
      if (parsed)
        banner.patterns = std::move(layers);
    }
    if (!parsed)
      banner.rawPatterns = *patterns; // 整棵保留，写盘原样回写。
  }
  banner.customName.reset();
  if (const nbt::Tag *name = in.get("CustomName"))
    banner.customName = *name;
}

// --- Skull ---------------------------------------------------------------
void skullSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &skull = static_cast<const SkullBlockEntity &>(be);
  // `SkullBlockEntity.saveAdditional`：三键全部 storeNullable。
  if (skull.profile)
    nbt_util::putTag(out, "profile", *skull.profile);
  if (skull.noteBlockSound)
    nbt_util::putTag(out, "note_block_sound",
                     nbt_util::strTag(*skull.noteBlockSound));
  if (skull.customName)
    nbt_util::putTag(out, "custom_name", *skull.customName);
}

void skullLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &skull = static_cast<SkullBlockEntity &>(be);
  skull.profile.reset();
  skull.noteBlockSound.reset();
  skull.customName.reset();
  if (const nbt::Tag *profile = in.get("profile"))
    skull.profile = *profile;
  if (auto sound = nbt_util::getString(in, "note_block_sound");
      sound && !sound->empty())
    skull.noteBlockSound = std::string(*sound);
  if (const nbt::Tag *name = in.get("custom_name"))
    skull.customName = *name;
}

// --- Bed -----------------------------------------------------------------
// `BedBlockEntity` 没有任何 saveAdditional/loadAdditional 覆写 → 两者都是空实现。
// 这是**有意**的：原版 NBT 里不存在 `color` 键（Batch 4 的登记有误，已改正）。
void bedSave(const BlockEntity &, nbt::Tag &) {}
void bedLoad(BlockEntity &, const nbt::Tag &) {}

// --- Campfire ------------------------------------------------------------
void campfireSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &campfire = static_cast<const CampfireBlockEntity &>(be);
  // `ContainerHelper.saveAllItems(output, this.items, true)`
  nbt_util::putTag(out, "Items", encodeItemsList(
                             std::vector<ItemStack>(campfire.items.begin(),
                                                    campfire.items.end())));
  // `output.putIntArray("CookingTimes", cookingProgress)`
  nbt_util::putTag(out, "CookingTimes",
                   nbt::Tag::makeIntArray(std::vector<std::int32_t>(
                       campfire.cookingProgress.begin(),
                       campfire.cookingProgress.end())));
  nbt_util::putTag(out, "CookingTotalTimes",
                   nbt::Tag::makeIntArray(std::vector<std::int32_t>(
                       campfire.cookingTime.begin(),
                       campfire.cookingTime.end())));
}

void campfireLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &campfire = static_cast<CampfireBlockEntity &>(be);
  for (ItemStack &stack : campfire.items)
    stack = {};
  std::vector<ItemStack> items(campfire.items.size());
  decodeItemsList(in, items);
  for (std::size_t i = 0; i < campfire.items.size(); ++i)
    campfire.items[i] = std::move(items[i]);
  // `input.getIntArray("CookingTimes").ifPresentOrElse(copy, fill(0))`
  auto loadIntArray = [&](const char *key, std::array<int, 4> &target) {
    target.fill(0);
    const nbt::Tag *tag = in.get(key);
    if (!tag || !tag->isIntArray())
      return;
    const auto &ints = tag->asInts();
    const std::size_t count = std::min(target.size(), ints.size());
    for (std::size_t i = 0; i < count; ++i)
      target[i] = ints[i];
  };
  loadIntArray("CookingTimes", campfire.cookingProgress);
  loadIntArray("CookingTotalTimes", campfire.cookingTime);
}

// --- Beehive -------------------------------------------------------------
void beehiveSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &hive = static_cast<const BeehiveBlockEntity &>(be);
  // `output.store("bees", LIST_CODEC, getBees())`：即使为空也写（listOf 的空列表）。
  nbt_util::putTag(out, "bees", nbt::Tag::makeList(10, hive.bees));
  // `output.storeNullable("flower_pos", BlockPos.CODEC, savedFlowerPos)`
  // `BlockPos.CODEC = Codec.INT_STREAM` → TAG_Int_Array[3]。
  if (hive.flowerPos) {
    nbt_util::putTag(out, "flower_pos",
                     nbt::Tag::makeIntArray({(*hive.flowerPos)[0],
                                             (*hive.flowerPos)[1],
                                             (*hive.flowerPos)[2]}));
  }
}

void beehiveLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &hive = static_cast<BeehiveBlockEntity &>(be);
  hive.bees.clear();
  hive.flowerPos.reset();
  if (const nbt::Tag *bees = in.get("bees"); bees && bees->isList()) {
    for (const nbt::Tag &entry : bees->asList()) {
      if (entry.isCompound())
        hive.bees.push_back(entry);
    }
  }
  if (const nbt::Tag *pos = in.get("flower_pos");
      pos && pos->isIntArray() && pos->asInts().size() >= 3) {
    const auto &ints = pos->asInts();
    hive.flowerPos = std::array<int, 3>{ints[0], ints[1], ints[2]};
  }
}

// --- Lectern -------------------------------------------------------------
void lecternSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &lectern = static_cast<const LecternBlockEntity &>(be);
  // `saveAdditional`：只有当 `!getBook().isEmpty()` 时才写 Book + Page。
  if (!lectern.book.empty()) {
    nbt_util::putTag(out, "Book", encodeItem(lectern.book));
    nbt_util::putTag(out, "Page", nbt_util::intTag(3, lectern.page));
  }
}

void lecternLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &lectern = static_cast<LecternBlockEntity &>(be);
  lectern.book = {};
  lectern.page = 0;
  if (const nbt::Tag *book = in.get("Book"))
    lectern.book = decodeItem(*book);
  // `this.page = Mth.clamp(input.getIntOr("Page", 0), 0, this.pageCount - 1)`
  const int pageCount = lectern.pageCount();
  lectern.page = std::clamp(
      static_cast<int>(nbt_util::getInt(in, "Page").value_or(0)), 0,
      std::max(0, pageCount - 1));
}

// --- Jukebox -------------------------------------------------------------
void jukeboxSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &jukebox = static_cast<const JukeboxBlockEntity &>(be);
  // `if (!getTheItem().isEmpty()) output.store("RecordItem", ...)`
  if (!jukebox.item.empty())
    nbt_util::putTag(out, "RecordItem", encodeItem(jukebox.item));
  // `if (jukeboxSongPlayer.getSong() != null) output.putLong("ticks_since_song_started", ...)`
  // "getSong() != null" 是 song player 的状态（songActive），不是「槽里有唱片」。
  if (jukebox.songActive) {
    nbt_util::putTag(out, "ticks_since_song_started",
                     nbt_util::intTag(4, jukebox.ticksSinceSongStarted));
  }
}

void jukeboxLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &jukebox = static_cast<JukeboxBlockEntity &>(be);
  jukebox.item = {};
  jukebox.songActive = false;
  jukebox.ticksSinceSongStarted = 0;
  if (const nbt::Tag *record = in.get("RecordItem"))
    jukebox.item = decodeItem(*record);
  // `input.getLong("ticks_since_song_started").ifPresent(ticks -> setSongWithoutPlaying(...))`
  if (const nbt::Tag *ticks = in.get("ticks_since_song_started");
      ticks && ticks->isInteger()) {
    const std::int64_t value = ticks->asNumber();
    const std::string id = JukeboxBlockEntity::songIdOf(jukebox.item);
    const auto song = id.empty() ? std::nullopt : findJukeboxSongDefinition(id);
    // `setSongWithoutPlaying` 只在 `!hasFinished(ticks)` 时记录。
    if (song && value >= 0 &&
        value < static_cast<std::int64_t>(jukeboxSongEndTicks(*song))) {
      jukebox.songActive = true;
      jukebox.ticksSinceSongStarted = value;
    }
  }
}

// --- DecoratedPot --------------------------------------------------------
void decoratedPotSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &pot = static_cast<const DecoratedPotBlockEntity &>(be);
  // `if (!decorations.equals(EMPTY)) output.store("sherds", PotDecorations.CODEC, ...)`
  // PotDecorations.CODEC = ITEM.byNameCodec().sizeLimitedListOf(4) → TAG_List(String)。
  if (!pot.decorationsEmpty()) {
    nbt::Tag sherds = nbt::Tag::makeList(8);
    auto &sherdList = sherds.asList();
    // `ordered()` 把 empty 还原成 `minecraft:brick`；列表长度由最靠后的非空面决定
    //（Codec 的 sizeLimitedListOf 允许短于 4 的列表，`getItem(i)` 对越界下标返回 empty）。
    std::size_t last = 0;
    for (std::size_t i = 0; i < pot.sherds.size(); ++i) {
      if (!pot.sherds[i].empty() && pot.sherds[i] != "minecraft:brick")
        last = i + 1;
    }
    sherdList.reserve(last);
    for (std::size_t i = 0; i < last; ++i) {
      sherdList.push_back(nbt::Tag::makeString(
          pot.sherds[i].empty() ? std::string_view("minecraft:brick")
                                : std::string_view(pot.sherds[i])));
    }
    nbt_util::putTag(out, "sherds", std::move(sherds));
  }
  // `if (!trySaveLootTable(output) && !item.isEmpty()) output.store("item", ...)`
  if (!pot.trySaveLootTable(out) && !pot.item.empty())
    nbt_util::putTag(out, "item", encodeItem(pot.item));
}

void decoratedPotLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &pot = static_cast<DecoratedPotBlockEntity &>(be);
  pot.sherds = {};
  pot.hasSherds = false;
  pot.item = {};
  if (const nbt::Tag *sherds = in.get("sherds"); sherds && sherds->isList()) {
    pot.hasSherds = true;
    const auto &sherdList = sherds->asList();
    for (std::size_t i = 0; i < sherdList.size() && i < pot.sherds.size();
         ++i) {
      if (sherdList[i].isString())
        pot.sherds[i] = sherdList[i].asString();
    }
    if (pot.decorationsEmpty())
      pot.hasSherds = false;
  }
  // `if (!tryLoadLootTable(input)) item = read("item") else item = EMPTY`
  if (!pot.tryLoadLootTable(in)) {
    if (const nbt::Tag *item = in.get("item"))
      pot.item = decodeItem(*item);
  }
}

// --- ChiseledBookshelf ---------------------------------------------------
void chiseledBookshelfSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &shelf = static_cast<const ChiseledBookShelfBlockEntity &>(be);
  nbt_util::putTag(
      out, "Items",
      encodeItemsList(std::vector<ItemStack>(shelf.items.begin(),
                                             shelf.items.end())));
  nbt_util::putTag(out, "last_interacted_slot",
                   nbt_util::intTag(3, shelf.lastInteractedSlot));
}

void chiseledBookshelfLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &shelf = static_cast<ChiseledBookShelfBlockEntity &>(be);
  for (ItemStack &stack : shelf.items)
    stack = {};
  std::vector<ItemStack> items(shelf.items.size());
  decodeItemsList(in, items);
  for (std::size_t i = 0; i < shelf.items.size(); ++i)
    shelf.items[i] = std::move(items[i]);
  // `this.lastInteractedSlot = input.getIntOr("last_interacted_slot", -1)`
  shelf.lastInteractedSlot = static_cast<int>(
      nbt_util::getInt(in, "last_interacted_slot").value_or(-1));
}

// --- Shelf ---------------------------------------------------------------
void shelfSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &shelf = static_cast<const ShelfBlockEntity &>(be);
  nbt_util::putTag(
      out, "Items",
      encodeItemsList(std::vector<ItemStack>(shelf.items.begin(),
                                             shelf.items.end())));
  nbt_util::putTag(
      out, "align_items_to_bottom",
      nbt_util::intTag(1, shelf.alignItemsToBottom ? 1 : 0));
}

void shelfLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &shelf = static_cast<ShelfBlockEntity &>(be);
  for (ItemStack &stack : shelf.items)
    stack = {};
  std::vector<ItemStack> items(shelf.items.size());
  decodeItemsList(in, items);
  for (std::size_t i = 0; i < shelf.items.size(); ++i)
    shelf.items[i] = std::move(items[i]);
  shelf.alignItemsToBottom =
      nbt_util::getBool(in, "align_items_to_bottom").value_or(false);
}

// --- Brushable -----------------------------------------------------------
void brushableSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &brushable = static_cast<const BrushableBlockEntity &>(be);
  // 对应 `BrushableBlockEntity.saveAdditional`（BrushableBlockEntity.java:220-226）：
  // 仅持久化战利品表或 `item`；瞬态 `hit_direction` 仅通过 `getUpdateTag`（`brushableBuildUpdateTag`）
  // 同步给客户端，不写入普通存档。
  if (!brushable.trySaveLootTable(out) && !brushable.item.empty())
    nbt_util::putTag(out, "item", encodeItem(brushable.item));
}

void brushableLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &brushable = static_cast<BrushableBlockEntity &>(be);
  brushable.item = {};
  brushable.hitDirection.reset();
  brushable.brushCount = 0;
  brushable.brushCountResetsAtTick = 0;
  brushable.coolDownEndsAtTick = 0;
  if (!brushable.tryLoadLootTable(in)) {
    if (const nbt::Tag *item = in.get("item"))
      brushable.item = decodeItem(*item);
  }
  if (const nbt::Tag *dir = in.get("hit_direction");
      dir && dir->isInteger() && dir->asNumber() >= 0 && dir->asNumber() <= 5)
    brushable.hitDirection = static_cast<Direction>(dir->asNumber());
}

// --- CopperGolemStatue ---------------------------------------------------
// `CopperGolemStatueBlockEntity` 没有 saveAdditional/loadAdditional 覆写。
void copperGolemStatueSave(const BlockEntity &, nbt::Tag &) {}
void copperGolemStatueLoad(BlockEntity &, const nbt::Tag &) {}

// --- Bell / EnderChest ---------------------------------------------------
void bellSave(const BlockEntity &, nbt::Tag &) {}
void bellLoad(BlockEntity &, const nbt::Tag &) {}
void enderChestSave(const BlockEntity &, nbt::Tag &) {}
void enderChestLoad(BlockEntity &, const nbt::Tag &) {}

// --- EndGateway（TheEndGatewayBlockEntity.java:50-65）---------------------
void endGatewaySave(const BlockEntity &be, nbt::Tag &out) {
  const auto &gw = static_cast<const EndGatewayBlockEntity &>(be);
  nbt_util::putTag(out, "Age", nbt::Tag::makeLong(gw.age));
  if (gw.exitPortal.has_value()) {
    nbt_util::putTag(out, "exit_portal",
                     nbt::Tag::makeIntArray({gw.exitPortal->x, gw.exitPortal->y,
                                             gw.exitPortal->z}));
  }
  if (gw.exactTeleport) {
    nbt_util::putTag(out, "ExactTeleport", nbt::Tag::makeByte(1));
  }
}

void endGatewayLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &gw = static_cast<EndGatewayBlockEntity &>(be);
  if (const nbt::Tag *ageTag = in.get("Age"); ageTag && ageTag->isInteger()) {
    gw.age = ageTag->asNumber();
  } else {
    gw.age = 0;
  }
  gw.exitPortal.reset();
  if (const nbt::Tag *exitTag = in.get("exit_portal")) {
    auto inSpawnableBounds = [](Pos p) noexcept {
      return p.x >= -30000000 && p.x < 30000000 && p.z >= -30000000 &&
             p.z < 30000000 && p.y >= -20000000 && p.y < 20000000;
    };
    if (exitTag->isIntArray() && exitTag->asInts().size() == 3) {
      const auto &v = exitTag->asInts();
      const Pos p{v[0], v[1], v[2]};
      if (inSpawnableBounds(p))
        gw.exitPortal = p;
    } else if (exitTag->isCompound()) {
      const nbt::Tag *tx = exitTag->get("X");
      const nbt::Tag *ty = exitTag->get("Y");
      const nbt::Tag *tz = exitTag->get("Z");
      if (tx && ty && tz && tx->isInteger() && ty->isInteger() &&
          tz->isInteger()) {
        const Pos p{static_cast<int>(tx->asNumber()),
                    static_cast<int>(ty->asNumber()),
                    static_cast<int>(tz->asNumber())};
        if (inSpawnableBounds(p))
          gw.exitPortal = p;
      }
    }
  }
  gw.exactTeleport = nbt_util::getBool(in, "ExactTeleport").value_or(false);
}

// --- DaylightDetector ----------------------------------------------------
// `DaylightDetectorBlockEntity.java` 没有任何 saveAdditional/loadAdditional 覆写：
// 光强是方块状态 `POWER`，不是 BE 字段。两者都是**有意**的空实现。
void daylightDetectorSave(const BlockEntity &, nbt::Tag &) {}
void daylightDetectorLoad(BlockEntity &, const nbt::Tag &) {}

// --- EnchantingTable（EnchantingTableBlockEntity.java:39-49）--------------
void enchantingTableSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &table = static_cast<const EnchantingTableBlockEntity &>(be);
  // `output.storeNullable("CustomName", ComponentSerialization.CODEC, this.name)`
  // → 只有真正解析出名字时才写键（空 Component / 缺省都不写）。
  if (table.hasCustomName())
    nbt_util::putTag(out, "CustomName", *table.customName);
}

void enchantingTableLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &table = static_cast<EnchantingTableBlockEntity &>(be);
  // `this.name = parseCustomNameSafe(input, "CustomName")`：空字符串按"没有名字"处理。
  table.customName.reset();
  if (const nbt::Tag *name = in.get("CustomName"); name && tagHasText(*name))
    table.customName = *name;
}

// --- Beacon（BeaconBlockEntity.java:saveAdditional/loadAdditional）---------
void beaconSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &beacon = static_cast<const BeaconBlockEntity &>(be);
  auto storeEffect = [&](std::string_view field,
                         std::optional<MobEffectId> effect) {
    if (effect)
      nbt_util::putTag(out, std::string(field),
                       nbt_util::strTag(mobEffectDef(*effect).name));
  };
  // 字段顺序与 Java 一致：primary_effect -> secondary_effect -> Levels ->
  // CustomName -> lock。
  storeEffect("primary_effect", beacon.primaryPower);
  storeEffect("secondary_effect", beacon.secondaryPower);
  // 26.1 `saveAdditional` 无条件写 `Levels`（即使为 0）。
  nbt_util::putTag(out, "Levels", nbt::Tag::makeInt(beacon.levels));
  if (beacon.hasCustomName())
    nbt_util::putTag(out, "CustomName", *beacon.customName);
  if (beacon.lockKey)
    nbt_util::putTag(out, "lock", *beacon.lockKey);
}

void beaconLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &beacon = static_cast<BeaconBlockEntity &>(be);
  auto loadEffect = [&](std::string_view field) -> std::optional<MobEffectId> {
    const nbt::Tag *tag = in.get(field);
    if (!tag || tag->type() != 8)
      return std::nullopt;
    const auto id = mobEffectIdFromName(tag->asStringView());
    if (!id || !BeaconBlockEntity::isValidEffect(*id))
      return std::nullopt;
    return id;
  };
  beacon.primaryPower = loadEffect("primary_effect");
  beacon.secondaryPower = loadEffect("secondary_effect");
  // 与 26.1 `loadAdditional` 一致：**不**读回 `Levels`（由 `updateBase` 重算）。
  beacon.customName.reset();
  if (const nbt::Tag *name = in.get("CustomName"); name && tagHasText(*name))
    beacon.customName = *name;
  beacon.lockKey.reset();
  if (const nbt::Tag *lock = in.get("lock"))
    beacon.lockKey = *lock;
}

bool beaconBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // `getUpdateTag` = `saveCustomOnly`（本类型没有 metadata 键）。
  beaconSave(be, out);
  return true;
}

// --- EndPortal -----------------------------------------------------------
// `TheEndPortalBlockEntity` 没有 saveAdditional/loadAdditional 覆写。
void endPortalSave(const BlockEntity &, nbt::Tag &) {}
void endPortalLoad(BlockEntity &, const nbt::Tag &) {}

// --- Spawner（`SpawnerBlockEntity.java` + `BaseSpawner.java`）---------------
//
// 编码完全对照 `BaseSpawner.save`：7 个 TAG_Short + storeNullable(SpawnData) +
// SpawnPotentials。**唯一**的有意差异见 storage_entities.hpp 的注释：
// SpawnPotentials 只在"读入时存在且非空"时写回，避免为空状态凭空造键。
void spawnerSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &spawner = static_cast<const SpawnerBlockEntity &>(be);
  nbt_util::putTag(
      out, "Delay",
      nbt::Tag::makeShort(static_cast<std::int16_t>(spawner.spawnDelay)));
  nbt_util::putTag(
      out, "MinSpawnDelay",
      nbt::Tag::makeShort(static_cast<std::int16_t>(spawner.minSpawnDelay)));
  nbt_util::putTag(
      out, "MaxSpawnDelay",
      nbt::Tag::makeShort(static_cast<std::int16_t>(spawner.maxSpawnDelay)));
  nbt_util::putTag(
      out, "SpawnCount",
      nbt::Tag::makeShort(static_cast<std::int16_t>(spawner.spawnCount)));
  nbt_util::putTag(out, "MaxNearbyEntities",
                   nbt::Tag::makeShort(
                       static_cast<std::int16_t>(spawner.maxNearbyEntities)));
  nbt_util::putTag(out, "RequiredPlayerRange",
                   nbt::Tag::makeShort(
                       static_cast<std::int16_t>(spawner.requiredPlayerRange)));
  nbt_util::putTag(
      out, "SpawnRange",
      nbt::Tag::makeShort(static_cast<std::int16_t>(spawner.spawnRange)));
  // `output.storeNullable("SpawnData", ...)`：只有存在才写。
  if (spawner.spawnData.has_value() && !spawner.spawnData->isEnd() &&
      !(spawner.spawnData->isCompound() &&
        spawner.spawnData->asCompound().empty())) {
    nbt_util::putTag(out, "SpawnData", *spawner.spawnData);
  }
  // 有意偏离原版：缺省/空列表时不写键（见头文件注释），保证空状态往返恒等。
  if (spawner.spawnPotentials.has_value() &&
      !spawner.spawnPotentials->isEnd() &&
      !(spawner.spawnPotentials->isList() &&
        spawner.spawnPotentials->asList().empty())) {
    nbt_util::putTag(out, "SpawnPotentials", *spawner.spawnPotentials);
  }
}

// --- CreakingHeart（`CreakingHeartBlockEntity.java:345-357`）---------------
// `input.read("creaking", UUIDUtil.CODEC)` / `output.store("creaking", UUIDUtil.CODEC, ...)`：
// UUID 写成 4 个 int32 的 TAG_Int_Array；空状态**不写**键。
void creakingHeartSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &heart = static_cast<const CreakingHeartBlockEntity &>(be);
  if (!heart.creakingUuid)
    return;
  const auto &uuid = *heart.creakingUuid;
  nbt_util::putTag(out, "creaking",
                   nbt::Tag::makeIntArray(std::vector<std::int32_t>(
                       uuid.begin(), uuid.end())));
}

void creakingHeartLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &heart = static_cast<CreakingHeartBlockEntity &>(be);
  heart.creakingUuid.reset();
  heart.ticksExisted = 0;
  if (const nbt::Tag *uuid = in.get("creaking");
      uuid && uuid->isIntArray() && uuid->asInts().size() == 4) {
    std::array<std::int32_t, 4> value{};
    for (std::size_t i = 0; i < 4; ++i)
      value[i] = uuid->asInts()[i];
    // `setCreakingInfo(UUID)` 把 ticksExisted 归零（宽限期从读档重新开始）。
    heart.creakingUuid = value;
    heart.ticksExisted = 0;
  }
}

// --- Conduit（`ConduitBlockEntity.java:56-75`）-------------------------------
// `input.read("Target", EntityReference.codec())` / `EntityReference.store(..., "Target")`：
// UUID 写成 4 个 int32 的 TAG_Int_Array；空状态**不写**键。
void conduitSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &conduit = static_cast<const ConduitBlockEntity &>(be);
  if (!conduit.targetUuid)
    return;
  const auto &uuid = *conduit.targetUuid;
  nbt_util::putTag(out, "Target",
                   nbt::Tag::makeIntArray(
                       std::vector<std::int32_t>(uuid.begin(), uuid.end())));
}

void conduitLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &conduit = static_cast<ConduitBlockEntity &>(be);
  conduit.targetUuid.reset();
  if (const nbt::Tag *uuid = in.get("Target");
      uuid && uuid->isIntArray() && uuid->asInts().size() == 4) {
    std::array<std::int32_t, 4> value{};
    for (std::size_t i = 0; i < 4; ++i)
      value[i] = uuid->asInts()[i];
    conduit.targetUuid = value;
  }
}

bool conduitBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // `getUpdateTag` = `saveCustomOnly`（本类型没有 metadata 键）。
  conduitSave(be, out);
  return true;
}

// --- TrialSpawner（`TrialSpawnerBlockEntity.java` + trialspawner 包）--------
namespace {

using Uuid4 = std::array<std::int32_t, 4>;

nbt::Tag encodeUuidList(const std::vector<Uuid4> &list) {
  nbt::Tag out = nbt::Tag::makeList(11); // TAG_List(TAG_Int_Array)
  for (const Uuid4 &uuid : list) {
    out.asList().push_back(nbt::Tag::makeIntArray(
        std::vector<std::int32_t>(uuid.begin(), uuid.end())));
  }
  return out;
}

std::vector<Uuid4> decodeUuidList(const nbt::Tag *tag) {
  std::vector<Uuid4> out;
  if (!tag || !tag->isList())
    return out;
  for (const nbt::Tag &entry : tag->asList()) {
    if (!entry.isIntArray() || entry.asInts().size() != 4)
      continue;
    Uuid4 uuid{};
    for (std::size_t i = 0; i < 4; ++i)
      uuid[i] = entry.asInts()[i];
    out.push_back(uuid);
  }
  return out;
}

std::string entityIdOfSpawnDataTag(const std::optional<nbt::Tag> &spawnData) {
  if (!spawnData || !spawnData->isCompound())
    return {};
  if (const nbt::Tag *entity = spawnData->get("entity");
      entity && entity->isCompound()) {
    if (const nbt::Tag *id = entity->get("id"); id && id->isString())
      return std::string(id->asStringView());
  }
  if (const nbt::Tag *id = spawnData->get("id"); id && id->isString())
    return std::string(id->asStringView());
  return {};
}

nbt::Tag makeSpawnDataWithId(std::string_view entityId) {
  nbt::Tag entity = nbt::Tag::makeCompound();
  entity.put("id", nbt::Tag::makeString(entityId));
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("entity", std::move(entity));
  return data;
}

std::optional<Vec3> spawnDataPosition(const nbt::Tag &spawnData) {
  const nbt::Tag *pos = nullptr;
  if (const nbt::Tag *entity = extractSpawnEntityTag(spawnData))
    pos = entity->get("Pos");
  if (!pos)
    pos = spawnData.get("Pos");
  if (!pos || !pos->isList() || pos->asList().size() < 3)
    return std::nullopt;
  auto coordinate = [](const nbt::Tag &value) {
    if (!value.isNumeric())
      return 0.0;
    return value.isInteger() ? static_cast<double>(value.asNumber())
                             : value.asReal();
  };
  return Vec3{coordinate(pos->asList()[0]), coordinate(pos->asList()[1]),
              coordinate(pos->asList()[2])};
}

// 对应 `WeightedList.getRandom(random)`：`[{weight, data}]` 加权挑选。
const nbt::Tag *pickWeightedData(World &world, const nbt::Tag &list) {
  if (!list.isList())
    return nullptr;
  const auto &entries = list.asList();
  std::vector<int> weights;
  weights.reserve(entries.size());
  int totalWeight = 0;
  for (const nbt::Tag &entry : entries) {
    int weight = 1;
    if (entry.isCompound()) {
      if (const nbt::Tag *w = entry.get("weight"); w && w->isInteger())
        weight = static_cast<int>(w->asNumber());
    }
    weights.push_back(std::max(weight, 0));
    totalWeight += weights.back();
  }
  if (totalWeight <= 0)
    return nullptr;
  int roll = world.random.nextInt(totalWeight);
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (roll < weights[i]) {
      if (entries[i].isCompound()) {
        if (const nbt::Tag *data = entries[i].get("data"))
          return data;
      }
      return &entries[i];
    }
    roll -= weights[i];
  }
  return nullptr;
}

std::int64_t blockPosAsLong(Pos pos) noexcept {
  return (static_cast<std::int64_t>(pos.x & 0x3FFFFFF) << 38) |
         (static_cast<std::int64_t>(pos.z & 0x3FFFFFF) << 12) |
         static_cast<std::int64_t>(pos.y & 0xFFF);
}

} // namespace

} // namespace storage_detail

TrialSpawnerConfig TrialSpawnerConfig::defaults(bool ominous) {
  // Matches TrialSpawner.FullConfig.MAP_CODEC / TrialSpawnerConfig.DEFAULT
  // (TrialSpawner.java:390-391, TrialSpawnerConfig.java:29,83-95):
  // missing ominous_config and inline ominous configs without loot_tables_to_eject
  // inherit the regular default loot tables; ominous presets override explicitly.
  (void)ominous;
  TrialSpawnerConfig config;
  config.lootTablesToEject = {
      {"minecraft:spawners/trial_chamber/consumables", 1},
      {"minecraft:spawners/trial_chamber/key", 1}};
  return config;
}

namespace {

std::mutex &trialConfigRootMutex() {
  static std::mutex mtx;
  return mtx;
}

std::optional<std::filesystem::path> &trialConfigRootStorage() {
  static std::optional<std::filesystem::path> root;
  return root;
}

std::string normalizeResourceKey(std::string_view raw) {
  if (raw.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(raw);
  return std::string(raw);
}

nbt::Tag jsonToNbtValue(JsonVal v);

nbt::Tag buildTrialSpawnData(std::string_view entityId,
                             std::optional<bool> isBaby = std::nullopt,
                             std::optional<int> slimeSize = std::nullopt,
                             std::string_view equipmentTable = {}) {
  nbt::Tag entity = nbt::Tag::makeCompound();
  entity.put("id", nbt::Tag::makeString(std::string(entityId)));
  if (isBaby)
    entity.put("IsBaby", nbt::Tag::makeByte(*isBaby ? 1 : 0));
  if (slimeSize)
    entity.put("Size", nbt::Tag::makeByte(static_cast<std::int8_t>(*slimeSize)));
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("entity", std::move(entity));
  if (!equipmentTable.empty()) {
    nbt::Tag eq = nbt::Tag::makeCompound();
    eq.put("loot_table", nbt::Tag::makeString(std::string(equipmentTable)));
    eq.put("slot_drop_chances", nbt::Tag::makeFloat(0.0f));
    data.put("equipment", std::move(eq));
  }
  return data;
}

nbt::Tag makeWeightedSpawnPotentials(
    std::initializer_list<std::pair<int, nbt::Tag>> items) {
  nbt::Tag list = nbt::Tag::makeList(10);
  for (const auto &[weight, data] : items) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("weight", nbt::Tag::makeInt(weight));
    entry.put("data", data);
    list.asList().push_back(std::move(entry));
  }
  return list;
}

const std::vector<TrialSpawnerConfig::LootEntry> &ominousTrialChamberLoot() {
  static const std::vector<TrialSpawnerConfig::LootEntry> kLoot{
      {"minecraft:spawners/ominous/trial_chamber/key", 3},
      {"minecraft:spawners/ominous/trial_chamber/consumables", 7},
  };
  return kLoot;
}

TrialSpawnerConfig makeBuiltInTrialConfig(float sim, float simPerPlayer,
                                          int ticksBetween, float total,
                                          float totalPerPlayer,
                                          nbt::Tag potentials, bool ominous) {
  TrialSpawnerConfig cfg = TrialSpawnerConfig::defaults(ominous);
  cfg.simultaneousMobs = sim;
  cfg.simultaneousMobsAddedPerPlayer = simPerPlayer;
  cfg.ticksBetweenSpawn = ticksBetween;
  cfg.totalMobs = total;
  cfg.totalMobsAddedPerPlayer = totalPerPlayer;
  cfg.spawnPotentials = std::move(potentials);
  if (ominous)
    cfg.lootTablesToEject = ominousTrialChamberLoot();
  return cfg;
}

std::optional<TrialSpawnerConfig>
findBuiltInTrialSpawnerConfig(std::string_view rawId) {
  std::string key = normalizeResourceKey(rawId);
  constexpr std::string_view kPrefix = "minecraft:trial_spawner/";
  if (key.starts_with(kPrefix))
    key = "minecraft:" + key.substr(kPrefix.size());

  constexpr std::string_view eqMelee = "minecraft:equipment/trial_chamber_melee";
  constexpr std::string_view eqRanged =
      "minecraft:equipment/trial_chamber_ranged";

  struct Spec {
    std::string_view key;
    std::string_view mob;
    float sim;
    float simPerPlayer;
    int ticks;
    float total;
    float totalPerPlayer;
    bool ominous;
    std::string_view eq;
    std::optional<bool> baby;
    bool slime;
  };
  static constexpr std::array<Spec, 28> kTable{{
      {"minecraft:trial_chamber/breeze/normal", "minecraft:breeze", 1.0f, 0.5f, 20, 2.0f, 1.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/breeze/ominous", "minecraft:breeze", 2.0f, 0.5f, 20, 4.0f, 1.0f, true, {}, std::nullopt, false},
      {"minecraft:trial_chamber/melee/husk/normal", "minecraft:husk", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/melee/husk/ominous", "minecraft:husk", 3.0f, 0.5f, 20, 6.0f, 2.0f, true, eqMelee, std::nullopt, false},
      {"minecraft:trial_chamber/melee/spider/normal", "minecraft:spider", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/melee/spider/ominous", "minecraft:spider", 4.0f, 0.5f, 20, 12.0f, 2.0f, true, {}, std::nullopt, false},
      {"minecraft:trial_chamber/melee/zombie/normal", "minecraft:zombie", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/melee/zombie/ominous", "minecraft:zombie", 3.0f, 0.5f, 20, 6.0f, 2.0f, true, eqMelee, std::nullopt, false},
      {"minecraft:trial_chamber/ranged/poison_skeleton/normal", "minecraft:bogged", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/ranged/poison_skeleton/ominous", "minecraft:bogged", 3.0f, 0.5f, 20, 6.0f, 2.0f, true, eqRanged, std::nullopt, false},
      {"minecraft:trial_chamber/ranged/skeleton/normal", "minecraft:skeleton", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/ranged/skeleton/ominous", "minecraft:skeleton", 3.0f, 0.5f, 20, 6.0f, 2.0f, true, eqRanged, std::nullopt, false},
      {"minecraft:trial_chamber/ranged/stray/normal", "minecraft:stray", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/ranged/stray/ominous", "minecraft:stray", 3.0f, 0.5f, 20, 6.0f, 2.0f, true, eqRanged, std::nullopt, false},
      {"minecraft:trial_chamber/slow_ranged/poison_skeleton/normal", "minecraft:bogged", 4.0f, 2.0f, 160, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/slow_ranged/poison_skeleton/ominous", "minecraft:bogged", 4.0f, 2.0f, 160, 6.0f, 2.0f, true, eqRanged, std::nullopt, false},
      {"minecraft:trial_chamber/slow_ranged/skeleton/normal", "minecraft:skeleton", 4.0f, 2.0f, 160, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/slow_ranged/skeleton/ominous", "minecraft:skeleton", 4.0f, 2.0f, 160, 6.0f, 2.0f, true, eqRanged, std::nullopt, false},
      {"minecraft:trial_chamber/slow_ranged/stray/normal", "minecraft:stray", 4.0f, 2.0f, 160, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/slow_ranged/stray/ominous", "minecraft:stray", 4.0f, 2.0f, 160, 6.0f, 2.0f, true, eqRanged, std::nullopt, false},
      {"minecraft:trial_chamber/small_melee/baby_zombie/normal", "minecraft:zombie", 2.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, true, false},
      {"minecraft:trial_chamber/small_melee/baby_zombie/ominous", "minecraft:zombie", 2.0f, 0.5f, 20, 6.0f, 2.0f, true, eqMelee, true, false},
      {"minecraft:trial_chamber/small_melee/cave_spider/normal", "minecraft:cave_spider", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/small_melee/cave_spider/ominous", "minecraft:cave_spider", 4.0f, 0.5f, 20, 12.0f, 2.0f, true, {}, std::nullopt, false},
      {"minecraft:trial_chamber/small_melee/silverfish/normal", "minecraft:silverfish", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, false},
      {"minecraft:trial_chamber/small_melee/silverfish/ominous", "minecraft:silverfish", 4.0f, 0.5f, 20, 12.0f, 2.0f, true, {}, std::nullopt, false},
      {"minecraft:trial_chamber/small_melee/slime/normal", "minecraft:slime", 3.0f, 0.5f, 20, 6.0f, 2.0f, false, {}, std::nullopt, true},
      {"minecraft:trial_chamber/small_melee/slime/ominous", "minecraft:slime", 4.0f, 0.5f, 20, 12.0f, 2.0f, true, {}, std::nullopt, true},
  }};
  for (const auto &s : kTable) {
    if (s.key != key)
      continue;
    nbt::Tag potentials =
        s.slime
            ? makeWeightedSpawnPotentials(
                  {{3, buildTrialSpawnData("minecraft:slime", std::nullopt, 1)},
                   {1, buildTrialSpawnData("minecraft:slime", std::nullopt, 2)}})
            : makeWeightedSpawnPotentials(
                  {{1, buildTrialSpawnData(s.mob, s.baby, std::nullopt, s.eq)}});
    return makeBuiltInTrialConfig(s.sim, s.simPerPlayer, s.ticks, s.total,
                                  s.totalPerPlayer, std::move(potentials),
                                  s.ominous);
  }
  return std::nullopt;
}

nbt::Tag jsonToNbtValue(JsonVal v) {
  if (v.isBool())
    return nbt::Tag::makeByte(v.asBool() ? 1 : 0);
  if (v.isNumber()) {
    if (const auto i32 = v.tryInt32())
      return nbt::Tag::makeInt(*i32);
    return nbt::Tag::makeFloat(static_cast<float>(v.asDouble()));
  }
  if (v.isString())
    return nbt::Tag::makeString(v.asString());
  if (v.isArray()) {
    if (v.empty())
      return nbt::Tag::makeList(0);
    std::vector<nbt::Tag> elems;
    elems.reserve(v.size());
    for (const JsonVal el : v.items())
      elems.push_back(jsonToNbtValue(el));
    const std::uint8_t elemType = elems.front().type();
    nbt::Tag list = nbt::Tag::makeList(elemType);
    list.asList() = std::move(elems);
    return list;
  }
  if (v.isObject()) {
    nbt::Tag comp = nbt::Tag::makeCompound();
    for (const auto [k, val] : v.entries())
      comp.put(std::string(k), jsonToNbtValue(val));
    return comp;
  }
  return nbt::Tag{};
}

} // namespace

void setTrialSpawnerConfigRoot(std::optional<std::filesystem::path> root) {
  std::lock_guard lock(trialConfigRootMutex());
  trialConfigRootStorage() = std::move(root);
}

std::optional<TrialSpawnerConfig>
resolveTrialSpawnerConfig(std::string_view configId) {
  const std::string normalized = normalizeResourceKey(configId);
  const auto colon = normalized.find(':');
  const std::string_view ns =
      std::string_view(normalized).substr(0, colon);
  std::string_view rel = std::string_view(normalized).substr(colon + 1);
  if (rel.starts_with("trial_spawner/"))
    rel.remove_prefix(std::string_view("trial_spawner/").size());
  const bool looksOminous = rel.ends_with("/ominous");

  std::optional<std::filesystem::path> root;
  {
    std::lock_guard lock(trialConfigRootMutex());
    root = trialConfigRootStorage();
  }
  if (root && !rel.empty() && rel.find("..") == std::string_view::npos) {
    const std::filesystem::path candidates[] = {
        *root / std::string(ns) / "trial_spawner" / (std::string(rel) + ".json"),
        *root / "data" / std::string(ns) / "trial_spawner" /
            (std::string(rel) + ".json"),
        *root / (std::string(rel) + ".json"),
    };
    for (const auto &candidate : candidates) {
      std::ifstream in(candidate, std::ios::binary);
      if (!in.is_open())
        continue;
      std::string jsonStr((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
      const JsonDoc doc = JsonDoc::parse(jsonStr);
      if (doc && doc.root().isObject()) {
        return TrialSpawnerConfig::fromTag(jsonToNbtValue(doc.root()),
                                           looksOminous);
      }
    }
  }
  return findBuiltInTrialSpawnerConfig(normalized);
}

TrialSpawnerConfig TrialSpawnerConfig::fromTag(const nbt::Tag &tag,
                                               bool ominous) {
  if (tag.isString()) {
    if (auto resolved = resolveTrialSpawnerConfig(tag.asStringView()))
      return *resolved;
    return defaults(ominous);
  }
  TrialSpawnerConfig config = defaults(ominous);
  if (!tag.isCompound())
    return config;
  auto readInt = [&tag](std::string_view key, int fallback) {
    const nbt::Tag *value = tag.get(std::string(key));
    return value && value->isInteger()
               ? static_cast<int>(value->asNumber())
               : fallback;
  };
  auto readFloat = [&tag](std::string_view key, float fallback) {
    const nbt::Tag *value = tag.get(std::string(key));
    if (!value || !value->isNumeric())
      return fallback;
    return value->isInteger()
               ? static_cast<float>(value->asNumber())
               : static_cast<float>(value->asReal());
  };
  config.spawnRange = readInt("spawn_range", config.spawnRange);
  config.totalMobs = readFloat("total_mobs", config.totalMobs);
  config.simultaneousMobs =
      readFloat("simultaneous_mobs", config.simultaneousMobs);
  config.totalMobsAddedPerPlayer =
      readFloat("total_mobs_added_per_player",
                config.totalMobsAddedPerPlayer);
  config.simultaneousMobsAddedPerPlayer =
      readFloat("simultaneous_mobs_added_per_player",
                config.simultaneousMobsAddedPerPlayer);
  config.ticksBetweenSpawn =
      readInt("ticks_between_spawn", config.ticksBetweenSpawn);
  if (const nbt::Tag *potentials = tag.get("spawn_potentials");
      potentials && potentials->isList() && !potentials->asList().empty()) {
    config.spawnPotentials = *potentials;
  }
  if (const nbt::Tag *tables = tag.get("loot_tables_to_eject");
      tables && tables->isList()) {
    std::vector<TrialSpawnerConfig::LootEntry> entries;
    for (const nbt::Tag &entry : tables->asList()) {
      if (!entry.isCompound())
        continue;
      const nbt::Tag *data = entry.get("data");
      if (!data || !data->isString())
        continue;
      int weight = 1;
      if (const nbt::Tag *w = entry.get("weight"); w && w->isInteger())
        weight = static_cast<int>(w->asNumber());
      entries.push_back({std::string(data->asStringView()), weight});
    }
    config.lootTablesToEject = std::move(entries);
  }
  if (const nbt::Tag *item = tag.get("items_to_drop_when_ominous");
      item && item->isString()) {
    config.itemsToDropWhenOminous = std::string(item->asStringView());
  }
  return config;
}

nbt::Tag TrialSpawnerConfig::toTag() const {
  nbt::Tag out = nbt::Tag::makeCompound();
  nbt_util::putTag(out, "spawn_range", nbt::Tag::makeInt(spawnRange));
  nbt_util::putTag(out, "total_mobs", nbt::Tag::makeFloat(totalMobs));
  nbt_util::putTag(out, "simultaneous_mobs",
                   nbt::Tag::makeFloat(simultaneousMobs));
  nbt_util::putTag(out, "total_mobs_added_per_player",
                   nbt::Tag::makeFloat(totalMobsAddedPerPlayer));
  nbt_util::putTag(out, "simultaneous_mobs_added_per_player",
                   nbt::Tag::makeFloat(simultaneousMobsAddedPerPlayer));
  nbt_util::putTag(out, "ticks_between_spawn",
                   nbt::Tag::makeInt(ticksBetweenSpawn));
  if (spawnPotentials && spawnPotentials->isList() &&
      !spawnPotentials->asList().empty()) {
    nbt_util::putTag(out, "spawn_potentials", *spawnPotentials);
  }
  nbt::Tag tables = nbt::Tag::makeList(10);
  for (const LootEntry &entry : lootTablesToEject) {
    nbt::Tag item = nbt::Tag::makeCompound();
    item.put("data", nbt::Tag::makeString(entry.id));
    item.put("weight", nbt::Tag::makeInt(entry.weight));
    tables.asList().push_back(std::move(item));
  }
  nbt_util::putTag(out, "loot_tables_to_eject", std::move(tables));
  nbt_util::putTag(out, "items_to_drop_when_ominous",
                   nbt::Tag::makeString(itemsToDropWhenOminous));
  return out;
}

bool TrialSpawnerConfig::operator==(const TrialSpawnerConfig &other) const {
  if (spawnRange != other.spawnRange || totalMobs != other.totalMobs ||
      simultaneousMobs != other.simultaneousMobs ||
      totalMobsAddedPerPlayer != other.totalMobsAddedPerPlayer ||
      simultaneousMobsAddedPerPlayer !=
          other.simultaneousMobsAddedPerPlayer ||
      ticksBetweenSpawn != other.ticksBetweenSpawn ||
      itemsToDropWhenOminous != other.itemsToDropWhenOminous ||
      lootTablesToEject.size() != other.lootTablesToEject.size())
    return false;
  for (std::size_t i = 0; i < lootTablesToEject.size(); ++i) {
    if (lootTablesToEject[i].id != other.lootTablesToEject[i].id ||
        lootTablesToEject[i].weight != other.lootTablesToEject[i].weight)
      return false;
  }
  const bool hasA = spawnPotentials && spawnPotentials->isList() &&
                    !spawnPotentials->asList().empty();
  const bool hasB = other.spawnPotentials && other.spawnPotentials->isList() &&
                    !other.spawnPotentials->asList().empty();
  if (hasA != hasB)
    return false;
  if (hasA && !nbt_util::tagsEqual(*spawnPotentials, *other.spawnPotentials))
    return false;
  return true;
}

namespace {
// Matches Java `(int) Math.floor(base + perPlayer * additionalPlayers)`
// (TrialSpawnerConfig.java:50-56) with Java's saturating double->int conversion
// (NaN -> 0, <= INT_MIN -> INT_MIN, >= INT_MAX -> INT_MAX) and zero UB.
int trialSpawnerFloorSaturating(float base, float perPlayer,
                                int additionalPlayers) noexcept {
  const double sum = static_cast<double>(
      base + perPlayer * static_cast<float>(additionalPlayers));
  if (std::isnan(sum))
    return 0;
  const double floored = std::floor(sum);
  if (floored <= static_cast<double>(std::numeric_limits<int>::min()))
    return std::numeric_limits<int>::min();
  if (floored >= static_cast<double>(std::numeric_limits<int>::max()))
    return std::numeric_limits<int>::max();
  return static_cast<int>(floored);
}
} // namespace

int TrialSpawnerConfig::calculateTargetTotalMobs(int additionalPlayers) const {
  return trialSpawnerFloorSaturating(totalMobs, totalMobsAddedPerPlayer,
                                     additionalPlayers);
}

int TrialSpawnerConfig::calculateTargetSimultaneousMobs(
    int additionalPlayers) const {
  return trialSpawnerFloorSaturating(
      simultaneousMobs, simultaneousMobsAddedPerPlayer, additionalPlayers);
}

namespace storage_detail {

void trialSpawnerSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &spawner = static_cast<const TrialSpawnerBlockEntity &>(be);
  if (!spawner.registeredPlayers.empty())
    nbt_util::putTag(out, "registered_players",
                     encodeUuidList(spawner.registeredPlayers));
  if (!spawner.currentMobs.empty())
    nbt_util::putTag(out, "current_mobs",
                     encodeUuidList(spawner.currentMobs));
  if (spawner.cooldownEndsAt != 0)
    nbt_util::putTag(out, "cooldown_ends_at",
                     nbt::Tag::makeLong(spawner.cooldownEndsAt));
  if (spawner.nextMobSpawnsAt != 0)
    nbt_util::putTag(out, "next_mob_spawns_at",
                     nbt::Tag::makeLong(spawner.nextMobSpawnsAt));
  if (spawner.totalMobsSpawned != 0)
    nbt_util::putTag(out, "total_mobs_spawned",
                     nbt::Tag::makeInt(spawner.totalMobsSpawned));
  if (spawner.spawnData && spawner.spawnData->isCompound() &&
      !spawner.spawnData->asCompound().empty()) {
    nbt_util::putTag(out, "spawn_data", *spawner.spawnData);
  }
  if (spawner.ejectingLootTable)
    nbt_util::putTag(out, "ejecting_loot_table",
                     nbt::Tag::makeString(*spawner.ejectingLootTable));
  // 原始 Tag 优先（保留字符串形式/未知子键）；否则在配置偏离缺省时写出
  // 规范化 compound（对应 Java 的 optionalFieldOf(default) 编码行为）。
  if (spawner.normalConfigTag && !spawner.normalConfigTag->isEnd()) {
    nbt_util::putTag(out, "normal_config", *spawner.normalConfigTag);
  } else if (!(spawner.normalConfig ==
               TrialSpawnerConfig::defaults(/*ominous=*/false))) {
    nbt_util::putTag(out, "normal_config", spawner.normalConfig.toTag());
  }
  if (spawner.ominousConfigTag && !spawner.ominousConfigTag->isEnd()) {
    nbt_util::putTag(out, "ominous_config", *spawner.ominousConfigTag);
  } else if (!(spawner.ominousConfig ==
               TrialSpawnerConfig::defaults(/*ominous=*/true))) {
    nbt_util::putTag(out, "ominous_config", spawner.ominousConfig.toTag());
  }
  if (spawner.targetCooldownLength !=
      TrialSpawnerBlockEntity::kDefaultTargetCooldownLength) {
    nbt_util::putTag(out, "target_cooldown_length",
                     nbt::Tag::makeInt(spawner.targetCooldownLength));
  }
  if (spawner.requiredPlayerRange !=
      TrialSpawnerBlockEntity::kDefaultPlayerScanRange) {
    nbt_util::putTag(out, "required_player_range",
                     nbt::Tag::makeInt(spawner.requiredPlayerRange));
  }
}

void trialSpawnerLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &spawner = static_cast<TrialSpawnerBlockEntity &>(be);
  spawner.registeredPlayers = decodeUuidList(in.get("registered_players"));
  spawner.currentMobs = decodeUuidList(in.get("current_mobs"));
  auto readLong = [&in](std::string_view key, std::int64_t fallback) {
    const nbt::Tag *tag = in.get(std::string(key));
    return tag && tag->isInteger() ? static_cast<std::int64_t>(tag->asNumber())
                                   : fallback;
  };
  auto readInt = [&in](std::string_view key, int fallback) {
    const nbt::Tag *tag = in.get(std::string(key));
    return tag && tag->isInteger() ? static_cast<int>(tag->asNumber())
                                   : fallback;
  };
  spawner.cooldownEndsAt = readLong("cooldown_ends_at", 0);
  spawner.nextMobSpawnsAt = readLong("next_mob_spawns_at", 0);
  spawner.totalMobsSpawned = std::max(0, readInt("total_mobs_spawned", 0));
  spawner.spawnData.reset();
  if (const nbt::Tag *data = in.get("spawn_data");
      data && data->isCompound() && !data->asCompound().empty()) {
    spawner.spawnData = *data;
  }
  spawner.ejectingLootTable.reset();
  if (const nbt::Tag *table = in.get("ejecting_loot_table");
      table && table->isString()) {
    spawner.ejectingLootTable = std::string(table->asStringView());
  }
  spawner.normalConfigTag.reset();
  spawner.ominousConfigTag.reset();
  spawner.normalConfig = TrialSpawnerConfig::defaults(false);
  spawner.ominousConfig = TrialSpawnerConfig::defaults(true);
  if (const nbt::Tag *config = in.get("normal_config");
      config && !config->isEnd()) {
    spawner.normalConfigTag = *config;
    spawner.normalConfig =
        TrialSpawnerConfig::fromTag(*config, /*ominous=*/false);
  }
  if (const nbt::Tag *config = in.get("ominous_config");
      config && !config->isEnd()) {
    spawner.ominousConfigTag = *config;
    spawner.ominousConfig =
        TrialSpawnerConfig::fromTag(*config, /*ominous=*/true);
  }
  spawner.targetCooldownLength = readInt(
      "target_cooldown_length",
      TrialSpawnerBlockEntity::kDefaultTargetCooldownLength);
  spawner.requiredPlayerRange = readInt(
      "required_player_range",
      TrialSpawnerBlockEntity::kDefaultPlayerScanRange);
  spawner.ominous = false;
  spawner.dispensingLoaded = false;
  spawner.dispensing.clear();
}

bool trialSpawnerBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  const auto &spawner = static_cast<const TrialSpawnerBlockEntity &>(be);
  // `TrialSpawnerStateData.getUpdateTag(state)`：ACTIVE 时同步
  // `next_mob_spawns_at`，有 nextSpawnData 时同步 `spawn_data`。
  if (trialSpawnerStateOf(spawner.cachedState) ==
      TrialSpawnerState::Active) {
    nbt_util::putTag(out, "next_mob_spawns_at",
                     nbt::Tag::makeLong(spawner.nextMobSpawnsAt));
  }
  if (spawner.spawnData && spawner.spawnData->isCompound() &&
      !spawner.spawnData->asCompound().empty()) {
    nbt_util::putTag(out, "spawn_data", *spawner.spawnData);
  }
  return true;
}

void spawnerLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &spawner = static_cast<SpawnerBlockEntity &>(be);
  auto readShort = [&in](std::string_view key, std::int16_t fallback) {
    const nbt::Tag *tag = in.get(std::string(key));
    if (!tag || !tag->isInteger())
      return static_cast<std::int32_t>(fallback);
    return static_cast<std::int32_t>(static_cast<std::int16_t>(tag->asNumber()));
  };
  auto readInt = [&in](std::string_view key, std::int32_t fallback) {
    const nbt::Tag *tag = in.get(std::string(key));
    if (!tag || !tag->isInteger())
      return fallback;
    return static_cast<std::int32_t>(tag->asNumber());
  };
  // 对齐 `BaseSpawner.load`：仅 `Delay` 使用 `getShortOr`，其余 6 个配置字段使用 `getIntOr`。
  spawner.spawnDelay = readShort(
      "Delay", static_cast<std::int16_t>(SpawnerBlockEntity::kDefaultSpawnDelay));
  spawner.spawnData.reset();
  if (const nbt::Tag *data = in.get("SpawnData"); data && !data->isEnd())
    spawner.spawnData = *data;
  spawner.spawnPotentials.reset();
  if (const nbt::Tag *potentials = in.get("SpawnPotentials");
      potentials && !potentials->isEnd() && potentials->isList() &&
      !potentials->asList().empty()) {
    spawner.spawnPotentials = *potentials;
  }
  spawner.minSpawnDelay =
      readInt("MinSpawnDelay", SpawnerBlockEntity::kDefaultMinSpawnDelay);
  spawner.maxSpawnDelay =
      readInt("MaxSpawnDelay", SpawnerBlockEntity::kDefaultMaxSpawnDelay);
  spawner.spawnCount =
      readInt("SpawnCount", SpawnerBlockEntity::kDefaultSpawnCount);
  spawner.maxNearbyEntities = readInt(
      "MaxNearbyEntities", SpawnerBlockEntity::kDefaultMaxNearbyEntities);
  spawner.requiredPlayerRange = readInt(
      "RequiredPlayerRange", SpawnerBlockEntity::kDefaultRequiredPlayerRange);
  spawner.spawnRange =
      readInt("SpawnRange", SpawnerBlockEntity::kDefaultSpawnRange);
}


} // namespace storage_detail


// --- Spawner 结构体成员 ---------------------------------------------------
void SpawnerBlockEntity::setEntityId(std::string_view entityId) {
  // `getOrCreateNextSpawnData(...).getEntityToSpawn().putString("id", id)`：
  // 只覆盖 entity.id，SpawnData 其余子键（custom_spawn_rules / equipment / 其它
  // 实体字段）原样保留。
  if (!spawnData || !spawnData->isCompound())
    spawnData = nbt::Tag::makeCompound();
  nbt::Tag *entity = spawnData->get("entity");
  if (!entity || !entity->isCompound()) {
    nbt::Tag created = nbt::Tag::makeCompound();
    spawnData->put("entity", std::move(created));
    entity = spawnData->get("entity");
  }
  if (entity)
    entity->put("id", nbt::Tag::makeString(std::string(entityId)));
}

std::string SpawnerBlockEntity::entityId() const {
  if (!spawnData || !spawnData->isCompound())
    return {};
  if (const nbt::Tag *entity = spawnData->get("entity");
      entity && entity->isCompound()) {
    if (const nbt::Tag *id = entity->get("id"); id && id->isString())
      return std::string(id->asStringView());
  }
  return {};
}

bool SpawnerBlockEntity::spawnPotentialsEmpty() const {
  return !spawnPotentials.has_value() || !spawnPotentials->isList() ||
         spawnPotentials->asList().empty();
}

// --- TrialSpawner 结构体成员 ------------------------------------------------
std::string_view trialSpawnerStateName(TrialSpawnerState state) noexcept {
  switch (state) {
  case TrialSpawnerState::Inactive:
    return "inactive";
  case TrialSpawnerState::WaitingForPlayers:
    return "waiting_for_players";
  case TrialSpawnerState::Active:
    return "active";
  case TrialSpawnerState::WaitingForRewardEjection:
    return "waiting_for_reward_ejection";
  case TrialSpawnerState::EjectingReward:
    return "ejecting_reward";
  case TrialSpawnerState::Cooldown:
    return "cooldown";
  }
  return "inactive";
}

TrialSpawnerState trialSpawnerStateFromName(std::string_view name) noexcept {
  if (name == "waiting_for_players")
    return TrialSpawnerState::WaitingForPlayers;
  if (name == "active")
    return TrialSpawnerState::Active;
  if (name == "waiting_for_reward_ejection")
    return TrialSpawnerState::WaitingForRewardEjection;
  if (name == "ejecting_reward")
    return TrialSpawnerState::EjectingReward;
  if (name == "cooldown")
    return TrialSpawnerState::Cooldown;
  return TrialSpawnerState::Inactive;
}

TrialSpawnerState trialSpawnerStateOf(const BlockState &state) noexcept {
  return trialSpawnerStateFromName(
      state.getView("trial_spawner_state", "inactive"));
}

void TrialSpawnerBlockEntity::setEntityId(std::string_view id) {
  if (!spawnData || !spawnData->isCompound())
    spawnData = nbt::Tag::makeCompound();
  nbt::Tag *entity = spawnData->get("entity");
  if (!entity || !entity->isCompound()) {
    spawnData->put("entity", nbt::Tag::makeCompound());
    entity = spawnData->get("entity");
  }
  if (entity)
    entity->put("id", nbt::Tag::makeString(std::string(id)));
}

std::string TrialSpawnerBlockEntity::entityId() const {
  return storage_detail::entityIdOfSpawnDataTag(spawnData);
}

void TrialSpawnerBlockEntity::overrideEntityToSpawn(std::string_view id) {
  // `TrialSpawner.overrideEntityToSpawn` + `FullConfig.overrideEntity` +
  // `TrialSpawnerConfig.withSpawning`：只替换现有配置的 spawn_potentials，
  // 保留其余自定义字段与战利品表并序列化成内联配置。
  registeredPlayers.clear();
  currentMobs.clear();
  totalMobsSpawned = 0;
  nextMobSpawnsAt = 0;
  cooldownEndsAt = 0;
  ejectingLootTable.reset();
  spawnData = storage_detail::makeSpawnDataWithId(id);
  nbt::Tag potentials = nbt::Tag::makeList(10);
  {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("weight", nbt::Tag::makeInt(1));
    entry.put("data", *spawnData);
    potentials.asList().push_back(std::move(entry));
  }
  normalConfig.spawnPotentials = potentials;
  ominousConfig.spawnPotentials = std::move(potentials);
  normalConfigTag = normalConfig.toTag();
  ominousConfigTag = ominousConfig.toTag();
}

bool TrialSpawnerBlockEntity::hasMobToSpawn() const {
  if (!entityId().empty())
    return true;
  const auto &potentials = activeConfig().spawnPotentials;
  return potentials && potentials->isList() && !potentials->asList().empty();
}

bool EnchantingTableBlockEntity::hasCustomName() const {
  return customName && tagHasText(*customName);
}

namespace {

// 对应 26.1 `EasingType.symmetricCubicBezier(0.362F, 0.241F)`（`EasingType.java:56-96`）。
float applySymmetricCubicBezier(float x1, float y1, float x) noexcept {
  const float x2 = 1.0f - x1;
  const float y2 = 1.0f - y1;
  const float xa = 3.0f * x1 - 3.0f * x2 + 1.0f;
  const float xb = -6.0f * x1 + 3.0f * x2;
  const float xc = 3.0f * x1;
  const float ya = 3.0f * y1 - 3.0f * y2 + 1.0f;
  const float yb = -6.0f * y1 + 3.0f * y2;
  const float yc = 3.0f * y1;
  float t = x;
  for (int i = 0; i < 4; ++i) {
    const float gradient = (3.0f * xa * t + 2.0f * xb) * t + xc;
    if (gradient < 1.0e-5f)
      break;
    const float error = (((xa * t + xb) * t + xc) * t) - x;
    t -= error / gradient;
  }
  return ((ya * t + yb) * t + yc) * t;
}

// 对应 26.1 `Timelines.OVERWORLD_DAY` 的 `EnvironmentAttributes.SUN_ANGLE` 采样（度）。
float overworldSunAngleDegrees(const World &world) noexcept {
  if (world.dimension().hasFixedTime)
    return 0.0f;
  const std::int64_t dayTicks = ((world.dayTime() % 24000) + 24000) % 24000;
  // KeyframeTrackSampler：segment [-18000, 6000] 与 [6000, 30000]，两端值 0.0F -> 360.0F。
  const std::int64_t elapsed =
      dayTicks >= 6000 ? (dayTicks - 6000) : (dayTicks + 18000);
  if (elapsed <= 0)
    return 0.0f;
  const float alpha = static_cast<float>(elapsed) / 24000.0f;
  const float easedAlpha = applySymmetricCubicBezier(0.362f, 0.241f, alpha);
  return easedAlpha * 360.0f;
}

// 对应 26.1 `Mth.cos(double)`（`Mth.java:53-55`）：65536 点查找表语义。
float javaMthCos(double radians) noexcept {
  const std::int64_t raw =
      static_cast<std::int64_t>(radians * 10430.378350470453 + 16384.0);
  const int index = static_cast<int>(raw & 65535LL);
  return static_cast<float>(
      std::sin(static_cast<double>(index) / 10430.378350470453));
}

} // namespace

// ===========================================================================
// DaylightDetectorBlock.tickEntity / updateSignalStrength
// ===========================================================================
void daylightDetectorUpdateSignalStrength(World &world, Pos pos,
                                          const BlockState &state) {
  // `int target = level.getEffectiveSkyBrightness(pos);`
  // = `getBrightness(LightLayer.SKY, pos) - getSkyDarken()`。
  const int sky = world.skyBrightness(pos).value_or(
      (world.canSeeSky(pos) ||
       (lightPropertiesOf(state).dampening == 0 &&
        world.canSeeSky(pos.relative(Direction::Up))))
          ? 15
          : 0);
  int target = sky - world.skyDarken;

  // `float sunAngle = level.environmentAttributes().getValue(EnvironmentAttributes.SUN_ANGLE, pos) * (float)(Math.PI / 180.0);`
  constexpr float kPi = static_cast<float>(std::numbers::pi);
  constexpr float kTwoPi = static_cast<float>(std::numbers::pi * 2.0);
  constexpr float kDegToRad = static_cast<float>(std::numbers::pi / 180.0);
  float sunAngle = overworldSunAngleDegrees(world) * kDegToRad;

  const bool isInverted = propertyValue(state, PropertyKind::Inverted, 0) != 0;
  if (isInverted) {
    target = 15 - target;
  } else if (target > 0) {
    const float offset = sunAngle < kPi ? 0.0f : kTwoPi;
    sunAngle += (offset - sunAngle) * 0.2f;
    // Java `Math.round(float)` = `floor(val + 0.5f)`。
    target = static_cast<int>(
        std::floor(static_cast<float>(target) * javaMthCos(sunAngle) + 0.5f));
  }

  target = std::clamp(target, 0, 15);
  if (static_cast<int>(propertyValue(state, PropertyKind::Power, 0)) != target) {
    world.setBlock(
        pos, state.with(PropertyKind::Power, static_cast<std::uint8_t>(target)),
        3);
  }
}

namespace storage_detail {

// `DaylightDetectorBlock.tickEntity`：`if (level.getGameTime() % 20L == 0L)`。
// `getTicker` 只在 `!level.isClientSide() && level.dimensionType().hasSkyLight()`
// 时返回 ticker，因此这里对无天空光的维度直接跳过。
void daylightDetectorTickServer(World &world, Pos pos, const BlockState &state,
                                BlockEntity &) {
  if (!world.dimension().hasSkyLight)
    return;
  if (world.gameTime() % 20 != 0)
    return;
  daylightDetectorUpdateSignalStrength(world, pos, state);
}

} // namespace storage_detail

// ===========================================================================
// 世界侧强类型访问器（对应原版 `level.getBlockEntity(pos) instanceof X`）
// ===========================================================================
std::shared_ptr<SignBlockEntity> signEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<SignBlockEntity>(pos);
}
std::shared_ptr<BannerBlockEntity> bannerEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<BannerBlockEntity>(pos);
}
std::shared_ptr<SkullBlockEntity> skullEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<SkullBlockEntity>(pos);
}
std::shared_ptr<CampfireBlockEntity> campfireEntityAt(const World &world,
                                                      Pos pos) {
  return world.getBlockEntity<CampfireBlockEntity>(pos);
}
std::shared_ptr<BeehiveBlockEntity> beehiveEntityAt(const World &world,
                                                    Pos pos) {
  return world.getBlockEntity<BeehiveBlockEntity>(pos);
}
std::shared_ptr<LecternBlockEntity> lecternEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<LecternBlockEntity>(pos);
}
std::shared_ptr<JukeboxBlockEntity> jukeboxEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<JukeboxBlockEntity>(pos);
}
std::shared_ptr<DecoratedPotBlockEntity>
decoratedPotEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<DecoratedPotBlockEntity>(pos);
}
std::shared_ptr<ChiseledBookShelfBlockEntity>
chiseledBookshelfEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<ChiseledBookShelfBlockEntity>(pos);
}
std::shared_ptr<ShelfBlockEntity> shelfEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<ShelfBlockEntity>(pos);
}
std::shared_ptr<BrushableBlockEntity> brushableEntityAt(const World &world,
                                                        Pos pos) {
  return world.getBlockEntity<BrushableBlockEntity>(pos);
}
std::shared_ptr<BellBlockEntity> bellEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<BellBlockEntity>(pos);
}
std::shared_ptr<EnderChestBlockEntity> enderChestEntityAt(const World &world,
                                                          Pos pos) {
  return world.getBlockEntity<EnderChestBlockEntity>(pos);
}
std::shared_ptr<EndGatewayBlockEntity> endGatewayEntityAt(const World &world,
                                                          Pos pos) {
  return world.getBlockEntity<EndGatewayBlockEntity>(pos);
}
std::shared_ptr<DaylightDetectorBlockEntity>
daylightDetectorEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<DaylightDetectorBlockEntity>(pos);
}
std::shared_ptr<EnchantingTableBlockEntity>
enchantingTableEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<EnchantingTableBlockEntity>(pos);
}

std::shared_ptr<BeaconBlockEntity> beaconEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<BeaconBlockEntity>(pos);
}
std::shared_ptr<EndPortalBlockEntity> endPortalEntityAt(const World &world,
                                                        Pos pos) {
  return world.getBlockEntity<EndPortalBlockEntity>(pos);
}

std::shared_ptr<SpawnerBlockEntity> spawnerEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<SpawnerBlockEntity>(pos);
}

std::shared_ptr<TrialSpawnerBlockEntity>
trialSpawnerEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<TrialSpawnerBlockEntity>(pos);
}

std::shared_ptr<VaultBlockEntity> vaultEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<VaultBlockEntity>(pos);
}

std::shared_ptr<CommandBlockEntity> commandBlockEntityAt(const World &world,
                                                         Pos pos) {
  return world.getBlockEntity<CommandBlockEntity>(pos);
}

std::shared_ptr<CreakingHeartBlockEntity>
creakingHeartEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<CreakingHeartBlockEntity>(pos);
}

std::shared_ptr<ConduitBlockEntity> conduitEntityAt(const World &world,
                                                    Pos pos) {
  return world.getBlockEntity<ConduitBlockEntity>(pos);
}

void EndGatewayBlockEntity::triggerCooldown(World &world, Pos pos,
                                            const BlockState &state,
                                            EndGatewayBlockEntity &gateway) {
  gateway.teleportCooldown = kCooldownTime;
  world.blockEvent(pos, state.block(), kEventCooldown, 0);
  storageSetChanged(world, pos, BlockEntityType::EndGateway);
}

bool bellAttemptToRing(World &world, Pos pos, const BlockState &state,
                       std::optional<Direction> direction,
                       Entity *ringingEntity) {
  auto bell = bellEntityAt(world, pos);
  if (!bell)
    return false;
  const Direction dir = direction.value_or(directionOf(state));
  bell->onHit(world, pos, state, dir);
  world.playSound("minecraft:block.bell.use", SoundSource::Blocks, pos, 2.0f,
                  1.0f);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ringingEntity));
  return true;
}

bool bellOnHit(World &world, const BlockState &state, const BlockHitResult &hit,
               Entity *player, bool requireHitFromCorrectSide) {
  const double clickY = hit.location.y - static_cast<double>(hit.pos.y);
  const bool properHit =
      !requireHitFromCorrectSide ||
      bellIsProperHit(state, hit.direction, clickY);
  if (!properHit)
    return false;
  (void)bellAttemptToRing(world, hit.pos, state, hit.direction, player);
  return true;
}

bool bellOnProjectileHit(World &world, const BlockState &state,
                         const BlockHitResult &hit, Projectile &projectile) {
  auto *playerOwner = dynamic_cast<ServerPlayer *>(projectile.getOwner(world));
  return bellOnHit(world, state, hit, playerOwner, true);
}

void enderChestUpdateOpenCount(World &world, Pos pos, const BlockState &,
                               int delta) {
  auto ec = enderChestEntityAt(world, pos);
  if (!ec)
    return;
  const int previous = ec->openCount;
  ec->openCount = std::max(0, previous + delta);
  if (ec->openCount != previous) {
    world.blockEvent(pos, Blocks::ENDER_CHEST, 1, ec->openCount);
    if (previous == 0 && ec->openCount > 0) {
      world.gameEvent(GameEventId::ContainerOpen, pos);
    } else if (previous > 0 && ec->openCount == 0) {
      world.gameEvent(GameEventId::ContainerClose, pos);
    }
  }
}

void CopperGolemStatueBlockEntity::createStatue(
    const CopperGolem &copperGolem) {
  std::optional<nbt::Tag> nameTag;
  if (const auto &comp = copperGolem.customNameComponent();
      comp.has_value() && !comp->isEnd()) {
    if (!comp->isString() || !comp->asStringView().empty())
      nameTag = *comp;
  } else if (const auto &name = copperGolem.customName();
             name && !name->empty()) {
    nameTag = nbt::Tag::makeString(*name);
  }
  if (nameTag.has_value()) {
    if (!extraNbt || !extraNbt->isCompound()) {
      extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    }
    nbt::Tag comps = nbt::Tag::makeCompound();
    if (const nbt::Tag *existingComps = extraNbt->get("components");
        existingComps && existingComps->isCompound()) {
      comps = *existingComps;
    }
    comps.put("minecraft:custom_name", std::move(*nameTag));
    extraNbt->put("components", std::move(comps));
  } else if (extraNbt && extraNbt->isCompound()) {
    if (const nbt::Tag *existingComps = extraNbt->get("components");
        existingComps && existingComps->isCompound()) {
      nbt::Tag comps = *existingComps;
      comps.erase("minecraft:custom_name");
      if (comps.asCompound().empty()) {
        extraNbt->erase("components");
      } else {
        extraNbt->put("components", std::move(comps));
      }
    }
    if (extraNbt->asCompound().empty()) {
      extraNbt.reset();
    }
  }
}

std::shared_ptr<CopperGolem>
CopperGolemStatueBlockEntity::removeStatue(World &world, Pos pos,
                                           const BlockState &state) const {
  std::optional<nbt::Tag> customNameComp;
  if (extraNbt && extraNbt->isCompound()) {
    if (const nbt::Tag *comps = extraNbt->get("components");
        comps && comps->isCompound()) {
      if (const nbt::Tag *nameTag = comps->get("minecraft:custom_name");
          nameTag &&
          (nameTag->isCompound() || nameTag->isList() ||
           (nameTag->isString() && !nameTag->asStringView().empty()))) {
        customNameComp = *nameTag;
      }
    }
  }

  auto mob = createMob(world, "minecraft:copper_golem");
  auto golem = std::dynamic_pointer_cast<CopperGolem>(mob);
  if (!golem)
    return nullptr;

  golem->setSpawnReason(EntitySpawnReason::Triggered);
  if (auto ws = weatherStateForCopperGolemStatueBlock(state.block())) {
    golem->setWeatherState(*ws);
  }
  if (customNameComp) {
    golem->setCustomNameComponent(std::move(customNameComp));
  }

  const Direction facing =
      directionFromString(state.getView("facing", "south"));
  const float yaw = copperGolemDirectionToYRot(facing);
  golem->setPos(
      Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5});
  golem->yaw = yaw;
  golem->oldYaw = yaw;
  golem->yHeadRot = yaw;
  golem->yHeadRotO = yaw;
  golem->yBodyRot = yaw;
  golem->yBodyRotO = yaw;
  golem->pitch = 0.0f;
  golem->oldPitch = 0.0f;

  golem->playSpawnSound(world);
  world.addEntity(golem);
  const BlockState afterState = waterloggedOf(state)
                                    ? Blocks::WATER.defaultState()
                                    : Blocks::AIR.defaultState();
  world.setBlock(pos, afterState, 3);
  return golem;
}

// ===========================================================================
// create 工厂
// ===========================================================================
namespace storage_detail {

template <class T>
std::shared_ptr<BlockEntity> createStorage(Pos pos, const BlockState &state) {
  auto be = std::make_shared<T>(pos, state);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createSign(Pos pos, const BlockState &state) {
  auto be = std::make_shared<SignBlockEntity>(BlockEntityType::Sign, pos, state);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createHangingSign(Pos pos,
                                               const BlockState &state) {
  auto be =
      std::make_shared<SignBlockEntity>(BlockEntityType::HangingSign, pos, state);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createBanner(Pos pos, const BlockState &state) {
  return createStorage<BannerBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createSkull(Pos pos, const BlockState &state) {
  return createStorage<SkullBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createBed(Pos pos, const BlockState &state) {
  return createStorage<BedBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createCampfire(Pos pos, const BlockState &state) {
  return createStorage<CampfireBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createBeehive(Pos pos, const BlockState &state) {
  return createStorage<BeehiveBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createLectern(Pos pos, const BlockState &state) {
  return createStorage<LecternBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createJukebox(Pos pos, const BlockState &state) {
  return createStorage<JukeboxBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createDecoratedPot(Pos pos,
                                                const BlockState &state) {
  return createStorage<DecoratedPotBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createChiseledBookshelf(Pos pos,
                                                     const BlockState &state) {
  return createStorage<ChiseledBookShelfBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createShelf(Pos pos, const BlockState &state) {
  return createStorage<ShelfBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createBrushable(Pos pos, const BlockState &state) {
  return createStorage<BrushableBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createCopperGolemStatue(Pos pos,
                                                     const BlockState &state) {
  return createStorage<CopperGolemStatueBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createBell(Pos pos, const BlockState &state) {
  return createStorage<BellBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createEnderChest(Pos pos,
                                              const BlockState &state) {
  return createStorage<EnderChestBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createEndGateway(Pos pos,
                                              const BlockState &state) {
  return createStorage<EndGatewayBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createDaylightDetector(Pos pos,
                                                    const BlockState &state) {
  return createStorage<DaylightDetectorBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createEnchantingTable(Pos pos,
                                                   const BlockState &state) {
  return createStorage<EnchantingTableBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity> createBeacon(Pos pos, const BlockState &state) {
  auto beacon = createStorage<BeaconBlockEntity>(pos, state);
  // 对应 `setLevel`：`lastCheckY = level.getMinY() - 1`。这里没有 World 可读，
  // 首次 tick 时再按运行时 `minY` 初始化（`checkInitialized`）。
  return beacon;
}

std::shared_ptr<BlockEntity> createSpawner(Pos pos, const BlockState &state) {
  return createStorage<SpawnerBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity> createCreakingHeart(Pos pos,
                                                 const BlockState &state) {
  return createStorage<CreakingHeartBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity> createConduit(Pos pos, const BlockState &state) {
  return createStorage<ConduitBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity> createTrialSpawner(Pos pos,
                                                const BlockState &state) {
  return createStorage<TrialSpawnerBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createEndPortal(Pos pos, const BlockState &state) {
  return createStorage<EndPortalBlockEntity>(pos, state);
}

// ===========================================================================
// preRemoveSideEffects
//
// 对应 26.1 `BlockBehaviour.BlockStateBase` 在 `LevelChunk.setBlockState` 里
// 对「方块类型改变且 `(flags & 256) == 0`」调用的 `BlockEntity.preRemoveSideEffects`。
// ===========================================================================

// 基类默认实现：容器掉落内容物；非容器什么都不做。
// `SignBlockEntity` / `BannerBlockEntity` / `SkullBlockEntity` / `BedBlockEntity` /
// `BeehiveBlockEntity` / `CopperGolemStatueBlockEntity` 都没有覆写 → 保持空实现。
void signPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void bannerPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void skullPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void bedPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void beehivePreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void copperGolemStatuePreRemove(World &, Pos, const BlockState &, BlockEntity &,
                                bool) {}
void bellPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}

// `CampfireBlockEntity.preRemoveSideEffects`：
//   Containers.dropContents(level, pos, getItems());
void campfirePreRemove(World &world, Pos pos, const BlockState &,
                       BlockEntity &be, bool dropItems) {
  auto &campfire = static_cast<CampfireBlockEntity &>(be);
  for (ItemStack &stack : campfire.items) {
    if (stack.empty())
      continue;
    // dropItems == false 对应 `LevelChunk.setBlockState` 的 `UPDATE_SUPPRESS_DROPS`：
    // 物品被静默销毁，不产生物品实体（与原版 Containers 只在非抑制路径被调用一致）。
    if (dropItems)
      world.spawnItem(pos, stack);
    stack = {};
  }
}

void jukeboxApplyItemChange(World &world, Pos pos, const BlockState &state,
                            JukeboxBlockEntity &jukebox, ItemStack newItem,
                            bool forRemoval = false);

// `JukeboxBlockEntity.preRemoveSideEffects` + `setRemoved`：
// `popOutTheItem()` 经 `setTheItem(EMPTY)` 触发 `notifyItemChangedInJukebox` 与停播，
// 再掉落唱片；`setRemoved()` 无条件派发 `JUKEBOX_STOP_PLAY` 与 1011。
void jukeboxPreRemove(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, bool dropItems) {
  auto &jukebox = static_cast<JukeboxBlockEntity &>(be);
  const ItemStack popped = jukebox.item;
  if (dropItems && !popped.empty()) {
    jukeboxApplyItemChange(world, pos, state, jukebox, ItemStack{},
                           /*forRemoval=*/true);
    const Vec3 dropPos{pos.x + 0.5, pos.y + 1.01, pos.z + 0.5};
    world.spawnItemAt(dropPos, popped);
  } else {
    jukebox.item = {};
    jukebox.stopSong();
  }
  // 对应 `JukeboxBlockEntity.setRemoved`：无论先前是否仍在播放，均无条件发出停播事件。
  world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                  GameEventContext::of(state));
  world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
}

// `LecternBlockEntity.preRemoveSideEffects`：有书时把书从 y+1 处按朝向偏移抛出。
void lecternPreRemove(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, bool dropItems) {
  auto &lectern = static_cast<LecternBlockEntity &>(be);
  if (!dropItems) {
    lectern.book = {};
    lectern.page = 0;
    return;
  }
  if (state.hasProperty("has_book") && propertyValue(state, PropertyKind::HasBook, 0) == 0)
    return;
  if (lectern.book.empty())
    return;
  const Direction direction = directionOf(state, Direction::North);
  const Pos step = Pos{0, 0, 0}.relative(direction);
  const float xo = 0.25f * static_cast<float>(step.x);
  const float zo = 0.25f * static_cast<float>(step.z);
  const Vec3 dropPos{pos.x + 0.5 + xo, pos.y + 1.0, pos.z + 0.5 + zo};
  world.spawnItemAt(dropPos, lectern.book);
  lectern.book = {};
  lectern.page = 0;
}

// `DecoratedPotBlockEntity` 没有覆写 `preRemoveSideEffects`；它实现的是
// `BlockContainerSingleItem`（`Container`），因此走**基类默认实现**：
//   `if (this instanceof Container container) Containers.dropContents(level, pos, container);
void decoratedPotPreRemove(World &world, Pos pos, const BlockState &,
                           BlockEntity &be, bool dropItems) {
  auto &pot = static_cast<DecoratedPotBlockEntity &>(be);
  if (!dropItems) {
    pot.lootTable.reset();
    pot.lootTableSeed = 0;
    pot.item = {};
    return;
  }
  unpackDecoratedPotLoot(world, pos, pot);
  if (pot.item.empty())
    return;
  world.spawnItem(pos, pot.item);
  pot.item = {};
}

// `ChiseledBookShelfBlockEntity` 实现 ListBackedContainer → 基类默认实现掉落 6 格。
void chiseledBookshelfPreRemove(World &world, Pos pos, const BlockState &,
                                BlockEntity &be, bool dropItems) {
  auto &shelf = static_cast<ChiseledBookShelfBlockEntity &>(be);
  for (ItemStack &stack : shelf.items) {
    if (stack.empty())
      continue;
    if (dropItems)
      world.spawnItem(pos, stack);
    stack = {};
  }
}

// `ShelfBlockEntity` 实现 ListBackedContainer → 基类默认实现掉落 3 格。
void shelfPreRemove(World &world, Pos pos, const BlockState &, BlockEntity &be,
                    bool dropItems) {
  auto &shelf = static_cast<ShelfBlockEntity &>(be);
  for (ItemStack &stack : shelf.items) {
    if (stack.empty())
      continue;
    if (dropItems)
      world.spawnItem(pos, stack);
    stack = {};
  }
}

// `BrushableBlockEntity` 不是 Container（`item` 只是被刷出来的战利品），
// 原版**没有**覆写 `preRemoveSideEffects` → 丢弃内容物而不是掉落。
// 这条与「刷完才掉落」的语义一致：未刷出的物品不该被玩家用镐子薅走。
void brushablePreRemove(World &, Pos, const BlockState &, BlockEntity &be, bool) {
  auto &brushable = static_cast<BrushableBlockEntity &>(be);
  brushable.item = {};
}

// ===========================================================================
// analogOutput
// ===========================================================================
// `LecternBlock.getAnalogOutputSignal`：只在 `HAS_BOOK` 时问 BE。
int lecternAnalogOutput(World &world, Pos pos, const BlockState &state,
                        const BlockEntity &) {
  if (state.hasProperty("has_book") &&
      propertyValue(state, PropertyKind::HasBook, 0) == 0)
    return 0;
  auto lectern = lecternEntityAt(world, pos);
  return lectern ? lectern->getRedstoneSignal() : 0;
}

// `JukeboxBlock.getAnalogOutputSignal`
int jukeboxAnalogOutput(World &world, Pos pos, const BlockState &,
                        const BlockEntity &) {
  auto jukebox = jukeboxEntityAt(world, pos);
  return jukebox ? jukebox->getComparatorOutput() : 0;
}

// `ChiseledBookShelfBlock.getAnalogOutputSignal`：`getLastInteractedSlot() + 1`
int chiseledBookshelfAnalogOutput(World &world, Pos pos, const BlockState &,
                                  const BlockEntity &) {
  auto shelf = chiseledBookshelfEntityAt(world, pos);
  return shelf ? shelf->getRedstoneSignal() : 0;
}

// `DecoratedPotBlock.getAnalogOutputSignal`：`getRedstoneSignalFromBlockEntity`
int decoratedPotAnalogOutput(World &world, Pos pos, const BlockState &,
                             const BlockEntity &) {
  auto pot = decoratedPotEntityAt(world, pos);
  if (!pot)
    return 0;
  unpackDecoratedPotLoot(world, pos, *pot);
  return pot->comparatorSignal();
}

int beehiveAnalogOutput(World &, Pos, const BlockState &state,
                        const BlockEntity &) {
  return propertyValue(state, PropertyKind::HoneyLevel, 0);
}

// ===========================================================================
// 方块实体刻
// ===========================================================================
// `CampfireBlock.getTicker`（服务端分支）：
//   点燃 → `CampfireBlockEntity.cookTick`
//   熄灭 → `CampfireBlockEntity.cooldownTick`
void campfireTickServer(World &world, Pos pos, const BlockState &state,
                        BlockEntity &be) {
  auto &campfire = static_cast<CampfireBlockEntity &>(be);
  if (litOf(state)) {
    (void)campfire.cookTick(world, pos, state);
    return;
  }
  if (campfire.cooldownTick())
    storageSetChanged(world, pos, BlockEntityType::Campfire);
}

void beehiveTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be) {
  auto &hive = static_cast<BeehiveBlockEntity &>(be);
  bool changed = false;
  for (auto it = hive.bees.begin(); it != hive.bees.end();) {
    nbt::Tag &occ = *it;
    if (!occ.isCompound()) {
      it = hive.bees.erase(it);
      changed = true;
      continue;
    }
    int ticksInHive =
        static_cast<int>(nbt_util::getInt(occ, "ticks_in_hive").value_or(0));
    const int minTicksInHive = static_cast<int>(
        nbt_util::getInt(occ, "min_ticks_in_hive").value_or(600));
    // 对应 `BeehiveBlockEntity.BeeData.tick()`（BeehiveBlockEntity.java:347-349）：
    // `return this.ticksInHive++ > this.occupant.minTicksInHive;`
    const bool readyToRelease = ticksInHive++ > minTicksInHive;
    nbt_util::putTag(occ, "ticks_in_hive", nbt_util::intTag(3, ticksInHive));
    if (readyToRelease) {
      const nbt::Tag *entityData = occ.get("entity_data");
      const bool hasNectar =
          entityData && nbt_util::getBool(*entityData, "HasNectar").value_or(false);
      const BeeReleaseStatus releaseStatus =
          hasNectar ? BeeReleaseStatus::HoneyDelivered
                    : BeeReleaseStatus::BeeReleased;
      // 对应 `BeehiveBlockEntity.tickOccupants`：循环内始终传递刻初捕获的 `state`。
      if (hive.releaseOccupant(world, pos, state, occ, releaseStatus)) {
        changed = true;
        it = hive.bees.erase(it);
        continue;
      }
    }
    ++it;
  }
  if (changed)
    storageSetChanged(world, pos, BlockEntityType::Beehive);
  if (!hive.bees.empty() && world.random.nextDouble() < 0.005) {
    world.playSound(
        "minecraft:block.beehive.work", SoundSource::Blocks,
        Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5}, 1.0f,
        1.0f);
  }
}

// `JukeboxBlock.getTicker`：只在 `HAS_RECORD` 时注册；`JukeboxBlockEntity.tick`
// 推进 `JukeboxSongPlayer`。
void jukeboxTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be) {
  auto &jukebox = static_cast<JukeboxBlockEntity &>(be);
  if (propertyValue(state, PropertyKind::HasRecord, 0) == 0)
    return;
  if (!jukebox.isPlaying())
    return;
  const std::int64_t tickBefore = jukebox.ticksSinceSongStarted;
  if (jukebox.tickSong()) {
    world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                    GameEventContext::of(state));
    world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
    world.updateNeighborsAt(pos, BlockRef(state.block()));
    storageSetChanged(world, pos, BlockEntityType::Jukebox);
  } else if (tickBefore % 20 == 0) {
    world.gameEvent(GameEventId::JukeboxPlay, pos, GameEventContext::of(state));
    const std::uint64_t hash =
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) *
            0x9E3779B97F4A7C15ULL ^
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z)) *
            0xBF58476D1CE4E5B9ULL ^
        static_cast<std::uint64_t>(tickBefore);
    const float randomColor = static_cast<float>((hash >> 32) & 3ULL) / 24.0f;
    world.sendParticles("minecraft:note",
                        Vec3{pos.x + 0.5, pos.y + 1.2, pos.z + 0.5}, 0,
                        Vec3{static_cast<double>(randomColor), 0.0, 0.0}, 1.0f);
  }
}

namespace {

bool bellCloserToCenterThan(Pos pos, Vec3 point, double radius) noexcept {
  const double dx = (pos.x + 0.5) - point.x;
  const double dy = (pos.y + 0.5) - point.y;
  const double dz = (pos.z + 0.5) - point.z;
  return dx * dx + dy * dy + dz * dz < radius * radius;
}

template <class Fn>
void bellForEachNearbyLiving(World &world, const BellBlockEntity &bell,
                             Fn &&fn) {
  if (bell.nearbyEntityIds.empty())
    return;
  for (const auto &entity : world.entities) {
    if (!entity || !entity->isLiving())
      continue;
    if (std::find(bell.nearbyEntityIds.begin(), bell.nearbyEntityIds.end(),
                  entity->id) == bell.nearbyEntityIds.end()) {
      continue;
    }
    fn(static_cast<LivingEntity &>(*entity));
  }
}

bool isBellRaiderEntity(const World &world, const LivingEntity &living) {
  const std::string_view id = living.typeName();
  if (const auto tagged = world.hasEntityTypeTag(id, "minecraft:raiders"))
    return *tagged;
  return id == "minecraft:evoker" || id == "minecraft:pillager" ||
         id == "minecraft:ravager" || id == "minecraft:vindicator" ||
         id == "minecraft:illusioner" || id == "minecraft:witch";
}

bool bellIsRaiderWithinRange(const World &world, Pos pos,
                             const LivingEntity &living, double range) {
  return living.isAlive() && !living.isRemoved() &&
         bellCloserToCenterThan(pos, living.position, range) &&
         isBellRaiderEntity(world, living);
}

void bellUpdateEntities(World &world, Pos pos, BellBlockEntity &bell) {
  const std::int64_t now = world.gameTime();
  if (now > bell.lastRingTimestamp + 60 || !bell.nearbyEntitiesPopulated) {
    bell.lastRingTimestamp = now;
    bell.nearbyEntitiesPopulated = true;
    bell.nearbyEntityIds.clear();
    const Aabb aabb{static_cast<double>(pos.x) - 48.0,
                    static_cast<double>(pos.y) - 48.0,
                    static_cast<double>(pos.z) - 48.0,
                    static_cast<double>(pos.x + 1) + 48.0,
                    static_cast<double>(pos.y + 1) + 48.0,
                    static_cast<double>(pos.z + 1) + 48.0};
    for (Entity *entity : world.entitiesIn(aabb)) {
      if (entity && entity->isLiving())
        bell.nearbyEntityIds.push_back(entity->id);
    }
  }
  bellForEachNearbyLiving(world, bell, [&](LivingEntity &living) {
    if (!living.isAlive() || living.isRemoved())
      return;
    if (!bellCloserToCenterThan(pos, living.position, 32.0))
      return;
    if (auto *villager = dynamic_cast<Villager *>(&living))
      villager->brain().setMemory(MemoryModuleType::HeardBellTime, now);
  });
}

bool bellAreRaidersNearby(World &world, Pos pos, const BellBlockEntity &bell) {
  bool found = false;
  bellForEachNearbyLiving(world, bell, [&](LivingEntity &living) {
    if (!found && bellIsRaiderWithinRange(world, pos, living, 32.0))
      found = true;
  });
  return found;
}

void bellMakeRaidersGlow(World &world, Pos pos, const BellBlockEntity &bell) {
  bellForEachNearbyLiving(world, bell, [&](LivingEntity &living) {
    if (!bellIsRaiderWithinRange(world, pos, living, 48.0))
      return;
    MobEffectInstance glowing;
    glowing.effect = MobEffectId::Glowing;
    glowing.duration = 60;
    living.addEffect(std::move(glowing));
  });
}

} // namespace

// 推进 `BellBlockEntity.tick` 摇铃计时与袭击者探测/高亮共鸣（`BellBlockEntity.java:56-163`）。
void bellTickServer(World &world, Pos pos, const BlockState &, BlockEntity &be) {
  auto &bell = static_cast<BellBlockEntity &>(be);
  if (bell.shaking)
    ++bell.ticks;
  if (bell.ticks >= 50) {
    bell.shaking = false;
    bell.ticks = 0;
  }
  if (bell.ticks >= 5 && bell.resonationTicks == 0 &&
      bellAreRaidersNearby(world, pos, bell)) {
    bell.resonating = true;
    world.playSound("minecraft:block.bell.resonate", SoundSource::Blocks, pos,
                    1.0f, 1.0f);
  }
  if (bell.resonating) {
    if (bell.resonationTicks < 40) {
      ++bell.resonationTicks;
    } else {
      bellMakeRaidersGlow(world, pos, bell);
      bell.resonating = false;
    }
  }
}

// 推进 `TheEndGatewayBlockEntity.portalTick` 的 age 与传送冷却。
void endGatewayTickServer(World &world, Pos pos, const BlockState &state,
                          BlockEntity &be) {
  auto &gw = static_cast<EndGatewayBlockEntity &>(be);
  const bool spawning = gw.isSpawning();
  const bool coolingDown = gw.isCoolingDown();
  ++gw.age;
  if (coolingDown) {
    --gw.teleportCooldown;
  } else if (gw.age % EndGatewayBlockEntity::kAttentionInterval == 0) {
    EndGatewayBlockEntity::triggerCooldown(world, pos, state, gw);
  }
  if (spawning != gw.isSpawning() || coolingDown != gw.isCoolingDown()) {
    storageSetChanged(world, pos, BlockEntityType::EndGateway);
  }
}

bool decoratedPotTriggerEvent(World &world, Pos, const BlockState &,
                              BlockEntity &be, int type, int data) {
  auto *pot = blockEntityCast<DecoratedPotBlockEntity>(&be);
  if (!pot || type != 1 || (data != 0 && data != 1))
    return false;
  pot->wobbleStartedAtTick = world.gameTime();
  pot->lastWobbleStyle = static_cast<DecoratedPotWobbleStyle>(data);
  return true;
}

bool bellTriggerEvent(World &world, Pos pos, const BlockState &, BlockEntity &be,
                      int type, int data) {
  auto *bell = blockEntityCast<BellBlockEntity>(&be);
  if (!bell || type != 1 || data < 0 || data > 5)
    return false;
  bell->resonationTicks = 0;
  bell->clickDirection = static_cast<Direction>(data);
  bell->ticks = 0;
  bell->shaking = true;
  bellUpdateEntities(world, pos, *bell);
  return true;
}

bool enderChestTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                            int type, int data) {
  auto *ec = blockEntityCast<EnderChestBlockEntity>(&be);
  if (!ec || type != 1)
    return false;
  ec->lidShouldBeOpen = (data > 0);
  return true;
}

bool endGatewayTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                            int type, int) {
  auto *gw = blockEntityCast<EndGatewayBlockEntity>(&be);
  if (!gw || type != EndGatewayBlockEntity::kEventCooldown)
    return false;
  gw->teleportCooldown = EndGatewayBlockEntity::kCooldownTime;
  return true;
}


// --- Spawner 运行时（`BaseSpawner.serverTick` / `onEventTriggered`）---------
namespace {

// `SpawnData.getEntityToSpawn().getString("id")`：实体 id 在 `SpawnData.entity.id`。
std::string entityIdOfSpawnData(const std::optional<nbt::Tag> &spawnData) {
  if (!spawnData || !spawnData->isCompound())
    return {};
  const nbt::Tag *entity = spawnData->get("entity");
  if (entity && entity->isCompound()) {
    if (const nbt::Tag *id = entity->get("id"); id && id->isString())
      return std::string(id->asStringView());
  }
  // 兼容把实体字段平铺在 SpawnData 顶层的旧形态。
  if (const nbt::Tag *id = spawnData->get("id"); id && id->isString())
    return std::string(id->asStringView());
  return {};
}

// 对应 `WeightedList.getRandom(random)`：按 `weight`（缺省 1）加权挑选
// `[{weight, data}]` 里的 `data`。
const nbt::Tag *pickSpawnPotential(World &world, const nbt::Tag &potentials) {
  if (!potentials.isList())
    return nullptr;
  const auto &entries = potentials.asList();
  std::vector<int> weights;
  weights.reserve(entries.size());
  int totalWeight = 0;
  for (const nbt::Tag &entry : entries) {
    int weight = 1;
    if (entry.isCompound()) {
      if (const nbt::Tag *w = entry.get("weight"); w && w->isInteger())
        weight = static_cast<int>(w->asNumber());
    }
    weights.push_back(std::max(weight, 0));
    totalWeight += weights.back();
  }
  if (totalWeight <= 0)
    return nullptr;
  int roll = world.random.nextInt(totalWeight);
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (roll < weights[i]) {
      const nbt::Tag &entry = entries[i];
      if (entry.isCompound()) {
        if (const nbt::Tag *data = entry.get("data"))
          return data;
      }
      return &entry;
    }
    roll -= weights[i];
  }
  return nullptr;
}

struct CustomSpawnRules {
  int blockLightMin = 0;
  int blockLightMax = 15;
  int skyLightMin = 0;
  int skyLightMax = 15;

  bool isValidPosition(World &world, Pos pos) const {
    const int blockLight = blockLightAt(world, pos);
    // Matches SpawnData.CustomSpawnRules.isValidPosition (SpawnData.java:72-75)
    // -> LevelReader.getEffectiveSkyBrightness (rawSkyLight - skyDarken, signed;
    // negative values MUST NOT be clamped to 0).
    const int effSkyLight = skyLightAt(world, pos) - world.skyDarken;
    return blockLight >= blockLightMin && blockLight <= blockLightMax &&
           effSkyLight >= skyLightMin && effSkyLight <= skyLightMax;
  }
};

std::optional<std::pair<int, int>> parseLightRange(const nbt::Tag *tag) {
  if (!tag)
    return std::make_pair(0, 15);
  int minV = 0;
  int maxV = 15;
  if (tag->isInteger()) {
    minV = maxV = static_cast<int>(tag->asNumber());
  } else if (tag->isList() && tag->asList().size() == 2 &&
             tag->asList()[0].isInteger() && tag->asList()[1].isInteger()) {
    minV = static_cast<int>(tag->asList()[0].asNumber());
    maxV = static_cast<int>(tag->asList()[1].asNumber());
  } else if (tag->isCompound()) {
    const nbt::Tag *minTag = tag->get("min_inclusive");
    const nbt::Tag *maxTag = tag->get("max_inclusive");
    if (!minTag || !maxTag || !minTag->isInteger() || !maxTag->isInteger())
      return std::nullopt;
    minV = static_cast<int>(minTag->asNumber());
    maxV = static_cast<int>(maxTag->asNumber());
  } else {
    return std::nullopt;
  }
  if (minV < 0 || maxV > 15 || minV > maxV)
    return std::nullopt;
  return std::make_pair(minV, maxV);
}

std::optional<CustomSpawnRules>
parseCustomSpawnRules(const nbt::Tag &spawnData) {
  if (!spawnData.isCompound())
    return std::nullopt;
  const nbt::Tag *rulesTag = spawnData.get("custom_spawn_rules");
  if (!rulesTag || !rulesTag->isCompound())
    return std::nullopt;
  const auto blockRange = parseLightRange(rulesTag->get("block_light_limit"));
  const auto skyRange = parseLightRange(rulesTag->get("sky_light_limit"));
  if (!blockRange || !skyRange)
    return CustomSpawnRules{};
  return CustomSpawnRules{blockRange->first, blockRange->second,
                          skyRange->first, skyRange->second};
}

Vec3 spawnerCandidatePos(World &world, Pos pos, const nbt::Tag &spawnData,
                         int spawnRange) {
  if (auto explicitPos = storage_detail::spawnDataPosition(spawnData))
    return *explicitPos;
  return Vec3{
      pos.x + (world.random.nextDouble() - world.random.nextDouble()) *
                  static_cast<double>(spawnRange) +
          0.5,
      static_cast<double>(pos.y + world.random.nextInt(3) - 1),
      pos.z + (world.random.nextDouble() - world.random.nextDouble()) *
                  static_cast<double>(spawnRange) +
          0.5};
}

bool spawnerInLineOfSight(World &world, Vec3 origin, Vec3 dest) {
  // Matches PlayerDetector.inLineOfSight / TrialSpawner.inLineOfSight
  // (PlayerDetector.java:55-58, TrialSpawner.java:293-295): ClipContext.Block.VISUAL.
  const BlockHitResult hit = world.clipBlockVisual(dest, origin);
  if (!hit.hit)
    return true;
  const Pos originPos{static_cast<int>(std::floor(origin.x)),
                      static_cast<int>(std::floor(origin.y)),
                      static_cast<int>(std::floor(origin.z))};
  return hit.pos == originPos;
}

// Matches BaseSpawner.java:139-144 `EntityTypeTest.forExactClass(entity.getClass())`:
// regular wood boats share `Boat.class`, chest wood boats share `ChestBoat.class`,
// while bamboo_raft (`Raft.class`), bamboo_chest_raft (`ChestRaft.class`), and all
// other entity types each have their own distinct runtime class.
std::string_view spawnerRuntimeClassKey(std::string_view typeId) noexcept {
  if (typeId == "minecraft:acacia_boat" || typeId == "minecraft:birch_boat" ||
      typeId == "minecraft:cherry_boat" ||
      typeId == "minecraft:dark_oak_boat" ||
      typeId == "minecraft:jungle_boat" ||
      typeId == "minecraft:mangrove_boat" || typeId == "minecraft:oak_boat" ||
      typeId == "minecraft:pale_oak_boat" ||
      typeId == "minecraft:spruce_boat") {
    return "#class:boat";
  }
  if (typeId == "minecraft:acacia_chest_boat" ||
      typeId == "minecraft:birch_chest_boat" ||
      typeId == "minecraft:cherry_chest_boat" ||
      typeId == "minecraft:dark_oak_chest_boat" ||
      typeId == "minecraft:jungle_chest_boat" ||
      typeId == "minecraft:mangrove_chest_boat" ||
      typeId == "minecraft:oak_chest_boat" ||
      typeId == "minecraft:pale_oak_chest_boat" ||
      typeId == "minecraft:spruce_chest_boat") {
    return "#class:chest_boat";
  }
  return typeId;
}

} // namespace

// Matches DefaultDispenseItemBehavior.spawnItem(level, item, 2, Direction.UP,
// Vec3.atBottomCenterOf(pos).relative(Direction.UP, 1.2))
// (DefaultDispenseItemBehavior.java:31-49, TrialSpawner.java:247, VaultState.java:124).
void dispenseRewardItemUpward(World &world, Pos pos, ItemStack stack) {
  if (stack.empty())
    return;
  // Direction.UP: position.y = pos.y + 1.2, minus 0.125 for Axis.Y => pos.y + 1.075.
  const Vec3 dropPos{static_cast<double>(pos.x) + 0.5,
                     static_cast<double>(pos.y) + 1.075,
                     static_cast<double>(pos.z) + 0.5};
  auto itemEntity =
      std::make_shared<ItemEntity>(world, dropPos, std::move(stack));
  itemEntity->pickupDelay = 0;
  // Consume `pow = random.nextDouble() * 0.1 + 0.2` (stepX = stepZ = 0 for UP)
  // and apply Java `random.triangle(mean, 0.0172275 * accuracy)` with accuracy = 2.
  (void)(world.random.nextDouble() * 0.1 + 0.2);
  constexpr double kSpread = 0.0172275 * 2.0;
  auto triangle = [&](double mean) {
    return mean + kSpread * (world.random.nextDouble() - world.random.nextDouble());
  };
  itemEntity->setDeltaMovement(triangle(0.0), triangle(0.2), triangle(0.0));
  world.addEntity(itemEntity);
}

namespace {

// `BaseSpawner.delay(level, pos)`
void spawnerDelay(World &world, Pos pos, const BlockState &state,
                  SpawnerBlockEntity &spawner) {
  if (spawner.maxSpawnDelay <= spawner.minSpawnDelay) {
    spawner.spawnDelay = spawner.minSpawnDelay;
  } else {
    spawner.spawnDelay =
        spawner.minSpawnDelay +
        world.random.nextInt(spawner.maxSpawnDelay - spawner.minSpawnDelay);
  }
  if (spawner.spawnPotentials.has_value() &&
      spawner.spawnPotentials->isList() &&
      !spawner.spawnPotentials->asList().empty()) {
    if (const nbt::Tag *picked =
            pickSpawnPotential(world, *spawner.spawnPotentials)) {
      spawner.spawnData = *picked;
      // 匿名子类 `setNextSpawnData` -> `sendBlockUpdated(pos, state, state, 260)`。
      world.notifyBlockEntityUpdate(pos);
    }
  }
  // `BaseSpawner.broadcastEvent` -> `level.blockEvent(pos, Blocks.SPAWNER, 1, 0)`。
  world.blockEvent(pos, state.block(), SpawnerBlockEntity::kEventSpawn, 0);
}

// 对应 `ServerLevel.isSpawnerBlockEnabled()` = `GameRules.SPAWNER_BLOCKS_WORK`。
bool spawnerBlockEnabled(const World &world) {
  return world.rules.spawnerBlocksWork;
}

// 对应 `ServerLevel.tryAddFreshEntityWithPassengers`：整棵骑乘树预检 UUID 唯一性与
// 可注册性，任一节点冲突时整棵拒绝，避免根实体落入世界而乘客丢失。
bool tryAddFreshEntityWithPassengers(World &world,
                                     const std::shared_ptr<Entity> &root) {
  if (!root || root->isRemoved())
    return false;
  std::vector<std::shared_ptr<Entity>> tree;
  std::set<const Entity *> seenPtrs;
  auto collect = [&](auto &self, const std::shared_ptr<Entity> &node) -> bool {
    if (!node || !seenPtrs.insert(node.get()).second)
      return true;
    if (node->isRemoved())
      return false;
    tree.push_back(node);
    for (const auto &passenger : node->getPassengers()) {
      if (passenger && !self(self, passenger))
        return false;
    }
    return true;
  };
  if (!collect(collect, root))
    return false;

  constexpr std::array<std::int32_t, 4> kZeroUuid{};
  std::set<std::array<std::int32_t, 4>> seenUuids;
  for (const auto &node : tree) {
    if (std::find(world.entities.begin(), world.entities.end(), node) !=
        world.entities.end()) {
      return false;
    }
    if (node->uuid != kZeroUuid) {
      if (world.hasEntityUuid(node->uuid) || !seenUuids.insert(node->uuid).second)
        return false;
    }
  }

  std::vector<std::shared_ptr<Entity>> added;
  added.reserve(tree.size());
  for (const auto &node : tree) {
    if (!world.addEntity(node)) {
      for (auto it = added.rbegin(); it != added.rend(); ++it) {
        if (*it)
          (*it)->discard();
      }
      return false;
    }
    added.push_back(node);
  }
  return true;
}

} // namespace

void spawnerTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be) {
  auto &spawner = static_cast<SpawnerBlockEntity &>(be);

  // `this.isNearPlayer(level, pos) && level.isSpawnerBlockEnabled()`
  const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  const double range = static_cast<double>(spawner.requiredPlayerRange);
  bool nearPlayer = false;
  for (Entity *player : world.players()) {
    if (!player || !player->isAlive() || player->isSpectator())
      continue;
    if (player->distanceToSqr(center) <= range * range) {
      nearPlayer = true;
      break;
    }
  }
  if (!nearPlayer || !spawnerBlockEnabled(world))
    return;

  if (spawner.spawnDelay == -1)
    spawnerDelay(world, pos, state, spawner);

  if (spawner.spawnDelay > 0) {
    --spawner.spawnDelay;
    return;
  }

  // `getOrCreateNextSpawnData(level, random, pos)`：缺失时优先从
  // `SpawnPotentials` 抽取，否则物化默认空 `SpawnData`（`{entity: {}}`）。
  if (!spawner.spawnData.has_value()) {
    const nbt::Tag *picked = nullptr;
    if (spawner.spawnPotentials.has_value() &&
        spawner.spawnPotentials->isList() &&
        !spawner.spawnPotentials->asList().empty()) {
      picked = pickSpawnPotential(world, *spawner.spawnPotentials);
    }
    if (picked != nullptr) {
      spawner.spawnData = *picked;
    } else {
      nbt::Tag emptySpawnData = nbt::Tag::makeCompound();
      emptySpawnData.put("entity", nbt::Tag::makeCompound());
      spawner.spawnData = std::move(emptySpawnData);
    }
    world.notifyBlockEntityUpdate(pos);
  }

  bool didSpawn = false;
  for (int count = 0; count < spawner.spawnCount; ++count) {
    const std::string entityId = entityIdOfSpawnData(spawner.spawnData);
    const EntityType *et = entityId.empty() ? nullptr : entityType(entityId);
    if (entityId.empty() || (et == nullptr && !canCreateEntityById(entityId))) {
      // `entityType.isEmpty()` -> `this.delay(level, pos); return;`
      spawnerDelay(world, pos, state, spawner);
      return;
    }
    const Vec3 spawnPos =
        spawnerCandidatePos(world, pos, *spawner.spawnData, spawner.spawnRange);
    if (et != nullptr) {
      if (!world.noCollision(
              worldgen::spawnAabb(*et, spawnPos.x, spawnPos.y, spawnPos.z)))
        continue;
    } else {
      const Pos fallbackPos{static_cast<int>(std::floor(spawnPos.x)),
                            static_cast<int>(std::floor(spawnPos.y)),
                            static_cast<int>(std::floor(spawnPos.z))};
      const BlockState spawnState = world.getBlock(fallbackPos);
      if (!spawnState.isAir() &&
          !collisionShape(world, fallbackPos, spawnState).empty())
        continue;
    }

    const Pos spawnBlockPos{static_cast<int>(std::floor(spawnPos.x)),
                            static_cast<int>(std::floor(spawnPos.y)),
                            static_cast<int>(std::floor(spawnPos.z))};
    const auto customRules = parseCustomSpawnRules(*spawner.spawnData);
    if (customRules.has_value()) {
      if (et && !mobCategorySettings(et->category).friendly &&
          world.difficulty == Difficulty::Peaceful) {
        continue;
      }
      if (!customRules->isValidPosition(world, spawnBlockPos))
        continue;
    } else if (et != nullptr) {
      if (!spawnCheckSpawnRules(*et, world, world.spawnRegistries,
                                EntitySpawnReason::Spawner, spawnBlockPos,
                                world.random)) {
        continue;
      }
    }

    // `EntityType.loadEntityRecursive(input, level, SPAWNER, ...)`
    auto loaded = loadSpawnedEntity(world, *spawner.spawnData, entityId, spawnPos);
    auto entity = std::move(loaded.entity);
    if (!entity) {
      spawnerDelay(world, pos, state, spawner);
      return;
    }
    entity->setPos(spawnPos);
    entity->oldPosition = spawnPos;
    entity->yaw = world.random.nextFloat() * 360.0f;
    entity->pitch = 0.0f;
    entity->setYHeadRot(entity->yaw);

    // `level.getEntities(forExactClass, AABB(pos, pos+1).inflate(spawnRange),
    //   NO_SPECTATORS).size()`
    const Aabb nearbyBox{static_cast<double>(pos.x), static_cast<double>(pos.y),
                         static_cast<double>(pos.z),
                         static_cast<double>(pos.x) + 1.0,
                         static_cast<double>(pos.y) + 1.0,
                         static_cast<double>(pos.z) + 1.0};
    const Aabb query =
        nearbyBox.inflate(static_cast<double>(spawner.spawnRange));
    int nearBy = 0;
    const std::string_view spawnedClass =
        spawnerRuntimeClassKey(entity->typeName());
    for (Entity *other : world.entitiesIn(query)) {
      if (!other || other == entity.get() || other->isSpectator() ||
          other->isRemoved())
        continue;
      if (spawnerRuntimeClassKey(other->typeName()) == spawnedClass)
        ++nearBy;
    }
    if (nearBy >= spawner.maxNearbyEntities) {
      spawnerDelay(world, pos, state, spawner);
      return;
    }

    if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
      if ((!customRules.has_value() &&
           !mob->checkSpawnRules(world, EntitySpawnReason::Spawner)) ||
          !mob->checkSpawnObstruction(world)) {
        continue;
      }
      if (loaded.hasNoConfiguration) {
        mob->finalizeSpawn(world, SpawnGroupData{},
                           EntitySpawnReason::Spawner);
      }
      applySpawnDataEquipment(world, *mob, *spawner.spawnData);
    }

    // `level.tryAddFreshEntityWithPassengers(entity)` + levelEvent(2004) +
    // `GameEvent.ENTITY_PLACE`。
    if (!tryAddFreshEntityWithPassengers(world, entity)) {
      spawnerDelay(world, pos, state, spawner);
      return;
    }
    world.levelEvent(2004, pos, 0);
    world.gameEvent(GameEventId::EntityPlace, spawnBlockPos,
                    GameEventContext::of(entity.get()));
    didSpawn = true;
  }

  if (didSpawn) {
    spawnerDelay(world, pos, state, spawner);
    storageSetChanged(world, pos, BlockEntityType::MobSpawner);
  }
}

bool spawnerTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                         int type, int) {
  auto *spawner = blockEntityCast<SpawnerBlockEntity>(&be);
  if (!spawner || type != SpawnerBlockEntity::kEventSpawn)
    return false;
  // `BaseSpawner.onEventTriggered`：服务端只返回 true 以便广播事件 1 给客户端
  // （原版仅客户端侧把 spawnDelay 设为 minSpawnDelay；服务端已在 spawnerDelay()
  // 中按 [minSpawnDelay, maxSpawnDelay) 随机重排，绝不能在此覆盖）。
  return true;
}

// ===========================================================================
// TrialSpawner 运行时（`TrialSpawner.java` + `TrialSpawnerState.java`）
// ===========================================================================
namespace {

TrialSpawnerBlockEntity *asTrialSpawner(BlockEntity &be) {
  return blockEntityCast<TrialSpawnerBlockEntity>(&be);
}

Entity *findEntityByUuid(World &world, const std::array<std::int32_t, 4> &uuid) {
  for (const auto &entity : world.entities) {
    if (entity && !entity->isRemoved() && entity->uuid == uuid)
      return entity.get();
  }
  return nullptr;
}

ServerPlayer *playerByUuid(World &world,
                           const std::array<std::int32_t, 4> &uuid) {
  for (Entity *entity : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(entity);
    if (player && player->uuid == uuid)
      return player;
  }
  return nullptr;
}

// 对应 `PlayerDetector.NO_CREATIVE_PLAYERS`：严格方块坐标距离
// `p.blockPosition().closerThan(pos, requiredPlayerRange)` + 非创造/旁观。
bool trialPlayerInRange(const Entity *entity, Pos spawnerPos, double range) {
  const auto *player = dynamic_cast<const ServerPlayer *>(entity);
  if (!player || !player->isAlive() || player->isRemoved())
    return false;
  if (player->creative || player->spectator)
    return false;
  const Pos playerPos = player->blockPosition();
  const double dx = static_cast<double>(playerPos.x - spawnerPos.x);
  const double dy = static_cast<double>(playerPos.y - spawnerPos.y);
  const double dz = static_cast<double>(playerPos.z - spawnerPos.z);
  return dx * dx + dy * dy + dz * dz < range * range;
}

std::vector<std::array<std::int32_t, 4>>
detectTrialPlayers(World &world, Pos pos, double range,
                   bool requireLineOfSight) {
  const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  std::vector<std::array<std::int32_t, 4>> out;
  for (Entity *entity : world.players()) {
    if (!trialPlayerInRange(entity, pos, range))
      continue;
    if (requireLineOfSight &&
        !spawnerInLineOfSight(world, center, entity->eyePosition())) {
      continue;
    }
    out.push_back(entity->uuid);
  }
  return out;
}

void resetTrialSpawnerStatistics(TrialSpawnerBlockEntity &spawner) {
  spawner.registeredPlayers.clear();
  spawner.totalMobsSpawned = 0;
  spawner.nextMobSpawnsAt = 0;
  spawner.cooldownEndsAt = 0;
}

void applyTrialSpawnerState(World &world, Pos pos, BlockState &state,
                            TrialSpawnerBlockEntity &spawner,
                            TrialSpawnerState next) {
  BlockState updated =
      state.with(PropertyKind::TrialSpawnerState,
                 static_cast<std::uint8_t>(next));
  if (!(updated == state))
    world.setBlock(pos, updated, 3);
  state = updated;
  spawner.cachedState = updated;
  storageSetChanged(world, pos, BlockEntityType::TrialSpawner);
}

// `TrialSpawner.applyOminous` + `TrialSpawnerStateData.resetAfterBecomingOminous`。
void applyTrialSpawnerOminous(World &world, Pos pos, BlockState &state,
                              TrialSpawnerBlockEntity &spawner) {
  if (spawner.ominous)
    return;
  BlockState updated = state.with(PropertyKind::Ominous, std::uint8_t{1});
  if (!(updated == state))
    world.setBlock(pos, updated, 3);
  state = updated;
  spawner.cachedState = updated;
  world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_BECOME_OMINOUS, pos, 1);
  spawner.ominous = true;
  for (const auto &uuid : spawner.currentMobs) {
    if (Entity *entity = findEntityByUuid(world, uuid)) {
      world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_SPAWN_MOB_AT,
                       entity->blockPosition(), 0);
      if (auto *mob = dynamic_cast<Mob *>(entity)) {
        for (EquipmentSlot slot :
             {EquipmentSlot::MainHand, EquipmentSlot::OffHand,
              EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest,
              EquipmentSlot::Head, EquipmentSlot::Body,
              EquipmentSlot::Saddle}) {
          ItemStack stack = mob->getItemBySlot(slot);
          if (!stack.empty() && mob->dropChance(slot) > 1.0f) {
            mob->setItemSlot(slot, ItemStack{});
            mob->spawnAtLocation(world, stack);
          }
        }
      }
      entity->discard();
    }
  }
  if (spawner.ominousConfig.spawnPotentials &&
      spawner.ominousConfig.spawnPotentials->isList() &&
      !spawner.ominousConfig.spawnPotentials->asList().empty()) {
    spawner.spawnData.reset();
  }
  spawner.totalMobsSpawned = 0;
  spawner.currentMobs.clear();
  spawner.nextMobSpawnsAt =
      world.gameTime() + spawner.ominousConfig.ticksBetweenSpawn;
  spawner.cooldownEndsAt =
      world.gameTime() + TrialSpawnerConfig::kTicksBetweenItemSpawners;
  spawner.cachedState = state;
  storageSetChanged(world, pos, BlockEntityType::TrialSpawner);
  world.notifyBlockEntityUpdate(pos);
}

// `TrialSpawnerStateData.tryDetectPlayers`（分离可见玩家扫描与后续无视线参与者扫描）。
void tryDetectTrialPlayers(World &world, Pos pos, BlockState &state,
                           TrialSpawnerBlockEntity &spawner) {
  if ((blockPosAsLong(pos) + world.gameTime()) % 20 != 0)
    return;
  const TrialSpawnerState currentState = trialSpawnerStateOf(state);
  if (currentState == TrialSpawnerState::Cooldown && spawner.ominous)
    return;

  const double range = static_cast<double>(spawner.requiredPlayerRange);
  const auto inLineOfSightPlayers =
      detectTrialPlayers(world, pos, range, /*requireLineOfSight=*/true);

  bool becameOminous = false;
  if (!spawner.ominous && !inLineOfSightPlayers.empty()) {
    ServerPlayer *trialOmenPlayer = nullptr;
    ServerPlayer *badOmenPlayer = nullptr;
    for (const auto &uuid : inLineOfSightPlayers) {
      ServerPlayer *player = playerByUuid(world, uuid);
      if (!player)
        continue;
      if (player->hasEffect(MobEffectId::TrialOmen)) {
        trialOmenPlayer = player;
        break;
      }
      if (player->hasEffect(MobEffectId::BadOmen))
        badOmenPlayer = player;
    }
    if (ServerPlayer *ominousPlayer =
            trialOmenPlayer ? trialOmenPlayer : badOmenPlayer) {
      if (!trialOmenPlayer && badOmenPlayer) {
        // `transformBadOmenIntoTrialOmen`：duration = 18000 * (amp + 1)。
        const MobEffectInstance *badOmen =
            badOmenPlayer->getEffect(MobEffectId::BadOmen);
        const int amplifier = badOmen ? badOmen->amplifier + 1 : 1;
        badOmenPlayer->removeEffect(MobEffectId::BadOmen);
        badOmenPlayer->addEffect(MobEffectInstance(
            MobEffectId::TrialOmen,
            TrialSpawnerBlockEntity::kTrialOmenPerBadOmenLevel * amplifier));
      }
      const Vec3 eyePos = ominousPlayer->eyePosition();
      const Pos eyeBlockPos{static_cast<int>(std::floor(eyePos.x)),
                            static_cast<int>(std::floor(eyePos.y)),
                            static_cast<int>(std::floor(eyePos.z))};
      world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_BECOME_OMINOUS,
                       eyeBlockPos, 0);
      applyTrialSpawnerOminous(world, pos, state, spawner);
      becameOminous = true;
    }
  }

  if (currentState != TrialSpawnerState::Cooldown || becameOminous) {
    const bool isSearchingForFirstPlayer = spawner.registeredPlayers.empty();
    const auto foundPlayers =
        isSearchingForFirstPlayer
            ? inLineOfSightPlayers
            : detectTrialPlayers(world, pos, range,
                                 /*requireLineOfSight=*/false);
    bool added = false;
    for (const auto &uuid : foundPlayers) {
      const bool known =
          std::find(spawner.registeredPlayers.begin(),
                    spawner.registeredPlayers.end(),
                    uuid) != spawner.registeredPlayers.end();
      if (!known) {
        spawner.registeredPlayers.push_back(uuid);
        added = true;
      }
    }
    if (added) {
      spawner.nextMobSpawnsAt =
          std::max(world.gameTime() +
                       TrialSpawnerBlockEntity::kDetectPlayerSpawnBuffer,
                   spawner.nextMobSpawnsAt);
      if (!becameOminous) {
        world.levelEvent(
            spawner.ominous
                ? LevelEvents::PARTICLES_TRIAL_SPAWNER_DETECT_PLAYER_OMINOUS
                : LevelEvents::PARTICLES_TRIAL_SPAWNER_DETECT_PLAYER,
            pos, static_cast<int>(spawner.registeredPlayers.size()));
      }
    }
  }
}

// 对应 `TrialSpawner.canSpawnInLevel`。
bool trialSpawnerCanSpawnInLevel(const World &world) noexcept {
  if (!world.rules.spawnerBlocksWork)
    return false;
  if (world.difficulty == Difficulty::Peaceful)
    return false;
  return world.rules.spawnMobs;
}

std::optional<std::array<std::int32_t, 4>>
spawnTrialSpawnerMob(World &world, Pos pos,
                     TrialSpawnerBlockEntity &spawner) {
  if (!trialSpawnerCanSpawnInLevel(world))
    return std::nullopt;
  const auto &config = spawner.activeConfig();
  if (!spawner.spawnData && config.spawnPotentials) {
    if (const nbt::Tag *picked =
            pickWeightedData(world, *config.spawnPotentials)) {
      spawner.spawnData = *picked;
    }
  }
  if (!spawner.spawnData)
    return std::nullopt;
  const std::string entityId = spawner.entityId();
  if (entityId.empty())
    return std::nullopt;

  const Vec3 spawnPos =
      spawnerCandidatePos(world, pos, *spawner.spawnData, config.spawnRange);
  const EntityType *et = entityType(entityId);
  if (et != nullptr &&
      !world.noCollision(
          worldgen::spawnAabb(*et, spawnPos.x, spawnPos.y, spawnPos.z))) {
    return std::nullopt;
  }
  const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  if (!spawnerInLineOfSight(world, center, spawnPos))
    return std::nullopt;

  const Pos spawnBlockPos{static_cast<int>(std::floor(spawnPos.x)),
                          static_cast<int>(std::floor(spawnPos.y)),
                          static_cast<int>(std::floor(spawnPos.z))};
  if (et != nullptr &&
      !spawnCheckSpawnRules(*et, world, world.spawnRegistries,
                            EntitySpawnReason::TrialSpawner, spawnBlockPos,
                            world.random)) {
    return std::nullopt;
  }
  if (const auto customRules = parseCustomSpawnRules(*spawner.spawnData)) {
    if (!customRules->isValidPosition(world, spawnBlockPos))
      return std::nullopt;
  }

  auto loaded = loadSpawnedEntity(world, *spawner.spawnData, entityId, spawnPos);
  auto entity = std::move(loaded.entity);
  if (!entity)
    return std::nullopt;
  entity->setPos(spawnPos);
  entity->oldPosition = spawnPos;
  entity->yaw = world.random.nextFloat() * 360.0f;
  entity->pitch = 0.0f;
  entity->setYHeadRot(entity->yaw);
  if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
    if (!mob->checkSpawnObstruction(world))
      return std::nullopt;
    if (loaded.hasNoConfiguration) {
      mob->finalizeSpawn(world, SpawnGroupData{},
                         EntitySpawnReason::TrialSpawner);
    }
    mob->setPersistenceRequired();
    applySpawnDataEquipment(world, *mob, *spawner.spawnData);
  }
  if (!tryAddFreshEntityWithPassengers(world, entity))
    return std::nullopt;
  const int flame = spawner.ominous ? 1 : 0;
  world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_SPAWN, pos, flame);
  world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_SPAWN_MOB_AT,
                   spawnBlockPos, flame);
  world.gameEvent(GameEventId::EntityPlace, spawnBlockPos,
                  GameEventContext::of(entity.get()));
  return entity->uuid;
}

// 对应 `TrialSpawner.ejectReward`：只弹射战利品表实际产物；空结果不弹射、不发 3014。
void ejectTrialSpawnerReward(World &world, Pos pos,
                             TrialSpawnerBlockEntity &,
                             std::string_view lootTableId) {
  std::vector<ItemStack> loot;
  if (const LootTable *table = world.lootTables().find(lootTableId)) {
    LootParams params;
    params.world = &world;
    params.origin = Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
    loot = table->getRandomItems(params);
    loot.erase(std::remove_if(loot.begin(), loot.end(),
                              [](const ItemStack &s) { return s.empty(); }),
               loot.end());
  }
  if (loot.empty())
    return;
  for (ItemStack &stack : loot)
    storage_detail::dispenseRewardItemUpward(world, pos, std::move(stack));
  world.levelEvent(LevelEvents::ANIMATION_TRIAL_SPAWNER_EJECT_ITEM, pos, 0);
}

std::optional<std::string>
pickTrialSpawnerLootTable(World &world,
                          const TrialSpawnerBlockEntity &spawner) {
  const auto &entries = spawner.activeConfig().lootTablesToEject;
  if (entries.empty())
    return std::nullopt;
  int totalWeight = 0;
  for (const auto &entry : entries)
    totalWeight += std::max(entry.weight, 0);
  if (totalWeight <= 0)
    return std::nullopt;
  int roll = world.random.nextInt(totalWeight);
  for (const auto &entry : entries) {
    const int weight = std::max(entry.weight, 0);
    if (roll < weight)
      return entry.id;
    roll -= weight;
  }
  return entries.front().id;
}

// 对应 `TrialSpawnerStateData.getDispensingItems` + `lowResolutionPosition`。
const std::vector<TrialSpawnerBlockEntity::DispensingItemEntry> &
getTrialDispensingItems(World &world, const TrialSpawnerConfig &config,
                        Pos pos, TrialSpawnerBlockEntity &spawner) {
  static const std::vector<TrialSpawnerBlockEntity::DispensingItemEntry> kEmpty;
  if (spawner.dispensingLoaded)
    return spawner.dispensing;
  const LootTable *table = world.lootTables().find(config.itemsToDropWhenOminous);
  if (!table &&
      config.itemsToDropWhenOminous.find(':') == std::string::npos) {
    table = world.lootTables().find("minecraft:" + config.itemsToDropWhenOminous);
  }
  if (!table)
    return kEmpty;
  const Pos lowRes{
      static_cast<int>(std::floor(static_cast<float>(pos.x) / 30.0f)),
      static_cast<int>(std::floor(static_cast<float>(pos.y) / 20.0f)),
      static_cast<int>(std::floor(static_cast<float>(pos.z) / 30.0f))};
  const std::int64_t seed =
      static_cast<std::int64_t>(world.seed) + blockPosAsLong(lowRes);
  LootParams params;
  params.world = &world;
  std::vector<ItemStack> lootDrops = table->getRandomItems(params, seed);
  lootDrops.erase(std::remove_if(lootDrops.begin(), lootDrops.end(),
                                 [](const ItemStack &s) { return s.empty(); }),
                  lootDrops.end());
  if (lootDrops.empty())
    return kEmpty;
  spawner.dispensing.clear();
  spawner.dispensing.reserve(lootDrops.size());
  for (const ItemStack &drop : lootDrops) {
    ItemStack single = drop;
    single.count = 1;
    spawner.dispensing.push_back(
        {std::move(single), std::max(drop.count, 1)});
  }
  spawner.dispensingLoaded = true;
  return spawner.dispensing;
}

ItemStack pickTrialDispensingItem(
    World &world,
    const std::vector<TrialSpawnerBlockEntity::DispensingItemEntry> &entries) {
  if (entries.empty())
    return {};
  int totalWeight = 0;
  for (const auto &entry : entries)
    totalWeight += std::max(entry.weight, 0);
  if (totalWeight <= 0)
    return {};
  int roll = world.random.nextInt(totalWeight);
  for (const auto &entry : entries) {
    const int weight = std::max(entry.weight, 0);
    if (roll < weight)
      return entry.item;
    roll -= weight;
  }
  return entries.front().item;
}

// 对应 `TrialSpawnerState.calculatePositionAbove`。
std::optional<Vec3> calculateOminousItemPosAbove(const Entity &entity,
                                                 World &world) {
  const Vec3 entityPos = entity.position;
  const Aabb bb = entity.boundingBox();
  const double entityHeight = std::max(0.0, bb.maxY - bb.minY);
  const Vec3 trySpawnPos{
      entityPos.x,
      entityPos.y + entityHeight + 2.0 +
          static_cast<double>(world.random.nextInt(4)),
      entityPos.z};
  const BlockHitResult hit = world.clipBlockVisual(entityPos, trySpawnPos);
  const Pos hitPos =
      hit.hit ? hit.pos
              : Pos{static_cast<int>(std::floor(trySpawnPos.x)),
                    static_cast<int>(std::floor(trySpawnPos.y)),
                    static_cast<int>(std::floor(trySpawnPos.z))};
  const Vec3 down{static_cast<double>(hitPos.x) + 0.5,
                  static_cast<double>(hitPos.y) - 0.5,
                  static_cast<double>(hitPos.z) + 0.5};
  const Pos blockPosDown{hitPos.x, hitPos.y - 1, hitPos.z};
  if (!collisionShape(world, blockPosDown, world.getBlock(blockPosDown))
           .empty()) {
    return std::nullopt;
  }
  return down;
}

// 对应 `TrialSpawnerState.spawnOminousOminousItemSpawner` +
// `calculatePositionToSpawnSpawner` + `selectEntityToSpawnItemAbove`。
void spawnOminousItemSpawner(World &world, Pos spawnerPos,
                             TrialSpawnerBlockEntity &spawner) {
  const auto &dispensingItems =
      getTrialDispensingItems(world, spawner.activeConfig(), spawnerPos,
                              spawner);
  const ItemStack itemToDispense =
      pickTrialDispensingItem(world, dispensingItems);
  if (itemToDispense.empty())
    return;
  if (world.gameTime() < spawner.cooldownEndsAt)
    return;

  const Vec3 center{spawnerPos.x + 0.5, spawnerPos.y + 0.5,
                    spawnerPos.z + 0.5};
  const double rangeSq = static_cast<double>(spawner.requiredPlayerRange) *
                         static_cast<double>(spawner.requiredPlayerRange);
  std::vector<Entity *> nearbyPlayers;
  for (const auto &uuid : spawner.registeredPlayers) {
    ServerPlayer *player = playerByUuid(world, uuid);
    if (!player || player->creative || player->spectator ||
        !player->isAlive() || player->isRemoved()) {
      continue;
    }
    if (player->distanceToSqr(center) <= rangeSq)
      nearbyPlayers.push_back(player);
  }
  if (nearbyPlayers.empty())
    return;

  std::vector<Entity *> nearbyMobs;
  for (const auto &uuid : spawner.currentMobs) {
    Entity *mob = findEntityByUuid(world, uuid);
    if (!mob || !mob->isAlive() || mob->isRemoved())
      continue;
    if (mob->distanceToSqr(center) <= rangeSq)
      nearbyMobs.push_back(mob);
  }

  const auto &eligibleEntities =
      (world.random.nextInt(2) != 0) ? nearbyMobs : nearbyPlayers;
  if (eligibleEntities.empty())
    return;
  const Entity *target =
      eligibleEntities.size() == 1
          ? eligibleEntities.front()
          : eligibleEntities[static_cast<std::size_t>(
                world.random.nextInt(
                    static_cast<int>(eligibleEntities.size())))];
  if (!target)
    return;

  const auto spawnPos = calculateOminousItemPosAbove(*target, world);
  if (!spawnPos)
    return;

  auto itemSpawner = OminousItemSpawnerEntity::create(world, itemToDispense);
  itemSpawner->setPos(*spawnPos);
  itemSpawner->oldPosition = *spawnPos;
  world.addEntity(itemSpawner);
  const float pitch =
      (world.random.nextFloat() - world.random.nextFloat()) * 0.2f + 1.0f;
  const Pos soundPos{static_cast<int>(std::floor(spawnPos->x)),
                     static_cast<int>(std::floor(spawnPos->y)),
                     static_cast<int>(std::floor(spawnPos->z))};
  world.playSound("minecraft:block.trial_spawner.spawn_item_begin",
                  SoundSource::Blocks, soundPos, 1.0f, pitch);
  spawner.cooldownEndsAt =
      world.gameTime() + TrialSpawnerConfig::kTicksBetweenItemSpawners;
}

TrialSpawnerState tickTrialSpawnerState(World &world, Pos pos,
                                        BlockState &state,
                                        TrialSpawnerBlockEntity &spawner) {
  const TrialSpawnerState current = trialSpawnerStateOf(state);
  const bool canSpawn = trialSpawnerCanSpawnInLevel(world);
  switch (current) {
  case TrialSpawnerState::Inactive:
    // `INACTIVE`：有可生成生物（nextSpawnData 或 spawn_potentials）才进入
    // `waiting_for_players`；否则保持未激活。
    return spawner.hasMobToSpawn() ? TrialSpawnerState::WaitingForPlayers
                                   : TrialSpawnerState::Inactive;
  case TrialSpawnerState::WaitingForPlayers: {
    if (!canSpawn) {
      resetTrialSpawnerStatistics(spawner);
      return current;
    }
    if (!spawner.hasMobToSpawn())
      return TrialSpawnerState::Inactive;
    tryDetectTrialPlayers(world, pos, state, spawner);
    return spawner.registeredPlayers.empty() ? current
                                             : TrialSpawnerState::Active;
  }
  case TrialSpawnerState::Active: {
    if (!canSpawn) {
      resetTrialSpawnerStatistics(spawner);
      return TrialSpawnerState::WaitingForPlayers;
    }
    if (!spawner.hasMobToSpawn())
      return TrialSpawnerState::Inactive;
    const int additionalPlayers =
        std::max(0, static_cast<int>(spawner.registeredPlayers.size()) - 1);
    tryDetectTrialPlayers(world, pos, state, spawner);
    if (spawner.ominous)
      spawnOminousItemSpawner(world, pos, spawner);

    const auto &config = spawner.activeConfig();
    const int totalMobs = config.calculateTargetTotalMobs(additionalPlayers);
    const int simultaneousMobs =
        config.calculateTargetSimultaneousMobs(additionalPlayers);
    if (spawner.totalMobsSpawned >= totalMobs) {
      if (spawner.currentMobs.empty()) {
        // 对齐 `TrialSpawnerState.java:94-97`：以遭遇结束时刻锚定唯一冷却截止点。
        spawner.cooldownEndsAt =
            world.gameTime() + spawner.targetCooldownLength;
        spawner.totalMobsSpawned = 0;
        spawner.nextMobSpawnsAt = 0;
        return TrialSpawnerState::WaitingForRewardEjection;
      }
    } else if (world.gameTime() >= spawner.nextMobSpawnsAt &&
               static_cast<int>(spawner.currentMobs.size()) <
                   simultaneousMobs) {
      if (auto uuid = spawnTrialSpawnerMob(world, pos, spawner)) {
        spawner.currentMobs.push_back(*uuid);
        ++spawner.totalMobsSpawned;
        spawner.nextMobSpawnsAt =
            world.gameTime() + config.ticksBetweenSpawn;
        // 对齐 `TrialSpawnerState.java:104-107`：每次成功生成后重抽下一条加权实体配置。
        if (config.spawnPotentials && config.spawnPotentials->isList() &&
            !config.spawnPotentials->asList().empty()) {
          if (const nbt::Tag *picked =
                  pickWeightedData(world, *config.spawnPotentials)) {
            spawner.spawnData = *picked;
            storageSetChanged(world, pos, BlockEntityType::TrialSpawner);
            world.notifyBlockEntityUpdate(pos);
          }
        }
      }
    }
    return current;
  }
  case TrialSpawnerState::WaitingForRewardEjection: {
    // `isReadyToOpenShutter(serverLevel, 40.0F, targetCooldownLength)`
    const std::int64_t cooldownStartedAt =
        spawner.cooldownEndsAt - spawner.targetCooldownLength;
    if (static_cast<float>(world.gameTime()) >=
        static_cast<float>(cooldownStartedAt) +
            static_cast<float>(
                TrialSpawnerBlockEntity::kDelayBeforeEjectAfterKillingLastMob)) {
      world.playSound("minecraft:block.trial_spawner.open_shutter",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
      return TrialSpawnerState::EjectingReward;
    }
    return current;
  }
  case TrialSpawnerState::EjectingReward: {
    // `isReadyToEjectItems(serverLevel, TIME_BETWEEN_EACH_EJECTION, targetCooldownLength)`
    const std::int64_t cooldownStartedAt =
        spawner.cooldownEndsAt - spawner.targetCooldownLength;
    if (std::fmod(
            static_cast<float>(world.gameTime() - cooldownStartedAt),
            static_cast<float>(
                TrialSpawnerBlockEntity::kTimeBetweenEachEjection)) != 0.0f) {
      return current;
    }
    if (spawner.registeredPlayers.empty()) {
      world.playSound("minecraft:block.trial_spawner.close_shutter",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
      spawner.ejectingLootTable.reset();
      return TrialSpawnerState::Cooldown;
    }
    if (!spawner.ejectingLootTable)
      spawner.ejectingLootTable = pickTrialSpawnerLootTable(world, spawner);
    if (spawner.ejectingLootTable)
      ejectTrialSpawnerReward(world, pos, spawner,
                              *spawner.ejectingLootTable);
    spawner.registeredPlayers.erase(spawner.registeredPlayers.begin());
    return current;
  }
  case TrialSpawnerState::Cooldown: {
    // 对齐 `TrialSpawnerState.java:139-151`：普通冷却期间继续节流检测不祥之兆并可直接转入 ACTIVE。
    tryDetectTrialPlayers(world, pos, state, spawner);
    if (!spawner.registeredPlayers.empty()) {
      spawner.totalMobsSpawned = 0;
      spawner.nextMobSpawnsAt = 0;
      return TrialSpawnerState::Active;
    }
    if (world.gameTime() >= spawner.cooldownEndsAt) {
      if (spawner.ominous) {
        BlockState updated = state.with(PropertyKind::Ominous,
                                        std::uint8_t{0});
        if (!(updated == state))
          world.setBlock(pos, updated, 3);
        state = updated;
        spawner.cachedState = updated;
        spawner.ominous = false;
      }
      spawner.currentMobs.clear();
      spawner.spawnData.reset();
      resetTrialSpawnerStatistics(spawner);
      return TrialSpawnerState::WaitingForPlayers;
    }
    return current;
  }
  }
  return current;
}

} // namespace

void trialSpawnerTickServer(World &world, Pos pos, const BlockState &state,
                            BlockEntity &be) {
  auto *spawner = asTrialSpawner(be);
  if (!spawner)
    return;
  BlockState currentState = state;
  spawner->ominous = currentState.getView("ominous", "false") == "true";

  // `TrialSpawner.tickServer` 开头：丢弃已死亡/被移除/过远的生物记录。
  bool untracked = false;
  for (auto it = spawner->currentMobs.begin();
       it != spawner->currentMobs.end();) {
    Entity *entity = findEntityByUuid(world, *it);
    bool tooFar = false;
    if (entity) {
      const Pos entityPos = entity->blockPosition();
      const double dx = static_cast<double>(entityPos.x - pos.x);
      const double dy = static_cast<double>(entityPos.y - pos.y);
      const double dz = static_cast<double>(entityPos.z - pos.z);
      tooFar = dx * dx + dy * dy + dz * dz >
               TrialSpawnerBlockEntity::kMaxMobTrackingDistance *
                   TrialSpawnerBlockEntity::kMaxMobTrackingDistance;
    }
    const bool drop = entity == nullptr || !entity->isAlive() ||
                      entity->isRemoved() || tooFar;
    if (drop) {
      it = spawner->currentMobs.erase(it);
      untracked = true;
    } else {
      ++it;
    }
  }
  if (untracked) {
    spawner->nextMobSpawnsAt =
        world.gameTime() + spawner->activeConfig().ticksBetweenSpawn;
  }

  const TrialSpawnerState current = trialSpawnerStateOf(currentState);
  const TrialSpawnerState next =
      tickTrialSpawnerState(world, pos, currentState, *spawner);
  if (next != current)
    applyTrialSpawnerState(world, pos, currentState, *spawner, next);
}

// ===========================================================================
// Vault（`VaultBlockEntity.java` + vault 包）
// ===========================================================================
} // namespace storage_detail

namespace {

// `ItemStack.CODEC.listOf()`：`items_to_eject` 是 compound 列表。
nbt::Tag encodeVaultItemList(const std::vector<ItemStack> &items) {
  nbt::Tag list = nbt::Tag::makeList(10);
  for (const ItemStack &stack : items) {
    if (stack.empty())
      continue;
    list.asList().push_back(encodeItemStackField(stack));
  }
  return list;
}

std::vector<ItemStack> decodeVaultItemList(const nbt::Tag *tag) {
  std::vector<ItemStack> items;
  if (!tag || !tag->isList())
    return items;
  for (const nbt::Tag &entry : tag->asList()) {
    if (auto stack = decodeItemStackField(entry))
      items.push_back(std::move(*stack));
  }
  return items;
}

double readVaultDouble(const nbt::Tag &tag, std::string_view key,
                       double fallback) {
  const nbt::Tag *value = tag.get(std::string(key));
  if (!value || !value->isNumeric())
    return fallback;
  return value->isInteger() ? static_cast<double>(value->asNumber())
                            : value->asReal();
}

std::int64_t readVaultLong(const nbt::Tag &tag, std::string_view key,
                           std::int64_t fallback) {
  const nbt::Tag *value = tag.get(std::string(key));
  return value && value->isInteger()
             ? static_cast<std::int64_t>(value->asNumber())
             : fallback;
}

std::int32_t readVaultInt(const nbt::Tag &tag, std::string_view key,
                          std::int32_t fallback) {
  const nbt::Tag *value = tag.get(std::string(key));
  return value && value->isInteger() ? static_cast<std::int32_t>(value->asNumber())
                                     : fallback;
}

const ItemStack *vaultHeldItem(const BlockUseContext &ctx) {
  return (ctx.heldItem && !ctx.heldItem->empty()) ? ctx.heldItem : nullptr;
}

bool vaultBoolProperty(const BlockState &state, std::string_view name) {
  return state.getView(name, "false") == "true";
}

const LootTable *vaultLootTable(World &world, std::string_view id) {
  if (id.empty())
    return nullptr;
  return world.lootTables().find(std::string(id));
}

std::vector<ItemStack> vaultRollLoot(World &world, Pos pos,
                                     std::string_view tableId,
                                     const ServerPlayer *player,
                                     const ItemStack *tool = nullptr) {
  std::vector<ItemStack> loot;
  const LootTable *table = vaultLootTable(world, tableId);
  if (!table)
    return loot;
  LootParams params;
  params.world = &world;
  params.origin = Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  if (player) {
    params.thisEntity = const_cast<ServerPlayer *>(player);
    params.luck = static_cast<float>(player->attributeValue(AttributeId::Luck));
  }
  if (tool)
    params.tool = tool;
  loot = table->getRandomItems(params);
  loot.erase(std::remove_if(loot.begin(), loot.end(),
                            [](const ItemStack &stack) {
                              return stack.empty();
                            }),
             loot.end());
  return loot;
}

// `VaultBlockEntity.Server.cycleDisplayItemFromLootTable`：ACTIVE 且配置有钥匙时按
// `override_loot_table_to_display` 优先的 loot table 轮换展示物品。
bool vaultCycleDisplayItem(World &world, Pos pos, VaultBlockEntity &vault,
                           VaultState state, bool /*ominous*/) {
  if (state != VaultState::Active || vault.config.keyItem.empty()) {
    if (!vault.sharedData.displayItem.empty()) {
      vault.sharedData.displayItem = ItemStack{};
      return true;
    }
    return false;
  }
  const std::string &tableId = vault.config.overrideLootTableToDisplay
                                   ? *vault.config.overrideLootTableToDisplay
                                   : vault.config.lootTable;
  std::vector<ItemStack> results = vaultRollLoot(world, pos, tableId, nullptr);
  ItemStack display;
  if (!results.empty()) {
    display = results[static_cast<std::size_t>(
        world.random.nextInt(static_cast<int>(results.size())))];
  }
  if (vault.sharedData.displayItem == display)
    return false;
  vault.sharedData.displayItem = std::move(display);
  return true;
}

// `VaultSharedData.updateConnectedPlayersWithinRange`：收集未奖励过的
// 非旁观者玩家（对应 VaultConfig.java:45 `PlayerDetector.INCLUDING_CREATIVE_PLAYERS`）。
bool vaultUpdateConnectedPlayers(World &world, Pos pos, VaultBlockEntity &vault,
                                 double range) {
  std::vector<VaultUuid> connected;
  for (Entity *entity : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(entity);
    if (!player || !player->isAlive() || player->isRemoved() ||
        player->spectator)
      continue;
    const Pos playerPos = player->blockPosition();
    const double dx = static_cast<double>(playerPos.x - pos.x);
    const double dy = static_cast<double>(playerPos.y - pos.y);
    const double dz = static_cast<double>(playerPos.z - pos.z);
    // `BlockPos.closerThan(pos, range)` 是严格小于。
    if (dx * dx + dy * dy + dz * dz >= range * range)
      continue;
    if (vault.serverData.hasRewardedPlayer(player->uuid))
      continue;
    if (std::find(connected.begin(), connected.end(), player->uuid) !=
        connected.end())
      continue;
    connected.push_back(player->uuid);
  }
  if (connected == vault.sharedData.connectedPlayers)
    return false;
  vault.sharedData.connectedPlayers = std::move(connected);
  return true;
}

void vaultPlaySound(World &world, Pos pos, std::string_view soundId) {
  world.playSound(soundId, SoundSource::Blocks, pos, 1.0f, 1.0f);
}

// `VaultBlockEntity.Server.playInsertFailSound`：15 刻节流。
void vaultPlayInsertFailSound(World &world, Pos pos, VaultBlockEntity &vault,
                              std::string_view soundId) {
  if (world.gameTime() >= vault.serverData.lastInsertFailTimestamp + 15) {
    vaultPlaySound(world, pos, soundId);
    vault.serverData.lastInsertFailTimestamp = world.gameTime();
  }
}

// `VaultState.onTransition`：先 onExit(from)，再 `setBlock` 并 onEnter(to)。
void vaultApplyState(World &world, Pos pos, const BlockState &from,
                     VaultState to, VaultBlockEntity &vault, bool ominous) {
  const VaultState previous = vaultStateOf(from);
  // EJECTING.onExit：关闸门。
  if (previous == VaultState::Ejecting)
    vaultPlaySound(world, pos, "minecraft:block.vault.close_shutter");

  BlockState updated =
      from.with(PropertyKind::VaultState, static_cast<std::uint8_t>(to));
  world.setBlock(pos, updated, 3);
  vault.cachedState = updated;

  switch (to) {
  case VaultState::Inactive:
    // INACTIVE.onEnter：清空展示物品并发出 3016。
    vault.sharedData.displayItem = ItemStack{};
    world.levelEvent(LevelEvents::ANIMATION_VAULT_DEACTIVATE, pos,
                     ominous ? 1 : 0);
    vaultPlaySound(world, pos, "minecraft:block.vault.deactivate");
    break;
  case VaultState::Active:
    // ACTIVE.onEnter：没有展示物品时立刻从战利品表补一个，并发出 3015。
    if (!vault.sharedData.hasDisplayItem())
      vaultCycleDisplayItem(world, pos, vault, VaultState::Active, ominous);
    world.levelEvent(LevelEvents::ANIMATION_VAULT_ACTIVATE, pos,
                     ominous ? 1 : 0);
    vaultPlaySound(world, pos, "minecraft:block.vault.activate");
    break;
  case VaultState::Unlocking:
    vaultPlaySound(world, pos, "minecraft:block.vault.insert_item");
    break;
  case VaultState::Ejecting:
    vaultPlaySound(world, pos, "minecraft:block.vault.open_shutter");
    break;
  }
  storageSetChanged(world, pos, BlockEntityType::Vault);
  world.notifyBlockEntityUpdate(pos);
}

// `VaultState.EJECTING` 的产物弹射：物品实体 + 3017 + 音效。
void vaultEjectResultItem(World &world, Pos pos, ItemStack stack,
                          float ejectionProgress) {
  if (stack.empty())
    return;
  storage_detail::dispenseRewardItemUpward(world, pos, std::move(stack));
  world.levelEvent(LevelEvents::ANIMATION_VAULT_EJECT_ITEM, pos, 0);
  const float pitch = 0.8f + 0.4f * ejectionProgress;
  world.playSound("minecraft:block.vault.eject_item", SoundSource::Blocks, pos,
                  1.0f, pitch);
}

} // namespace

// --- VaultState ------------------------------------------------------------
std::string_view vaultStateName(VaultState state) noexcept {
  switch (state) {
  case VaultState::Inactive:
    return "inactive";
  case VaultState::Active:
    return "active";
  case VaultState::Unlocking:
    return "unlocking";
  case VaultState::Ejecting:
    return "ejecting";
  }
  return "inactive";
}

VaultState vaultStateFromName(std::string_view name) noexcept {
  if (name == "active")
    return VaultState::Active;
  if (name == "unlocking")
    return VaultState::Unlocking;
  if (name == "ejecting")
    return VaultState::Ejecting;
  return VaultState::Inactive;
}

VaultState vaultStateOf(const BlockState &state) noexcept {
  return vaultStateFromName(state.getView("vault_state", "inactive"));
}

// --- VaultConfig.cpp 对应实现 ---------------------------------------------
VaultConfig VaultConfig::defaults() { return VaultConfig{}; }

VaultConfig VaultConfig::fromTag(const nbt::Tag &tag) {
  VaultConfig config = defaults();
  if (!tag.isCompound())
    return config;
  if (const nbt::Tag *table = tag.get("loot_table"); table && table->isString())
    config.lootTable = std::string(table->asStringView());
  config.activationRange =
      readVaultDouble(tag, "activation_range", config.activationRange);
  config.deactivationRange =
      readVaultDouble(tag, "deactivation_range", config.deactivationRange);
  // `ItemStack.lenientOptionalFieldOf("key_item")`：存在 `config` 但省略 `key_item`
  // 时解码为空物品（禁用奖励）；只有整个 `config` 键缺失时才用 `VaultConfig::defaults()`。
  config.keyItem = ItemStack{};
  if (const nbt::Tag *key = tag.get("key_item")) {
    if (auto decoded = decodeItemStackField(*key))
      config.keyItem = std::move(*decoded);
  }
  config.overrideLootTableToDisplay.reset();
  if (const nbt::Tag *override = tag.get("override_loot_table_to_display");
      override && override->isString()) {
    config.overrideLootTableToDisplay =
        std::string(override->asStringView());
  }
  return config;
}

nbt::Tag VaultConfig::toTag() const {
  nbt::Tag out = nbt::Tag::makeCompound();
  const VaultConfig def = defaults();
  // `Codec.optionalFieldOf(name, default)` 在值等于缺省时不写键。
  if (lootTable != def.lootTable)
    nbt_util::putTag(out, "loot_table", nbt_util::strTag(lootTable));
  if (activationRange != def.activationRange)
    nbt_util::putTag(out, "activation_range",
                     nbt::Tag::makeDouble(activationRange));
  if (deactivationRange != def.deactivationRange)
    nbt_util::putTag(out, "deactivation_range",
                     nbt::Tag::makeDouble(deactivationRange));
  if (!keyItem.empty())
    nbt_util::putTag(out, "key_item", encodeItemStackField(keyItem));
  if (overrideLootTableToDisplay)
    nbt_util::putTag(out, "override_loot_table_to_display",
                     nbt_util::strTag(*overrideLootTableToDisplay));
  return out;
}

bool VaultConfig::operator==(const VaultConfig &other) const {
  return lootTable == other.lootTable &&
         activationRange == other.activationRange &&
         deactivationRange == other.deactivationRange &&
         keyItem == other.keyItem &&
         overrideLootTableToDisplay == other.overrideLootTableToDisplay;
}

// --- VaultSharedData ------------------------------------------------------
VaultSharedData VaultSharedData::fromTag(const nbt::Tag &tag) {
  VaultSharedData data;
  if (!tag.isCompound())
    return data;
  if (const nbt::Tag *display = tag.get("display_item")) {
    if (auto decoded = decodeItemStackField(*display))
      data.displayItem = std::move(*decoded);
  }
  data.connectedPlayers =
      storage_detail::decodeUuidList(tag.get("connected_players"));
  data.connectedParticlesRange = readVaultDouble(
      tag, "connected_particles_range", data.connectedParticlesRange);
  return data;
}

nbt::Tag VaultSharedData::toTag() const {
  nbt::Tag out = nbt::Tag::makeCompound();
  if (!displayItem.empty())
    nbt_util::putTag(out, "display_item", encodeItemStackField(displayItem));
  if (!connectedPlayers.empty())
    nbt_util::putTag(out, "connected_players",
                     storage_detail::encodeUuidList(connectedPlayers));
  if (connectedParticlesRange != kDefaultConnectedParticlesRange)
    nbt_util::putTag(out, "connected_particles_range",
                     nbt::Tag::makeDouble(connectedParticlesRange));
  return out;
}

bool VaultSharedData::isDefault() const {
  return displayItem.empty() && connectedPlayers.empty() &&
         connectedParticlesRange == kDefaultConnectedParticlesRange;
}

// --- VaultServerData ------------------------------------------------------
VaultServerData VaultServerData::fromTag(const nbt::Tag &tag) {
  VaultServerData data;
  if (!tag.isCompound())
    return data;
  data.rewardedPlayers =
      storage_detail::decodeUuidList(tag.get("rewarded_players"));
  data.stateUpdatingResumesAt =
      readVaultLong(tag, "state_updating_resumes_at", 0);
  data.itemsToEject = decodeVaultItemList(tag.get("items_to_eject"));
  data.totalEjectionsNeeded =
      readVaultInt(tag, "total_ejections_needed", 0);
  return data;
}

nbt::Tag VaultServerData::toTag() const {
  nbt::Tag out = nbt::Tag::makeCompound();
  if (!rewardedPlayers.empty())
    nbt_util::putTag(out, "rewarded_players",
                     storage_detail::encodeUuidList(rewardedPlayers));
  if (stateUpdatingResumesAt != 0)
    nbt_util::putTag(out, "state_updating_resumes_at",
                     nbt::Tag::makeLong(stateUpdatingResumesAt));
  if (!itemsToEject.empty())
    nbt_util::putTag(out, "items_to_eject", encodeVaultItemList(itemsToEject));
  if (totalEjectionsNeeded != 0)
    nbt_util::putTag(out, "total_ejections_needed",
                     nbt::Tag::makeInt(totalEjectionsNeeded));
  return out;
}

bool VaultServerData::isDefault() const {
  return rewardedPlayers.empty() && stateUpdatingResumesAt == 0 &&
         itemsToEject.empty() && totalEjectionsNeeded == 0;
}

bool VaultServerData::hasRewardedPlayer(const VaultUuid &uuid) const {
  return std::find(rewardedPlayers.begin(), rewardedPlayers.end(), uuid) !=
         rewardedPlayers.end();
}

void VaultServerData::addToRewardedPlayer(const VaultUuid &uuid) {
  if (hasRewardedPlayer(uuid)) {
    isDirty = true;
    return;
  }
  rewardedPlayers.push_back(uuid);
  // `VaultServerData.MAX_REWARD_PLAYERS` 的 FIFO 淘汰（LinkedOpenHashSet 迭代序）。
  while (static_cast<int>(rewardedPlayers.size()) > kMaxRewardPlayers)
    rewardedPlayers.erase(rewardedPlayers.begin());
  isDirty = true;
}

void VaultServerData::setItemsToEject(std::vector<ItemStack> items) {
  itemsToEject = std::move(items);
  totalEjectionsNeeded = static_cast<int>(itemsToEject.size());
  isDirty = true;
}

ItemStack VaultServerData::nextItemToEject() const {
  return itemsToEject.empty() ? ItemStack{} : itemsToEject.back();
}

ItemStack VaultServerData::popNextItemToEject() {
  if (itemsToEject.empty())
    return ItemStack{};
  ItemStack stack = std::move(itemsToEject.back());
  itemsToEject.pop_back();
  isDirty = true;
  return stack;
}

float VaultServerData::ejectionProgress() const {
  if (totalEjectionsNeeded <= 1)
    return 1.0f;
  const float inverse = static_cast<float>(
      static_cast<int>(itemsToEject.size()) - 1) /
      static_cast<float>(totalEjectionsNeeded - 1);
  return std::clamp(1.0f - inverse, 0.0f, 1.0f);
}

// --- VaultBlockEntity -----------------------------------------------------
ItemStack VaultBlockEntity::effectiveKeyItem(bool /*ominous*/) const {
  // 对齐 `VaultBlockEntity.Server.isValidToInsert`：始终直接比较 `config.keyItem`，
  // 不因方块状态 `ominous=true` 静默替换或丢弃组件。
  return config.keyItem;
}

namespace storage_detail {

// --- 持久化 ---------------------------------------------------------------
void vaultSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &vault = static_cast<const VaultBlockEntity &>(be);
  // 三个子 compound 都是 `lenientOptionalFieldOf`：等于缺省时整块省略，
  // 保证空状态（`{id,x,y,z}`）逐字节往返。
  if (!(vault.config == VaultConfig::defaults()))
    nbt_util::putTag(out, "config", vault.config.toTag());
  if (!vault.sharedData.isDefault())
    nbt_util::putTag(out, "shared_data", vault.sharedData.toTag());
  if (!vault.serverData.isDefault())
    nbt_util::putTag(out, "server_data", vault.serverData.toTag());
}

void vaultLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &vault = static_cast<VaultBlockEntity &>(be);
  vault.config = VaultConfig::defaults();
  vault.sharedData = VaultSharedData{};
  vault.serverData = VaultServerData{};
  if (const nbt::Tag *config = in.get("config"); config && !config->isEnd())
    vault.config = VaultConfig::fromTag(*config);
  if (const nbt::Tag *shared = in.get("shared_data");
      shared && !shared->isEnd()) {
    vault.sharedData = VaultSharedData::fromTag(*shared);
  }
  if (const nbt::Tag *server = in.get("server_data");
      server && !server->isEnd()) {
    vault.serverData = VaultServerData::fromTag(*server);
  }
}

bool vaultBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  const auto &vault = static_cast<const VaultBlockEntity &>(be);
  // `VaultBlockEntity.getUpdateTag`：`tag.store("shared_data", ...)`。
  // 只同步 `shared_data`，`server_data` 的奖励名单永不出网。
  nbt_util::putTag(out, "shared_data", vault.sharedData.toTag());
  return true;
}

// --- CommandBlock（CommandBlockEntity.java + BaseCommandBlock.java）-----
void commandBlockSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &cmd = static_cast<const CommandBlockEntity &>(be);
  // 字段顺序严格对照 CommandBlockEntity.saveAdditional：
  // super.saveAdditional -> commandBlock.save(...) -> powered/conditionMet/auto。
  nbt_util::putTag(out, "Command", nbt_util::strTag(cmd.command));
  nbt_util::putTag(out, "SuccessCount", nbt::Tag::makeInt(cmd.successCount));
  // storeNullable(CustomName, ...)：未设置时整键省略。
  if (cmd.customName)
    nbt_util::putTag(out, "CustomName", *cmd.customName);
  nbt_util::putTag(out, "TrackOutput",
                   nbt::Tag::makeByte(cmd.trackOutput ? 1 : 0));
  // if (trackOutput) storeNullable("LastOutput", ...)。
  if (cmd.trackOutput && cmd.lastOutput)
    nbt_util::putTag(out, "LastOutput", *cmd.lastOutput);
  nbt_util::putTag(out, "UpdateLastExecution",
                   nbt::Tag::makeByte(cmd.updateLastExecution ? 1 : 0));
  // if (updateLastExecution && lastExecution != -1L) putLong(...)。
  if (cmd.updateLastExecution && cmd.lastExecution != -1)
    nbt_util::putTag(out, "LastExecution",
                     nbt::Tag::makeLong(cmd.lastExecution));
  nbt_util::putTag(out, "powered", nbt::Tag::makeByte(cmd.powered ? 1 : 0));
  nbt_util::putTag(out, "conditionMet",
                   nbt::Tag::makeByte(cmd.conditionMet ? 1 : 0));
  nbt_util::putTag(out, "auto", nbt::Tag::makeByte(cmd.automatic ? 1 : 0));
}

int commandBlockAnalogOutput(World &, Pos, const BlockState &,
                             const BlockEntity &be) {
  const auto &cmd = static_cast<const CommandBlockEntity &>(be);
  // 对齐 `CommandBlock.getAnalogOutputSignal`：直接返回未截断的 `successCount`。
  return cmd.successCount;
}

void commandBlockLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &cmd = static_cast<CommandBlockEntity &>(be);
  cmd.command = std::string(nbt_util::getString(in, "Command").value_or(""));
  cmd.successCount = static_cast<int>(
      nbt_util::getInt(in, "SuccessCount").value_or(0));
  cmd.customName.reset();
  if (const nbt::Tag *name = in.get("CustomName"); name && tagHasText(*name))
    cmd.customName = *name;
  cmd.trackOutput = nbt_util::getBool(in, "TrackOutput").value_or(true);
  cmd.lastOutput.reset();
  // if (trackOutput) lastOutput = parse(...) else lastOutput = null。
  if (cmd.trackOutput) {
    if (const nbt::Tag *last = in.get("LastOutput"); last && tagHasText(*last))
      cmd.lastOutput = *last;
  }
  cmd.updateLastExecution =
      nbt_util::getBool(in, "UpdateLastExecution").value_or(true);
  cmd.lastExecution = cmd.updateLastExecution
                          ? nbt_util::getInt(in, "LastExecution").value_or(-1)
                          : -1;
  cmd.powered = nbt_util::getBool(in, "powered").value_or(false);
  cmd.conditionMet = nbt_util::getBool(in, "conditionMet").value_or(false);
  cmd.automatic = nbt_util::getBool(in, "auto").value_or(false);
}

// --- 服务端刻 -------------------------------------------------------------
void vaultTickServer(World &world, Pos pos, const BlockState &state,
                     BlockEntity &be) {
  auto &vault = static_cast<VaultBlockEntity &>(be);
  const bool ominous = vaultBoolProperty(state, "ominous");
  const VaultState current = vaultStateOf(state);

  bool sharedDirty = false;
  bool serverDirty = false;

  // `shouldCycleDisplayItem`：`gameTime % 20 == 0 && state == ACTIVE`，
  // 与状态更新暂停无关（原版在 tick 开头单独执行）。
  if (world.gameTime() % 20 == 0 && current == VaultState::Active) {
    if (vaultCycleDisplayItem(world, pos, vault, current, ominous))
      sharedDirty = true;
  }

  // `if (serverLevel.getGameTime() >= serverData.stateUpdatingResumesAt())`
  if (world.gameTime() >= vault.serverData.stateUpdatingResumesAt) {
    VaultState next = current;
    switch (current) {
    case VaultState::Inactive:
    case VaultState::Active: {
      const double range = current == VaultState::Inactive
                               ? vault.config.activationRange
                               : vault.config.deactivationRange;
      if (vaultUpdateConnectedPlayers(world, pos, vault, range))
        sharedDirty = true;
      vault.serverData.stateUpdatingResumesAt =
          world.gameTime() + VaultBlockEntity::kUpdateConnectedPlayersTickRate;
      serverDirty = true;
      next = vault.sharedData.hasConnectedPlayers() ? VaultState::Active
                                                    : VaultState::Inactive;
      break;
    }
    case VaultState::Unlocking:
      vault.serverData.stateUpdatingResumesAt =
          world.gameTime() +
          VaultBlockEntity::kDelayBeforeFirstEjectionTicks;
      serverDirty = true;
      next = VaultState::Ejecting;
      break;
    case VaultState::Ejecting:
      if (vault.serverData.itemsToEject.empty()) {
        vault.serverData.markEjectionFinished();
        // 原版在这一分支重跑 updateStateForConnectedPlayers(deactivationRange)，
        // 已被奖励的玩家不会再把 vault 重新点亮。
        if (vaultUpdateConnectedPlayers(world, pos, vault,
                                        vault.config.deactivationRange))
          sharedDirty = true;
        vault.serverData.stateUpdatingResumesAt =
            world.gameTime() +
            VaultBlockEntity::kUpdateConnectedPlayersTickRate;
        serverDirty = true;
        next = vault.sharedData.hasConnectedPlayers() ? VaultState::Active
                                                      : VaultState::Inactive;
      } else {
        const float progress = vault.serverData.ejectionProgress();
        ItemStack stack = vault.serverData.popNextItemToEject();
        vaultEjectResultItem(world, pos, std::move(stack), progress);
        vault.sharedData.displayItem = vault.serverData.nextItemToEject();
        sharedDirty = true;
        serverDirty = true;
        vault.serverData.stateUpdatingResumesAt =
            world.gameTime() +
            VaultBlockEntity::kDelayBetweenEjectionsTicks;
        next = VaultState::Ejecting;
      }
      break;
    }
    if (next != current) {
      vaultApplyState(world, pos, state, next, vault, ominous);
      sharedDirty = true;
      serverDirty = true;
    }
  }

  if (serverDirty || sharedDirty) {
    storageSetChanged(world, pos, BlockEntityType::Vault);
    if (sharedDirty)
      world.notifyBlockEntityUpdate(pos);
    vault.serverData.isDirty = false;
  }
}

// --- `VaultBlock.useItemOn` + `VaultBlockEntity.Server.tryInsertKey` ------
bool vaultUseItemOn(World &world, Pos pos, const BlockState &state,
                    const BlockUseContext &ctx) {
  auto vault = vaultEntityAt(world, pos);
  if (!vault)
    return false;
  const ItemStack *held = vaultHeldItem(ctx);
  if (!held || !held->item())
    return false;
  // 原版只在 `state == ACTIVE` 且手持非空时尝试插入。
  if (vaultStateOf(state) != VaultState::Active)
    return false;
  auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity);
  if (!player)
    return false;

  const ItemStack &key = vault->config.keyItem;
  // `canEjectReward`：空钥匙的 config 直接不处理。
  if (key.empty())
    return false;
  // `isValidToInsert`：同物品同组件且数量足够。
  if (!held->isSameItemSameComponents(key) || held->count < key.count) {
    vaultPlayInsertFailSound(world, pos, *vault,
                             "minecraft:block.vault.insert_item_fail");
    return true;
  }
  if (vault->serverData.hasRewardedPlayer(player->uuid)) {
    vaultPlayInsertFailSound(world, pos, *vault,
                             "minecraft:block.vault.reject_rewarded_player");
    return true;
  }

  std::vector<ItemStack> items = vaultRollLoot(
      world, pos, vault->config.lootTable, player, held);
  // 对应 `VaultBlockEntity.Server.tryInsertKey`：空结果不扣钥匙、不解锁、不记名。
  if (items.empty())
    return true;

  // `stackToInsert.consume(config.keyItem().getCount(), player)`：非创造模式
  // 才消耗；交互层通过 `consumeHeldItem` / `consumeHeldCount` 按配置数量扣减。
  if (!ctx.creative) {
    if (ctx.consumeHeldItem)
      *ctx.consumeHeldItem = true;
    if (ctx.consumeHeldCount)
      *ctx.consumeHeldCount = key.count;
  }

  vault->serverData.setItemsToEject(std::move(items));
  vault->sharedData.displayItem = vault->serverData.nextItemToEject();
  vault->serverData.addToRewardedPlayer(player->uuid);
  vault->serverData.stateUpdatingResumesAt =
      world.gameTime() + VaultBlockEntity::kUnlockingDelayTicks;
  // `sharedData.updateConnectedPlayersWithinRange(..., deactivationRange())`：
  // 刚被奖励的玩家立刻从连接集合里移除。
  vaultUpdateConnectedPlayers(world, pos, *vault,
                              vault->config.deactivationRange);

  BlockState updated = state.with(PropertyKind::VaultState,
                                  static_cast<std::uint8_t>(
                                      VaultState::Unlocking));
  world.setBlock(pos, updated, 3);
  vault->cachedState = updated;
  // 对齐 `VaultState.UNLOCKING.onEnter`：仅播放 `insert_item`；
  // `open_shutter` 仅在 +14 刻进入 `EJECTING` 回调时播放一次。
  vaultPlaySound(world, pos, "minecraft:block.vault.insert_item");
  storageSetChanged(world, pos, BlockEntityType::Vault);
  world.notifyBlockEntityUpdate(pos);
  return true;
}

std::shared_ptr<BlockEntity> createVault(Pos pos, const BlockState &state) {
  auto be = std::make_shared<VaultBlockEntity>(pos, state);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createCommandBlock(Pos pos, const BlockState &state) {
  auto be = std::make_shared<CommandBlockEntity>(pos, state);
  be->cachedState = state;
  // 对应 CommandBlock.newBlockEntity 后的 setAutomatic(this.automatic)：
  // 只有循环命令方块（REPEATING_COMMAND_BLOCK）的 automatic 为 true。
  // 原版 setAutomatic 在排刻前会 markConditionMet()；这里在创建时直接给出等价
  // 的首刻前置状态，保证放置后第一次 tick 就执行。
  be->automatic = state.is(Blocks::REPEATING_COMMAND_BLOCK);
  be->conditionMet = be->automatic;
  return be;
}

// ===========================================================================
// CreakingHeart 运行时（`CreakingHeartBlockEntity.java`）
// ===========================================================================
namespace {

Creaking *resolveBoundCreaking(
    World &world, const std::array<std::int32_t, 4> &uuid) {
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved() || entity->uuid != uuid)
      continue;
    if (auto *creaking = dynamic_cast<Creaking *>(entity.get()))
      return creaking;
  }
  return nullptr;
}

// 对应 `SpawnUtil.moveToPossibleSpawnPosition` + `ON_TOP_OF_COLLIDER_NO_LEAVES`
// (SpawnUtil.java:56-75, 98-100).
bool moveToPossibleSpawnPosition(World &world, int spawnRangeY, Pos &searchPos) {
  Pos abovePos = searchPos;
  BlockState aboveState = world.getBlock(abovePos);
  for (int y = spawnRangeY; y >= -spawnRangeY; --y) {
    searchPos.y -= 1;
    abovePos = searchPos.relative(Direction::Up);
    const BlockState currentState = world.getBlock(searchPos);
    const bool aboveFree =
        collisionShape(world, abovePos, aboveState).empty();
    const bool floorFull =
        faceSturdy(world, searchPos, currentState, Direction::Up,
                   SupportType::Full);
    const bool notLeaves =
        !currentState.block().isLeaves() &&
        !world.hasBlockTag(currentState, "minecraft:leaves").value_or(false);
    if (aboveFree && floorFull && notLeaves) {
      searchPos.y += 1;
      return true;
    }
    aboveState = currentState;
  }
  return false;
}

// 对应 `CreakingHeartBlockEntity.spawnProtector`（SpawnUtil.trySpawnMob 的
// SPAWNER / 5 次 / XZ=16 / Y=8 / ON_TOP_OF_COLLIDER_NO_LEAVES / checkCollisions=true）。
Creaking *spawnProtector(World &world, Pos pos) {
  const EntityType *creakingType = entityType("minecraft:creaking");
  for (int attempt = 0; attempt < CreakingHeartBlockEntity::kAttemptsPerSpawn;
       ++attempt) {
    const int dx = world.random.nextInt(
                       CreakingHeartBlockEntity::kSpawnRangeXZ * 2 + 1) -
                   CreakingHeartBlockEntity::kSpawnRangeXZ;
    const int dz = world.random.nextInt(
                       CreakingHeartBlockEntity::kSpawnRangeXZ * 2 + 1) -
                   CreakingHeartBlockEntity::kSpawnRangeXZ;
    Pos searchPos{pos.x + dx,
                  pos.y + CreakingHeartBlockEntity::kSpawnRangeY, pos.z + dz};
    if (!isWithinWorldBorder(searchPos) ||
        !moveToPossibleSpawnPosition(world, CreakingHeartBlockEntity::kSpawnRangeY,
                                     searchPos)) {
      continue;
    }
    const Vec3 spawnPos{searchPos.x + 0.5, static_cast<double>(searchPos.y),
                        searchPos.z + 0.5};
    if (creakingType != nullptr) {
      if (!world.noCollision(worldgen::spawnAabb(*creakingType, spawnPos.x,
                                                 spawnPos.y, spawnPos.z))) {
        continue;
      }
    } else {
      bool blocked = false;
      for (int dy = 0; dy < 3 && !blocked; ++dy) {
        const Pos cell{searchPos.x, searchPos.y + dy, searchPos.z};
        if (!collisionShape(world, cell, world.getBlock(cell)).empty())
          blocked = true;
      }
      if (blocked)
        continue;
    }

    auto entity = createEntityById(world, "minecraft:creaking", spawnPos);
    auto *creaking = dynamic_cast<Creaking *>(entity.get());
    if (!creaking)
      continue;
    entity->setPos(spawnPos);
    entity->oldPosition = spawnPos;
    entity->yaw = world.random.nextFloat() * 360.0f;
    entity->pitch = 0.0f;
    entity->setYHeadRot(entity->yaw);
    if (!creaking->checkSpawnRules(world, EntitySpawnReason::Spawner) ||
        !creaking->checkSpawnObstruction(world)) {
      creaking->discard();
      continue;
    }
    world.addEntity(entity);
    world.gameEvent(GameEventId::EntityPlace, spawnPos,
                    GameEventContext::of(creaking));
    world.broadcastEntityEvent(*creaking, std::uint8_t{60});
    creaking->setTransient(pos);
    return creaking;
  }
  return nullptr;
}

// 对应 `Util.shuffledCopy(Direction.values(), random)`。
std::array<Direction, 6> shuffledDirections(World &world) {
  std::array<Direction, 6> dirs{Direction::Down,  Direction::Up,
                                Direction::North, Direction::South,
                                Direction::West,  Direction::East};
  for (int i = static_cast<int>(dirs.size()) - 1; i > 0; --i) {
    const int j = world.random.nextInt(i + 1);
    std::swap(dirs[static_cast<std::size_t>(i)],
              dirs[static_cast<std::size_t>(j)]);
  }
  return dirs;
}

std::string_view multifaceFaceName(Direction dir) noexcept {
  switch (dir) {
  case Direction::Down:
    return "down";
  case Direction::Up:
    return "up";
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  }
  return "up";
}

bool multifaceHasFace(const BlockState &state, Direction dir) {
  return state.getView(multifaceFaceName(dir), "false") == "true";
}

// 对应 `CreakingHeartBlockEntity.spreadResin`：从心 2 层 BFS，在相邻的空气/
// 水源面放置 `resin_clump`。成功返回放置位置。
std::optional<Pos> spreadResin(World &world, Pos origin) {
  std::vector<std::pair<Pos, int>> queue;
  std::vector<Pos> visited;
  queue.emplace_back(origin, 0);
  visited.push_back(origin);
  std::size_t head = 0;
  while (head < queue.size() &&
         queue.size() < static_cast<std::size_t>(
                             CreakingHeartBlockEntity::kMaxCount)) {
    const auto [node, depth] = queue[head++];
    // breadthFirstTraversal 的 visitor：把相邻的苍白橡木原木加入队列。
    if (depth < CreakingHeartBlockEntity::kMaxDepth) {
      for (Direction dir : shuffledDirections(world)) {
        const Pos neighbour = node.relative(dir);
        if (world.hasBlockTag(world.getBlock(neighbour),
                              "minecraft:pale_oak_logs")
                .value_or(false) &&
            std::find(visited.begin(), visited.end(), neighbour) ==
                visited.end()) {
          visited.push_back(neighbour);
          queue.emplace_back(neighbour, depth + 1);
        }
      }
    }
    // 只有原木节点才会尝试在相邻面放置树脂。
    if (!world.hasBlockTag(world.getBlock(node), "minecraft:pale_oak_logs")
             .value_or(false)) {
      continue;
    }
    for (Direction dir : shuffledDirections(world)) {
      const Pos neighbour = node.relative(dir);
      const Direction oppositeDir = opposite(dir);
      BlockState neighbourState = world.getBlock(neighbour);
      if (neighbourState.isAir()) {
        neighbourState = Blocks::RESIN_CLUMP.defaultState();
      } else if (neighbourState.is(Blocks::WATER) &&
                 spawnFluidStateAt(world, neighbour).isSource()) {
        neighbourState =
            Blocks::RESIN_CLUMP.defaultState().with("waterlogged", "true");
      }
      if (neighbourState.is(Blocks::RESIN_CLUMP) &&
          !multifaceHasFace(neighbourState, oppositeDir)) {
        world.setBlock(
            neighbour,
            neighbourState.with(multifaceFaceName(oppositeDir), "true"), 3);
        return neighbour;
      }
    }
  }
  return std::nullopt;
}

void emitCreakingTrailParticles(World &world, Pos pos, Creaking &creaking,
                                int count, bool towardsCreaking) {
  const std::int32_t rgb = towardsCreaking ? 16545810 : 6250335;
  const Aabb box = creaking.boundingBox();
  const double sx = box.maxX - box.minX;
  const double sy = box.maxY - box.minY;
  const double sz = box.maxZ - box.minZ;
  for (int i = 0; i < count; ++i) {
    Vec3 source{box.minX + world.random.nextDouble() * sx,
                box.minY + world.random.nextDouble() * sy,
                box.minZ + world.random.nextDouble() * sz};
    Vec3 destination{static_cast<double>(pos.x) + world.random.nextDouble(),
                     static_cast<double>(pos.y) + world.random.nextDouble(),
                     static_cast<double>(pos.z) + world.random.nextDouble()};
    if (towardsCreaking)
      std::swap(source, destination);
    const std::int32_t duration = world.random.nextInt(40) + 10;
    world.sendParticles("minecraft:trail", source, 1, Vec3{0.0, 0.0, 0.0}, 0.0f,
                        TrailParticlePayload{destination, rgb, duration},
                        /*overrideLimiter=*/true, /*alwaysShow=*/true);
  }
}

} // namespace


// --- CreakingHeart 运行时 --------------------------------------------------
void creakingHeartTickServer(World &world, Pos pos, const BlockState &state,
                             BlockEntity &be) {
  auto *heart = blockEntityCast<CreakingHeartBlockEntity>(&be);
  if (!heart)
    return;

  ++heart->ticksExisted;
  const int computedOutputSignal = heart->computeAnalogOutputSignal(world);
  if (heart->outputSignal != computedOutputSignal) {
    heart->outputSignal = computedOutputSignal;
    world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
  }

  if (heart->hurtCooldown > 0)
    --heart->hurtCooldown;

  if (heart->emitter > 0) {
    if (heart->emitter > 50) {
      if (auto *creaking = heart->liveProtector(world)) {
        emitCreakingTrailParticles(world, pos, *creaking, 1, true);
        emitCreakingTrailParticles(world, pos, *creaking, 1, false);
      }
    }
    if (heart->emitter % CreakingHeartBlockEntity::kHurtCallInterval == 0 &&
        heart->emitterTarget.has_value()) {
      if (auto *creaking = heart->liveProtector(world)) {
        const auto box = creaking->boundingBox();
        heart->emitterTarget = Vec3{(box.minX + box.maxX) * 0.5,
                                    (box.minY + box.maxY) * 0.5,
                                    (box.minZ + box.maxZ) * 0.5};
      }
      const Vec3 heartPosition{pos.x + 0.5, static_cast<double>(pos.y) + 0.5,
                               pos.z + 0.5};
      const float progress =
          0.2f + 0.8f * static_cast<float>(
                             CreakingHeartBlockEntity::kHurtCallTotalTicks -
                             heart->emitter) /
                     100.0f;
      const Vec3 soundLocation =
          (heartPosition - *heart->emitterTarget) * progress +
          *heart->emitterTarget;
      const Pos soundPos{static_cast<int>(std::floor(soundLocation.x)),
                         static_cast<int>(std::floor(soundLocation.y)),
                         static_cast<int>(std::floor(soundLocation.z))};
      const float volume =
          static_cast<float>(heart->emitter) / 2.0f / 100.0f + 0.5f;
      world.playSound("minecraft:block.creaking_heart.hurt",
                      SoundSource::Blocks, soundPos, volume, 1.0f);
    }
    --heart->emitter;
  }

  if (heart->ticker-- >= 0)
    return;

  heart->ticker = CreakingHeartBlockEntity::kUpdateTicks +
                  world.random.nextInt(
                      CreakingHeartBlockEntity::kUpdateTicksVariance);

  // 对应 `CreakingHeartBlockEntity.updateCreakingState`：
  // 只有既缺少合格原木、又没有守护者引用时才转入 uprooted；已绑定的守护者按常规规则自行存活/消散。
  BlockState updatedState = state;
  if (!heart->hasRequiredLogs(world, pos, state) && !heart->creakingUuid) {
    updatedState = state.with("creaking_heart_state", "uprooted");
  } else {
    updatedState = state.with("creaking_heart_state",
                              heart->isCreakingActive(world) ? "awake"
                                                             : "dormant");
  }
  if (updatedState != state) {
    world.setBlock(pos, updatedState, 3);
    if (updatedState.getView("creaking_heart_state") == "uprooted")
      return;
  }

  if (!heart->creakingUuid) {
    if (updatedState.getView("creaking_heart_state") != "awake")
      return;
    // `serverLevel.isSpawningMonsters()` + `level.getNearestPlayer(pos.getX(), pos.getY(), pos.getZ(), 32.0, false)`：
    // 不排除创造模式玩家（仅排除旁观者），且以整数方块坐标为原点、严格 `< 32.0 * 32.0`。
    if (!world.rules.spawnMobs || !world.rules.spawnMonsters ||
        world.difficulty == Difficulty::Peaceful) {
      return;
    }
    bool playerNearby = false;
    const Vec3 heartOrigin{static_cast<double>(pos.x),
                           static_cast<double>(pos.y),
                           static_cast<double>(pos.z)};
    const double maxDistSqr =
        static_cast<double>(CreakingHeartBlockEntity::kPlayerDetectionRange) *
        static_cast<double>(CreakingHeartBlockEntity::kPlayerDetectionRange);
    for (const auto &entity : world.entities) {
      if (!entity || entity->isRemoved() || entity->isSpectator())
        continue;
      const auto *player = dynamic_cast<ServerPlayer *>(entity.get());
      if (!player)
        continue;
      if (player->distanceToSqr(heartOrigin) < maxDistSqr) {
        playerNearby = true;
        break;
      }
    }
    if (!playerNearby)
      return;
    if (auto *creaking = spawnProtector(world, pos)) {
      heart->creakingUuid = creaking->uuid;
      heart->ticksExisted = 0;
      world.playSound("minecraft:block.creaking_heart.spawn",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
      storageSetChanged(world, pos, BlockEntityType::CreakingHeart);
    }
    return;
  }

  auto *creaking = heart->liveProtector(world);
  if (!creaking)
    return;
  const double distance = std::sqrt(creaking->distanceToSqr(
      Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5}));
  if ((!heart->isCreakingActive(world) && !creaking->persistenceRequired) ||
      distance > static_cast<double>(
                     CreakingHeartBlockEntity::kDistanceCreakingTooFar) ||
      creaking->playerIsStuckInYou()) {
    creaking->tearDown(world);
    heart->creakingUuid.reset();
    storageSetChanged(world, pos, BlockEntityType::CreakingHeart);
  }
}

void creakingHeartRemoveProtector(World &world, CreakingHeartBlockEntity &heart,
                                  const DamageSource *damageSource) {
  if (!heart.creakingUuid)
    return;
  if (auto *creaking = resolveBoundCreaking(world, *heart.creakingUuid)) {
    if (damageSource == nullptr) {
      // Matches CreakingHeartBlockEntity.removeProtector(null) -> creaking.tearDown().
      creaking->tearDown(world);
    } else {
      // Matches CreakingHeartBlockEntity.removeProtector(damageSource)
      // (CreakingHeartBlockEntity.java:318-321) + Creaking.creakingDeathEffects
      // (Creaking.java:322-326): blame source, die(source), twitch sound,
      // setTearingDown(), setHealth(0.0f) -> 45-tick teardown in tickDeath().
      Entity *responsible = damageSource->causingEntity
                                ? damageSource->causingEntity
                                : damageSource->directEntity;
      if (responsible) {
        if (auto shared = responsible->weak_from_this().lock()) {
          if (dynamic_cast<ServerPlayer *>(responsible) != nullptr) {
            creaking->setLastHurtByPlayer(shared, 100);
          } else if (auto living =
                         std::dynamic_pointer_cast<LivingEntity>(shared)) {
            creaking->setLastHurtByMob(living);
          }
        }
      }
      creaking->die(world, *damageSource);
      world.playEntitySound("minecraft:entity.creaking.twitch",
                            SoundSource::Hostile, *creaking, 1.0f, 1.0f);
      creaking->setTearingDown();
      creaking->setHealth(0.0f);
    }
  }
  heart.creakingUuid.reset();
}

void creakingHeartPreRemove(World &world, Pos, const BlockState &,
                            BlockEntity &be, bool) {
  auto *heart = blockEntityCast<CreakingHeartBlockEntity>(&be);
  if (!heart)
    return;
  creakingHeartRemoveProtector(world, *heart, nullptr);
}

int creakingHeartAnalogOutput(World &, Pos, const BlockState &state,
                              const BlockEntity &be) {
  const auto *heart = blockEntityCast<CreakingHeartBlockEntity>(&be);
  if (!heart)
    return 0;
  // `CreakingHeartBlock.getAnalogOutputSignal`：uprooted 恒为 0。
  if (state.getView("creaking_heart_state") == "uprooted")
    return 0;
  return heart->outputSignal;
}

void creakingHeartHurt(World &world, Pos pos, CreakingHeartBlockEntity &heart) {
  if (!heart.creakingUuid)
    return;
  BlockState heartState = world.getBlock(pos);
  if (!heartState.is(Blocks::CREAKING_HEART))
    heartState = heart.cachedState;
  auto *creaking = resolveBoundCreaking(world, *heart.creakingUuid);
  if (!creaking)
    return;
  // `if (this.emitter <= 0)`：脉冲期间不能再次喷树脂（不再限制 natural 属性）。
  if (heart.emitter > 0 || heart.hurtCooldown > 0)
    return;
  emitCreakingTrailParticles(world, pos, *creaking, 20, false);
  if (heartState.getView("creaking_heart_state") == "awake") {
    // `nextIntBetweenInclusive(2, 3)`
    const int numberOfClumps = 2 + world.random.nextInt(2);
    for (int i = 0; i < numberOfClumps; ++i) {
      if (auto placed = spreadResin(world, pos)) {
        world.playSound("minecraft:block.resin.place", SoundSource::Blocks,
                        *placed, 1.0f, 1.0f);
        world.gameEvent(GameEventId::BlockPlace, *placed,
                        GameEventContext::of(heartState));
      }
    }
  }
  const auto box = creaking->boundingBox();
  heart.emitter = CreakingHeartBlockEntity::kHurtCallTotalTicks;
  heart.hurtCooldown = CreakingHeartBlockEntity::kHurtCallTotalTicks;
  heart.emitterTarget = Vec3{(box.minX + box.maxX) * 0.5,
                             (box.minY + box.maxY) * 0.5,
                             (box.minZ + box.maxZ) * 0.5};
}

bool isCreakingHeartWorldActive(const World &world) {
  // 26.1 `Timelines.OVERWORLD_DAY` 的 `CREAKING_ACTIVE` 轨道（12600..23400）；
  // `WeatherAttributes.THUNDER` 不修改 `CREAKING_ACTIVE`。
  if (!world.dimension().hasSkyLight || world.dimension().hasCeiling ||
      world.dimension().hasFixedTime)
    return false;
  std::int64_t dayTicks = world.dayTime() % 24000;
  if (dayTicks < 0)
    dayTicks += 24000;
  return dayTicks >= 12600 && dayTicks < 23401;
}

BlockState creakingHeartUpdateState(const BlockState &state, const World &world,
                                    Pos pos) {
  const bool hasLogs =
      CreakingHeartBlockEntity{}.hasRequiredLogs(world, pos, state);
  const bool disabled =
      state.getView("creaking_heart_state", "uprooted") == "uprooted";
  if (!hasLogs || !disabled)
    return state;
  return state.with("creaking_heart_state",
                    isCreakingHeartWorldActive(world) ? "awake" : "dormant");
}

std::optional<BlockState>
creakingHeartGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  std::string_view axis = "y";
  if (ctx.clickedFace == Direction::East || ctx.clickedFace == Direction::West)
    axis = "x";
  else if (ctx.clickedFace == Direction::North ||
           ctx.clickedFace == Direction::South)
    axis = "z";
  return creakingHeartUpdateState(block.defaultState().with("axis", axis),
                                  world, ctx.targetPos);
}

BlockState creakingHeartUpdateShape(World &world, Pos pos,
                                    const BlockState &state, Direction, Pos,
                                    const BlockState &) {
  world.scheduleTick(pos, BlockRef(state.block()), 1);
  return state;
}

void creakingHeartTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  const BlockState newState = creakingHeartUpdateState(state, world, pos);
  if (!(newState == state))
    world.setBlock(pos, newState, 3);
}

void creakingHeartAffectNeighborsAfterRemoval(World &world, Pos pos,
                                              const BlockState &state, bool) {
  world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
}

void creakingHeartPlayerWillDestroy(World &world, Pos pos,
                                    const BlockState &state, bool creative) {
  if (auto be = world.getBlockEntity<CreakingHeartBlockEntity>(pos)) {
    // Matches CreakingHeartBlock.playerWillDestroy (CreakingHeartBlock.java:178-185):
    // attribute protector removal to playerAttack damage so Creaking enters its
    // 45-tick teardown/death state instead of immediate discard.
    ServerPlayer *breaker = nullptr;
    const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
    double bestDistSq = std::numeric_limits<double>::max();
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved() || sp->isSpectator())
        continue;
      const double d2 = sp->distanceToSqr(center);
      if (d2 < bestDistSq) {
        bestDistSq = d2;
        breaker = sp;
      }
    }
    const DamageSource source =
        DamageSource::fromKind(DamageKind::PlayerAttack, breaker, breaker);
    creakingHeartRemoveProtector(world, *be, &source);
    if (!creative && state.getView("natural", "false") == "true") {
      popBlockExperience(world, pos, 20 + world.random.nextInt(5));
    }
  }
}

void creakingHeartOnExplosionHit(World &world, Pos pos, const BlockState &state,
                                 const ExplosionHitContext &ctx) {
  if (ctx.interaction == ExplosionBlockInteraction::Destroy) {
    if (auto be = world.getBlockEntity<CreakingHeartBlockEntity>(pos)) {
      // Matches CreakingHeartBlock.onExplosionHit (CreakingHeartBlock.java:162-175):
      // attribute protector removal to the explosion's DamageSource.
      LivingEntity *indirect = explosionBlockIndirectSource(world, ctx);
      Entity *causing =
          indirect ? static_cast<Entity *>(indirect) : ctx.sourceEntity;
      const DamageSource source = DamageSource::fromKind(
          DamageKind::Explosion, ctx.sourceEntity, causing);
      creakingHeartRemoveProtector(world, *be, &source);
      if (const auto *player = dynamic_cast<const ServerPlayer *>(indirect)) {
        if (!player->creative && !player->isSpectator() &&
            state.getView("natural", "false") == "true") {
          popBlockExperience(world, pos, 20 + world.random.nextInt(5));
        }
      }
    }
    defaultExplosionDestroy(world, pos, state, ctx);
  }
}

// ===========================================================================
// BeaconBlockEntity.tick（服务端）
// ===========================================================================
namespace {

// BeaconBeamBlock 的 getColor().getTextureDiffuseColor()：信标本体为白色，
// 染色玻璃 / 染色玻璃板为对应 DyeColor 的 diffuse 颜色。
std::optional<int> beaconBeamTint(const BlockState &state) {
  if (state.is(Blocks::BEACON))
    return 0xFFFFFF;
  std::string_view name = state.nameView();
  constexpr std::string_view kPrefix = "minecraft:";
  if (name.starts_with(kPrefix))
    name.remove_prefix(kPrefix.size());
  constexpr std::string_view kPane = "_pane";
  if (name.ends_with(kPane))
    name.remove_suffix(kPane.size());
  struct Tint {
    std::string_view name;
    int color;
  };
  static constexpr Tint kTints[] = {
      {"white_stained_glass", 16383998},     {"orange_stained_glass", 16351261},
      {"magenta_stained_glass", 13061821},   {"light_blue_stained_glass", 3847130},
      {"yellow_stained_glass", 16701501},    {"lime_stained_glass", 8439583},
      {"pink_stained_glass", 15961002},      {"gray_stained_glass", 4673362},
      {"light_gray_stained_glass", 10329495},
      {"cyan_stained_glass", 1481884},       {"purple_stained_glass", 8991416},
      {"blue_stained_glass", 3949738},       {"brown_stained_glass", 8606770},
      {"green_stained_glass", 6192150},      {"red_stained_glass", 11546150},
      {"black_stained_glass", 1908001}};
  for (const Tint &tint : kTints)
    if (name == tint.name)
      return tint.color;
  return std::nullopt;
}

// ARGB.average：逐通道取平均（输入均已不透明）。
int beaconAverageColor(int a, int b) noexcept {
  const int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
  const int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
  return ((ar + br) / 2) << 16 | ((ag + bg) / 2) << 8 | ((ab + bb) / 2);
}

// updateBase：逐层检查 y-step 平面上 (2*step+1)^2 个方块是否都在
// #minecraft:beacon_base_blocks 中。
int beaconUpdateBase(const World &world, int x, int y, int z) {
  int levels = 0;
  for (int step = 1; step <= BeaconBlockEntity::kMaxLevels; ++step) {
    const int ly = y - step;
    if (ly < world.minY())
      break;
    bool ok = true;
    for (int lx = x - step; lx <= x + step && ok; ++lx) {
      for (int lz = z - step; lz <= z + step; ++lz) {
        if (!world
                 .hasBlockTag(world.getBlock({lx, ly, lz}),
                              "minecraft:beacon_base_blocks")
                 .value_or(false)) {
          ok = false;
          break;
        }
      }
    }
    if (!ok)
      break;
    levels = step;
  }
  return levels;
}

// applyEffects（BeaconBlockEntity.java:240-268）
void beaconApplyEffects(World &world, Pos pos, int levels,
                        std::optional<MobEffectId> primaryPower,
                        std::optional<MobEffectId> secondaryPower) {
  if (!primaryPower)
    return;
  const double range = levels * 10.0 + 10.0;
  const int durationTicks = (9 + levels * 2) * 20;
  const int baseAmp =
      (levels >= 4 && primaryPower == secondaryPower) ? 1 : 0;
  const double worldHeight =
      static_cast<double>(world.maxY() - world.minY());
  // `new AABB(worldPosition).inflate(range).expandTowards(0.0, level.getHeight(), 0.0)`
  const Aabb bb = Aabb{static_cast<double>(pos.x), static_cast<double>(pos.y),
                       static_cast<double>(pos.z),
                       static_cast<double>(pos.x + 1),
                       static_cast<double>(pos.y + 1),
                       static_cast<double>(pos.z + 1)}
                      .inflate(range)
                      .expandTowards(Vec3{0.0, worldHeight, 0.0});
  std::vector<ServerPlayer *> players;
  for (Entity *entity : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(entity);
    if (!player || player->isRemoved() || player->isSpectator() ||
        !player->boundingBox().intersects(bb))
      continue;
    players.push_back(player);
  }
  for (ServerPlayer *player : players) {
    player->addEffect(MobEffectInstance(*primaryPower, durationTicks, baseAmp,
                                        true, true));
  }
  if (levels >= 4 && primaryPower != secondaryPower && secondaryPower) {
    for (ServerPlayer *player : players) {
      player->addEffect(
          MobEffectInstance(*secondaryPower, durationTicks, 0, true, true));
    }
  }
}

void beaconPlaySound(World &world, Pos pos, std::string_view sound) {
  world.playSound(sound, SoundSource::Blocks, pos, 1.0f, 1.0f);
}

} // namespace

void beaconTickServer(World &world, Pos pos, const BlockState &,
                      BlockEntity &be) {
  auto &beacon = static_cast<BeaconBlockEntity &>(be);
  const int x = pos.x, y = pos.y, z = pos.z;
  if (!beacon.checkInitialized) {
    beacon.lastCheckY = world.minY() - 1;
    beacon.checkInitialized = true;
  }

  Pos checkPos;
  if (beacon.lastCheckY < y) {
    checkPos = pos;
    beacon.checkingBeamSections.clear();
    beacon.lastCheckY = pos.y - 1;
  } else {
    checkPos = {x, beacon.lastCheckY + 1, z};
  }

  int lastSection = beacon.checkingBeamSections.empty()
                        ? -1
                        : static_cast<int>(beacon.checkingBeamSections.size()) -
                              1;
  const int lastSetBlock =
      world.getHeight(HeightmapType::WorldSurface, x, z);

  for (int i = 0; i < BeaconBlockEntity::kBlocksCheckPerTick &&
                  checkPos.y <= lastSetBlock;
       ++i) {
    const BlockState state = world.getBlock(checkPos);
    if (const auto tint = beaconBeamTint(state)) {
      if (beacon.checkingBeamSections.size() <= 1) {
        beacon.checkingBeamSections.push_back(BeaconBeamSection{*tint, 1});
        lastSection = static_cast<int>(beacon.checkingBeamSections.size()) - 1;
      } else if (lastSection >= 0) {
        auto &section =
            beacon.checkingBeamSections[static_cast<std::size_t>(lastSection)];
        if (*tint == section.color) {
          ++section.height;
        } else {
          beacon.checkingBeamSections.push_back(BeaconBeamSection{
              beaconAverageColor(section.color, *tint), 1});
          lastSection =
              static_cast<int>(beacon.checkingBeamSections.size()) - 1;
        }
      }
    } else {
      const bool blocksLight =
          blockLightProperties(state).dampening >= 15 &&
          !state.is(Blocks::BEDROCK);
      if (lastSection < 0 || blocksLight) {
        beacon.checkingBeamSections.clear();
        beacon.lastCheckY = lastSetBlock;
        break;
      }
      ++beacon.checkingBeamSections[static_cast<std::size_t>(lastSection)]
          .height;
    }
    checkPos.y += 1;
    ++beacon.lastCheckY;
  }

  const int previousLevels = beacon.levels;
  if (world.gameTime() % BeaconBlockEntity::kAmbientIntervalTicks == 0) {
    if (!beacon.beamSections.empty())
      beacon.levels = beaconUpdateBase(world, x, y, z);
    if (beacon.levels > 0 && !beacon.beamSections.empty()) {
      beaconApplyEffects(world, pos, beacon.levels, beacon.primaryPower,
                         beacon.secondaryPower);
      beaconPlaySound(world, pos, "minecraft:block.beacon.ambient");
    }
  }

  if (beacon.lastCheckY >= lastSetBlock) {
    beacon.lastCheckY = world.minY() - 1;
    const bool wasActive = previousLevels > 0;
    beacon.beamSections = beacon.checkingBeamSections;
    const bool isActive = beacon.levels > 0;
    if (!wasActive && isActive) {
      beaconPlaySound(world, pos, "minecraft:block.beacon.activate");
      // Matches BeaconBlockEntity.java:196-198:
      // new AABB(x, y, z, x, y - 4, z).inflate(10.0, 5.0, 10.0)
      // -> CriteriaTriggers.CONSTRUCT_BEACON.trigger(player, entity.levels).
      const Aabb triggerBox =
          Aabb{static_cast<double>(x), static_cast<double>(y - 4),
               static_cast<double>(z), static_cast<double>(x),
               static_cast<double>(y), static_cast<double>(z)}
              .inflate(10.0, 5.0, 10.0);
      for (Entity *entity : world.entitiesIn(triggerBox)) {
        auto *player = dynamic_cast<ServerPlayer *>(entity);
        if (!player || player->isRemoved())
          continue;
        if (beacon.levels >= 1) {
          auto &prog = player->advancements["minecraft:nether/create_beacon"];
          prog.obtainedCriteria.insert("beacon");
          prog.done = true;
        }
        if (beacon.levels == 4) {
          auto &prog =
              player->advancements["minecraft:nether/create_full_beacon"];
          prog.obtainedCriteria.insert("beacon");
          prog.done = true;
        }
        if (player->onConstructBeacon)
          player->onConstructBeacon(beacon.levels);
      }
    } else if (wasActive && !isActive) {
      beaconPlaySound(world, pos, "minecraft:block.beacon.deactivate");
    }
  }
}

void beaconPreRemove(World &world, Pos pos, const BlockState &, BlockEntity &be,
                     bool) {
  const auto &beacon = static_cast<const BeaconBlockEntity &>(be);
  if (beacon.levels > 0 && !beacon.beamSections.empty())
    beaconPlaySound(world, pos, "minecraft:block.beacon.deactivate");
}

namespace {

bool conduitIsWaterAt(const World &world, Pos pos) {
  return fluidHasTag(fluidStateOf(world.getBlock(pos)).getType(),
                     FluidTag::Water);
}

// 对应 `Entity.isInWaterOrRain()`：`isInWater() || isInRain()`，其中
// `isInRain()` 检查脚部方块与包围盒顶部的降雨。
bool conduitIsInWaterOrRain(World &world, Entity &entity) {
  if (entity.isInWater(world))
    return true;
  const Pos base = entity.blockPosition();
  if (world.isRainingAt(base))
    return true;
  const Aabb box = entity.boundingBox();
  const int top = static_cast<int>(std::floor(box.maxY));
  return world.isRainingAt(Pos{base.x, top, base.z});
}

// 对应 `ConduitBlockEntity.updateShape`：3x3x3 必须全是水；5x5x5 的
// 3 个正交 5x5 环上统计 VALID_BLOCKS；>= 16 激活。
bool conduitUpdateShape(World &world, Pos worldPosition,
                        std::vector<Pos> &effectBlocks) {
  effectBlocks.clear();

  for (int ox = -1; ox <= 1; ++ox)
    for (int oy = -1; oy <= 1; ++oy)
      for (int oz = -1; oz <= 1; ++oz)
        if (!conduitIsWaterAt(world, Pos{worldPosition.x + ox,
                                         worldPosition.y + oy,
                                         worldPosition.z + oz}))
          return false;

  for (int ox = -2; ox <= 2; ++ox) {
    for (int oy = -2; oy <= 2; ++oy) {
      for (int oz = -2; oz <= 2; ++oz) {
        const int ax = std::abs(ox);
        const int ay = std::abs(oy);
        const int az = std::abs(oz);
        const bool inRing =
            (ax > 1 || ay > 1 || az > 1) &&
            ((ox == 0 && (ay == 2 || az == 2)) ||
             (oy == 0 && (ax == 2 || az == 2)) ||
             (oz == 0 && (ax == 2 || ay == 2)));
        if (!inRing)
          continue;
        const Pos testPos{worldPosition.x + ox, worldPosition.y + oy,
                          worldPosition.z + oz};
        const BlockState testBlock = world.getBlock(testPos);
        if (testBlock.is(Blocks::PRISMARINE) ||
            testBlock.is(Blocks::PRISMARINE_BRICKS) ||
            testBlock.is(Blocks::SEA_LANTERN) ||
            testBlock.is(Blocks::DARK_PRISMARINE))
          effectBlocks.push_back(testPos);
      }
    }
  }

  return effectBlocks.size() >=
         static_cast<std::size_t>(ConduitBlockEntity::kMinActiveSize);
}

// 对应 `ConduitBlockEntity.applyEffects`：range = size / 7 * 16。
void conduitApplyEffects(World &world, Pos worldPosition,
                         const std::vector<Pos> &effectBlocks) {
  const int effectRange =
      static_cast<int>(effectBlocks.size()) /
          ConduitBlockEntity::kEffectRangeStep *
      ConduitBlockEntity::kEffectRangeUnit;
  const double worldHeight =
      static_cast<double>(world.maxY() - world.minY());
  const Aabb bb{static_cast<double>(worldPosition.x),
                static_cast<double>(worldPosition.y),
                static_cast<double>(worldPosition.z),
                static_cast<double>(worldPosition.x + 1),
                static_cast<double>(worldPosition.y + 1),
                static_cast<double>(worldPosition.z + 1)};
  const Aabb query = bb.inflate(static_cast<double>(effectRange))
                         .expandTowards(Vec3{0.0, worldHeight, 0.0});
  const double rangeSqr =
      static_cast<double>(effectRange) * static_cast<double>(effectRange);
  for (Entity *entity : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(entity);
    if (!player || player->isRemoved() || !player->boundingBox().intersects(query))
      continue;
    const Pos playerPos = player->blockPosition();
    const double dx = static_cast<double>(playerPos.x - worldPosition.x);
    const double dy = static_cast<double>(playerPos.y - worldPosition.y);
    const double dz = static_cast<double>(playerPos.z - worldPosition.z);
    if (dx * dx + dy * dy + dz * dz >= rangeSqr)
      continue;
    if (!conduitIsInWaterOrRain(world, *player))
      continue;
    player->addEffect(MobEffectInstance(MobEffectId::ConduitPower,
                                        ConduitBlockEntity::kEffectDuration, 0,
                                        /*ambient=*/true, /*visible=*/true));
  }
}

LivingEntity *conduitFindByUuid(World &world,
                               const std::array<std::int32_t, 4> &uuid) {
  for (const auto &entity : world.entities) {
    if (entity && entity->uuid == uuid)
      return dynamic_cast<LivingEntity *>(entity.get());
  }
  return nullptr;
}

// Matches Java `input instanceof Enemy` (ConduitBlockEntity.java:215):
// `Monster` subclasses plus `Slime`/`MagmaCube`, `Ghast`, `Phantom`, `Shulker`,
// `Hoglin`, and `EnderDragon`. Excludes non-`Enemy` monsters such as `ZombieNautilus`.
bool isConduitEnemy(const LivingEntity &living) {
  if (dynamic_cast<const Monster *>(&living) != nullptr)
    return true;
  const std::string_view id = living.typeName();
  return id == "minecraft:slime" || id == "minecraft:magma_cube" ||
         id == "minecraft:ghast" || id == "minecraft:phantom" ||
         id == "minecraft:shulker" || id == "minecraft:hoglin" ||
         id == "minecraft:ender_dragon";
}

// 对应 `ConduitBlockEntity.selectNewTarget`：8 格 AABB 内的存活敌对生物（Enemy），
// 且处于水中/雨中；随机取一个。
std::optional<std::array<std::int32_t, 4>>
conduitSelectNewTarget(World &world, Pos pos) {
  const Aabb query = Aabb{static_cast<double>(pos.x), static_cast<double>(pos.y),
                          static_cast<double>(pos.z),
                          static_cast<double>(pos.x + 1),
                          static_cast<double>(pos.y + 1),
                          static_cast<double>(pos.z + 1)}
                         .inflate(static_cast<double>(
                             ConduitBlockEntity::kKillRange));
  std::vector<LivingEntity *> candidates;
  for (Entity *entity : world.entitiesIn(query)) {
    auto *living = dynamic_cast<LivingEntity *>(entity);
    if (!living || !living->isAlive())
      continue;
    if (!isConduitEnemy(*living))
      continue;
    if (!conduitIsInWaterOrRain(world, *living))
      continue;
    candidates.push_back(living);
  }
  if (candidates.empty())
    return std::nullopt;
  const int index = world.random.nextInt(static_cast<int>(candidates.size()));
  return candidates[static_cast<std::size_t>(index)]->uuid;
}

// 对应 `ConduitBlockEntity.updateDestroyTarget`。
std::optional<std::array<std::int32_t, 4>>
conduitUpdateDestroyTarget(World &world, Pos pos,
                           const std::optional<std::array<std::int32_t, 4>> &target,
                           bool isActive) {
  if (!isActive)
    return std::nullopt;
  if (!target)
    return conduitSelectNewTarget(world, pos);
  LivingEntity *targetEntity = conduitFindByUuid(world, *target);
  if (!targetEntity || !targetEntity->isAlive())
    return std::nullopt;
  const Pos targetPos = targetEntity->blockPosition();
  const double dx = static_cast<double>(targetPos.x - pos.x);
  const double dy = static_cast<double>(targetPos.y - pos.y);
  const double dz = static_cast<double>(targetPos.z - pos.z);
  const double range = static_cast<double>(ConduitBlockEntity::kKillRange);
  return dx * dx + dy * dy + dz * dz < range * range
             ? target
             : std::nullopt;
}

void conduitUpdateAndAttackTarget(World &world, Pos pos,
                                  ConduitBlockEntity &conduit,
                                  bool hunting) {
  const auto newTarget = conduitUpdateDestroyTarget(world, pos,
                                                    conduit.targetUuid, hunting);
  LivingEntity *targetEntity =
      newTarget ? conduitFindByUuid(world, *newTarget) : nullptr;
  if (targetEntity) {
    world.playSound("minecraft:block.conduit.attack.target",
                    SoundSource::Blocks, targetEntity->position, 1.0f, 1.0f);
    targetEntity->hurtServer(world, DamageSource::fromKind(DamageKind::Magic),
                             4.0f);
  }
  if (newTarget != conduit.targetUuid) {
    conduit.targetUuid = newTarget;
    world.notifyBlockEntityUpdate(pos);
  }
}

void conduitPlaySound(World &world, Pos pos, std::string_view sound) {
  world.playSound(sound, SoundSource::Blocks, pos, 1.0f, 1.0f);
}

} // namespace

void conduitTickServer(World &world, Pos pos, const BlockState &,
                       BlockEntity &be) {
  auto &conduit = static_cast<ConduitBlockEntity &>(be);
  ++conduit.tickCount;
  const std::int64_t gameTime = world.gameTime();
  if (gameTime % 40 == 0) {
    const bool active = conduitUpdateShape(world, pos, conduit.effectBlocks);
    if (active != conduit.isActive)
      conduitPlaySound(world, pos,
                       active ? "minecraft:block.conduit.activate"
                              : "minecraft:block.conduit.deactivate");
    conduit.isActive = active;
    conduit.isHunting =
        conduit.effectBlocks.size() >=
        static_cast<std::size_t>(ConduitBlockEntity::kMinKillSize);
    // 对应 `ConduitBlockEntity.serverTick`（ConduitBlockEntity.java:106-109）：
    // 仅在 `active` 时应用效果并更新/清空 `destroyTarget`；失活时不清空已存目标 UUID。
    if (active) {
      conduitApplyEffects(world, pos, conduit.effectBlocks);
      conduitUpdateAndAttackTarget(world, pos, conduit, conduit.isHunting);
    }
  }

  if (conduit.isActive) {
    if (gameTime % 80 == 0)
      conduitPlaySound(world, pos, "minecraft:block.conduit.ambient");
    if (gameTime > conduit.nextAmbientSoundActivation) {
      conduit.nextAmbientSoundActivation =
          gameTime + 60 + world.random.nextInt(40);
      conduitPlaySound(world, pos, "minecraft:block.conduit.ambient.short");
    }
  }
}

} // namespace storage_detail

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
    const auto &extra = ctx.heldItem->components->extraComponents;
    if (auto it = extra.find("minecraft:block_entity_data");
        it != extra.end() && it->second.isCompound() &&
        it->second.get("Book") != nullptr) {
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
  const auto &extra = stack.components->extraComponents;
  if (auto it = extra.find("minecraft:use_effects");
      it != extra.end() && it->second.isCompound()) {
    return nbt_util::getBool(it->second, "interact_vibrations").value_or(true);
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
    const auto it = stack.components->extraComponents.find("minecraft:entity_data");
    if (it != stack.components->extraComponents.end()) {
      const auto id = nbt_util::getString(it->second, "id");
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
      opposite(lookingDirections(ctx.playerYaw, ctx.playerPitch)[0]);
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

// ===========================================================================
// StructureBlockEntity（StructureBlockEntity.java + StructureBlock.java）
// ===========================================================================
namespace {

const char *structureModeNbtName(StructureMode mode) noexcept {
  switch (mode) {
  case StructureMode::Save:
    return "SAVE";
  case StructureMode::Load:
    return "LOAD";
  case StructureMode::Corner:
    return "CORNER";
  case StructureMode::Data:
    return "DATA";
  }
  return "DATA";
}

StructureMode structureModeFromNbt(std::string_view name) noexcept {
  if (name == "SAVE" || name == "save")
    return StructureMode::Save;
  if (name == "LOAD" || name == "load")
    return StructureMode::Load;
  if (name == "CORNER" || name == "corner")
    return StructureMode::Corner;
  return StructureMode::Data;
}

const char *structureMirrorNbtName(StructureMirror mirror) noexcept {
  switch (mirror) {
  case StructureMirror::LeftRight:
    return "LEFT_RIGHT";
  case StructureMirror::FrontBack:
    return "FRONT_BACK";
  case StructureMirror::None:
    break;
  }
  return "NONE";
}

StructureMirror structureMirrorFromNbt(std::string_view name) noexcept {
  if (name == "LEFT_RIGHT" || name == "left_right")
    return StructureMirror::LeftRight;
  if (name == "FRONT_BACK" || name == "front_back")
    return StructureMirror::FrontBack;
  return StructureMirror::None;
}

const char *structureRotationNbtName(StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return "CLOCKWISE_90";
  case StructureRotation::Clockwise180:
    return "CLOCKWISE_180";
  case StructureRotation::Counterclockwise90:
    return "COUNTERCLOCKWISE_90";
  case StructureRotation::None:
    break;
  }
  return "NONE";
}

StructureRotation structureRotationFromNbt(std::string_view name) noexcept {
  if (name == "CLOCKWISE_90" || name == "clockwise_90")
    return StructureRotation::Clockwise90;
  if (name == "CLOCKWISE_180" || name == "clockwise_180")
    return StructureRotation::Clockwise180;
  if (name == "COUNTERCLOCKWISE_90" || name == "counterclockwise_90")
    return StructureRotation::Counterclockwise90;
  return StructureRotation::None;
}

// 对应 StructureTemplate.transform(BlockPos, Mirror, Rotation, pivot=ZERO)。
Pos structureTransformPos(Pos p, StructureMirror mirror,
                          StructureRotation rotation) noexcept {
  int x = p.x;
  const int y = p.y;
  int z = p.z;
  bool wasMirrored = true;
  if (mirror == StructureMirror::LeftRight) {
    z = -z;
  } else if (mirror == StructureMirror::FrontBack) {
    x = -x;
  } else {
    wasMirrored = false;
  }
  switch (rotation) {
  case StructureRotation::Counterclockwise90:
    return Pos{z, y, -x};
  case StructureRotation::Clockwise90:
    return Pos{-z, y, x};
  case StructureRotation::Clockwise180:
    return Pos{-x, y, -z};
  case StructureRotation::None:
    return wasMirrored ? Pos{x, y, z} : p;
  }
  return p;
}

int clampStructureInt(std::int64_t value, int lo, int hi) noexcept {
  return static_cast<int>(std::clamp<std::int64_t>(value, lo, hi));
}

} // namespace

namespace storage_detail {

std::shared_ptr<BlockEntity> createStructureBlock(Pos pos,
                                                  const BlockState &state) {
  auto be = std::make_shared<StructureBlockEntity>(pos, state);
  be->cachedState = state;
  return be;
}

void structureBlockSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &s = static_cast<const StructureBlockEntity &>(be);
  nbt_util::putTag(out, "name", nbt_util::strTag(s.structureName));
  nbt_util::putTag(out, "author", nbt_util::strTag(s.author));
  nbt_util::putTag(out, "metadata", nbt_util::strTag(s.metadata));
  nbt_util::putTag(out, "posX", nbt_util::int32Tag(s.structurePos.x));
  nbt_util::putTag(out, "posY", nbt_util::int32Tag(s.structurePos.y));
  nbt_util::putTag(out, "posZ", nbt_util::int32Tag(s.structurePos.z));
  nbt_util::putTag(out, "sizeX", nbt_util::int32Tag(s.structureSize.x));
  nbt_util::putTag(out, "sizeY", nbt_util::int32Tag(s.structureSize.y));
  nbt_util::putTag(out, "sizeZ", nbt_util::int32Tag(s.structureSize.z));
  nbt_util::putTag(out, "rotation",
                   nbt_util::strTag(structureRotationNbtName(s.rotation)));
  nbt_util::putTag(out, "mirror",
                   nbt_util::strTag(structureMirrorNbtName(s.mirror)));
  nbt_util::putTag(out, "mode", nbt_util::strTag(structureModeNbtName(s.mode)));
  nbt_util::putTag(out, "ignoreEntities",
                   nbt::Tag::makeByte(s.ignoreEntities ? 1 : 0));
  nbt_util::putTag(out, "strict", nbt::Tag::makeByte(s.strict ? 1 : 0));
  nbt_util::putTag(out, "powered", nbt::Tag::makeByte(s.powered ? 1 : 0));
  nbt_util::putTag(out, "showair", nbt::Tag::makeByte(s.showAir ? 1 : 0));
  nbt_util::putTag(out, "showboundingbox",
                   nbt::Tag::makeByte(s.showBoundingBox ? 1 : 0));
  nbt_util::putTag(out, "integrity", nbt::Tag::makeFloat(s.integrity));
  nbt_util::putTag(out, "seed", nbt::Tag::makeLong(s.seed));
}

void structureBlockLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &s = static_cast<StructureBlockEntity &>(be);
  s.structureName =
      std::string(nbt_util::getString(in, "name").value_or(""));
  s.author = std::string(nbt_util::getString(in, "author").value_or(""));
  s.metadata = std::string(nbt_util::getString(in, "metadata").value_or(""));
  s.structurePos = {
      clampStructureInt(nbt_util::getInt(in, "posX").value_or(0), -48, 48),
      clampStructureInt(nbt_util::getInt(in, "posY").value_or(1), -48, 48),
      clampStructureInt(nbt_util::getInt(in, "posZ").value_or(0), -48, 48)};
  s.structureSize = {
      clampStructureInt(nbt_util::getInt(in, "sizeX").value_or(0), 0, 48),
      clampStructureInt(nbt_util::getInt(in, "sizeY").value_or(0), 0, 48),
      clampStructureInt(nbt_util::getInt(in, "sizeZ").value_or(0), 0, 48)};
  s.rotation = structureRotationFromNbt(
      nbt_util::getString(in, "rotation").value_or("NONE"));
  s.mirror = structureMirrorFromNbt(
      nbt_util::getString(in, "mirror").value_or("NONE"));
  s.mode = structureModeFromNbt(
      nbt_util::getString(in, "mode").value_or("DATA"));
  s.ignoreEntities = nbt_util::getBool(in, "ignoreEntities").value_or(true);
  s.strict = nbt_util::getBool(in, "strict").value_or(false);
  s.powered = nbt_util::getBool(in, "powered").value_or(false);
  s.showAir = nbt_util::getBool(in, "showair").value_or(false);
  s.showBoundingBox =
      nbt_util::getBool(in, "showboundingbox").value_or(true);
  s.integrity = static_cast<float>(std::clamp(
      nbt_util::getReal(in, "integrity").value_or(1.0), 0.0, 1.0));
  s.seed = nbt_util::getInt(in, "seed").value_or(0);
}

bool structureBlockBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // getUpdateTag = saveCustomOnly（本类型没有 metadata 键）。
  structureBlockSave(be, out);
  return true;
}

void structureBlockNeighborChanged(World &world, Pos pos,
                                   const BlockState &state,
                                   const BlockRef &, bool) {
  auto be = structureBlockEntityAt(world, pos);
  if (!be)
    return;
  const bool shouldTrigger = world.hasNeighborSignal(pos);
  if (shouldTrigger && !be->powered) {
    be->powered = true;
    // StructureBlock.trigger：SAVE / LOAD / CORNER 在上升沿分别执行保存、放置、卸载缓存。
    switch (be->mode) {
    case StructureMode::Save:
      (void)be->saveStructure(world, pos, false);
      break;
    case StructureMode::Load:
      (void)be->loadStructure(world, pos, true);
      break;
    case StructureMode::Corner:
      be->unloadStructure(world);
      break;
    case StructureMode::Data:
      break;
    }
  } else if (!shouldTrigger && be->powered) {
    be->powered = false;
  }
  (void)state;
}

} // namespace storage_detail

StructureBlockEntity::StructureBlockEntity(Pos pos, BlockState cachedState)
    : BlockEntity(BlockEntityType::StructureBlock, pos, cachedState) {
  // 对应 this.mode = blockState.getValue(StructureBlock.MODE)。非 STRUCTURE_BLOCK
  // 状态（例如注册表空状态测试的 air）没有 mode 属性，此时保留 Java
  // loadAdditional 的缺省值 DATA。
  if (cachedState.is(Blocks::STRUCTURE_BLOCK)) {
    const std::string_view modeName = cachedState.getView("mode");
    if (modeName == "save")
      mode = StructureMode::Save;
    else if (modeName == "load")
      mode = StructureMode::Load;
    else if (modeName == "corner")
      mode = StructureMode::Corner;
    else
      mode = StructureMode::Data;
  }
}

bool StructureBlockEntity::detectSize(World &world, Pos blockPos) {
  // 对齐 `StructureBlockEntity.detectSize` / `getRelatedCorners` /
  // `calculateEnclosingBoundingBox`：水平扫描 ±80，垂直扫描整个构建高度
  // `[world.minY(), world.maxY() - 1]`；仅找到 1 个同名 CORNER 时把 SAVE 自身作为第二角点。
  if (mode != StructureMode::Save)
    return false;
  if (structureName.empty())
    return false;
  const int range = kScanCornerBlocksRange;
  const int minX = blockPos.x - range;
  const int maxX = blockPos.x + range;
  const int minY = world.minY();
  const int maxY = world.maxY() - 1;
  const int minZ = blockPos.z - range;
  const int maxZ = blockPos.z + range;

  bool found = false;
  int count = 0;
  Pos minCorner{};
  Pos maxCorner{};
  const int minChunkX = minX >> 4;
  const int maxChunkX = maxX >> 4;
  const int minChunkZ = minZ >> 4;
  const int maxChunkZ = maxZ >> 4;
  for (int cx = minChunkX; cx <= maxChunkX; ++cx) {
    for (int cz = minChunkZ; cz <= maxChunkZ; ++cz) {
      world.forEachBlockEntityInChunk(
          cx, cz, [&](const Pos &p, const std::shared_ptr<BlockEntity> &be) {
            if (p.x < minX || p.x > maxX || p.y < minY || p.y > maxY ||
                p.z < minZ || p.z > maxZ) {
              return;
            }
            if (!world.getBlock(p).is(Blocks::STRUCTURE_BLOCK))
              return;
            const auto *corner = blockEntityCast<StructureBlockEntity>(be.get());
            if (!corner || corner->mode != StructureMode::Corner)
              return;
            if (corner->structureName != structureName)
              return;
            if (!found) {
              minCorner = maxCorner = p;
              found = true;
            } else {
              minCorner.x = std::min(minCorner.x, p.x);
              minCorner.y = std::min(minCorner.y, p.y);
              minCorner.z = std::min(minCorner.z, p.z);
              maxCorner.x = std::max(maxCorner.x, p.x);
              maxCorner.y = std::max(maxCorner.y, p.y);
              maxCorner.z = std::max(maxCorner.z, p.z);
            }
            ++count;
          });
    }
  }
  if (!found)
    return false;
  if (count == 1) {
    minCorner.x = std::min(minCorner.x, blockPos.x);
    minCorner.y = std::min(minCorner.y, blockPos.y);
    minCorner.z = std::min(minCorner.z, blockPos.z);
    maxCorner.x = std::max(maxCorner.x, blockPos.x);
    maxCorner.y = std::max(maxCorner.y, blockPos.y);
    maxCorner.z = std::max(maxCorner.z, blockPos.z);
  }
  const int deltaX = maxCorner.x - minCorner.x;
  const int deltaY = maxCorner.y - minCorner.y;
  const int deltaZ = maxCorner.z - minCorner.z;
  if (deltaX <= 1 || deltaY <= 1 || deltaZ <= 1)
    return false;
  structurePos = {minCorner.x - blockPos.x + 1, minCorner.y - blockPos.y + 1,
                  minCorner.z - blockPos.z + 1};
  structureSize = {deltaX - 1, deltaY - 1, deltaZ - 1};
  storageSetChanged(world, blockPos, BlockEntityType::StructureBlock);
  world.notifyBlockEntityUpdate(blockPos);
  return true;
}

namespace {

bool isValidStructureChar(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
         c == '_' || c == '-';
}

bool isValidStructureSegment(std::string_view seg) noexcept {
  if (seg.empty() || seg == "." || seg == "..")
    return false;
  for (unsigned char c : seg) {
    if (!isValidStructureChar(c))
      return false;
  }
  return true;
}

struct ParsedResourceId {
  std::string ns;
  std::string path;
};

std::optional<ParsedResourceId> parseStrictResourceId(std::string_view id) {
  if (id.empty() || id.find('\0') != std::string_view::npos ||
      id.find('\\') != std::string_view::npos) {
    return std::nullopt;
  }
  std::string_view ns = "minecraft";
  std::string_view path = id;
  const auto colon = id.find(':');
  if (colon != std::string_view::npos) {
    if (id.find(':', colon + 1) != std::string_view::npos)
      return std::nullopt;
    ns = id.substr(0, colon);
    path = id.substr(colon + 1);
  }
  if (ns.empty() || path.empty())
    return std::nullopt;
  for (unsigned char c : ns) {
    if (!isValidStructureChar(c))
      return std::nullopt;
  }
  if (path.front() == '/' || path.back() == '/')
    return std::nullopt;
  std::size_t pos = 0;
  while (pos <= path.size()) {
    const auto slash = path.find('/', pos);
    const std::string_view seg =
        slash == std::string_view::npos ? path.substr(pos)
                                        : path.substr(pos, slash - pos);
    if (!isValidStructureSegment(seg))
      return std::nullopt;
    if (slash == std::string_view::npos)
      break;
    pos = slash + 1;
  }
  return ParsedResourceId{std::string(ns), std::string(path)};
}

struct RichStructureBlock {
  Pos pos{};
  BlockState state;
  std::optional<nbt::Tag> nbt;
};

struct RichStructureEntity {
  Vec3 pos{};
  Pos blockPos{};
  nbt::Tag nbt;
};

struct RichStructureTemplate {
  Pos size{};
  std::string author;
  // 对齐 `StructureTemplate.palettes`：保留全部调色板变体。
  std::vector<std::vector<RichStructureBlock>> palettes;
  std::vector<RichStructureEntity> entities;
  std::size_t compatBlockCount = 0;
  BlockState compatFirstState;
  BlockState compatLastState;

  const std::vector<RichStructureBlock> &primaryBlocks() const noexcept {
    static const std::vector<RichStructureBlock> kEmpty;
    return palettes.empty() ? kEmpty : palettes.front();
  }
};

std::mutex gStructureIoMutex;
std::unordered_map<const World *, std::filesystem::path> gStructureRoots;
std::unordered_map<const World *, std::filesystem::path> gJigsawPoolRoots;
std::unordered_map<const World *,
                   std::unordered_map<std::string, RichStructureTemplate>>
    gRichStructures;

bool richMatchesCompat(const RichStructureTemplate &rich,
                       const SavedStructureTemplate &compat) noexcept {
  if (!(rich.size == compat.size) || rich.author != compat.author ||
      rich.compatBlockCount != compat.blocks.size()) {
    return false;
  }
  if (compat.blocks.empty())
    return true;
  return compat.blocks.front().state == rich.compatFirstState &&
         compat.blocks.back().state == rich.compatLastState;
}

bool isIgnoredStructureBlock(const BlockState &state,
                             const std::vector<BlockRef> &ignoreBlocks) {
  if (state.is(Blocks::STRUCTURE_VOID))
    return true;
  for (const BlockRef &ref : ignoreBlocks) {
    if (!ref.empty() && state.is(*ref))
      return true;
  }
  return false;
}

nbt::Tag makeIntList3(int x, int y, int z) {
  std::vector<nbt::Tag> vals;
  vals.reserve(3);
  vals.push_back(nbt::Tag::makeInt(x));
  vals.push_back(nbt::Tag::makeInt(y));
  vals.push_back(nbt::Tag::makeInt(z));
  return nbt::Tag::makeList(3, std::move(vals));
}

nbt::Tag makeDoubleList3(double x, double y, double z) {
  std::vector<nbt::Tag> vals;
  vals.reserve(3);
  vals.push_back(nbt::Tag::makeDouble(x));
  vals.push_back(nbt::Tag::makeDouble(y));
  vals.push_back(nbt::Tag::makeDouble(z));
  return nbt::Tag::makeList(6, std::move(vals));
}

nbt::RootTag encodeStructureTemplateNbt(
    const RichStructureTemplate &rich,
    const std::vector<BlockRef> &ignoreBlocks) {
  nbt::Tag root = nbt::Tag::makeCompound();
  std::vector<BlockState> paletteStates;
  std::unordered_map<BlockState::Id, int> paletteIndexById;
  const auto &primary = rich.primaryBlocks();
  std::vector<nbt::Tag> blockEntries;
  blockEntries.reserve(primary.size());

  for (const RichStructureBlock &b : primary) {
    if (isIgnoredStructureBlock(b.state, ignoreBlocks))
      continue;
    auto [it, inserted] =
        paletteIndexById.emplace(b.state.id(),
                                 static_cast<int>(paletteStates.size()));
    if (inserted)
      paletteStates.push_back(b.state);
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("pos", makeIntList3(b.pos.x, b.pos.y, b.pos.z));
    entry.put("state", nbt::Tag::makeInt(it->second));
    if (b.nbt && b.nbt->isCompound())
      entry.put("nbt", *b.nbt);
    blockEntries.push_back(std::move(entry));
  }

  std::vector<nbt::Tag> paletteEntries;
  paletteEntries.reserve(paletteStates.size());
  for (const BlockState &s : paletteStates)
    paletteEntries.push_back(codec::NbtCodec<BlockState>::encode(s));

  std::vector<nbt::Tag> entityEntries;
  entityEntries.reserve(rich.entities.size());
  for (const RichStructureEntity &e : rich.entities) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("pos", makeDoubleList3(e.pos.x, e.pos.y, e.pos.z));
    entry.put("blockPos",
              makeIntList3(e.blockPos.x, e.blockPos.y, e.blockPos.z));
    if (e.nbt.isCompound())
      entry.put("nbt", e.nbt);
    entityEntries.push_back(std::move(entry));
  }

  root.put("size", makeIntList3(rich.size.x, rich.size.y, rich.size.z));
  root.put("palette",
           nbt::Tag::makeList(paletteEntries.empty() ? 0 : 10,
                              std::move(paletteEntries)));
  root.put("blocks",
           nbt::Tag::makeList(blockEntries.empty() ? 0 : 10,
                              std::move(blockEntries)));
  root.put("entities",
           nbt::Tag::makeList(entityEntries.empty() ? 0 : 10,
                              std::move(entityEntries)));
  root.put("DataVersion", nbt::Tag::makeInt(kCurrentDataVersion));
  return nbt::RootTag{"", std::move(root)};
}

BlockState decodeStructurePaletteState(const nbt::Tag &entry) {
  auto decoded = codec::NbtCodec<BlockState>::decode(entry);
  if (decoded.hasValue())
    return decoded.value();
  // StructureTemplate / vanilla .nbt palette lookup allows any registered block
  // even before its `supported` flag is flipped in blocks_registry.inc.
  // Matches NbtUtils.readBlockState (NbtUtils.java:117-150): apply properties
  // one at a time, skipping unknown/non-string/invalid-enum properties while
  // preserving all valid properties.
  if (!entry.isCompound())
    return airState();
  const nbt::Tag *nameTag = nbt_util::getField(entry, "Name");
  if (!nameTag || !nameTag->isString() || nameTag->asStringView().empty())
    return airState();
  const Block *block = findBlockByName(nameTag->asStringView());
  if (!block)
    return airState();
  const StateDefinition &def = block->stateDefinition();
  std::uint32_t variant = block->defaultState().variant();
  if (const nbt::Tag *ptag = nbt_util::getField(entry, "Properties");
      ptag && ptag->isCompound()) {
    for (const auto &[key, value] : ptag->asCompound()) {
      if (!value.isString())
        continue;
      std::uint32_t nextVariant = variant;
      if (def.with(variant, key, value.asStringView(), nextVariant))
        variant = nextVariant;
    }
  }
  return BlockState::fromId(block->firstState() + variant);
}

std::optional<RichStructureTemplate>
decodeStructureTemplateNbt(const nbt::Tag &rootVal) {
  if (!rootVal.isCompound())
    return std::nullopt;
  RichStructureTemplate rich;
  if (const nbt::Tag *authorTag = rootVal.get("author");
      authorTag && authorTag->isString()) {
    rich.author = authorTag->asString();
  }
  const nbt::Tag *sizeTag = rootVal.get("size");
  if (!sizeTag || !sizeTag->isList() || sizeTag->asList().size() < 3)
    return std::nullopt;
  const auto &sz = sizeTag->asList();
  rich.size = {static_cast<int>(sz[0].asNumber()),
               static_cast<int>(sz[1].asNumber()),
               static_cast<int>(sz[2].asNumber())};

  std::vector<std::vector<BlockState>> rawPalettes;
  if (const nbt::Tag *palettesTag = rootVal.get("palettes");
      palettesTag && palettesTag->isList()) {
    rawPalettes.reserve(palettesTag->asList().size());
    for (const nbt::Tag &pListTag : palettesTag->asList()) {
      std::vector<BlockState> pal;
      if (pListTag.isList()) {
        pal.reserve(pListTag.asList().size());
        for (const nbt::Tag &entry : pListTag.asList())
          pal.push_back(decodeStructurePaletteState(entry));
      }
      rawPalettes.push_back(std::move(pal));
    }
  } else {
    std::vector<BlockState> pal;
    if (const nbt::Tag *paletteTag = rootVal.get("palette");
        paletteTag && paletteTag->isList()) {
      pal.reserve(paletteTag->asList().size());
      for (const nbt::Tag &entry : paletteTag->asList())
        pal.push_back(decodeStructurePaletteState(entry));
    }
    rawPalettes.push_back(std::move(pal));
  }

  const nbt::Tag *blocksTag = rootVal.get("blocks");
  rich.palettes.reserve(rawPalettes.size());
  for (const auto &palette : rawPalettes) {
    std::vector<RichStructureBlock> paletteBlocks;
    if (blocksTag && blocksTag->isList()) {
      paletteBlocks.reserve(blocksTag->asList().size());
      for (const nbt::Tag &bTag : blocksTag->asList()) {
        if (!bTag.isCompound())
          continue;
        const nbt::Tag *posTag = bTag.get("pos");
        const nbt::Tag *stateIdxTag = bTag.get("state");
        if (!posTag || !posTag->isList() || posTag->asList().size() < 3 ||
            !stateIdxTag || !stateIdxTag->isInteger()) {
          continue;
        }
        const auto idx = static_cast<std::size_t>(stateIdxTag->asNumber());
        if (idx >= palette.size())
          continue;
        const auto &p = posTag->asList();
        RichStructureBlock blk;
        blk.pos = {static_cast<int>(p[0].asNumber()),
                   static_cast<int>(p[1].asNumber()),
                   static_cast<int>(p[2].asNumber())};
        blk.state = palette[idx];
        if (const nbt::Tag *beTag = bTag.get("nbt");
            beTag && beTag->isCompound()) {
          blk.nbt = *beTag;
        }
        paletteBlocks.push_back(std::move(blk));
      }
    }
    rich.palettes.push_back(std::move(paletteBlocks));
  }

  if (const nbt::Tag *entitiesTag = rootVal.get("entities");
      entitiesTag && entitiesTag->isList()) {
    rich.entities.reserve(entitiesTag->asList().size());
    for (const nbt::Tag &eTag : entitiesTag->asList()) {
      if (!eTag.isCompound())
        continue;
      const nbt::Tag *posTag = eTag.get("pos");
      const nbt::Tag *nbtTag = eTag.get("nbt");
      if (!posTag || !posTag->isList() || posTag->asList().size() < 3 ||
          !nbtTag || !nbtTag->isCompound()) {
        continue;
      }
      const auto &ep = posTag->asList();
      RichStructureEntity ent;
      ent.pos = {ep[0].asReal(), ep[1].asReal(), ep[2].asReal()};
      if (const nbt::Tag *bpTag = eTag.get("blockPos");
          bpTag && bpTag->isList() && bpTag->asList().size() >= 3) {
        const auto &bp = bpTag->asList();
        ent.blockPos = {static_cast<int>(bp[0].asNumber()),
                        static_cast<int>(bp[1].asNumber()),
                        static_cast<int>(bp[2].asNumber())};
      } else {
        ent.blockPos = {static_cast<int>(std::floor(ent.pos.x)),
                        static_cast<int>(std::floor(ent.pos.y)),
                        static_cast<int>(std::floor(ent.pos.z))};
      }
      ent.nbt = *nbtTag;
      rich.entities.push_back(std::move(ent));
    }
  }
  return rich;
}

std::optional<RichStructureTemplate>
readStructureNbtFile(const std::filesystem::path &path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec))
    return std::nullopt;
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return std::nullopt;
  const std::vector<std::uint8_t> compressed(
      (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (compressed.empty())
    return std::nullopt;
  try {
    const std::vector<std::uint8_t> plain = nbt::decompress(compressed, 31);
    const nbt::RootTag root = nbt::parseRoot(plain);
    return decodeStructureTemplateNbt(root.value);
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

bool writeStructureNbtFile(const std::filesystem::path &path,
                           const RichStructureTemplate &rich,
                           const std::vector<BlockRef> &ignoreBlocks) {
  try {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
      return false;
    const nbt::RootTag root = encodeStructureTemplateNbt(rich, ignoreBlocks);
    const std::vector<std::uint8_t> raw = nbt::writeRoot(root);
    const std::vector<std::uint8_t> gz = nbt::compress(raw, 31);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
      return false;
    out.write(reinterpret_cast<const char *>(gz.data()),
              static_cast<std::streamsize>(gz.size()));
    return out.good();
  } catch (const std::exception &) {
    return false;
  }
}

Vec3 structureTransformVec(Vec3 p, StructureMirror mirror,
                           StructureRotation rotation) noexcept {
  double x = p.x;
  const double y = p.y;
  double z = p.z;
  if (mirror == StructureMirror::LeftRight)
    z = 1.0 - z;
  else if (mirror == StructureMirror::FrontBack)
    x = 1.0 - x;
  switch (rotation) {
  case StructureRotation::Counterclockwise90:
    return {z, y, 1.0 - x};
  case StructureRotation::Clockwise90:
    return {1.0 - z, y, x};
  case StructureRotation::Clockwise180:
    return {1.0 - x, y, 1.0 - z};
  case StructureRotation::None:
    break;
  }
  return {x, y, z};
}

Pos structureRotateCenteredPos(Pos p, Pos size,
                               StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return {size.z - 1 - p.z, p.y, p.x};
  case StructureRotation::Clockwise180:
    return {size.x - 1 - p.x, p.y, size.z - 1 - p.z};
  case StructureRotation::Counterclockwise90:
    return {p.z, p.y, size.x - 1 - p.x};
  case StructureRotation::None:
    break;
  }
  return p;
}

Vec3 structureRotateCenteredVec(Vec3 p, Pos size,
                                StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return {static_cast<double>(size.z) - p.z, p.y, p.x};
  case StructureRotation::Clockwise180:
    return {static_cast<double>(size.x) - p.x, p.y,
            static_cast<double>(size.z) - p.z};
  case StructureRotation::Counterclockwise90:
    return {p.z, p.y, static_cast<double>(size.x) - p.x};
  case StructureRotation::None:
    break;
  }
  return p;
}

float wrapDegrees360(double deg) noexcept {
  double m = std::fmod(deg, 360.0);
  if (m >= 180.0)
    m -= 360.0;
  if (m < -180.0)
    m += 360.0;
  return static_cast<float>(m);
}

bool isRandomizableContainerBeType(BlockEntityType t) noexcept {
  return isRandomizableContainerBlockEntityType(t) ||
         t == BlockEntityType::DecoratedPot;
}

FluidState structureFluidStateOf(const BlockState &state) {
  FluidState fs = fluidStateOf(state);
  if (fs.isEmpty() && state.block().isWaterloggedHost() && waterloggedOf(state))
    fs = FluidState(Fluids::water(), 8, false);
  return fs;
}

bool structurePlaceLiquid(World &world, Pos pos, const BlockState &state,
                          const FluidState &fluid) {
  if (!state.block().isWaterloggedHost())
    return false;
  if (fluid.isEmpty() || !fluid.getType().isSame(Fluids::water()))
    return false;
  if (waterloggedOf(state))
    return false;
  const BlockState wet =
      state.with(PropertyKind::Waterlogged, std::uint8_t{1});
  world.setBlock(pos, wet, 3);
  world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
  return true;
}

void placeBlockEntityFromStructureNbt(
    World &world, Pos dstPos, const BlockState &state,
    const nbt::Tag &savedBeNbt,
    worldgen::LegacyRandomSource *placementRandom = nullptr) {
  if (!state.block().hasBlockEntity())
    return;
  nbt::Tag patch = savedBeNbt;
  if (!patch.isCompound())
    return;
  const BlockEntityType beType = state.block().blockEntityType();
  if (!patch.contains("id")) {
    if (beType == BlockEntityType::Unknown)
      return;
    patch.put("id", nbt::Tag::makeString(blockEntityTypeDesc(beType).id));
  }
  // Matches StructureTemplate.placeInWorld (StructureTemplate.java:301-303):
  // assign a fresh random.nextLong() as LootTableSeed on each RandomizableContainer
  // before loading its NBT (when LootTable is present).
  if (placementRandom && isRandomizableContainerBeType(beType) &&
      patch.contains("LootTable")) {
    patch.put("LootTableSeed", nbt::Tag::makeLong(placementRandom->nextLong()));
  }
  patch.put("x", nbt::Tag::makeInt(dstPos.x));
  patch.put("y", nbt::Tag::makeInt(dstPos.y));
  patch.put("z", nbt::Tag::makeInt(dstPos.z));
  if (auto loaded = loadBlockEntityFromNbt(patch, state))
    world.setBlockEntity(std::move(loaded));
}

void spawnEntityFromStructureEntry(World &world, Pos origin, Pos size,
                                   const RichStructureEntity &entry,
                                   StructureMirror mirror,
                                   StructureRotation rotation,
                                   bool centeredRotation) {
  if (!entry.nbt.isCompound())
    return;
  nbt::Tag tag = entry.nbt;
  tag.erase("UUID");
  const Vec3 relPos = centeredRotation
                          ? structureRotateCenteredVec(entry.pos, size, rotation)
                          : structureTransformVec(entry.pos, mirror, rotation);
  const Vec3 worldPos{static_cast<double>(origin.x) + relPos.x,
                      static_cast<double>(origin.y) + relPos.y,
                      static_cast<double>(origin.z) + relPos.z};
  tag.put("Pos", makeDoubleList3(worldPos.x, worldPos.y, worldPos.z));
  if (nbt::Tag *rotTag = tag.get("Rotation");
      rotTag && rotTag->isList() && !rotTag->asList().empty()) {
    const double angle = wrapDegrees360(rotTag->asList()[0].asReal());
    double rotYaw = angle;
    if (rotation == StructureRotation::Clockwise90)
      rotYaw = angle + 90.0;
    else if (rotation == StructureRotation::Clockwise180)
      rotYaw = angle + 180.0;
    else if (rotation == StructureRotation::Counterclockwise90)
      rotYaw = angle + 270.0;
    double mirYaw = angle;
    if (mirror == StructureMirror::FrontBack)
      mirYaw = -angle;
    else if (mirror == StructureMirror::LeftRight)
      mirYaw = 180.0 - angle;
    rotTag->asList()[0] =
        nbt::Tag::makeFloat(wrapDegrees360(rotYaw + (mirYaw - angle)));
  }
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  if (decoded.entity)
    entity_codec::addEntityTreeToWorld(world, decoded.entity);
}

RichStructureTemplate convertWorldgenTemplate(
    const worldgen::StructureTemplate &wgTpl) {
  RichStructureTemplate out;
  out.size = wgTpl.size;
  out.palettes.reserve(wgTpl.palettes.size());
  for (const auto &wgPal : wgTpl.palettes) {
    std::vector<RichStructureBlock> blocks;
    blocks.reserve(wgPal.blocks.size());
    for (const auto &b : wgPal.blocks)
      blocks.push_back(RichStructureBlock{b.pos, b.state, b.nbt});
    out.palettes.push_back(std::move(blocks));
  }
  out.entities.reserve(wgTpl.entities.size());
  for (const auto &e : wgTpl.entities)
    out.entities.push_back(RichStructureEntity{{e.x, e.y, e.z}, e.blockPos, e.nbt});
  return out;
}

RichStructureTemplate
convertCompatTemplate(const SavedStructureTemplate &compat) {
  RichStructureTemplate out;
  out.size = compat.size;
  out.author = compat.author;
  std::vector<RichStructureBlock> blocks;
  blocks.reserve(compat.blocks.size());
  for (const SavedStructureBlock &b : compat.blocks)
    blocks.push_back(RichStructureBlock{b.pos, b.state, std::nullopt});
  out.palettes.push_back(std::move(blocks));
  return out;
}

std::int64_t createStructurePlacementSeed(std::int64_t seed) noexcept {
  if (seed != 0)
    return seed;
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// 对应 `StructurePlaceSettings.getRandomPalette(palettes, pos)`：
// 存在显式随机源时取该源，否则用 `RandomSource.create(Mth.getSeed(pos))`。
const std::vector<RichStructureBlock> &
selectRichPalette(const RichStructureTemplate &rich, Pos origin,
                  worldgen::LegacyRandomSource *explicitRandom) {
  static const std::vector<RichStructureBlock> kEmpty;
  if (rich.palettes.empty())
    return kEmpty;
  if (rich.palettes.size() == 1)
    return rich.palettes.front();
  const int count = static_cast<int>(rich.palettes.size());
  if (explicitRandom != nullptr)
    return rich.palettes[static_cast<std::size_t>(explicitRandom->nextInt(count))];
  worldgen::LegacyRandomSource posRandom(
      worldgen::positionalSeedHash(origin.x, origin.y, origin.z));
  return rich.palettes[static_cast<std::size_t>(posRandom.nextInt(count))];
}

} // namespace

std::optional<std::filesystem::path>
resolveStructureNbtPath(const std::filesystem::path &worldDir,
                        std::string_view structureId) {
  if (worldDir.empty())
    return std::nullopt;
  const auto parsed = parseStrictResourceId(structureId);
  if (!parsed)
    return std::nullopt;
  const std::filesystem::path base =
      (worldDir / "generated" / parsed->ns / "structures").lexically_normal();
  const std::filesystem::path target =
      (base / (parsed->path + ".nbt")).lexically_normal();
  auto bi = base.begin();
  auto ti = target.begin();
  for (; bi != base.end() && ti != target.end(); ++bi, ++ti) {
    if (*bi != *ti)
      return std::nullopt;
  }
  if (bi != base.end() || ti == target.end())
    return std::nullopt;
  return target;
}

void setStructureStorageRoot(World &world,
                             std::optional<std::filesystem::path> root) {
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (root && !root->empty())
    gStructureRoots[&world] = *root;
  else
    gStructureRoots.erase(&world);
}

std::optional<std::filesystem::path> structureStorageRoot(const World &world) {
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (auto it = gStructureRoots.find(&world); it != gStructureRoots.end())
    return it->second;
  return std::nullopt;
}

void setJigsawTemplatePoolRoot(World &world,
                               std::optional<std::filesystem::path> root) {
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (root && !root->empty())
    gJigsawPoolRoots[&world] = *root;
  else
    gJigsawPoolRoots.erase(&world);
}

std::optional<std::filesystem::path>
jigsawTemplatePoolRoot(const World &world) {
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (auto it = gJigsawPoolRoots.find(&world); it != gJigsawPoolRoots.end())
    return it->second;
  return std::nullopt;
}

bool saveWorldStructureTemplate(World &world,
                                const StructureSaveOptions &opts) {
  if (opts.name.empty() || !parseStrictResourceId(opts.name))
    return false;
  RichStructureTemplate rich;
  rich.size = {(std::max)(0, opts.size.x), (std::max)(0, opts.size.y),
               (std::max)(0, opts.size.z)};
  rich.author = opts.author;

  SavedStructureTemplate compat;
  compat.size = rich.size;
  compat.author = opts.author;

  const std::size_t volume = static_cast<std::size_t>(rich.size.x) *
                             static_cast<std::size_t>(rich.size.y) *
                             static_cast<std::size_t>(rich.size.z);
  auto &richBlocks = rich.palettes.emplace_back();
  richBlocks.reserve(volume);
  compat.blocks.reserve(volume);

  for (int y = 0; y < rich.size.y; ++y) {
    for (int z = 0; z < rich.size.z; ++z) {
      for (int x = 0; x < rich.size.x; ++x) {
        const Pos wp{opts.origin.x + x, opts.origin.y + y, opts.origin.z + z};
        const BlockState state = world.getBlock(wp);
        bool explicitIgnored = false;
        for (const BlockRef &ref : opts.ignoreBlocks) {
          if (!ref.empty() && state.is(*ref)) {
            explicitIgnored = true;
            break;
          }
        }
        if (explicitIgnored)
          continue;
        std::optional<nbt::Tag> beTag;
        if (const auto be = world.getBlockEntity(wp)) {
          nbt::Tag raw = saveBlockEntityWithId(*be);
          if (raw.isCompound()) {
            raw.erase("x");
            raw.erase("y");
            raw.erase("z");
            beTag = std::move(raw);
          }
        }
        compat.blocks.push_back(SavedStructureBlock{Pos{x, y, z}, state});
        richBlocks.push_back(
            RichStructureBlock{Pos{x, y, z}, state, std::move(beTag)});
      }
    }
  }

  if (!opts.ignoreEntities && rich.size.x > 0 && rich.size.y > 0 &&
      rich.size.z > 0) {
    const Aabb bounds{
        static_cast<double>(opts.origin.x),
        static_cast<double>(opts.origin.y),
        static_cast<double>(opts.origin.z),
        static_cast<double>(opts.origin.x + rich.size.x),
        static_cast<double>(opts.origin.y + rich.size.y),
        static_cast<double>(opts.origin.z + rich.size.z),
    };
    std::set<int> seenIds;
    for (Entity *entity : world.entitiesIn(bounds)) {
      if (!entity || entity->isRemoved() || entity->isPlayer() ||
          !seenIds.insert(entity->id).second ||
          !entity->boundingBox().intersects(bounds)) {
        continue;
      }
      std::string err;
      nbt::Tag entityTag = entity_codec::encodeEntityNbt(*entity, err);
      if (!entityTag.isCompound())
        continue;
      const Vec3 relPos{
          entity->position.x - static_cast<double>(opts.origin.x),
          entity->position.y - static_cast<double>(opts.origin.y),
          entity->position.z - static_cast<double>(opts.origin.z)};
      const Pos relBlockPos{static_cast<int>(std::floor(relPos.x)),
                            static_cast<int>(std::floor(relPos.y)),
                            static_cast<int>(std::floor(relPos.z))};
      rich.entities.push_back(
          RichStructureEntity{relPos, relBlockPos, std::move(entityTag)});
    }
  }

  rich.compatBlockCount = compat.blocks.size();
  if (!compat.blocks.empty()) {
    rich.compatFirstState = compat.blocks.front().state;
    rich.compatLastState = compat.blocks.back().state;
  }

  world.savedStructureTemplates[opts.name] = std::move(compat);
  std::optional<std::filesystem::path> diskRoot;
  {
    std::lock_guard<std::mutex> lock(gStructureIoMutex);
    gRichStructures[&world][opts.name] = rich;
    if (auto it = gStructureRoots.find(&world); it != gStructureRoots.end())
      diskRoot = it->second;
  }

  if (opts.writeToDisk && diskRoot) {
    const auto nbtPath = resolveStructureNbtPath(*diskRoot, opts.name);
    if (!nbtPath || !writeStructureNbtFile(*nbtPath, rich, opts.ignoreBlocks))
      return false;
  }
  return true;
}

bool loadWorldStructureTemplate(World &world,
                                const StructureLoadOptions &opts) {
  if (opts.name.empty() || !parseStrictResourceId(opts.name))
    return false;

  std::optional<RichStructureTemplate> rich;
  const auto compatIt = world.savedStructureTemplates.find(opts.name);
  std::optional<std::filesystem::path> diskRoot;
  {
    std::lock_guard<std::mutex> lock(gStructureIoMutex);
    if (auto it = gStructureRoots.find(&world); it != gStructureRoots.end())
      diskRoot = it->second;
    if (compatIt != world.savedStructureTemplates.end()) {
      if (auto wit = gRichStructures.find(&world); wit != gRichStructures.end()) {
        if (auto rit = wit->second.find(opts.name);
            rit != wit->second.end() &&
            richMatchesCompat(rit->second, compatIt->second)) {
          rich = rit->second;
        }
      }
    }
  }

  if (!rich && diskRoot) {
    if (const auto nbtPath = resolveStructureNbtPath(*diskRoot, opts.name))
      rich = readStructureNbtFile(*nbtPath);
  }
  if (!rich && compatIt != world.savedStructureTemplates.end())
    rich = convertCompatTemplate(compatIt->second);
  if (!rich && world.spawnRegistries && world.spawnRegistries->templateCache()) {
    if (const auto *wg =
            world.spawnRegistries->templateCache()->getOrLoad(opts.name)) {
      rich = convertWorldgenTemplate(*wg);
    }
  }
  if (!rich)
    return false;

  if (opts.outAuthor)
    *opts.outAuthor = rich->author;
  if (opts.outSize)
    *opts.outSize = rich->size;
  if (!opts.placeBlocks)
    return true;

  if (rich->palettes.empty())
    return false;

  // 对齐 `StructureBlockEntity.placeStructure` + `StructurePlaceSettings.getRandomPalette`：
  // 仅当 `integrity < 1.0F` 时构造显式随机源 `createRandom(seed)` 并同时驱动调色板抽取与
  // `BlockRotProcessor`；否则使用 `Mth.getSeed(origin)` 选择调色板。
  // 同时独立构造放置随机源 `placementRandom`（StructureBlockEntity.java:431），
  // 用于为 RandomizableContainer 分配新的 LootTableSeed。
  std::optional<worldgen::LegacyRandomSource> settingsRandom;
  if (opts.integrity < 1.0F)
    settingsRandom.emplace(createStructurePlacementSeed(opts.seed));
  worldgen::LegacyRandomSource placementRandom(
      createStructurePlacementSeed(opts.seed));
  const auto &selectedBlocks = selectRichPalette(
      *rich, opts.origin, settingsRandom ? &*settingsRandom : nullptr);

  struct PlacedStructureBlock {
    Pos pos;
    bool hasNbt = false;
  };
  std::vector<PlacedStructureBlock> placed;
  placed.reserve(selectedBlocks.size());
  std::vector<Pos> toFill;
  std::set<Pos> lockedFluids;
  int minX = std::numeric_limits<int>::max();
  int minY = std::numeric_limits<int>::max();
  int minZ = std::numeric_limits<int>::max();
  int maxX = std::numeric_limits<int>::min();
  int maxY = std::numeric_limits<int>::min();
  int maxZ = std::numeric_limits<int>::min();

  for (const RichStructureBlock &saved : selectedBlocks) {
    if (saved.state.is(Blocks::STRUCTURE_VOID))
      continue;
    if (opts.integrity < 1.0F && settingsRandom->nextFloat() > opts.integrity)
      continue;
    const Pos transformed =
        opts.centeredRotation
            ? structureRotateCenteredPos(saved.pos, rich->size, opts.rotation)
            : structureTransformPos(saved.pos, opts.mirror, opts.rotation);
    const BlockState state = blockTransformApply(
        saved.state, static_cast<Mirror>(opts.mirror),
        static_cast<Rotation>(opts.rotation));
    const Pos dstPos{opts.origin.x + transformed.x,
                     opts.origin.y + transformed.y,
                     opts.origin.z + transformed.z};
    const std::optional<FluidState> previousFluidState =
        opts.applyWaterlogging
            ? std::optional<FluidState>(
                  structureFluidStateOf(world.getBlock(dstPos)))
            : std::nullopt;
    const bool hasNbt = saved.nbt && saved.nbt->isCompound();
    if (hasNbt) {
      // `StructureTemplate.placeInWorld`: 先以抑制掉落的 BARRIER(820) 清除原方块实体，
      // 防止原容器掉落物撒出，也保证同状态容器的 setBlock 能返回 true 并重新加载 NBT。
      world.setBlock(dstPos, Blocks::BARRIER.defaultState(), 820);
    }
    if (world.setBlock(dstPos, state, opts.setBlockFlags)) {
      minX = std::min(minX, dstPos.x);
      minY = std::min(minY, dstPos.y);
      minZ = std::min(minZ, dstPos.z);
      maxX = std::max(maxX, dstPos.x);
      maxY = std::max(maxY, dstPos.y);
      maxZ = std::max(maxZ, dstPos.z);
      placed.push_back(PlacedStructureBlock{dstPos, hasNbt});
      if (hasNbt) {
        placeBlockEntityFromStructureNbt(world, dstPos, state, *saved.nbt,
                                         &placementRandom);
      }
      if (previousFluidState.has_value()) {
        // Matches StructureTemplate.java:309-318 (APPLY_WATERLOGGING).
        if (structureFluidStateOf(state).isSource()) {
          lockedFluids.insert(dstPos);
        } else if (state.block().isWaterloggedHost()) {
          if (previousFluidState->isSource()) {
            structurePlaceLiquid(world, dstPos, state, *previousFluidState);
          } else {
            toFill.push_back(dstPos);
          }
        }
      }
    }
  }

  // Matches StructureTemplate.java:323-352: deferred source-neighbor pass for
  // waterloggable blocks placed where destination fluid was not a source.
  if (opts.applyWaterlogging && !toFill.empty()) {
    static constexpr std::array<Direction, 5> kFluidDirs{
        Direction::Up, Direction::North, Direction::East, Direction::South,
        Direction::West};
    bool filled = true;
    while (filled && !toFill.empty()) {
      filled = false;
      for (auto it = toFill.begin(); it != toFill.end();) {
        const Pos pos = *it;
        FluidState toPlace = structureFluidStateOf(world.getBlock(pos));
        for (std::size_t i = 0; i < kFluidDirs.size() && !toPlace.isSource();
             ++i) {
          const Pos neighborPos = pos.relative(kFluidDirs[i]);
          const FluidState neighbor =
              structureFluidStateOf(world.getBlock(neighborPos));
          if (neighbor.isSource() && !lockedFluids.contains(neighborPos))
            toPlace = neighbor;
        }
        if (toPlace.isSource()) {
          const BlockState cur = world.getBlock(pos);
          if (cur.block().isWaterloggedHost()) {
            structurePlaceLiquid(world, pos, cur, toPlace);
            filled = true;
            it = toFill.erase(it);
            continue;
          }
        }
        ++it;
      }
    }
  }

  const bool knownShape = opts.knownShape || ((opts.setBlockFlags & 16) != 0);
  if (minX <= maxX) {
    if (!knownShape) {
      // `StructureTemplate.updateShapeAtEdge`：沿已放置体素的边界面对双侧执行 updateShape。
      const int sx = maxX - minX + 1;
      const int sy = maxY - minY + 1;
      const int sz = maxZ - minZ + 1;
      const std::size_t total = static_cast<std::size_t>(sx) *
                                static_cast<std::size_t>(sy) *
                                static_cast<std::size_t>(sz);
      std::vector<std::uint8_t> filled(total, 0);
      auto cellIndex = [&](int x, int y, int z) -> std::size_t {
        return (static_cast<std::size_t>(y) * static_cast<std::size_t>(sz) +
                static_cast<std::size_t>(z)) *
                   static_cast<std::size_t>(sx) +
               static_cast<std::size_t>(x);
      };
      auto isFilled = [&](int x, int y, int z) -> bool {
        if (x < 0 || x >= sx || y < 0 || y >= sy || z < 0 || z >= sz)
          return false;
        return filled[cellIndex(x, y, z)] != 0;
      };
      for (const PlacedStructureBlock &entry : placed) {
        filled[cellIndex(entry.pos.x - minX, entry.pos.y - minY,
                         entry.pos.z - minZ)] = 1;
      }
      constexpr std::array<Direction, 6> kDirs{
          Direction::Down,  Direction::Up,   Direction::North,
          Direction::South, Direction::West, Direction::East};
      const auto updateEdgeShape = [&](Pos p, const BlockState &st,
                                       Direction dir, Pos np,
                                       const BlockState &nb) -> BlockState {
        if (st.isAir())
          return st;
        if (st.block().isWaterloggedHost() && st.getView("waterlogged") == "true")
          world.scheduleFluidTick(p, FluidRef(Fluids::water()),
                                  Fluids::water().tickDelay());
        return st.block().updateShape(world, p, st, dir, np, nb);
      };
      const int edgeFlags = opts.setBlockFlags & ~1;
      for (int y = 0; y < sy; ++y) {
        for (int z = 0; z < sz; ++z) {
          for (int x = 0; x < sx; ++x) {
            if (!isFilled(x, y, z))
              continue;
            const Pos pos{minX + x, minY + y, minZ + z};
            for (Direction dir : kDirs) {
              const Pos nPos = pos.relative(dir);
              if (isFilled(nPos.x - minX, nPos.y - minY, nPos.z - minZ))
                continue;
              const BlockState curState = world.getBlock(pos);
              const BlockState neighborState = world.getBlock(nPos);
              const BlockState newState =
                  updateEdgeShape(pos, curState, dir, nPos, neighborState);
              if (!(curState == newState))
                world.setBlock(pos, newState, edgeFlags);
              const BlockState newNeighborState = updateEdgeShape(
                  nPos, neighborState, opposite(dir), pos, newState);
              if (!(neighborState == newNeighborState))
                world.setBlock(nPos, newNeighborState, edgeFlags);
            }
          }
        }
      }
    }

    for (const PlacedStructureBlock &entry : placed) {
      const Pos blockPos = entry.pos;
      if (!knownShape) {
        const BlockState curState = world.getBlock(blockPos);
        const BlockState newState =
            world.updateFromNeighbourShapes(blockPos, curState);
        if (!(curState == newState))
          world.setBlock(blockPos, newState, (opts.setBlockFlags & ~1) | 16);
        world.updateNeighborsAt(blockPos, BlockRef(newState.block()));
      }
      if (entry.hasNbt) {
        if (auto be = world.getBlockEntity(blockPos))
          storageSetChanged(world, blockPos, be->type);
      }
    }
  }

  if (!opts.ignoreEntities) {
    for (const RichStructureEntity &entityInfo : rich->entities) {
      spawnEntityFromStructureEntry(world, opts.origin, rich->size, entityInfo,
                                    opts.mirror, opts.rotation,
                                    opts.centeredRotation);
    }
  }
  return true;
}

bool StructureBlockEntity::saveStructure(World &world, Pos blockPos,
                                         bool saveToDisk) {
  if (structureName.empty())
    return false;
  StructureSaveOptions opts;
  opts.name = structureName;
  opts.author = author;
  opts.origin = {blockPos.x + structurePos.x, blockPos.y + structurePos.y,
                 blockPos.z + structurePos.z};
  opts.size = structureSize;
  opts.ignoreEntities = ignoreEntities;
  opts.writeToDisk = saveToDisk;
  if (!saveWorldStructureTemplate(world, opts))
    return false;
  storageSetChanged(world, blockPos, BlockEntityType::StructureBlock);
  return true;
}

bool StructureBlockEntity::loadStructure(World &world, Pos blockPos,
                                         bool placeBlocks) {
  if (structureName.empty())
    return false;
  StructureLoadOptions opts;
  opts.name = structureName;
  opts.origin = {blockPos.x + structurePos.x, blockPos.y + structurePos.y,
                 blockPos.z + structurePos.z};
  opts.mirror = mirror;
  opts.rotation = rotation;
  opts.centeredRotation = false;
  opts.ignoreEntities = ignoreEntities;
  opts.placeBlocks = placeBlocks;
  opts.knownShape = strict;
  opts.integrity = integrity;
  opts.seed = seed;
  opts.setBlockFlags = 2 | (strict ? 816 : 0);
  opts.outAuthor = &author;
  opts.outSize = &structureSize;
  if (!loadWorldStructureTemplate(world, opts))
    return false;
  storageSetChanged(world, blockPos, BlockEntityType::StructureBlock);
  if (placeBlocks)
    world.notifyBlockEntityUpdate(blockPos);
  return true;
}

bool StructureBlockEntity::placeStructureIfSameSize(World &world,
                                                    Pos blockPos) {
  if (mode != StructureMode::Load || structureName.empty())
    return false;
  StructureLoadOptions probeOpts;
  probeOpts.name = structureName;
  probeOpts.placeBlocks = false;
  std::string probedAuthor;
  Pos probedSize{};
  probeOpts.outAuthor = &probedAuthor;
  probeOpts.outSize = &probedSize;
  if (!loadWorldStructureTemplate(world, probeOpts))
    return false;
  if (probedSize == structureSize)
    return loadStructure(world, blockPos, true);
  author = std::move(probedAuthor);
  structureSize = probedSize;
  storageSetChanged(world, blockPos, BlockEntityType::StructureBlock);
  return false;
}

void StructureBlockEntity::unloadStructure(World &world) {
  if (structureName.empty())
    return;
  std::vector<std::string> keys;
  keys.push_back(structureName);
  if (const auto parsed = parseStrictResourceId(structureName)) {
    const std::string full = parsed->ns + ":" + parsed->path;
    if (full != structureName)
      keys.push_back(full);
    if (parsed->ns == "minecraft" && parsed->path != structureName)
      keys.push_back(parsed->path);
  }
  for (const std::string &key : keys)
    world.savedStructureTemplates.erase(key);
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (auto wit = gRichStructures.find(&world); wit != gRichStructures.end()) {
    for (const std::string &key : keys)
      wit->second.erase(key);
  }
}

std::shared_ptr<StructureBlockEntity> structureBlockEntityAt(const World &world,
                                                             Pos pos) {
  return world.getBlockEntity<StructureBlockEntity>(pos);
}

// ===========================================================================
// JigsawBlockEntity（JigsawBlockEntity.java + JigsawBlock.java）
// ===========================================================================
namespace {

Direction jigsawFrontFromOrientation(std::string_view orientation) noexcept {
  const auto sep = orientation.find('_');
  const std::string_view front =
      sep == std::string_view::npos ? orientation : orientation.substr(0, sep);
  if (front == "down")
    return Direction::Down;
  if (front == "up")
    return Direction::Up;
  if (front == "north")
    return Direction::North;
  if (front == "south")
    return Direction::South;
  if (front == "west")
    return Direction::West;
  if (front == "east")
    return Direction::East;
  return Direction::North;
}

std::string_view trimStateToken(std::string_view text) noexcept {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
    text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
    text.remove_suffix(1);
  return text;
}

} // namespace

std::string_view jigsawJointTypeName(JigsawJointType type) noexcept {
  switch (type) {
  case JigsawJointType::Aligned:
    return "aligned";
  case JigsawJointType::Rollable:
    break;
  }
  return "rollable";
}

JigsawJointType jigsawJointTypeFromName(std::string_view name,
                                        JigsawJointType fallback) noexcept {
  if (name == "aligned")
    return JigsawJointType::Aligned;
  if (name == "rollable")
    return JigsawJointType::Rollable;
  return fallback;
}

BlockState blockStateFromString(std::string_view text) {
  text = trimStateToken(text);
  if (text.empty())
    return airState();
  const auto open = text.find('[');
  std::string_view name = text;
  std::string_view body;
  if (open != std::string_view::npos) {
    name = trimStateToken(text.substr(0, open));
    const auto close = text.rfind(']');
    const std::size_t end =
        (close != std::string_view::npos && close > open) ? close : text.size();
    body = text.substr(open + 1, end - (open + 1));
  }
  const Block *block = findBlockByName(name);
  if (block == nullptr)
    return airState();
  BlockState state = block->defaultState();
  if (!state.isSchemaState())
    return state;
  const StateDefinition &def = block->stateDefinition();
  while (!body.empty()) {
    const auto comma = body.find(',');
    const std::string_view entry = body.substr(0, comma);
    const auto eq = entry.find('=');
    if (eq != std::string_view::npos) {
      const std::string_view key = trimStateToken(entry.substr(0, eq));
      const std::string_view value = trimStateToken(entry.substr(eq + 1));
      std::uint32_t nextVariant = 0;
      if (def.with(state.variant(), key, value, nextVariant))
        state = BlockState::fromId(block->firstState() + nextVariant);
    }
    if (comma == std::string_view::npos)
      break;
    body.remove_prefix(comma + 1);
  }
  return state;
}

Direction JigsawBlockEntity::frontFacing(const BlockState &state) noexcept {
  return jigsawFrontFromOrientation(state.getView("orientation", "north_up"));
}

JigsawJointType
JigsawBlockEntity::defaultJointType(const BlockState &state) noexcept {
  const Direction front = frontFacing(state);
  return (front == Direction::Up || front == Direction::Down)
             ? JigsawJointType::Rollable
             : JigsawJointType::Aligned;
}

namespace {

void jigsawOrientationOf(const BlockState &state, Direction &front,
                         Direction &top) noexcept {
  const std::string_view ori = state.getView("orientation", "north_up");
  const auto sep = ori.find('_');
  if (sep == std::string_view::npos) {
    front = jigsawFrontFromOrientation(ori);
    top = Direction::Up;
    return;
  }
  front = jigsawFrontFromOrientation(ori.substr(0, sep));
  top = jigsawFrontFromOrientation(ori.substr(sep + 1));
}

bool jigsawJointMatches(const BlockState &srcState, JigsawJointType srcJoint,
                        std::string_view srcTarget, const BlockState &tgtState,
                        std::string_view tgtName) noexcept {
  Direction sf = Direction::North, st = Direction::Up;
  Direction tf = Direction::North, tt = Direction::Up;
  jigsawOrientationOf(srcState, sf, st);
  jigsawOrientationOf(tgtState, tf, tt);
  const bool rollable = srcJoint == JigsawJointType::Rollable;
  return sf == opposite(tf) && (rollable || st == tt) && srcTarget == tgtName;
}

std::optional<worldgen::StructureTemplatePool>
resolveWorldTemplatePool(const World &world, std::string_view poolId) {
  const auto parsed = parseStrictResourceId(poolId);
  if (!parsed)
    return std::nullopt;

  if (auto root = jigsawTemplatePoolRoot(world)) {
    const std::filesystem::path candidates[] = {
        *root / "data" / parsed->ns / "worldgen" / "template_pool" /
            (parsed->path + ".json"),
        *root / parsed->ns / "worldgen" / "template_pool" /
            (parsed->path + ".json"),
        *root / "worldgen" / "template_pool" / (parsed->path + ".json"),
        *root / (parsed->path + ".json"),
    };
    for (const auto &p : candidates) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(p, ec))
        continue;
      std::ifstream in(p);
      if (!in)
        continue;
      std::string jsonStr((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
      const JsonDoc doc = JsonDoc::parse(jsonStr);
      if (!doc)
        continue;
      return worldgen::parseTemplatePoolJson(doc.root(), poolId);
    }
  }

  if (world.spawnRegistries) {
    if (const auto *found = world.spawnRegistries->findTemplatePool(poolId))
      return *found;
  }
  return std::nullopt;
}

std::optional<RichStructureTemplate>
resolvePoolElementTemplate(const World &world, std::string_view loc) {
  const auto parsed = parseStrictResourceId(loc);
  if (!parsed)
    return std::nullopt;

  if (auto root = jigsawTemplatePoolRoot(world)) {
    const std::filesystem::path candidates[] = {
        *root / "data" / parsed->ns / "structure" / (parsed->path + ".nbt"),
        *root / "data" / parsed->ns / "structures" / (parsed->path + ".nbt"),
        *root / parsed->ns / "structure" / (parsed->path + ".nbt"),
        *root / parsed->ns / "structures" / (parsed->path + ".nbt"),
        *root / "structure" / (parsed->path + ".nbt"),
        *root / "structures" / (parsed->path + ".nbt"),
        *root / (parsed->path + ".nbt"),
    };
    for (const auto &p : candidates) {
      if (auto loaded = readStructureNbtFile(p))
        return loaded;
    }
  }

  if (auto diskRoot = structureStorageRoot(world)) {
    if (auto p = resolveStructureNbtPath(*diskRoot, loc)) {
      if (auto loaded = readStructureNbtFile(*p))
        return loaded;
    }
  }

  if (world.spawnRegistries && world.spawnRegistries->templateCache()) {
    if (const auto *wg = world.spawnRegistries->templateCache()->getOrLoad(loc))
      return convertWorldgenTemplate(*wg);
  }

  const auto compatIt = world.savedStructureTemplates.find(std::string(loc));
  if (compatIt != world.savedStructureTemplates.end()) {
    std::lock_guard<std::mutex> lock(gStructureIoMutex);
    if (auto wit = gRichStructures.find(&world); wit != gRichStructures.end()) {
      if (auto rit = wit->second.find(std::string(loc));
          rit != wit->second.end() &&
          richMatchesCompat(rit->second, compatIt->second)) {
        return rit->second;
      }
    }
    return convertCompatTemplate(compatIt->second);
  }
  return std::nullopt;
}

// Matches BlockStateParser.parseForBlock(blocks, text, true) used by
// JigsawReplacementProcessor (JigsawReplacementProcessor.java:49-56):
// rejects unknown block IDs, malformed bracket syntax, unknown property keys,
// or invalid property values by returning std::nullopt.
std::optional<BlockState> parseStrictJigsawFinalState(std::string_view text) {
  text = trimStateToken(text);
  if (text.empty())
    return std::nullopt;
  const auto open = text.find('[');
  std::string_view name = text;
  std::string_view body;
  bool hasBrackets = false;
  if (open != std::string_view::npos) {
    hasBrackets = true;
    name = trimStateToken(text.substr(0, open));
    const auto close = text.find(']', open + 1);
    if (close == std::string_view::npos)
      return std::nullopt;
    if (!trimStateToken(text.substr(close + 1)).empty())
      return std::nullopt;
    body = trimStateToken(text.substr(open + 1, close - (open + 1)));
  } else if (text.find(']') != std::string_view::npos) {
    return std::nullopt;
  }
  const Block *block = findBlockByName(name);
  if (block == nullptr)
    return std::nullopt;
  BlockState state = block->defaultState();
  if (!hasBrackets || body.empty())
    return state;
  if (!state.isSchemaState())
    return std::nullopt;
  const StateDefinition &def = block->stateDefinition();
  while (!body.empty()) {
    const auto comma = body.find(',');
    const std::string_view entry = trimStateToken(body.substr(0, comma));
    const auto eq = entry.find('=');
    if (eq == std::string_view::npos)
      return std::nullopt;
    const std::string_view key = trimStateToken(entry.substr(0, eq));
    const std::string_view value = trimStateToken(entry.substr(eq + 1));
    if (key.empty() || value.empty())
      return std::nullopt;
    std::uint32_t nextVariant = 0;
    if (!def.with(state.variant(), key, value, nextVariant))
      return std::nullopt;
    state = BlockState::fromId(block->firstState() + nextVariant);
    if (comma == std::string_view::npos)
      break;
    body = trimStateToken(body.substr(comma + 1));
    if (body.empty())
      return std::nullopt;
  }
  return state;
}

StructureRotation toStructRotation(Rotation r) noexcept;

void placeJigsawTemplateInWorld(World &world, Pos origin, Rotation rotation,
                                const RichStructureTemplate &tpl,
                                bool keepJigsaws,
                                worldgen::LegacyRandomSource &placementRandom) {
  const StructureRotation srot = toStructRotation(rotation);
  const auto &paletteBlocks = selectRichPalette(tpl, origin, nullptr);
  for (const RichStructureBlock &pb : paletteBlocks) {
    if (pb.state.is(Blocks::STRUCTURE_VOID))
      continue;
    const Pos pLocal =
        structureTransformPos(pb.pos, StructureMirror::None, srot);
    const Pos dstPos{origin.x + pLocal.x, origin.y + pLocal.y,
                     origin.z + pLocal.z};
    BlockState pState = pb.state;
    const nbt::Tag *beNbt =
        (pb.nbt && pb.nbt->isCompound()) ? &*pb.nbt : nullptr;

    // Matches StructureTemplate.processBlockInfos -> JigsawReplacementProcessor.processBlock
    // (JigsawReplacementProcessor.java:38-57, StructureTemplate.java:278-285):
    // process before rotating/writing blocks; retain missing-NBT jigsaw as-is;
    // skip destination block completely if final_state fails to parse or is
    // minecraft:structure_void.
    if (!keepJigsaws && pState.is(Blocks::JIGSAW)) {
      if (beNbt != nullptr) {
        const std::string pFinal(
            nbt_util::getString(*beNbt, "final_state")
                .value_or(JigsawBlockEntity::kDefaultFinalState));
        const auto parsed = parseStrictJigsawFinalState(pFinal);
        if (!parsed.has_value() || parsed->is(Blocks::STRUCTURE_VOID))
          continue;
        pState = *parsed;
        beNbt = nullptr;
      }
    }
    pState = blockTransformApply(pState, Mirror::None, rotation);

    // Matches StructureTemplate.placeInWorld (StructureTemplate.java:286-306):
    // barrier-first placement with skip-side-effects flag 820 before NBT blocks
    // so replacing an existing container does not spill its old inventory.
    if (beNbt != nullptr) {
      world.setBlock(dstPos, Blocks::BARRIER.defaultState(), 820);
    }
    if (world.setBlock(dstPos, pState, 2) && beNbt != nullptr) {
      placeBlockEntityFromStructureNbt(world, dstPos, pState, *beNbt,
                                       &placementRandom);
    }
  }
  for (const RichStructureEntity &pe : tpl.entities) {
    spawnEntityFromStructureEntry(world, origin, tpl.size, pe,
                                  StructureMirror::None, srot, false);
  }
}

void collectElementLocations(const worldgen::StructurePoolElement &el,
                             std::vector<std::string> &out) {
  switch (el.kind) {
  case worldgen::StructurePoolElement::Kind::Single:
  case worldgen::StructurePoolElement::Kind::LegacySingle:
    if (!el.location.empty())
      out.push_back(el.location);
    break;
  case worldgen::StructurePoolElement::Kind::List:
    for (const auto &child : el.children)
      collectElementLocations(child, out);
    break;
  case worldgen::StructurePoolElement::Kind::Empty:
  case worldgen::StructurePoolElement::Kind::Feature:
    break;
  }
}

bool resolveElementTemplates(const World &world,
                             const worldgen::StructurePoolElement &el,
                             std::vector<RichStructureTemplate> &out) {
  std::vector<std::string> locs;
  collectElementLocations(el, locs);
  if (locs.empty())
    return false;
  out.clear();
  out.reserve(locs.size());
  for (const std::string &loc : locs) {
    auto tpl = resolvePoolElementTemplate(world, loc);
    if (!tpl || tpl->palettes.empty())
      return false;
    out.push_back(std::move(*tpl));
  }
  return !out.empty();
}

StructureRotation toStructRotation(Rotation r) noexcept {
  switch (r) {
  case Rotation::Clockwise90:
    return StructureRotation::Clockwise90;
  case Rotation::Clockwise180:
    return StructureRotation::Clockwise180;
  case Rotation::Counterclockwise90:
    return StructureRotation::Counterclockwise90;
  case Rotation::None:
    break;
  }
  return StructureRotation::None;
}

struct PieceBounds {
  int minX = 0, minY = 0, minZ = 0;
  int maxX = 0, maxY = 0, maxZ = 0;
  bool intersects(const PieceBounds &o) const noexcept {
    return maxX >= o.minX && minX <= o.maxX && maxY >= o.minY &&
           minY <= o.maxY && maxZ >= o.minZ && minZ <= o.maxZ;
  }
};

PieceBounds computeRotatedPieceBounds(Pos anchor, Pos size, Rotation rot) {
  const int sx = (std::max)(1, size.x) - 1;
  const int sy = (std::max)(1, size.y) - 1;
  const int sz = (std::max)(1, size.z) - 1;
  const StructureRotation srot = toStructRotation(rot);
  const Pos c0 = structureTransformPos({0, 0, 0}, StructureMirror::None, srot);
  const Pos c1 =
      structureTransformPos({sx, sy, sz}, StructureMirror::None, srot);
  return {
      anchor.x + (std::min)(c0.x, c1.x), anchor.y + (std::min)(c0.y, c1.y),
      anchor.z + (std::min)(c0.z, c1.z), anchor.x + (std::max)(c0.x, c1.x),
      anchor.y + (std::max)(c0.y, c1.y), anchor.z + (std::max)(c0.z, c1.z)};
}

PieceBounds computeCombinedPieceBounds(
    Pos anchor, const std::vector<RichStructureTemplate> &templates,
    Rotation rot) {
  PieceBounds combined =
      computeRotatedPieceBounds(anchor, templates.front().size, rot);
  for (std::size_t i = 1; i < templates.size(); ++i) {
    const PieceBounds childBox =
        computeRotatedPieceBounds(anchor, templates[i].size, rot);
    combined.minX = (std::min)(combined.minX, childBox.minX);
    combined.minY = (std::min)(combined.minY, childBox.minY);
    combined.minZ = (std::min)(combined.minZ, childBox.minZ);
    combined.maxX = (std::max)(combined.maxX, childBox.maxX);
    combined.maxY = (std::max)(combined.maxY, childBox.maxY);
    combined.maxZ = (std::max)(combined.maxZ, childBox.maxZ);
  }
  return combined;
}

} // namespace

bool JigsawBlockEntity::generate(World &world, Pos pos, int levels,
                                 bool keepJigsaws) {
  if (levels < 0 || pool.empty() || pool == kEmptyId)
    return false;

  const BlockState liveState = world.getBlock(pos);
  const BlockState &opState =
      liveState.is(Blocks::JIGSAW) ? liveState : cachedState;
  const Pos startPosition = pos.relative(frontFacing(opState));
  worldgen::LegacyRandomSource placementRandom(
      createStructurePlacementSeed(0));

  if (auto startPool = resolveWorldTemplatePool(world, pool)) {
    // 对齐 `JigsawBlockEntity.generate` -> `JigsawPlacement.generateJigsaw` ->
    // `JigsawPlacement.addPieces` + `ListPoolElement` (ListPoolElement.java:53-92):
    // 1. 允许 `levels == 0`（仍放置根拼图件）；
    // 2. 保持 ListPoolElement 为单个池条目（单一权重），仅从首个子模板读连接器、
    //    合并所有子模板包围盒，并在同一锚点放置所有子模板；
    // 3. `keepJigsaws == false` 在写入方块前执行 JigsawReplacementProcessor，
    //    绝不替换操作者方块自身。
    struct GeneratedPiece {
      Pos origin{};
      Rotation rotation = Rotation::None;
      std::vector<RichStructureTemplate> templates;
      PieceBounds box{};
      std::vector<PieceBounds> insideChildrenBoxes;
    };
    struct PendingPiece {
      std::size_t pieceIdx = 0;
      int depth = 0;
      int placementPriority = 0;
    };

    auto shuffledJigsawsOf = [&](const RichStructureTemplate &tpl, Pos origin) {
      std::vector<RichStructureBlock> jigsaws;
      for (const RichStructureBlock &blk :
           selectRichPalette(tpl, origin, nullptr)) {
        if (blk.state.is(Blocks::JIGSAW) && blk.nbt && blk.nbt->isCompound())
          jigsaws.push_back(blk);
      }
      for (std::size_t i = jigsaws.size(); i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(
            world.random.nextInt(static_cast<int>(i)));
        std::swap(jigsaws[i - 1], jigsaws[j]);
      }
      std::stable_sort(
          jigsaws.begin(), jigsaws.end(),
          [](const RichStructureBlock &a, const RichStructureBlock &b) {
            const int pa = static_cast<int>(
                nbt_util::getInt(*a.nbt, "selection_priority").value_or(0));
            const int pb = static_cast<int>(
                nbt_util::getInt(*b.nbt, "selection_priority").value_or(0));
            return pa > pb;
          });
      return jigsaws;
    };

    // 1. 随机选择中心旋转与起始池元素（`Rotation.getRandom` + `centerPool.getRandomTemplate`）。
    constexpr std::array<Rotation, 4> kAllRotations = {
        Rotation::None, Rotation::Clockwise90, Rotation::Clockwise180,
        Rotation::Counterclockwise90};
    const Rotation centerRotation =
        kAllRotations[static_cast<std::size_t>(world.random.nextInt(4))];

    int startTotalWeight = 0;
    for (const auto &we : startPool->elements)
      startTotalWeight += (std::max)(1, we.weight);
    if (startTotalWeight <= 0)
      return false;
    int startPick = world.random.nextInt(startTotalWeight);
    const worldgen::StructurePoolElement *centerElement = nullptr;
    for (const auto &we : startPool->elements) {
      startPick -= (std::max)(1, we.weight);
      if (startPick < 0) {
        centerElement = &we.element;
        break;
      }
    }
    if (!centerElement ||
        centerElement->kind == worldgen::StructurePoolElement::Kind::Empty) {
      return false;
    }
    std::vector<RichStructureTemplate> centerTemplates;
    if (!resolveElementTemplates(world, *centerElement, centerTemplates))
      return false;

    // 2. `getRandomNamedJigsaw`：仅按名称 `target` 在起始件首模板内寻找锚点拼图方块。
    const auto centerJigsaws =
        shuffledJigsawsOf(centerTemplates.front(), startPosition);
    const RichStructureBlock *anchorBlk = nullptr;
    for (const RichStructureBlock &blk : centerJigsaws) {
      const std::string_view jName =
          nbt_util::getString(*blk.nbt, "name").value_or(kEmptyId);
      if (jName == target) {
        anchorBlk = &blk;
        break;
      }
    }
    if (!anchorBlk)
      return false;

    const StructureRotation centerSRot = toStructRotation(centerRotation);
    const Pos localAnchor = structureTransformPos(
        anchorBlk->pos, StructureMirror::None, centerSRot);
    const Pos adjustedPos{startPosition.x - localAnchor.x,
                          startPosition.y - localAnchor.y,
                          startPosition.z - localAnchor.z};
    const PieceBounds centerBox = computeCombinedPieceBounds(
        adjustedPos, centerTemplates, centerRotation);

    std::vector<GeneratedPiece> pieces;
    pieces.push_back(GeneratedPiece{adjustedPos, centerRotation,
                                    std::move(centerTemplates), centerBox, {}});

    // 3. `maxDepth > 0` 时按正常拼图展开规则扩展子件。
    if (levels > 0) {
      const int centerX = (centerBox.minX + centerBox.maxX) / 2;
      const int centerY = adjustedPos.y + localAnchor.y;
      const int centerZ = (centerBox.minZ + centerBox.maxZ) / 2;
      const PieceBounds maxBox{
          centerX - 128, (std::max)(centerY - 128, world.minY()), centerZ - 128,
          centerX + 128, (std::min)(centerY + 128, world.maxY() - 1),
          centerZ + 128};

      std::vector<PendingPiece> worklist;
      worklist.push_back({0, 0, 0});

      auto appendPoolElements =
          [&](const worldgen::StructureTemplatePool &p,
              std::vector<std::optional<worldgen::StructurePoolElement>> &out) {
            std::vector<
                std::pair<int, std::optional<worldgen::StructurePoolElement>>>
                weighted;
            for (const auto &we : p.elements) {
              if (we.element.kind ==
                  worldgen::StructurePoolElement::Kind::Empty) {
                weighted.emplace_back((std::max)(1, we.weight), std::nullopt);
                continue;
              }
              weighted.emplace_back((std::max)(1, we.weight), we.element);
            }
            while (!weighted.empty()) {
              int total = 0;
              for (const auto &[w, _] : weighted)
                total += w;
              int pick = world.random.nextInt(total);
              std::size_t chosen = 0;
              for (std::size_t i = 0; i < weighted.size(); ++i) {
                pick -= weighted[i].first;
                if (pick < 0) {
                  chosen = i;
                  break;
                }
              }
              out.push_back(std::move(weighted[chosen].second));
              weighted.erase(weighted.begin() +
                             static_cast<std::ptrdiff_t>(chosen));
            }
          };

      while (!worklist.empty()) {
        // 按 `placementPriority` 降序、同优先级 FIFO 弹出（对应 `SequencedPriorityIterator`）。
        std::size_t bestIdx = 0;
        for (std::size_t i = 1; i < worklist.size(); ++i) {
          if (worklist[i].placementPriority >
              worklist[bestIdx].placementPriority) {
            bestIdx = i;
          }
        }
        const PendingPiece cur = worklist[bestIdx];
        worklist.erase(worklist.begin() + static_cast<std::ptrdiff_t>(bestIdx));

        const Pos srcOrigin = pieces[cur.pieceIdx].origin;
        const Rotation srcRot = pieces[cur.pieceIdx].rotation;
        const StructureRotation srcSRot = toStructRotation(srcRot);
        const PieceBounds srcBox = pieces[cur.pieceIdx].box;
        const auto srcJigsaws =
            shuffledJigsawsOf(pieces[cur.pieceIdx].templates.front(), srcOrigin);

        for (const RichStructureBlock &srcBlk : srcJigsaws) {
          const std::string srcPoolId(
              nbt_util::getString(*srcBlk.nbt, "pool").value_or(kEmptyId));
          if (srcPoolId.empty() || srcPoolId == kEmptyId)
            continue;
          auto tgtPool = resolveWorldTemplatePool(world, srcPoolId);
          if (!tgtPool)
            continue;

          const BlockState srcState =
              blockTransformApply(srcBlk.state, Mirror::None, srcRot);
          const Pos srcLocal = structureTransformPos(
              srcBlk.pos, StructureMirror::None, srcSRot);
          const Pos srcWorldPos{srcOrigin.x + srcLocal.x,
                                srcOrigin.y + srcLocal.y,
                                srcOrigin.z + srcLocal.z};
          const Pos targetWorldPos =
              srcWorldPos.relative(frontFacing(srcState));
          const std::string srcTarget(
              nbt_util::getString(*srcBlk.nbt, "target").value_or(kEmptyId));
          const JigsawJointType srcFallback = defaultJointType(srcState);
          const auto srcJointName = nbt_util::getString(*srcBlk.nbt, "joint");
          const JigsawJointType srcJoint =
              srcJointName ? jigsawJointTypeFromName(*srcJointName, srcFallback)
                           : srcFallback;
          const int srcPlacementPriority = static_cast<int>(
              nbt_util::getInt(*srcBlk.nbt, "placement_priority").value_or(0));

          const bool attachInsideSource =
              targetWorldPos.x >= srcBox.minX &&
              targetWorldPos.x <= srcBox.maxX &&
              targetWorldPos.y >= srcBox.minY &&
              targetWorldPos.y <= srcBox.maxY &&
              targetWorldPos.z >= srcBox.minZ &&
              targetWorldPos.z <= srcBox.maxZ;

          std::vector<std::optional<worldgen::StructurePoolElement>> candidates;
          if (cur.depth != levels)
            appendPoolElements(*tgtPool, candidates);
          if (!tgtPool->fallback.empty() && tgtPool->fallback != kEmptyId) {
            if (auto fbPool = resolveWorldTemplatePool(world, tgtPool->fallback))
              appendPoolElements(*fbPool, candidates);
          }

          std::array<Rotation, 4> rotations = kAllRotations;
          for (int i = 3; i > 0; --i) {
            const int j = world.random.nextInt(i + 1);
            std::swap(rotations[static_cast<std::size_t>(i)],
                      rotations[static_cast<std::size_t>(j)]);
          }

          bool attached = false;
          for (const auto &maybeElem : candidates) {
            if (!maybeElem.has_value())
              break; // EmptyPoolElement 终止该连接器尝试。
            std::vector<RichStructureTemplate> elemTemplates;
            if (!resolveElementTemplates(world, *maybeElem, elemTemplates))
              continue;

            for (Rotation rot : rotations) {
              const StructureRotation srot = toStructRotation(rot);
              const auto tgtJigsaws =
                  shuffledJigsawsOf(elemTemplates.front(), {0, 0, 0});
              for (const RichStructureBlock &blk : tgtJigsaws) {
                const BlockState tgtState =
                    blockTransformApply(blk.state, Mirror::None, rot);
                const std::string_view tgtName =
                    nbt_util::getString(*blk.nbt, "name").value_or(kEmptyId);
                if (!jigsawJointMatches(srcState, srcJoint, srcTarget, tgtState,
                                        tgtName)) {
                  continue;
                }
                const Pos tgtLocalPos = structureTransformPos(
                    blk.pos, StructureMirror::None, srot);
                const Pos anchor{targetWorldPos.x - tgtLocalPos.x,
                                 targetWorldPos.y - tgtLocalPos.y,
                                 targetWorldPos.z - tgtLocalPos.z};
                const PieceBounds pieceBox =
                    computeCombinedPieceBounds(anchor, elemTemplates, rot);

                bool fits = true;
                if (attachInsideSource) {
                  if (pieceBox.minX < srcBox.minX ||
                      pieceBox.maxX > srcBox.maxX ||
                      pieceBox.minY < srcBox.minY ||
                      pieceBox.maxY > srcBox.maxY ||
                      pieceBox.minZ < srcBox.minZ ||
                      pieceBox.maxZ > srcBox.maxZ) {
                    fits = false;
                  }
                  for (const PieceBounds &existing :
                       pieces[cur.pieceIdx].insideChildrenBoxes) {
                    if (pieceBox.intersects(existing)) {
                      fits = false;
                      break;
                    }
                  }
                } else {
                  if (pieceBox.minX < maxBox.minX ||
                      pieceBox.maxX > maxBox.maxX ||
                      pieceBox.minY < maxBox.minY ||
                      pieceBox.maxY > maxBox.maxY ||
                      pieceBox.minZ < maxBox.minZ ||
                      pieceBox.maxZ > maxBox.maxZ) {
                    fits = false;
                  }
                  for (const GeneratedPiece &existing : pieces) {
                    if (pieceBox.intersects(existing.box)) {
                      fits = false;
                      break;
                    }
                  }
                }
                if (!fits)
                  continue;

                if (attachInsideSource)
                  pieces[cur.pieceIdx].insideChildrenBoxes.push_back(pieceBox);
                const std::size_t newIdx = pieces.size();
                pieces.push_back(GeneratedPiece{anchor, rot,
                                                std::move(elemTemplates),
                                                pieceBox, {}});
                if (cur.depth + 1 <= levels) {
                  worklist.push_back(
                      {newIdx, cur.depth + 1, srcPlacementPriority});
                }
                attached = true;
                break;
              }
              if (attached)
                break;
            }
            if (attached)
              break;
          }
        }
      }
    }

    // 4. 放置全部生成件；ListPoolElement 在同一锚点依次放置所有子模板。
    for (const GeneratedPiece &piece : pieces) {
      for (const RichStructureTemplate &tpl : piece.templates) {
        placeJigsawTemplateInWorld(world, piece.origin, piece.rotation, tpl,
                                   keepJigsaws, placementRandom);
      }
    }
    return true;
  }

  // 回退路径：pool 未命中模板池 JSON / WorldgenRegistries 时，与直接模板名放置兼容；
  // 同样允许 `levels == 0`，且在写入前执行 JigsawReplacementProcessor 与 barrier-first 放置。
  if (auto fallbackTpl = resolvePoolElementTemplate(world, pool);
      fallbackTpl && !fallbackTpl->palettes.empty()) {
    placeJigsawTemplateInWorld(world, startPosition, Rotation::None,
                               *fallbackTpl, keepJigsaws, placementRandom);
    return true;
  }
  return false;
}

std::shared_ptr<JigsawBlockEntity> jigsawEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<JigsawBlockEntity>(pos);
}

namespace storage_detail {

std::shared_ptr<BlockEntity> createJigsaw(Pos pos, const BlockState &state) {
  auto be = std::make_shared<JigsawBlockEntity>(pos, state);
  be->cachedState = state;
  return be;
}

void jigsawSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &j = static_cast<const JigsawBlockEntity &>(be);
  nbt_util::putTag(out, "name", nbt_util::strTag(j.name));
  nbt_util::putTag(out, "target", nbt_util::strTag(j.target));
  nbt_util::putTag(out, "pool", nbt_util::strTag(j.pool));
  nbt_util::putTag(out, "final_state", nbt_util::strTag(j.finalState));
  nbt_util::putTag(out, "joint",
                   nbt_util::strTag(jigsawJointTypeName(j.joint)));
  nbt_util::putTag(out, "placement_priority",
                   nbt_util::int32Tag(j.placementPriority));
  nbt_util::putTag(out, "selection_priority",
                   nbt_util::int32Tag(j.selectionPriority));
}

void jigsawLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &j = static_cast<JigsawBlockEntity &>(be);
  j.name = std::string(nbt_util::getString(in, "name")
                           .value_or(JigsawBlockEntity::kEmptyId));
  j.target = std::string(nbt_util::getString(in, "target")
                             .value_or(JigsawBlockEntity::kEmptyId));
  j.pool = std::string(nbt_util::getString(in, "pool")
                           .value_or(JigsawBlockEntity::kEmptyId));
  j.finalState = std::string(nbt_util::getString(in, "final_state")
                                 .value_or(JigsawBlockEntity::kDefaultFinalState));
  const JigsawJointType fallback =
      JigsawBlockEntity::defaultJointType(be.cachedState);
  if (const auto jointName = nbt_util::getString(in, "joint")) {
    j.joint = jigsawJointTypeFromName(*jointName, fallback);
  } else {
    j.joint = fallback;
  }
  j.placementPriority = nbt_util::getInt(in, "placement_priority").value_or(0);
  j.selectionPriority = nbt_util::getInt(in, "selection_priority").value_or(0);
}

bool jigsawBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // getUpdateTag = saveCustomOnly（7 个字段全部同步）。
  jigsawSave(be, out);
  return true;
}

} // namespace storage_detail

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
