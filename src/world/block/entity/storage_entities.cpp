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

LivingEntity *explosionBlockIndirectSource(World &world,
                                           const ExplosionHitContext &ctx);
void defaultExplosionDestroy(World &world, Pos pos, const BlockState &state,
                             const ExplosionHitContext &ctx);
namespace storage_detail {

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

} // namespace storage_detail
using namespace storage_detail;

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
namespace storage_detail {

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
    if (book.components->has(ComponentId::WrittenBookContent) ||
        book.components->has(ComponentId::WritableBookContent)) {
      return true;
    }
  }
  return book.is(Items::WRITABLE_BOOK) || book.is(Items::WRITTEN_BOOK);
}

int LecternBlockEntity::pageCountOf(const ItemStack &stack) {
  // `getPageCount`：优先 `written_book_content.pages.size()`，否则 `writable_book_content`。
  if (stack.empty() || !stack.components)
    return 0;
  if (const auto *wb = stack.components->get<ComponentId::WrittenBookContent>())
    return static_cast<int>(wb->pages.size());
  if (const auto *wr = stack.components->get<ComponentId::WritableBookContent>();
      wr && !wr->pages.empty())
    return static_cast<int>(wr->pages.size());
  for (ComponentId cid :
       {ComponentId::WrittenBookContent, ComponentId::WritableBookContent}) {
    const nbt::Tag *tag = stack.components->getExtra(cid);
    if (!tag)
      continue;
    if (const nbt::Tag *pages = tag->get("pages"); pages && pages->isList())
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

  if (const auto *wb = stack.components->get<ComponentId::WrittenBookContent>();
      wb && !wb->resolved) {
    WrittenBookContent content = *wb;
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
  const auto *wb = book.components
                       ? book.components->get<ComponentId::WrittenBookContent>()
                       : nullptr;
  if (book.empty() || !wb || wb->resolved) {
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
    if (const nbt::Tag *jp = stack.components->getExtra(ComponentId::JukeboxPlayable)) {
      // `JukeboxSong.CODEC` 是 `RegistryFixedCodec`：写盘直接是资源位置字符串。
      std::string rawId;
      if (jp->isString()) {
        rawId = jp->asString();
      } else if (const nbt::Tag *song = jp->get("song");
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


} // namespace tuff
