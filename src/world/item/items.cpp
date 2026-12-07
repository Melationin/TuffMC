#include "tuff/world/item/item.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <cstdint>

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

std::string canonicalComponentId(std::string_view key) {
  if (!key.empty() && key.front() == '!')
    key.remove_prefix(1);
  return canonicalId(key);
}

void clearAddedComponentField(ItemComponentData &data,
                              std::string_view canonicalKey) {
  if (canonicalKey == "minecraft:max_stack_size") {
    data.maxStackSize.reset();
  } else if (canonicalKey == "minecraft:max_damage") {
    data.maxDamage.reset();
  } else if (canonicalKey == "minecraft:damage") {
    data.damage = 0;
    data.hasExplicitDamage = false;
  } else if (canonicalKey == "minecraft:unbreakable") {
    data.unbreakable = false;
  } else if (canonicalKey == "minecraft:custom_name") {
    data.customName.reset();
    data.customNameTag.reset();
  } else if (canonicalKey == "minecraft:item_name") {
    data.itemName.reset();
    data.itemNameTag.reset();
  } else if (canonicalKey == "minecraft:repair_cost") {
    data.repairCost.reset();
  } else if (canonicalKey == "minecraft:enchantments") {
    data.enchantments.clear();
  } else if (canonicalKey == "minecraft:stored_enchantments") {
    data.storedEnchantments.clear();
  } else if (canonicalKey == "minecraft:block_state") {
    data.blockState.clear();
  } else if (canonicalKey == "minecraft:potion_contents") {
    data.potionId.clear();
    data.potionCustomColor.reset();
    data.potionCustomEffects.clear();
    data.potionCustomName.reset();
  } else if (canonicalKey == "minecraft:dyed_color") {
    data.dyedColor.reset();
  } else if (canonicalKey == "minecraft:container") {
    data.containerItems.clear();
  } else if (canonicalKey == "minecraft:bundle_contents") {
    data.bundleContents.clear();
  } else if (canonicalKey == "minecraft:charged_projectiles") {
    data.chargedProjectiles.clear();
  } else if (canonicalKey == "minecraft:map_id") {
    data.mapId.reset();
  } else if (canonicalKey == "minecraft:writable_book_content") {
    data.writableBookPages.clear();
    data.writableBookFilteredPages.clear();
  } else if (canonicalKey == "minecraft:written_book_content") {
    data.writtenBookContent.reset();
  } else if (canonicalKey == "minecraft:instrument") {
    data.instrumentId.reset();
  } else if (canonicalKey == "minecraft:lodestone_tracker") {
    data.lodestoneTracker.reset();
  } else if (canonicalKey == "minecraft:firework_explosion") {
    data.fireworkExplosion.reset();
  } else if (canonicalKey == "minecraft:fireworks") {
    data.fireworks.reset();
  } else if (canonicalKey == "minecraft:use_cooldown") {
    data.useCooldown.reset();
  }
  data.extraComponents.erase(std::string(canonicalKey));
}

void normalizeComponentPatch(ItemComponentData &data) {
  if (data.removedComponents.empty())
    return;
  for (std::string &entry : data.removedComponents)
    entry = canonicalComponentId(entry);
  std::erase_if(data.removedComponents,
                [](const std::string &s) { return s.empty(); });
  std::sort(data.removedComponents.begin(), data.removedComponents.end());
  data.removedComponents.erase(
      std::unique(data.removedComponents.begin(), data.removedComponents.end()),
      data.removedComponents.end());
  for (const std::string &removedKey : data.removedComponents)
    clearAddedComponentField(data, removedKey);
}

void normalizeComponentPatchForItem(ItemComponentData &data, const Item *item) {
  normalizeComponentPatch(data);
  if (!item || data.removedComponents.empty())
    return;
  std::erase_if(data.removedComponents, [item](const std::string &removedKey) {
    return !itemPrototypeHasComponent(*item, removedKey);
  });
}

