#include "tuff/world/block/entity/storage_entities.hpp"

#include "tuff/core/codec.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "storage_entities_detail.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff {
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
  switch (tag.type) {
  case 0:
    return false;
  case 8:
    return !tag.text.empty();
  case 10: {
    const nbt::Tag *text = tag.get("text");
    if (text && text->type == 8)
      return !text->text.empty();
    for (std::string_view key :
         {"translate", "keybind", "nbt", "selector", "score", "entity"}) {
      if (tag.get(std::string(key)))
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
  int lengthInSeconds;
  int comparatorOutput;
  int registryId;
};
constexpr std::array<JukeboxSongInfo, 21> kJukeboxSongs{{
    {"minecraft:13", 178, 1, 1},
    {"minecraft:cat", 185, 2, 4},
    {"minecraft:blocks", 345, 3, 3},
    {"minecraft:chirp", 185, 4, 5},
    {"minecraft:far", 174, 5, 8},
    {"minecraft:mall", 197, 6, 10},
    {"minecraft:mellohi", 96, 7, 11},
    {"minecraft:stal", 150, 8, 16},
    {"minecraft:strad", 188, 9, 17},
    {"minecraft:ward", 251, 10, 20},
    {"minecraft:11", 71, 11, 0},
    {"minecraft:wait", 238, 12, 19},
    {"minecraft:pigstep", 149, 13, 13},
    {"minecraft:otherside", 195, 14, 12},
    {"minecraft:5", 178, 15, 2},
    {"minecraft:relic", 218, 14, 15},
    {"minecraft:precipice", 299, 13, 14},
    {"minecraft:creator", 176, 12, 6},
    {"minecraft:creator_music_box", 73, 11, 7},
    {"minecraft:tears", 175, 10, 18},
    {"minecraft:lava_chicken", 134, 9, 9},
}};

const JukeboxSongInfo *findJukeboxSong(std::string_view id) {
  for (const JukeboxSongInfo &song : kJukeboxSongs) {
    if (song.id == id)
      return &song;
  }
  return nullptr;
}

// `JukeboxSong.lengthInTicks()` = Mth.ceil(lengthInSeconds * 20.0F)。
int jukeboxLengthInTicks(const JukeboxSongInfo &song) {
  return static_cast<int>(
      std::ceil(static_cast<float>(song.lengthInSeconds) * 20.0f));
}

// `JukeboxSong.hasFinished(ticks)` = ticks >= lengthInTicks() + 20。
int jukeboxSongEndTicks(const JukeboxSongInfo &song) {
  return jukeboxLengthInTicks(song) + 20;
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
}

nbt::Tag encodeItemsList(const std::vector<ItemStack> &items) {
  nbt::Tag list;
  list.type = 9;
  list.listElementType = 10;
  for (std::size_t slot = 0; slot < items.size(); ++slot) {
    const ItemStack &stack = items[slot];
    if (stack.empty())
      continue;
    nbt::Tag entry = encodeItemStackNbt(stack, true);
    // ItemStackWithSlot.CODEC：Slot 是 UNSIGNED_BYTE，缺省 0。
    entry.type = 10;
    if (auto it = entry.compound.find("Slot"); it != entry.compound.end()) {
      it->second = nbt::Tag{};
      it->second.type = 1;
      it->second.number = static_cast<std::int8_t>(slot);
    } else {
      entry.compoundOrder.push_back("Slot");
      nbt::Tag slotTag;
      slotTag.type = 1;
      slotTag.number = static_cast<std::int8_t>(slot);
      entry.compound.emplace("Slot", std::move(slotTag));
    }
    list.list.push_back(std::move(entry));
  }
  return list;
}

void decodeItemsList(const nbt::Tag &in, std::vector<ItemStack> &items) {
  for (ItemStack &stack : items)
    stack = {};
  const nbt::Tag *list = in.get("Items");
  if (!list || list->type != 9)
    return;
  for (const nbt::Tag &entry : list->list) {
    if (entry.type != 10)
      continue;
    const nbt::Tag *slotTag = entry.get("Slot");
    if (!slotTag || slotTag->type < 1 || slotTag->type > 4)
      continue;
    const int slot =
        slotTag->type == 1
            ? static_cast<int>(static_cast<std::uint8_t>(slotTag->number))
            : static_cast<int>(slotTag->number);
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
  if (tag.type != 10)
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
    nbt::Tag line;
    line.type = 8;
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

bool SignTextData::hasMessage() const {
  for (const nbt::Tag &line : messages) {
    if (tagHasText(line))
      return true;
  }
  return false;
}

SignTextData SignTextData::fromTag(const nbt::Tag &tag) {
  SignTextData text;
  if (tag.type != 10) {
    text.rawFallback = tag;
    return text;
  }
  text.present = true;
  const nbt::Tag *messagesTag = tag.get("messages");
  // `LINES_CODEC` 用 `Util.fixedSize(input, 4)`：不足或超出 4 项时整个 Codec 失败。
  // 原版会因此丢弃该方块实体；本实现不丢数据，整棵保留并原样回写。
  if (!messagesTag || messagesTag->type != 9 || messagesTag->list.size() != 4) {
    text.rawFallback = tag;
    return text;
  }
  for (int i = 0; i < kLines; ++i)
    text.messages[static_cast<std::size_t>(i)] =
        messagesTag->list[static_cast<std::size_t>(i)];
  if (const nbt::Tag *filtered = tag.get("filtered_messages");
      filtered && filtered->type == 9 && filtered->list.size() == 4) {
    for (int i = 0; i < kLines; ++i)
      text.filteredMessages[static_cast<std::size_t>(i)] =
          filtered->list[static_cast<std::size_t>(i)];
  } else {
    text.filteredMessages = text.messages;
  }
  if (const nbt::Tag *color = tag.get("color");
      color && color->type == 8 && !color->text.empty()) {
    text.color = color->text;
    text.hasExplicitColor = true;
  }
  text.hasExplicitGlowing = tag.get("has_glowing_text") != nullptr;
  text.hasGlowingText = nbt_util::getBool(tag, "has_glowing_text").value_or(false);
  return text;
}

nbt::Tag SignTextData::toTag() const {
  if (rawFallback)
    return *rawFallback;
  nbt::Tag out;
  out.type = 10;
  // `LINES_CODEC` 的元素类型是 `ComponentSerialization.CODEC`：既可以编码成
  // TAG_String（纯文本），也可以编码成 TAG_Compound（带样式）。NBT 的同质列表约束
  // 要求元素类型一致，因此统一按「有任何一个非字符串行就全用复合标签」处理。
  bool allStrings = true;
  for (const nbt::Tag &line : messages) {
    if (line.type != 8) {
      allStrings = false;
      break;
    }
  }
  const std::uint8_t elementType = allStrings ? 8 : 10;
  nbt::Tag messagesTag;
  messagesTag.type = 9;
  messagesTag.listElementType = elementType;
  for (const nbt::Tag &line : messages) {
    if (elementType == 8) {
      nbt::Tag entry;
      entry.type = 8;
      entry.text = line.text;
      messagesTag.list.push_back(std::move(entry));
    } else if (line.type == 10) {
      messagesTag.list.push_back(line);
    } else {
      nbt::Tag entry;
      entry.type = 10;
      if (line.type == 8 && !line.text.empty()) {
        nbt::Tag text;
        text.type = 8;
        text.text = line.text;
        entry.compoundOrder.push_back("text");
        entry.compound.emplace("text", std::move(text));
      }
      messagesTag.list.push_back(std::move(entry));
    }
  }
  nbt_util::putTag(out, "messages", std::move(messagesTag));
  if (filteredDiffers()) {
    nbt::Tag filtered;
    filtered.type = 9;
    filtered.listElementType = elementType;
    for (const nbt::Tag &line : filteredMessages) {
      if (elementType == 8) {
        nbt::Tag entry;
        entry.type = 8;
        entry.text = line.type == 8 ? line.text : std::string{};
        filtered.list.push_back(std::move(entry));
      } else if (line.type == 10) {
        filtered.list.push_back(line);
      } else {
        nbt::Tag entry;
        entry.type = 10;
        if (line.type == 8 && !line.text.empty()) {
          nbt::Tag text;
          text.type = 8;
          text.text = line.text;
          entry.compoundOrder.push_back("text");
          entry.compound.emplace("text", std::move(text));
        }
        filtered.list.push_back(std::move(entry));
      }
    }
    nbt_util::putTag(out, "filtered_messages", std::move(filtered));
  }
  nbt_util::putTag(out, "color", nbt_util::strTag(color));
  nbt_util::putTag(out, "has_glowing_text",
                   nbt_util::intTag(1, hasGlowingText ? 1 : 0));
  return out;
}

void SignTextData::setLiteralMessages(
    const std::array<std::string, kLines> &lines) {
  rawFallback.reset();
  present = true;
  for (int i = 0; i < kLines; ++i) {
    nbt::Tag tag;
    tag.type = 8;
    tag.text = lines[static_cast<std::size_t>(i)];
    messages[static_cast<std::size_t>(i)] = tag;
    filteredMessages[static_cast<std::size_t>(i)] = std::move(tag);
  }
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
        pages && pages->type == 9)
      return static_cast<int>(pages->list.size());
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
  return true;
}

void LecternBlockEntity::setBook(const ItemStack &stack) {
  book = stack;
  page = 0;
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
// JukeboxBlockEntity
// ===========================================================================
std::string JukeboxBlockEntity::songIdOf(const ItemStack &stack) {
  if (stack.empty())
    return {};
  if (stack.components) {
    const auto &extra = stack.components->extraComponents;
    if (auto it = extra.find("minecraft:jukebox_playable"); it != extra.end()) {
      // `JukeboxSong.CODEC` 是 `RegistryFixedCodec`：写盘直接是资源位置字符串。
      if (it->second.type == 8)
        return it->second.text;
      // 兼容 `{song: "..."}` 形态。
      if (const nbt::Tag *song = it->second.get("song"); song && song->type == 8)
        return song->text;
      return {};
    }
  }
  constexpr std::string_view kDiscPrefix = "minecraft:music_disc_";
  const std::string_view itemId = stack.id();
  if (itemId.starts_with(kDiscPrefix)) {
    const std::string candidate =
        "minecraft:" + std::string(itemId.substr(kDiscPrefix.size()));
    if (findJukeboxSong(candidate) != nullptr)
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
  songActive = !songIdOf(item).empty();
  ticksSinceSongStarted = 0;
}

int JukeboxBlockEntity::getComparatorOutput() const {
  // getComparatorOutput()：只看唱片对应的歌曲注册表项，不看播放进度（原版如此）。
  const std::string id = songIdOf(item);
  if (id.empty())
    return 0;
  const JukeboxSongInfo *song = findJukeboxSong(id);
  return song ? song->comparatorOutput : 0;
}

bool JukeboxBlockEntity::tickSong() {
  // JukeboxSongPlayer.tick：if (this.song != null) { ... }
  if (!songActive)
    return false;
  const std::string id = songIdOf(item);
  const JukeboxSongInfo *song = id.empty() ? nullptr : findJukeboxSong(id);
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
      seed && seed->type >= 1 && seed->type <= 4)
    lootTableSeed = static_cast<std::int64_t>(seed->number);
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
      seed && seed->type >= 1 && seed->type <= 4)
    lootTableSeed = static_cast<std::int64_t>(seed->number);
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
    nbt::Tag list;
    list.type = 9;
    list.listElementType = 10;
    for (const BannerPatternLayer &layer : banner.patterns) {
      nbt::Tag entry;
      entry.type = 10;
      // `BannerPatternLayers.Layer.CODEC`：pattern 是 holder（资源位置字符串），
      // color 是 DyeColor 名。
      nbt_util::putTag(entry, "pattern", nbt_util::strTag(layer.patternId));
      nbt_util::putTag(entry, "color", nbt_util::strTag(layer.color));
      list.list.push_back(std::move(entry));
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
    bool parsed = patterns->type == 9 && patterns->listElementType == 10;
    if (parsed) {
      std::vector<BannerPatternLayer> layers;
      for (const nbt::Tag &entry : patterns->list) {
        if (entry.type != 10) {
          parsed = false;
          break;
        }
        BannerPatternLayer layer;
        if (const nbt::Tag *pattern = entry.get("pattern")) {
          if (pattern->type == 8)
            layer.patternId = pattern->text;
          else if (const nbt::Tag *id = pattern->get("id");
                   id && id->type == 8)
            layer.patternId = id->text; // `Holder` 的 `{id: ...}` 编码。
        }
        if (const nbt::Tag *color = entry.get("color");
            color && color->type == 8)
          layer.color = color->text;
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
  nbt::Tag times;
  times.type = 11;
  times.ints.assign(campfire.cookingProgress.begin(),
                    campfire.cookingProgress.end());
  nbt_util::putTag(out, "CookingTimes", std::move(times));
  nbt::Tag totals;
  totals.type = 11;
  totals.ints.assign(campfire.cookingTime.begin(), campfire.cookingTime.end());
  nbt_util::putTag(out, "CookingTotalTimes", std::move(totals));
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
    if (!tag || tag->type != 11)
      return;
    const std::size_t count =
        std::min(target.size(), static_cast<std::size_t>(tag->ints.size()));
    for (std::size_t i = 0; i < count; ++i)
      target[i] = tag->ints[i];
  };
  loadIntArray("CookingTimes", campfire.cookingProgress);
  loadIntArray("CookingTotalTimes", campfire.cookingTime);
}

// --- Beehive -------------------------------------------------------------
void beehiveSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &hive = static_cast<const BeehiveBlockEntity &>(be);
  // `output.store("bees", LIST_CODEC, getBees())`：即使为空也写（listOf 的空列表）。
  nbt::Tag list;
  list.type = 9;
  list.listElementType = 10;
  list.list = hive.bees;
  nbt_util::putTag(out, "bees", std::move(list));
  // `output.storeNullable("flower_pos", BlockPos.CODEC, savedFlowerPos)`
  // `BlockPos.CODEC = Codec.INT_STREAM` → TAG_Int_Array[3]。
  if (hive.flowerPos) {
    nbt::Tag pos;
    pos.type = 11;
    pos.ints = {(*hive.flowerPos)[0], (*hive.flowerPos)[1],
                (*hive.flowerPos)[2]};
    nbt_util::putTag(out, "flower_pos", std::move(pos));
  }
}

void beehiveLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &hive = static_cast<BeehiveBlockEntity &>(be);
  hive.bees.clear();
  hive.flowerPos.reset();
  if (const nbt::Tag *bees = in.get("bees"); bees && bees->type == 9) {
    for (const nbt::Tag &entry : bees->list) {
      if (entry.type == 10)
        hive.bees.push_back(entry);
    }
  }
  if (const nbt::Tag *pos = in.get("flower_pos");
      pos && pos->type == 11 && pos->ints.size() >= 3)
    hive.flowerPos =
        std::array<int, 3>{pos->ints[0], pos->ints[1], pos->ints[2]};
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
      ticks && ticks->type >= 1 && ticks->type <= 4) {
    const std::int64_t value = ticks->number;
    const std::string id = JukeboxBlockEntity::songIdOf(jukebox.item);
    const JukeboxSongInfo *song = id.empty() ? nullptr : findJukeboxSong(id);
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
    nbt::Tag sherds;
    sherds.type = 9;
    sherds.listElementType = 8;
    // `ordered()` 把 empty 还原成 `minecraft:brick`；列表长度由最靠后的非空面决定
    //（Codec 的 sizeLimitedListOf 允许短于 4 的列表，`getItem(i)` 对越界下标返回 empty）。
    std::size_t last = 0;
    for (std::size_t i = 0; i < pot.sherds.size(); ++i) {
      if (!pot.sherds[i].empty() && pot.sherds[i] != "minecraft:brick")
        last = i + 1;
    }
    for (std::size_t i = 0; i < last; ++i) {
      nbt::Tag entry;
      entry.type = 8;
      entry.text = pot.sherds[i].empty() ? std::string("minecraft:brick")
                                         : pot.sherds[i];
      sherds.list.push_back(std::move(entry));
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
  if (const nbt::Tag *sherds = in.get("sherds"); sherds && sherds->type == 9) {
    pot.hasSherds = true;
    for (std::size_t i = 0;
         i < sherds->list.size() && i < pot.sherds.size(); ++i) {
      if (sherds->list[i].type == 8)
        pot.sherds[i] = sherds->list[i].text;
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
  // `if (!trySaveLootTable(output) && !item.isEmpty()) output.store("item", ...)`
  if (!brushable.trySaveLootTable(out) && !brushable.item.empty())
    nbt_util::putTag(out, "item", encodeItem(brushable.item));
  // `hit_direction`：Direction.LEGACY_ID_CODEC，TAG_Byte（0..5）。
  if (brushable.hitDirection) {
    nbt_util::putTag(
        out, "hit_direction",
        nbt_util::intTag(1, static_cast<std::int8_t>(*brushable.hitDirection)));
  }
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
      dir && dir->type >= 1 && dir->type <= 4 && dir->number >= 0 &&
      dir->number <= 5)
    brushable.hitDirection = static_cast<Direction>(dir->number);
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

bool bellAttemptToRing(World &world, Pos pos, const BlockState &state,
                       std::optional<Direction> direction) {
  auto bell = bellEntityAt(world, pos);
  if (!bell)
    return false;
  const Direction dir = direction.value_or(directionOf(state));
  bell->onHit(world, pos, state, dir);
  world.playSound("minecraft:block.bell.use", SoundSource::Blocks, pos, 2.0f,
                  1.0f);
  world.gameEvent(GameEventId::BlockChange, pos);
  return true;
}

void enderChestUpdateOpenCount(World &world, Pos pos, const BlockState &,
                               int delta) {
  auto ec = enderChestEntityAt(world, pos);
  if (!ec)
    return;
  const int previous = ec->openCount;
  ec->openCount = std::max(0, previous + delta);
  if (ec->openCount != previous) {
    // TODO: hook into per-player EnderChestContainer UI when implemented.
    world.blockEvent(pos, Blocks::ENDER_CHEST, 1, ec->openCount);
    if (previous == 0 && ec->openCount > 0) {
      world.gameEvent(GameEventId::ContainerOpen, pos);
    } else if (previous > 0 && ec->openCount == 0) {
      world.gameEvent(GameEventId::ContainerClose, pos);
    }
  }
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

// `JukeboxBlockEntity.preRemoveSideEffects`：`popOutTheItem()`
void jukeboxPreRemove(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, bool dropItems) {
  auto &jukebox = static_cast<JukeboxBlockEntity &>(be);
  const bool wasPlaying = jukebox.isPlaying();
  if (!dropItems) {
    jukebox.item = {};
    jukebox.stopSong();
    if (wasPlaying) {
      world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                      GameEventContext::of(state));
      world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
    }
    return;
  }
  if (jukebox.item.empty()) {
    jukebox.stopSong();
    if (wasPlaying) {
      world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                      GameEventContext::of(state));
      world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
    }
    return;
  }
  const Vec3 dropPos{pos.x + 0.5, pos.y + 1.01, pos.z + 0.5};
  const ItemStack popped = jukebox.item;
  jukebox.item = {};
  jukebox.stopSong();
  if (wasPlaying) {
    world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                    GameEventContext::of(state));
    world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
  }
  world.spawnItemAt(dropPos, popped);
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
    pot.item = {};
    return;
  }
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
  return pot ? pot->comparatorSignal() : 0;
}

// ===========================================================================
// 方块实体刻
// ===========================================================================
// `CampfireBlock.getTicker`（服务端分支）：
//   点燃 → `CampfireBlockEntity.cookTick`（需要 `CAMPFIRE_COOKING` 配方）
//   熄灭 → `CampfireBlockEntity.cooldownTick`
void campfireTickServer(World &world, Pos pos, const BlockState &state,
                        BlockEntity &be) {
  auto &campfire = static_cast<CampfireBlockEntity &>(be);
  if (litOf(state)) {
    // TODO(Batch 5)：`cookTick` 需要 `CampfireCookingRecipe`（含 `cookingTime()` 与
    // `assemble(input)`）。`RecipeKind::CampfireCooking` 尚未建模，且 `recipe.cpp` 的
    // JSON 解析属于本批次红线，因此烹饪循环保持未实现；这里只维持刻注册本身，
    // 不做任何伪造的进度推进。
    (void)world;
    (void)pos;
    (void)campfire;
    return;
  }
  if (campfire.cooldownTick())
    storageSetChanged(world, pos, BlockEntityType::Campfire);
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

// 推进 `BellBlockEntity.tick` 摇铃计时。
void bellTickServer(World &, Pos, const BlockState &, BlockEntity &be) {
  auto &bell = static_cast<BellBlockEntity &>(be);
  if (bell.shaking)
    ++bell.ticks;
  if (bell.ticks >= 50) {
    bell.shaking = false;
    bell.ticks = 0;
  }
  // TODO: raider detection / resonation / glowing effect once Raider entities exist.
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

bool bellTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                      int type, int data) {
  auto *bell = blockEntityCast<BellBlockEntity>(&be);
  if (!bell || type != 1 || data < 0 || data > 5)
    return false;
  bell->resonationTicks = 0;
  bell->clickDirection = static_cast<Direction>(data);
  bell->ticks = 0;
  bell->shaking = true;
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

} // namespace storage_detail

// ===========================================================================
// 方块交互（useItemOn / useWithoutItem）
// ===========================================================================
namespace {


const ItemStack *heldOf(const BlockUseContext &ctx) {
  return (ctx.heldItem && !ctx.heldItem->empty()) ? ctx.heldItem : nullptr;
}

// `SignBlock.getYRotationDegrees`：
//   StandingSignBlock → rotation(0..15) * 22.5F
//   WallSignBlock     → facing.toYRot() + 180.0F
// `SignBlockEntity.isFacingFrontText` 依赖它判定玩家看到的是正面还是背面。
float signYRotation(const BlockState &state) {
  if (state.hasProperty("rotation")) {
    return static_cast<float>(propertyValue(state, PropertyKind::Rotation, 0)) *
           22.5f;
  }
  float yRot = 0.0f;
  switch (directionOf(state, Direction::North)) {
  case Direction::South:
    yRot = 0.0f;
    break;
  case Direction::West:
    yRot = 90.0f;
    break;
  case Direction::North:
    yRot = 180.0f;
    break;
  case Direction::East:
    yRot = 270.0f;
    break;
  default:
    yRot = 0.0f;
    break;
  }
  return yRot + 180.0f;
}

// `Mth.degreesDifferenceAbs(signYRot, playerYRot) <= 90.0F`
bool signPlayerSeesFront(const BlockState &state, const BlockUseContext &ctx) {
  float delta = ctx.playerYaw - signYRotation(state);
  while (delta <= -180.0f)
    delta += 360.0f;
  while (delta > 180.0f)
    delta -= 360.0f;
  return std::fabs(delta) <= 90.0f;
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
  const std::string_view id = held->id();
  const bool isHoneycomb = id == "minecraft:honeycomb";
  const bool isGlowInk = id == "minecraft:glow_ink_sac";
  const bool isInk = id == "minecraft:ink_sac";
  const std::string dyeColor = dyeColorNameFromItem(id);
  if (!isHoneycomb && !isGlowInk && !isInk && dyeColor.empty())
    return false;
  // `SignBlock.useItemOn`：`hasApplicatorToUse && !sign.isWaxed()` 才继续。
  if (sign->isWaxed)
    return false;

  const bool isFront = signPlayerSeesFront(state, ctx);
  // `SignApplicator.canApplyToSign` 默认实现要求该面至少有一行文字。
  // 蜜脾覆写了 `tryApplyToSign` 但不覆写 `canApplyToSign`，所以**同样**要求有文字。
  if (!sign->text(isFront).hasMessage())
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
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, state));
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

// `SignBlock.useWithoutItem`：蜡封的告示牌拒绝编辑；未蜡封时进入编辑。
bool signUseWithoutItem(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  auto sign = signEntityAt(world, pos);
  if (!sign)
    return false;
  const bool isFront = signPlayerSeesFront(state, ctx);
  if (sign->isWaxed) {
    world.playSound(sign->type == BlockEntityType::HangingSign
                        ? "minecraft:block.hanging_sign.waxed_interact_fail"
                        : "minecraft:block.sign.waxed_interact_fail",
                    SoundSource::Blocks, pos, 1.0f, 1.0f);
    return true;
  }
  // `hasEditableText`：4 行必须全是空文本或纯文本 Component。
  for (const nbt::Tag &line : sign->text(isFront).messages) {
    if (line.type == 0 || line.type == 8)
      continue;
    if (line.type == 10) {
      const nbt::Tag *text = line.get("text");
      if (text && text->type == 8)
        continue;
    }
    return false;
  }
  // `openTextEdit` 需要 `ClientboundOpenSignEditorPacket` 与
  // `ServerboundSignUpdatePacket` 两个网络包，本引擎尚未实现。
  // TODO(Batch 5)：网络层的告示牌编辑往返（含 `playerWhoMayEdit` 的并发保护）。
  // 这里把「允许编辑」的判定做完整，但**不**伪造"已打开编辑界面"。
  (void)world;
  (void)pos;
  return true;
}

// -------------------------------------------------------------------------
// `JukeboxBlock.useItemOn` / `useWithoutItem`
// -------------------------------------------------------------------------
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
  // `JukeboxPlayable.tryInsertIntoJukebox`：物品必须带 `JUKEBOX_PLAYABLE` 组件。
  const std::string songId = JukeboxBlockEntity::songIdOf(*held);
  if (songId.empty())
    return false;
  // `jukebox.setTheItem(inserted)`：插入后立即播放（`jukeboxSongPlayer.play`）。
  ItemStack inserted = *held;
  inserted.count = 1;
  jukebox->item = inserted;
  // setTheItem -> jukeboxSongPlayer.play(level, song)（song != null 即开始播放）。
  jukebox->playSong();
  if (const JukeboxSongInfo *song = findJukeboxSong(songId)) {
    world.levelEvent(LevelEvents::SOUND_PLAY_JUKEBOX_SONG, pos,
                     song->registryId);
  }
  // `notifyItemChangedInJukebox(true)`：`setBlock(.., HAS_RECORD=true, 2)`
  world.setBlock(pos, state.with(PropertyKind::HasRecord, std::uint8_t{1}), 2);
  storageSetChanged(world, pos, BlockEntityType::Jukebox);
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
  // `popOutTheItem()`：从 `Vec3.atLowerCornerWithOffset(pos, 0.5, 1.01, 0.5)` 弹出。
  const Vec3 dropPos{pos.x + 0.5, pos.y + 1.01, pos.z + 0.5};
  const ItemStack popped = jukebox->item;
  const bool wasPlaying = jukebox->isPlaying();
  jukebox->item = {};
  jukebox->stopSong();
  if (wasPlaying) {
    world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                    GameEventContext::of(state));
    world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
  }
  world.spawnItemAt(dropPos, popped);
  world.setBlock(pos, state.with(PropertyKind::HasRecord, std::uint8_t{0}), 2);
  // `onSongChanged()`：`updateNeighborsAt(pos, block)`
  world.updateNeighborsAt(pos, BlockRef(state.block()));
  storageSetChanged(world, pos, BlockEntityType::Jukebox);
  return true;
}

// -------------------------------------------------------------------------
// `LecternBlock.useItemOn` / `useWithoutItem`
// -------------------------------------------------------------------------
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
  // `placeBook`：`lectern.setBook(book.consumeAndReturn(1, sourceEntity))`
  ItemStack book = *held;
  book.count = 1;
  lectern->setBook(book);
  // `resetBookState(sourceEntity, level, pos, state, true)`：
  // `setBlock(pos, state.setValue(POWERED,false).setValue(HAS_BOOK,true), 3)`
  const BlockState next = state.with(PropertyKind::HasBook, std::uint8_t{1})
                              .with(PropertyKind::Powered, std::uint8_t{0});
  world.setBlock(pos, next, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, next));
  // `updateBelow(level, pos, state)`
  world.updateNeighborsAt(pos.relative(Direction::Down), BlockRef(state.block()));
  storageSetChanged(world, pos, BlockEntityType::Lectern);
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
  // `openScreen` 需要 `LecternMenu`（DATA_PAGE 容器数据 + SLOT_BOOK）与
  // `ClientboundOpenScreenPacket`。本引擎的容器菜单只覆盖既有容器族。
  // TODO(Batch 5)：讲台菜单与翻页网络往返；翻页目前只能经 `LecternBlockEntity::setPage`
  // 由脚本/测试驱动。返回 true 只表示"方块消耗了这次交互"，不表示界面已打开。
  (void)world;
  (void)pos;
  (void)lectern;
  (void)ctx;
  return true;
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
  if (!shelf->items[static_cast<std::size_t>(slot)].empty())
    return false;
  // `addBook`：`bookshelfBlock.setItem(slot, itemStack.consumeAndReturn(1, player))`
  ItemStack book = *held;
  book.count = 1;
  shelf->items[static_cast<std::size_t>(slot)] = book;
  chiseledBookshelfUpdateState(world, pos, state, *shelf, slot);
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
  if (shelf->items[static_cast<std::size_t>(slot)].empty())
    return true; // 原版返回 CONSUME。
  // `removeBook`：`bookshelfBlock.removeItem(slot, 1)`，然后进玩家背包或丢出。
  // `BlockUseContext` 没有背包句柄，因此统一走 `player.drop`（散落到世界里），
  // 语义与原版"背包满则丢出"一致，不会丢失物品。
  const ItemStack retrieved = shelf->items[static_cast<std::size_t>(slot)];
  shelf->items[static_cast<std::size_t>(slot)] = {};
  chiseledBookshelfUpdateState(world, pos, state, *shelf, slot);
  if (!retrieved.empty())
    world.spawnItem(pos, retrieved);
  storageSetChanged(world, pos, BlockEntityType::ChiseledBookshelf);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity));
  return true;
}

