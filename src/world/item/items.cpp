#include "tuff/world/item/item.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>

namespace tuff {
namespace {

struct ItemRegistryStorage {
  std::vector<const Item *> byId;
  phmap::flat_hash_map<std::string, const Item *, AnkerlStringHash,
                       std::equal_to<>>
      byName;
};

ItemRegistryStorage &registryStorage() {
  static ItemRegistryStorage *storage = new ItemRegistryStorage();
  return *storage;
}

std::string canonicalId(std::string_view name) {
  if (name.empty())
    return {};
  if (name.find(':') != std::string_view::npos)
    return std::string(name);
  return std::string("minecraft:") + std::string(name);
}

std::shared_ptr<ItemComponentData> cloneOrCreateComponents(const ItemStack &s) {
  if (s.components)
    return std::make_shared<ItemComponentData>(*s.components);
  return std::make_shared<ItemComponentData>();
}

} // namespace

namespace detail {
std::span<const ToolRuleDef> allItemToolRules() noexcept;
std::size_t blockToItemEntryCount() noexcept;
void forEachBlockToItemEntry(
    void (*fn)(std::string_view blockName, const Item *item, void *ctx),
    void *ctx);
} // namespace detail

Item::Item(std::string name, ItemMetadata meta)
    : name_(std::move(name)), meta_(meta) {
  auto &storage = registryStorage();
  if (storage.byId.size() <= meta_.id)
    storage.byId.resize(meta_.id + 1, nullptr);
  storage.byId[meta_.id] = this;
  storage.byName.emplace(name_, this);
  detail::bindItemBehaviours(*this);
}

std::string_view Item::shortName() const noexcept {
  const auto colon = name_.find(':');
  return colon == std::string::npos ? std::string_view(name_)
                                    : std::string_view(name_).substr(colon + 1);
}

const Block *Item::primaryBlock() const {
  if (meta_.primaryBlockName.empty())
    return nullptr;
  const BlockState s = defaultState(std::string(meta_.primaryBlockName));
  if (s.name() != meta_.primaryBlockName)
    return nullptr;
  return &s.block();
}

const Block *Item::wallBlock() const {
  if (meta_.wallBlockName.empty())
    return nullptr;
  const BlockState s = defaultState(std::string(meta_.wallBlockName));
  if (s.name() != meta_.wallBlockName)
    return nullptr;
  return &s.block();
}

std::span<const ToolRuleDef> Item::toolRules() const {
  if (meta_.toolRuleCount == 0)
    return {};
  return detail::allItemToolRules().subspan(meta_.toolRuleOffset,
                                            meta_.toolRuleCount);
}

float Item::destroySpeed(const BlockState &state,
                         const WorldTagBundle *tags) const {
  const WorldTagBundle &bundle = tags ? *tags : *vanillaTagBundle();
  for (const ToolRuleDef &rule : toolRules()) {
    if (!rule.hasSpeed)
      continue;
    const bool matches =
        rule.isTag
            ? bundle.blocks.contains(rule.target, state.block().index())
                  .value_or(false)
            : (state.name() == rule.target);
    if (matches)
      return rule.speed;
  }
  return 1.0f;
}

bool Item::isCorrectToolForDrops(const BlockState &state,
                                 const WorldTagBundle *tags) const {
  const WorldTagBundle &bundle = tags ? *tags : *vanillaTagBundle();
  for (const ToolRuleDef &rule : toolRules()) {
    if (rule.correctForDrops < 0)
      continue;
    const bool matches =
        rule.isTag
            ? bundle.blocks.contains(rule.target, state.block().index())
                  .value_or(false)
            : (state.name() == rule.target);
    if (matches)
      return rule.correctForDrops != 0;
  }
  return false;
}

bool Item::hasTag(std::string_view tag) const {
  return itemHasTag(*this, tag).value_or(false);
}

bool ItemComponentData::operator==(const ItemComponentData &other) const {
  if (maxStackSize != other.maxStackSize || maxDamage != other.maxDamage ||
      damage != other.damage || unbreakable != other.unbreakable ||
      customName != other.customName || itemName != other.itemName ||
      repairCost != other.repairCost || enchantments != other.enchantments ||
      storedEnchantments != other.storedEnchantments ||
      blockState != other.blockState || potionId != other.potionId ||
      potionCustomColor != other.potionCustomColor ||
      potionCustomEffects != other.potionCustomEffects ||
      potionCustomName != other.potionCustomName ||
      dyedColor != other.dyedColor || containerItems != other.containerItems ||
      bundleContents != other.bundleContents ||
      chargedProjectiles != other.chargedProjectiles ||
      mapId != other.mapId || writableBookPages != other.writableBookPages ||
      writtenBookContent != other.writtenBookContent ||
      instrumentId != other.instrumentId ||
      lodestoneTracker != other.lodestoneTracker ||
      fireworkExplosion != other.fireworkExplosion ||
      fireworks != other.fireworks || useCooldown != other.useCooldown ||
      extraComponents.size() != other.extraComponents.size())
    return false;
  for (const auto &[k, v] : extraComponents) {
    auto it = other.extraComponents.find(k);
    if (it == other.extraComponents.end() || !nbt_util::tagsEqual(v, it->second))
      return false;
  }
  return true;
}

const Item &airItem() { return Items::AIR; }

const Item *itemByName(std::string_view name) {
  if (name.empty())
    return nullptr;
  const std::string key = canonicalId(name);
  const auto &m = registryStorage().byName;
  const auto it = m.find(key);
  return it == m.end() ? nullptr : it->second;
}

const Item *itemById(std::uint16_t id) {
  const auto &v = registryStorage().byId;
  return id < v.size() ? v[id] : nullptr;
}

const std::vector<const Item *> &allItems() {
  static const std::vector<const Item *> list = [] {
    std::vector<const Item *> out;
    out.reserve(registryStorage().byId.size());
    for (const Item *ptr : registryStorage().byId) {
      if (ptr)
        out.push_back(ptr);
    }
    return out;
  }();
  return list;
}

const Item *itemForBlock(const Block &block) {
  static const phmap::flat_hash_map<std::string_view, const Item *,
                                    AnkerlStringHash>
      byBlockName = [] {
        using Map = phmap::flat_hash_map<std::string_view, const Item *,
                                         AnkerlStringHash>;
        Map m;
        m.reserve(detail::blockToItemEntryCount());
        detail::forEachBlockToItemEntry(
            [](std::string_view blockName, const Item *item, void *ctx) {
              static_cast<Map *>(ctx)->emplace(blockName, item);
            },
            &m);
        return m;
      }();
  const auto it = byBlockName.find(block.name());
  return it == byBlockName.end() ? nullptr : it->second;
}

const Item *itemForBlockState(const BlockState &state) {
  return itemForBlock(state.block());
}

// ---------------------------------------------------------------------------
// ItemStack methods
// ---------------------------------------------------------------------------
ItemStack::ItemStack(const Item *item, int c,
                     std::shared_ptr<const ItemComponentData> comp) {
  if (item == nullptr || item == &airItem() || c <= 0)
    return;
  item_ = item;
  count = c;
  components = std::move(comp);
}

ItemStack::ItemStack(const Item &item, int c,
                     std::shared_ptr<const ItemComponentData> comp)
    : ItemStack(&item, c, std::move(comp)) {}

std::string_view ItemStack::id() const noexcept {
  return item_ ? std::string_view(item_->name()) : std::string_view{};
}

bool ItemStack::is(std::string_view itemId) const {
  if (empty() || itemId.empty())
    return false;
  if (itemId.find(':') != std::string_view::npos)
    return item_->name() == itemId;
  return item_ == itemByName(itemId);
}

void ItemStack::setItem(const Item *item) {
  if (item == nullptr || item == &airItem()) {
    *this = {};
    return;
  }
  item_ = item;
}

int ItemStack::maxStackSize() const {
  if (components && components->maxStackSize)
    return std::clamp(*components->maxStackSize, 1, 99);
  if (const Item *it = item())
    return it->maxStackSize();
  return 64;
}

int ItemStack::maxDamage() const {
  if (components && components->maxDamage)
    return std::max(0, *components->maxDamage);
  if (const Item *it = item())
    return it->maxDamage();
  return 0;
}

int ItemStack::damageValue() const {
  return components ? std::max(0, components->damage) : 0;
}

bool ItemStack::isDamaged() const {
  return isDamageableItem() && damageValue() > 0;
}

bool ItemStack::isDamageableItem() const {
  return !empty() && maxDamage() > 0 && !isUnbreakable();
}

bool ItemStack::isUnbreakable() const {
  return components && components->unbreakable;
}

bool ItemStack::hurtAndBreak(int amount, bool instabuild) {
  return hurtAndBreak(amount, instabuild, nullptr);
}

bool ItemStack::hurtAndBreak(int amount, bool instabuild, Random *random) {
  if (instabuild || amount <= 0 || !isDamageableItem())
    return false;
  amount = EnchantmentHelper::processDurabilityChange(*this, amount, random);
  if (amount <= 0)
    return false;
  const int limit = maxDamage();
  const int nextDamage = damageValue() + amount;
  if (nextDamage >= limit) {
    --count;
    if (count <= 0) {
      *this = {};
      return true;
    }
    auto copy = cloneOrCreateComponents(*this);
    copy->damage = 0;
    components = copy->empty() ? nullptr : std::move(copy);
    return true;
  }
  auto copy = cloneOrCreateComponents(*this);
  copy->damage = nextDamage;
  components = std::move(copy);
  return false;
}

bool ItemStack::isSameItem(const ItemStack &other) const {
  if (empty() && other.empty())
    return true;
  return !empty() && !other.empty() && item_ == other.item_;
}

bool ItemStack::isSameItemSameComponents(const ItemStack &other) const {
  if (empty() && other.empty())
    return true;
  if (empty() || other.empty() || item_ != other.item_)
    return false;
  const bool aEmpty = !components || components->empty();
  const bool bEmpty = !other.components || other.components->empty();
  if (aEmpty && bEmpty)
    return true;
  if (aEmpty || bEmpty)
    return false;
  return *components == *other.components;
}

bool ItemStack::isValidRepairItem(const ItemStack &repairItem) const {
  if (empty() || repairItem.empty() || !item_)
    return false;
  const std::string_view mat = item_->repairMaterial();
  if (mat.empty())
    return false;
  if (mat.front() == '#')
    return itemHasTag(repairItem.id(), mat).value_or(false);
  return repairItem.is(mat);
}

float ItemStack::destroySpeed(const BlockState &state,
                              const WorldTagBundle *tags) const {
  return itemDestroySpeed(*this, state, tags);
}

bool ItemStack::isCorrectToolForDrops(const BlockState &state,
                                      const WorldTagBundle *tags) const {
  return itemIsCorrectToolForDrops(*this, state, tags);
}

int ItemStack::fuelBurnTime() const { return itemFuelBurnTime(*this); }

float ItemStack::compostChance() const {
  if (empty())
    return 0.0f;
  if (const Item *it = item())
    return it->compostChance();
  return 0.0f;
}

int ItemStack::enchantmentLevel(std::string_view enchantmentId) const {
  if (!components || components->enchantments.empty())
    return 0;
  const std::string key = canonicalId(enchantmentId);
  const auto it = components->enchantments.find(key);
  return it == components->enchantments.end() ? 0 : std::max(0, it->second);
}

bool ItemStack::hasNonEmptyComponents() const {
  return components && !components->empty();
}

bool ItemStack::operator==(const ItemStack &other) const {
  if (empty() && other.empty())
    return true;
  if (empty() || other.empty() || item_ != other.item_ || count != other.count)
    return false;
  const bool aEmpty = !components || components->empty();
  const bool bEmpty = !other.components || other.components->empty();
  if (aEmpty && bEmpty)
    return true;
  if (aEmpty || bEmpty)
    return false;
  return *components == *other.components;
}

ItemStack itemStack(std::string_view id, int count) {
  if (id.empty() || count <= 0)
    return {};
  return ItemStack(itemByName(id), count);
}

ItemStack itemStack(const Item &item, int count) {
  return ItemStack(item, count);
}

ItemStack itemStack(const Item *item, int count) {
  return ItemStack(item, count);
}

float itemDestroySpeed(const ItemStack &stack, const BlockState &state,
                       const WorldTagBundle *tags) {
  if (stack.empty())
    return 1.0f;
  const Item *it = stack.item();
  if (!it)
    return 1.0f;
  return it->destroySpeed(state, tags);
}

bool itemIsCorrectToolForDrops(const ItemStack &stack, const BlockState &state,
                               const WorldTagBundle *tags) {
  if (stack.empty())
    return false;
  const Item *it = stack.item();
  return it && it->isCorrectToolForDrops(state, tags);
}

std::vector<ItemStack> blockDropsForTool(const BlockState &state,
                                         const ItemStack &tool) {
  if (state.isAir() || state.is(Blocks::WATER) || state.is(Blocks::LAVA) ||
      state.is(Blocks::MOVING_PISTON) || state.is(Blocks::PISTON_HEAD) ||
      state.is(Blocks::BEDROCK) || state.is(Blocks::FIRE) ||
      state.is(Blocks::SOUL_FIRE) || state.is(Blocks::NETHER_PORTAL) ||
      state.is(Blocks::END_PORTAL) || state.is(Blocks::END_GATEWAY))
    return {};
  if (state.is(Blocks::TNT) && unstableOf(state))
    return {};

  if (!blockCanHarvestWithTool(state, tool))
    return {};

  const LootTable *table = findBlockLootTable(state.name());
  if (!table)
    return {};
  Random fallbackRandom(0x4C4F4F54ULL);
  LootParams params;
  params.blockState = state;
  params.tool = &tool;
  params.legacyRandom = &fallbackRandom;
  return table->getRandomItems(params);
}

int itemFuelBurnTime(const ItemStack &stack) {
  if (stack.empty())
    return 0;
  const Item *it = stack.item();
  return it ? it->fuelBurnTime() : 0;
}

bool isFuelItem(const ItemStack &stack) { return itemFuelBurnTime(stack) > 0; }

ItemStack withItemDamage(ItemStack stack, int damage) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->damage = std::max(0, damage);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemUnbreakable(ItemStack stack, bool unbreakable) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->unbreakable = unbreakable;
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemCustomName(ItemStack stack, std::string name) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->customName = std::move(name);
  stack.components = std::move(data);
  return stack;
}