bool needsItemComponentNormalization(const Item *item,
                                     const ItemComponentData &data) {
  if (data.removedComponents.empty())
    return false;
  for (std::size_t i = 0; i < data.removedComponents.size(); ++i) {
    const std::string &entry = data.removedComponents[i];
    if (entry.empty() || entry.front() == '!' ||
        entry.find(':') == std::string::npos) {
      return true;
    }
    if (i > 0 && data.removedComponents[i - 1] >= entry)
      return true;
    if (item && !itemPrototypeHasComponent(*item, entry))
      return true;
    if (data.extraComponents.contains(entry))
      return true;
  }
  return false;
}

bool hasRedundantDamagePresence(const Item *item,
                                const ItemComponentData &data) {
  return data.hasExplicitDamage &&
         (data.damage > 0 || (item && item->maxDamage() > 0));
}

bool effectiveComponentsEmptyForItem(const Item *item,
                                     const ItemComponentData *comp) {
  if (!comp || comp->empty())
    return true;
  const bool redundantDamage =
      comp->damage == 0 && hasRedundantDamagePresence(item, *comp);
  if (!redundantDamage && !needsItemComponentNormalization(item, *comp))
    return false;
  ItemComponentData copy = *comp;
  normalizeComponentPatchForItem(copy, item);
  if (redundantDamage)
    copy.hasExplicitDamage = false;
  return copy.empty();
}

bool effectiveComponentsEqualForItem(const Item *item,
                                     const ItemComponentData *a,
                                     const ItemComponentData *b) {
  const bool aRedundantDamage = a && hasRedundantDamagePresence(item, *a);
  const bool bRedundantDamage = b && hasRedundantDamagePresence(item, *b);
  const bool sameDamageFlag = (a && a->hasExplicitDamage) ==
                              (b && b->hasExplicitDamage);
  const bool aNeedsNorm = a && needsItemComponentNormalization(item, *a);
  const bool bNeedsNorm = b && needsItemComponentNormalization(item, *b);
  if (!aNeedsNorm && !bNeedsNorm &&
      (sameDamageFlag || (!aRedundantDamage && !bRedundantDamage))) {
    const bool aEmpty = !a || a->empty();
    const bool bEmpty = !b || b->empty();
    if (aEmpty && bEmpty)
      return true;
    if (aEmpty || bEmpty)
      return false;
    return *a == *b;
  }
  ItemComponentData na;
  if (a) {
    na = *a;
    normalizeComponentPatchForItem(na, item);
    if (aRedundantDamage)
      na.hasExplicitDamage = false;
  }
  ItemComponentData nb;
  if (b) {
    nb = *b;
    normalizeComponentPatchForItem(nb, item);
    if (bRedundantDamage)
      nb.hasExplicitDamage = false;
  }
  if (na.empty() && nb.empty())
    return true;
  if (na.empty() || nb.empty())
    return false;
  return na == nb;
}