// -------------------------------------------------------------------------
// `ShelfBlock.useItemOn`
// -------------------------------------------------------------------------
bool shelfUseItemOn(World &world, Pos pos, const BlockState &state,
                    const BlockUseContext &ctx) {
  auto shelf = shelfEntityAt(world, pos);
  if (!shelf)
    return false;
  // `ShelfBlock.getRows() == 1, getColumns() == 3`
  const int slot = hitSlotOf(ctx, state, 1, 3);
  if (slot < 0 || slot >= ShelfBlockEntity::kSlots)
    return false;
  if (propertyValue(state, PropertyKind::Powered, 0) != 0) {
    // `swapHotbar`：需要 `Player.getInventory().getSelectedSlot()` 与热键栏整排轮换。
    // BlockUseContext 不携带背包句柄。
    // TODO(Batch 5)：通电书架的整排交换（含 `SHELF_MULTI_SWAP` 音效）。
    // 返回 true 表示"方块处理了这次交互"，不伪造任何物品移动。
    return true;
  }
  // `swapSingleItem`：命中格与手持物品互换，被换下的物品进玩家背包（这里散落到世界）。
  ItemStack &slotStack = shelf->items[static_cast<std::size_t>(slot)];
  const ItemStack previous = slotStack;
  const ItemStack *held = heldOf(ctx);
  slotStack = held ? *held : ItemStack{};
  if (!slotStack.empty())
    slotStack.count = 1; // `getMaxStackSize() == 1`。
  if (!previous.empty())
    world.spawnItem(pos, previous);
  storageSetChanged(world, pos, BlockEntityType::Shelf);
  world.gameEvent(GameEventId::ItemInteractFinish, pos,
                  GameEventContext::of(state));
  if (held != nullptr && ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  const bool hadPrevious = !previous.empty();
  const bool hasHeld = held != nullptr && !held->empty();
  if (hadPrevious) {
    world.playSound(hasHeld ? "minecraft:block.shelf.single_swap"
                            : "minecraft:block.shelf.take_item",
                    SoundSource::Blocks, pos, 1.0f, 1.0f);
  } else if (hasHeld) {
    world.playSound("minecraft:block.shelf.place_item", SoundSource::Blocks,
                    pos, 1.0f, 1.0f);
  }
  return true;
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
    pot->wobble(world, pos, state, DecoratedPotWobbleStyle::Negative);
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(ctx.sourceEntity));
  }
  return true;
}