ItemStack withItemBlockState(ItemStack stack,
                             std::map<std::string, std::string> props) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->blockState = std::move(props);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemEnchantment(ItemStack stack, std::string enchantmentId,
                              int level) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  const std::string key = canonicalId(enchantmentId);
  if (level <= 0)
    data->enchantments.erase(key);
  else
    data->enchantments[key] = level;
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemMapId(ItemStack stack, int mapId) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->mapId = mapId;
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemWritableBook(ItemStack stack,
                               std::vector<std::string> pages) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->writableBookPages = std::move(pages);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemWrittenBook(ItemStack stack, WrittenBookContent content) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->writtenBookContent = std::move(content);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemInstrument(ItemStack stack, std::string instrumentId) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (instrumentId.empty())
    data->instrumentId.reset();
  else
    data->instrumentId = canonicalId(instrumentId);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemLodestoneTracker(ItemStack stack, LodestoneTracker tracker) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->lodestoneTracker = std::move(tracker);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemFireworks(ItemStack stack, FireworksData fireworks) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->fireworks = std::move(fireworks);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemUseCooldown(ItemStack stack, float seconds,
                              std::optional<std::string> cooldownGroup) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (seconds <= 0.0f) {
    data->useCooldown.reset();
  } else {
    UseCooldownData cd;
    cd.seconds = seconds;
    if (cooldownGroup && !cooldownGroup->empty())
      cd.cooldownGroup = canonicalId(*cooldownGroup);
    data->useCooldown = std::move(cd);
  }
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemBundleContents(ItemStack stack, std::vector<ItemStack> items) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  std::erase_if(items, [](const ItemStack &s) { return s.empty(); });
  data->bundleContents = std::move(items);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemComponents(ItemStack stack, ItemComponentData data) {
  if (stack.empty())
    return stack;
  if (data.empty())
    stack.components.reset();
  else
    stack.components = std::make_shared<ItemComponentData>(std::move(data));
  return stack;
}

} // namespace tuff