float sumAttributeModifierExtra(const ItemStack &stack,
                                std::string_view attributeType) {
  if (!stack.components)
    return 0.0f;
  const auto it =
      stack.components->extraComponents.find("minecraft:attribute_modifiers");
  if (it == stack.components->extraComponents.end() || !it->second.isList())
    return 0.0f;
  float total = 0.0f;
  for (const nbt::Tag &entry : it->second.asList()) {
    if (!entry.isCompound())
      continue;
    const auto typeStr = nbt_util::getString(entry, "type");
    if (!typeStr || canonicalId(*typeStr) != attributeType)
      continue;
    const auto op = nbt_util::getString(entry, "operation");
    if (op && *op != "add_value")
      continue;
    const nbt::Tag *amountTag = nbt_util::getField(entry, "amount");
    if (!amountTag || !amountTag->isNumeric())
      continue;
    total += amountTag->isInteger() ? static_cast<float>(amountTag->asNumber())
                                    : static_cast<float>(amountTag->asReal());
  }
  return total;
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

bool ItemComponentData::isComponentRemoved(
    std::string_view componentId) const noexcept {
  if (removedComponents.empty() || componentId.empty())
    return false;
  if (componentId.front() == '!')
    componentId.remove_prefix(1);
  if (componentId.empty())
    return false;
  const bool hasNamespace = componentId.find(':') != std::string_view::npos;
  for (const std::string &entry : removedComponents) {
    if (hasNamespace) {
      if (entry == componentId)
        return true;
    } else {
      constexpr std::string_view kPrefix = "minecraft:";
      if (entry.size() == kPrefix.size() + componentId.size() &&
          std::string_view(entry).starts_with(kPrefix) &&
          std::string_view(entry).substr(kPrefix.size()) == componentId) {
        return true;
      }
    }
  }
  return false;
}

void ItemComponentData::markComponentRemoved(std::string_view componentId) {
  const std::string key = canonicalComponentId(componentId);
  if (key.empty())
    return;
  clearAddedComponentField(*this, key);
  const auto it = std::lower_bound(removedComponents.begin(),
                                   removedComponents.end(), key);
  if (it == removedComponents.end() || *it != key)
    removedComponents.insert(it, key);
}

void ItemComponentData::unmarkComponentRemoved(std::string_view componentId) {
  if (removedComponents.empty())
    return;
  const std::string key = canonicalComponentId(componentId);
  if (key.empty())
    return;
  std::erase(removedComponents, key);
}

bool ItemComponentData::operator==(const ItemComponentData &other) const {
  if (maxStackSize != other.maxStackSize || maxDamage != other.maxDamage ||
      damage != other.damage || hasExplicitDamage != other.hasExplicitDamage ||
      unbreakable != other.unbreakable ||
      customName != other.customName || itemName != other.itemName ||
      customNameTag != other.customNameTag || itemNameTag != other.itemNameTag ||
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
      writableBookFilteredPages != other.writableBookFilteredPages ||
      writtenBookContent != other.writtenBookContent ||
      instrumentId != other.instrumentId ||
      lodestoneTracker != other.lodestoneTracker ||
      fireworkExplosion != other.fireworkExplosion ||
      fireworks != other.fireworks || useCooldown != other.useCooldown ||
      removedComponents != other.removedComponents ||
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
  if (comp) {
    if (comp->empty()) {
      components.reset();
    } else if (needsItemComponentNormalization(item_, *comp)) {
      auto normalized = std::make_shared<ItemComponentData>(*comp);
      normalizeComponentPatchForItem(*normalized, item_);
      components = normalized->empty() ? nullptr : std::move(normalized);
    } else {
      components = std::move(comp);
    }
  }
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
  if (components) {
    if (components->isComponentRemoved("minecraft:max_stack_size"))
      return 1;
    if (components->maxStackSize)
      return std::clamp(*components->maxStackSize, 1, 99);
  }
  if (const Item *it = item())
    return it->maxStackSize();
  return 64;
}

int ItemStack::maxDamage() const {
  if (components) {
    if (components->isComponentRemoved("minecraft:max_damage"))
      return 0;
    if (components->maxDamage)
      return std::max(0, *components->maxDamage);
  }
  if (const Item *it = item())
    return it->maxDamage();
  return 0;
}

int ItemStack::damageValue() const {
  if (!components || components->isComponentRemoved("minecraft:damage"))
    return 0;
  return std::clamp(components->damage, 0, maxDamage());
}

bool ItemStack::isDamaged() const {
  return isDamageableItem() && damageValue() > 0;
}

bool ItemStack::isDamageableItem() const {
  if (empty() || maxDamage() <= 0 || isUnbreakable())
    return false;
  if (components && components->isComponentRemoved("minecraft:damage"))
    return false;
  return item_->maxDamage() > 0 ||
         (components &&
          (components->hasExplicitDamage || components->damage > 0));
}

bool ItemStack::isUnbreakable() const {
  return components &&
         !components->isComponentRemoved("minecraft:unbreakable") &&
         components->unbreakable;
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
  const int currentDamage = damageValue();
  const std::int64_t nextDamage = static_cast<std::int64_t>(currentDamage) +
                                  static_cast<std::int64_t>(amount);
  if (nextDamage >= limit) {
    --count;
    if (count <= 0) {
      *this = {};
      return true;
    }
    auto copy = cloneOrCreateComponents(*this);
    copy->damage = 0;
    copy->hasExplicitDamage = item_->maxDamage() <= 0;
    components = copy->empty() ? nullptr : std::move(copy);
    return true;
  }
  auto copy = cloneOrCreateComponents(*this);
  copy->damage = static_cast<int>(nextDamage);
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
  return effectiveComponentsEqualForItem(item_, components.get(),
                                         other.components.get());
}

bool ItemStack::isValidRepairItem(const ItemStack &repairItem) const {
  if (empty() || repairItem.empty() || !item_)
    return false;
  if (components && components->isComponentRemoved("minecraft:repairable"))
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
  if (!components || components->enchantments.empty() ||
      components->isComponentRemoved("minecraft:enchantments"))
    return 0;
  const std::string key = canonicalId(enchantmentId);
  const auto it = components->enchantments.find(key);
  return it == components->enchantments.end() ? 0 : std::max(0, it->second);
}

bool ItemStack::hasNonEmptyComponents() const {
  return !effectiveComponentsEmptyForItem(item_, components.get());
}

bool ItemStack::operator==(const ItemStack &other) const {
  if (empty() && other.empty())
    return true;
  if (empty() || other.empty() || item_ != other.item_ || count != other.count)
    return false;
  return effectiveComponentsEqualForItem(item_, components.get(),
                                         other.components.get());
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
  if (stack.components && stack.components->isComponentRemoved("minecraft:tool"))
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
  if (stack.components && stack.components->isComponentRemoved("minecraft:tool"))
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

bool isItemComponentPersistent(std::string_view componentId) noexcept {
  if (!componentId.empty() && componentId.front() == '!')
    componentId.remove_prefix(1);
  if (componentId.empty())
    return false;
  if (componentId.starts_with("minecraft:"))
    componentId.remove_prefix(10);
  // Vanilla 26.1 DataComponents.java: the exact 3 transient (non-persistent)
  // DataComponentTypes registered without `.persistent(...)`.
  return componentId != "creative_slot_lock" &&
         componentId != "additional_trade_cost" &&
         componentId != "map_post_processing";
}

bool itemPrototypeHasComponent(const Item &it, std::string_view componentId) {
  if (componentId.empty())
    return false;
  const std::string key = canonicalComponentId(componentId);
  if (key.empty())
    return false;
  // DataComponents.COMMON_ITEM_COMPONENTS + Item.Properties defaults.
  if (key == "minecraft:max_stack_size")
    return it.maxStackSize() > 0;
  if (key == "minecraft:lore" || key == "minecraft:enchantments" ||
      key == "minecraft:repair_cost" || key == "minecraft:use_effects" ||
      key == "minecraft:attribute_modifiers" || key == "minecraft:rarity" ||
      key == "minecraft:break_sound" || key == "minecraft:tooltip_display" ||
      key == "minecraft:swing_animation" || key == "minecraft:item_name" ||
      key == "minecraft:item_model") {
    return true;
  }
  if (key == "minecraft:max_damage" || key == "minecraft:damage")
    return it.maxDamage() > 0;
  if (key == "minecraft:food")
    return it.isFood();
  if (key == "minecraft:consumable") {
    return it.isFood() || &it == &Items::POTION || &it == &Items::MILK_BUCKET ||
           &it == &Items::HONEY_BOTTLE || &it == &Items::OMINOUS_BOTTLE ||
           (it.consumeSeconds() > 0.0f &&
            (it.useAnim() == ItemUseAnim::Eat ||
             it.useAnim() == ItemUseAnim::Drink));
  }
  if (key == "minecraft:tool")
    return !it.toolRules().empty();
  if (key == "minecraft:weapon")
    return it.weaponDamagePerAttack() > 0;
  if (key == "minecraft:use_cooldown")
    return it.useCooldownSeconds() > 0.0f;
  if (key == "minecraft:use_remainder")
    return !it.useRemainderItem().empty();
  if (key == "minecraft:repairable")
    return !it.repairMaterial().empty();
  if (key == "minecraft:equippable")
    return it.equipSlot() != EquipSlotKind::None;
  if (key == "minecraft:glider")
    return it.glider();
  if (key == "minecraft:blocks_attacks")
    return it.blocksAttacks();
  if (key == "minecraft:potion_duration_scale")
    return &it == &Items::LINGERING_POTION;
  if (key == "minecraft:enchantable")
    return it.enchantableValue() > 0;
  if (key == "minecraft:damage_resistant")
    return it.fireResistant();
  if (key == "minecraft:potion_contents") {
    return it.behavior() == ItemBehaviorKind::Potion ||
           it.behavior() == ItemBehaviorKind::SplashPotion ||
           it.behavior() == ItemBehaviorKind::LingeringPotion ||
           it.behavior() == ItemBehaviorKind::TippedArrow;
  }
  if (key == "minecraft:bundle_contents")
    return it.behavior() == ItemBehaviorKind::Bundle;
  if (key == "minecraft:charged_projectiles")
    return it.behavior() == ItemBehaviorKind::Crossbow;
  if (key == "minecraft:stored_enchantments")
    return &it == &Items::ENCHANTED_BOOK;
  if (key == "minecraft:writable_book_content")
    return it.behavior() == ItemBehaviorKind::WritableBook;
  if (key == "minecraft:ominous_bottle_amplifier")
    return &it == &Items::OMINOUS_BOTTLE;
  if (key == "minecraft:suspicious_stew_effects")
    return &it == &Items::SUSPICIOUS_STEW;
  if (key == "minecraft:fireworks")
    return it.behavior() == ItemBehaviorKind::FireworkRocket;
  if (key == "minecraft:banner_patterns")
    return it.behavior() == ItemBehaviorKind::Banner ||
           it.behavior() == ItemBehaviorKind::Shield;
  if (key == "minecraft:pot_decorations")
    return &it == &Items::DECORATED_POT;
  if (key == "minecraft:instrument")
    return it.behavior() == ItemBehaviorKind::Instrument;
  return false;
}

bool itemIsComponentRemoved(const ItemStack &stack,
                            std::string_view componentId) noexcept {
  return stack.components && stack.components->isComponentRemoved(componentId);
}

bool itemHasComponent(const ItemStack &stack, std::string_view componentId) {
  if (stack.empty() || !stack.item() || componentId.empty())
    return false;
  const std::string key = canonicalComponentId(componentId);
  if (key.empty())
    return false;
  if (stack.components && stack.components->isComponentRemoved(key))
    return false;
  if (stack.components) {
    const auto &c = *stack.components;
    if (key == "minecraft:max_stack_size" && c.maxStackSize)
      return true;
    if (key == "minecraft:max_damage" && c.maxDamage)
      return true;
    if (key == "minecraft:damage" && (c.damage > 0 || c.hasExplicitDamage))
      return true;
    if (key == "minecraft:unbreakable" && c.unbreakable)
      return true;
    if (key == "minecraft:custom_name" && (c.customName || c.customNameTag))
      return true;
    if (key == "minecraft:item_name" && (c.itemName || c.itemNameTag))
      return true;
    if (key == "minecraft:repair_cost" && c.repairCost)
      return true;
    if (key == "minecraft:enchantments" && !c.enchantments.empty())
      return true;
    if (key == "minecraft:stored_enchantments" && !c.storedEnchantments.empty())
      return true;
    if (key == "minecraft:block_state" && !c.blockState.empty())
      return true;
    if (key == "minecraft:potion_contents" &&
        (!c.potionId.empty() || c.potionCustomColor ||
         !c.potionCustomEffects.empty() || c.potionCustomName))
      return true;
    if (key == "minecraft:dyed_color" && c.dyedColor)
      return true;
    if (key == "minecraft:container" && !c.containerItems.empty())
      return true;
    if (key == "minecraft:bundle_contents" && !c.bundleContents.empty())
      return true;
    if (key == "minecraft:charged_projectiles" && !c.chargedProjectiles.empty())
      return true;
    if (key == "minecraft:map_id" && c.mapId)
      return true;
    if (key == "minecraft:writable_book_content" &&
        (!c.writableBookPages.empty() || !c.writableBookFilteredPages.empty()))
      return true;
    if (key == "minecraft:written_book_content" && c.writtenBookContent)
      return true;
    if (key == "minecraft:instrument" && c.instrumentId)
      return true;
    if (key == "minecraft:lodestone_tracker" && c.lodestoneTracker)
      return true;
    if (key == "minecraft:firework_explosion" && c.fireworkExplosion)
      return true;
    if (key == "minecraft:fireworks" && c.fireworks)
      return true;
    if (key == "minecraft:use_cooldown" && c.useCooldown)
      return true;
    if (c.extraComponents.contains(key))
      return true;
  }
  return itemPrototypeHasComponent(*stack.item(), key);
}

bool itemIsFood(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return false;
  if (itemIsComponentRemoved(stack, "minecraft:food"))
    return false;
  if (stack.components &&
      stack.components->extraComponents.contains("minecraft:food"))
    return true;
  return stack.item()->isFood();
}

int itemFoodNutrition(const ItemStack &stack) {
  if (!itemIsFood(stack))
    return 0;
  if (stack.components) {
    const auto it = stack.components->extraComponents.find("minecraft:food");
    if (it != stack.components->extraComponents.end() && it->second.isCompound()) {
      return static_cast<int>(
          std::max<std::int64_t>(0, nbt_util::getInt(it->second, "nutrition").value_or(0)));
    }
  }
  return stack.item()->nutrition();
}

float itemFoodSaturation(const ItemStack &stack) {
  if (!itemIsFood(stack))
    return 0.0f;
  if (stack.components) {
    const auto it = stack.components->extraComponents.find("minecraft:food");
    if (it != stack.components->extraComponents.end() && it->second.isCompound()) {
      const nbt::Tag *satTag = nbt_util::getField(it->second, "saturation");
      if (satTag && satTag->isNumeric()) {
        return satTag->isInteger() ? static_cast<float>(satTag->asNumber())
                                   : static_cast<float>(satTag->asReal());
      }
      return 0.0f;
    }
  }
  return stack.item()->saturation();
}

bool itemCanAlwaysEat(const ItemStack &stack) {
  if (!itemIsFood(stack))
    return false;
  if (stack.components) {
    const auto it = stack.components->extraComponents.find("minecraft:food");
    if (it != stack.components->extraComponents.end() && it->second.isCompound())
      return nbt_util::getBool(it->second, "can_always_eat").value_or(false);
  }
  return stack.item()->canAlwaysEat();
}

bool itemIsConsumable(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return false;
  if (itemIsComponentRemoved(stack, "minecraft:consumable"))
    return false;
  if (stack.components &&
      stack.components->extraComponents.contains("minecraft:consumable"))
    return true;
  return itemPrototypeHasComponent(*stack.item(), "minecraft:consumable");
}

float itemConsumeSeconds(const ItemStack &stack) {
  if (!itemIsConsumable(stack))
    return 0.0f;
  if (stack.components) {
    const auto it =
        stack.components->extraComponents.find("minecraft:consumable");
    if (it != stack.components->extraComponents.end() &&
        it->second.isCompound()) {
      const nbt::Tag *secTag =
          nbt_util::getField(it->second, "consume_seconds");
      if (secTag && secTag->isNumeric()) {
        const float sec = secTag->isInteger()
                              ? static_cast<float>(secTag->asNumber())
                              : static_cast<float>(secTag->asReal());
        return std::max(0.0f, sec);
      }
      return 1.6f;
    }
  }
  const float base = stack.item()->consumeSeconds();
  return base > 0.0f ? base : 1.6f;
}

float itemAttackDamageBonus(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (itemIsComponentRemoved(stack, "minecraft:attribute_modifiers"))
    return 0.0f;
  if (stack.components &&
      stack.components->extraComponents.contains("minecraft:attribute_modifiers"))
    return sumAttributeModifierExtra(stack, "minecraft:attack_damage");
  return stack.item()->attackDamageBonus();
}

float itemAttackSpeedModifier(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (itemIsComponentRemoved(stack, "minecraft:attribute_modifiers"))
    return 0.0f;
  if (stack.components &&
      stack.components->extraComponents.contains("minecraft:attribute_modifiers"))
    return sumAttributeModifierExtra(stack, "minecraft:attack_speed");
  return stack.item()->attackSpeedModifier();
}

float itemArmorValue(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (itemIsComponentRemoved(stack, "minecraft:attribute_modifiers"))
    return 0.0f;
  if (stack.components &&
      stack.components->extraComponents.contains("minecraft:attribute_modifiers"))
    return sumAttributeModifierExtra(stack, "minecraft:armor");
  return stack.item()->armorValue();
}

float itemArmorToughness(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (itemIsComponentRemoved(stack, "minecraft:attribute_modifiers"))
    return 0.0f;
  if (stack.components &&
      stack.components->extraComponents.contains("minecraft:attribute_modifiers"))
    return sumAttributeModifierExtra(stack, "minecraft:armor_toughness");
  return stack.item()->armorToughness();
}

float itemKnockbackResistance(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (itemIsComponentRemoved(stack, "minecraft:attribute_modifiers"))
    return 0.0f;
  if (stack.components &&
      stack.components->extraComponents.contains("minecraft:attribute_modifiers"))
    return sumAttributeModifierExtra(stack, "minecraft:knockback_resistance");
  return stack.item()->knockbackResistance();
}

ItemStack withItemDamage(ItemStack stack, int damage) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->unmarkComponentRemoved("minecraft:damage");
  data->damage = std::max(0, damage);
  data->hasExplicitDamage = stack.item()->maxDamage() <= 0;
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemUnbreakable(ItemStack stack, bool unbreakable) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (unbreakable)
    data->unmarkComponentRemoved("minecraft:unbreakable");
  data->unbreakable = unbreakable;
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemCustomName(ItemStack stack, std::string name) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->unmarkComponentRemoved("minecraft:custom_name");
  data->customName = std::move(name);
  data->customNameTag.reset();
  stack.components = std::move(data);
  return stack;
}

ItemStack withItemBlockState(ItemStack stack,
                             std::map<std::string, std::string> props) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (!props.empty())
    data->unmarkComponentRemoved("minecraft:block_state");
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
  if (level <= 0) {
    data->enchantments.erase(key);
  } else {
    data->unmarkComponentRemoved("minecraft:enchantments");
    data->enchantments[key] = level;
  }
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemMapId(ItemStack stack, int mapId) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->unmarkComponentRemoved("minecraft:map_id");
  data->mapId = mapId;
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemWritableBook(ItemStack stack,
                               std::vector<std::string> pages) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (!pages.empty())
    data->unmarkComponentRemoved("minecraft:writable_book_content");
  data->writableBookPages = std::move(pages);
  data->writableBookFilteredPages.clear();
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemWrittenBook(ItemStack stack, WrittenBookContent content) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->unmarkComponentRemoved("minecraft:written_book_content");
  data->writtenBookContent = std::move(content);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemInstrument(ItemStack stack, std::string instrumentId) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (instrumentId.empty()) {
    data->instrumentId.reset();
  } else {
    data->unmarkComponentRemoved("minecraft:instrument");
    data->instrumentId = canonicalId(instrumentId);
  }
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemLodestoneTracker(ItemStack stack, LodestoneTracker tracker) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->unmarkComponentRemoved("minecraft:lodestone_tracker");
  data->lodestoneTracker = std::move(tracker);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemFireworks(ItemStack stack, FireworksData fireworks) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->unmarkComponentRemoved("minecraft:fireworks");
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
    data->unmarkComponentRemoved("minecraft:use_cooldown");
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
  if (!items.empty())
    data->unmarkComponentRemoved("minecraft:bundle_contents");
  data->bundleContents = std::move(items);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withRemovedItemComponent(ItemStack stack,
                                   std::string_view componentId) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->markComponentRemoved(componentId);
  normalizeComponentPatchForItem(*data, stack.item());
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemComponents(ItemStack stack, ItemComponentData data) {
  if (stack.empty())
    return stack;
  normalizeComponentPatchForItem(data, stack.item());
  if (data.empty())
    stack.components.reset();
  else
    stack.components = std::make_shared<ItemComponentData>(std::move(data));
  return stack;
}

} // namespace tuff