// -------------------------------------------------------------------------
// `BellBlock.useWithoutItem` / `isProperHit`
// -------------------------------------------------------------------------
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

bool bellUseWithoutItem(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  if (!bellIsProperHit(state, ctx.clickedFace, ctx.hitY))
    return false;
  return bellAttemptToRing(world, pos, state, ctx.clickedFace);
}

// -------------------------------------------------------------------------
// `CampfireBlock.useItemOn`
// -------------------------------------------------------------------------
bool campfireUseItemOn(World &world, Pos pos, const BlockState &state,
                       const BlockUseContext &ctx) {
  auto campfire = campfireEntityAt(world, pos);
  if (!campfire)
    return false;
  const ItemStack *held = heldOf(ctx);
  if (!held || !held->item())
    return false;
  // `level.recipeAccess().propertySet(CAMPFIRE_INPUT).test(itemInHand)`——
  // CAMPFIRE_INPUT 是「存在 campfire_cooking 配方」的输入集合。
  // TODO(Batch 5)：`RecipeKind::CampfireCooking` 尚未建模（`recipe.cpp` 的
  // `campfire_cooking` 仍走 deferred 分支，且该文件的 JSON 解析是本批次红线），
  // 因此无法判定输入是否可烤。这里**不**用"任何食物"之类近似判定冒充实现。
  (void)world;
  (void)pos;
  (void)state;
  (void)campfire;
  return false;
}

// -------------------------------------------------------------------------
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

void tickBrushableBlock(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  if (state.is(Blocks::SUSPICIOUS_SAND) || state.is(Blocks::SUSPICIOUS_GRAVEL))
    brushableBlockTick(world, pos, state, world.random);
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
    break;
  case BlockEntityType::Lectern:
    i.useItemOn = &lecternUseItemOn;
    i.useWithoutItem = &lecternUseWithoutItem;
    break;
  case BlockEntityType::ChiseledBookshelf:
    i.useItemOn = &chiseledBookshelfUseItemOn;
    i.useWithoutItem = &chiseledBookshelfUseWithoutItem;
    break;
  case BlockEntityType::Shelf:
    if (endsWith(name, "_shelf"))
      i.useItemOn = &shelfUseItemOn;
    break;
  case BlockEntityType::DecoratedPot:
    i.useItemOn = &decoratedPotUseItemOn;
    i.useWithoutItem = &decoratedPotUseWithoutItem;
    break;
  case BlockEntityType::Bell:
    i.useWithoutItem = &bellUseWithoutItem;
    break;
  case BlockEntityType::Campfire:
    i.useItemOn = &campfireUseItemOn;
    break;
  case BlockEntityType::BrushableBlock:
    i.useItemOn = &brushableUseItemOn;
    block.behaviours_.onPlace = &brushableBlockOnPlace;
    block.behaviours_.updateShape = &brushableBlockUpdateShape;
    block.behaviours_.tick = &brushableBlockTick;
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

} // namespace

void bindStorageAnalogOutput(Block &block) {
  auto &s = block.signalBehaviours_;
  switch (block.blockEntityType()) {
  case BlockEntityType::Lectern:
    s.getAnalogOutputSignal = &lecternBlockAnalogOutput;
    break;
  case BlockEntityType::Jukebox:
    s.getAnalogOutputSignal = &jukeboxBlockAnalogOutput;
    break;
  case BlockEntityType::ChiseledBookshelf:
    s.getAnalogOutputSignal = &chiseledBookshelfBlockAnalogOutput;
    break;
  case BlockEntityType::DecoratedPot:
    s.getAnalogOutputSignal = &decoratedPotBlockAnalogOutput;
    break;
  default:
    break;
  }
}

} // namespace detail
} // namespace tuff
