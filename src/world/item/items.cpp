#include "tuff/world/item/item.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace tuff {
namespace detail {
const nbt::Tag &itemPrototypeData();
}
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
                              const std::string &canonicalKey) {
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
  data.extraComponents.erase(canonicalKey);
  data.explicitEmptyComponents.erase(canonicalKey);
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

const nbt::Tag *prototypeComponent(const Item &item, std::string_view key) {
  const nbt::Tag &data = detail::itemPrototypeData();
  const nbt::Tag *itemPatch = data.get("items")->get(item.name());
  if (itemPatch) {
    if (const nbt::Tag *value = itemPatch->get(key))
      return value;
  }
  return data.get("common")->get(key);
}

const nbt::Tag *extraComponentCompound(const ItemStack &stack,
                                       const std::string &key) {
  if (!stack.components)
    return nullptr;
  const auto it = stack.components->extraComponents.find(key);
  return it != stack.components->extraComponents.end() && it->second.isCompound()
             ? &it->second
             : nullptr;
}

const std::string kToolComponent = "minecraft:tool";
const std::string kWeaponComponent = "minecraft:weapon";

int nonNegativeInt(const nbt::Tag &tag, std::string_view key, int fallback) {
  return static_cast<int>(std::clamp<std::int64_t>(
      nbt_util::getInt(tag, key).value_or(fallback), 0,
      std::numeric_limits<int>::max()));
}

float toolDefaultSpeed(const nbt::Tag &tool) {
  return static_cast<float>(
      nbt_util::getReal(tool, "default_mining_speed").value_or(1.0));
}

int toolMiningWear(const nbt::Tag &tool) {
  return nonNegativeInt(tool, "damage_per_block", 1);
}

bool toolAllowsCreativeBreaking(const nbt::Tag &tool) {
  return nbt_util::getBool(tool, "can_destroy_blocks_in_creative").value_or(true);
}

int weaponMeleeWear(const nbt::Tag &weapon) {
  return nonNegativeInt(weapon, "item_damage_per_attack", 1);
}

std::string_view singleBlock(const nbt::Tag &blocks) {
  if (blocks.isString())
    return blocks.asStringView();
  if (blocks.isList() && blocks.asList().size() == 1)
    return blocks.asList().front().asStringView();
  return {};
}

bool sameToolRules(const nbt::Tag &a, const nbt::Tag &b) {
  const nbt::Tag *lhs = a.get("rules");
  const nbt::Tag *rhs = b.get("rules");
  if (!lhs || !rhs || !lhs->isList() || !rhs->isList() ||
      lhs->asList().size() != rhs->asList().size()) {
    return false;
  }
  for (std::size_t i = 0; i < lhs->asList().size(); ++i) {
    const nbt::Tag &left = lhs->asList()[i];
    const nbt::Tag &right = rhs->asList()[i];
    const nbt::Tag *leftBlocks = nbt_util::getField(left, "blocks");
    const nbt::Tag *rightBlocks = nbt_util::getField(right, "blocks");
    if (!leftBlocks || !rightBlocks)
      return false;
    const auto leftBlock = singleBlock(*leftBlocks);
    if (!nbt_util::tagsEqual(*leftBlocks, *rightBlocks) &&
        (leftBlock.empty() || leftBlock != singleBlock(*rightBlocks))) {
      return false;
    }
    const auto speed = [](const nbt::Tag &rule) {
      const auto value = nbt_util::getReal(rule, "speed");
      return value ? std::optional<float>{static_cast<float>(*value)}
                   : std::nullopt;
    };
    if (speed(left) != speed(right) ||
        nbt_util::getBool(left, "correct_for_drops") !=
            nbt_util::getBool(right, "correct_for_drops")) {
      return false;
    }
  }
  return true;
}

bool matchesPrototype(const Item &item, std::string_view key,
                      const nbt::Tag &value) {
  const nbt::Tag *prototype = prototypeComponent(item, key);
  if (!prototype)
    return false;
  if (nbt_util::tagsEqual(value, *prototype))
    return true;
  if (prototype->isInteger() && value.isInteger())
    return value.asNumber() == prototype->asNumber();
  if (prototype->isFloat() && value.isNumeric()) {
    const auto real = value.isInteger() ? static_cast<double>(value.asNumber())
                                        : value.asReal();
    return static_cast<float>(real) == static_cast<float>(prototype->asReal());
  }
  if (value.isList() && prototype->isList() && value.asList().empty() &&
      prototype->asList().empty()) {
    return true;
  }
  if (key == kToolComponent && value.isCompound()) {
    return toolDefaultSpeed(value) == toolDefaultSpeed(*prototype) &&
           toolMiningWear(value) == toolMiningWear(*prototype) &&
           toolAllowsCreativeBreaking(value) ==
               toolAllowsCreativeBreaking(*prototype) &&
           sameToolRules(value, *prototype);
  }
  if (key == kWeaponComponent && value.isCompound()) {
    const auto disableBlocking = [](const nbt::Tag &weapon) {
      return static_cast<float>(nbt_util::getReal(
          weapon, "disable_blocking_for_seconds").value_or(0.0));
    };
    return weaponMeleeWear(value) == weaponMeleeWear(*prototype) &&
           disableBlocking(value) == disableBlocking(*prototype);
  }
  return false;
}

bool hasModeledComponentValue(const ItemComponentData &c, std::string_view key) {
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
  return false;
}

bool hasPrototypeDefaultEmpty(const Item &item, std::string_view key) {
  const auto *value = prototypeComponent(item, key);
  if (!value)
    return false;
  if (value->isList())
    return value->asList().empty();
  if (!value->isCompound())
    return false;
  if (key == "minecraft:writable_book_content") {
    const auto *pages = value->get("pages");
    return !pages || (pages->isList() && pages->asList().empty());
  }
  return value->asCompound().empty();
}

void normalizeComponentPatchForItem(ItemComponentData &data, const Item *item) {
  normalizeComponentPatch(data);
  if (auto it = data.extraComponents.find("minecraft:custom_data");
      it != data.extraComponents.end() && it->second.isString()) {
    if (auto parsed = detail::parseItemCustomData(it->second.asStringView()))
      it->second = std::move(*parsed);
  }
  if (data.damage > 0)
    data.hasExplicitDamage = false;
  if (!item)
    return;
  std::erase_if(data.removedComponents, [item](const std::string &key) {
    return !itemPrototypeHasComponent(*item, key);
  });
  if (data.maxStackSize == item->maxStackSize())
    data.maxStackSize.reset();
  if (item->maxDamage() > 0) {
    if (data.maxDamage == item->maxDamage())
      data.maxDamage.reset();
    if (data.damage == 0)
      data.hasExplicitDamage = false;
  }
  if (data.repairCost == 0)
    data.repairCost.reset();
  if (data.itemNameTag &&
      matchesPrototype(*item, "minecraft:item_name", *data.itemNameTag)) {
    data.itemNameTag.reset();
    data.itemName.reset();
  }
  if (!data.blockState.empty()) {
    const auto *value = prototypeComponent(*item, "minecraft:block_state");
    if (value && value->isCompound() &&
        data.blockState.size() == value->asCompound().size() &&
        std::all_of(data.blockState.begin(), data.blockState.end(),
                    [value](const auto &entry) {
                      const auto property =
                          nbt_util::getString(*value, entry.first);
                      return property && *property == entry.second;
                    })) {
      data.blockState.clear();
    }
  }
  if (data.instrumentId) {
    const auto *value = prototypeComponent(*item, "minecraft:instrument");
    const auto direct = data.extraComponents.find("minecraft:instrument");
    if ((direct != data.extraComponents.end() && direct->second.isCompound()) ||
        (value && value->isString() && value->asStringView() == *data.instrumentId))
      data.instrumentId.reset();
  }
  if (item == &Items::FIREWORK_ROCKET && data.fireworks == FireworksData{1, {}})
    data.fireworks.reset();
  if (data.useCooldown && item->useCooldownSeconds() > 0.0f &&
      *data.useCooldown == UseCooldownData{item->useCooldownSeconds(), {}}) {
    data.useCooldown.reset();
  }
  std::erase_if(data.explicitEmptyComponents,
                [item, &data](const std::string &key) {
                  return hasModeledComponentValue(data, key) ||
                         hasPrototypeDefaultEmpty(*item, key);
                });
  std::erase_if(data.extraComponents, [item](const auto &entry) {
    return matchesPrototype(*item, entry.first, entry.second);
  });
}

bool mayNeedItemComponentNormalization(const ItemComponentData &data) {
  return data.maxStackSize || data.maxDamage || data.hasExplicitDamage ||
         data.repairCost || data.itemNameTag || !data.blockState.empty() ||
         data.instrumentId || data.fireworks || data.useCooldown ||
         !data.removedComponents.empty() || !data.explicitEmptyComponents.empty() ||
         !data.extraComponents.empty();
}

std::shared_ptr<const ItemComponentData>
normalizedComponents(const Item *item,
                     const std::shared_ptr<const ItemComponentData> &components) {
  if (!components || components->empty())
    return {};
  if (!mayNeedItemComponentNormalization(*components))
    return components;
  ItemComponentData copy = *components;
  normalizeComponentPatchForItem(copy, item);
  if (copy.empty())
    return {};
  if (copy == *components)
    return components;
  return std::make_shared<ItemComponentData>(std::move(copy));
}

bool effectiveComponentsEqualForItem(
    const Item *item, const std::shared_ptr<const ItemComponentData> &a,
    const std::shared_ptr<const ItemComponentData> &b) {
  if (a == b || (a && b && *a == *b))
    return true;
  const auto lhs = normalizedComponents(item, a);
  const auto rhs = normalizedComponents(item, b);
  return lhs == rhs || (lhs && rhs && *lhs == *rhs);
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
      explicitEmptyComponents != other.explicitEmptyComponents ||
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
  components = normalizedComponents(item_, comp);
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
  if (instabuild || amount == 0 || !isDamageableItem())
    return false;
  if (amount > 0) {
    amount = EnchantmentHelper::processDurabilityChange(*this, amount, random);
    if (amount <= 0)
      return false;
  }
  const int limit = maxDamage();
  const auto nextDamage = static_cast<int>(std::clamp<std::int64_t>(
      static_cast<std::int64_t>(damageValue()) + amount, 0, limit));
  if (nextDamage == limit) {
    --count;
    if (count <= 0) {
      *this = {};
      return true;
    }
    *this = withItemDamage(std::move(*this), 0);
    return true;
  }
  *this = withItemDamage(std::move(*this), nextDamage);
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
  return effectiveComponentsEqualForItem(item_, components, other.components);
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
  return static_cast<bool>(normalizedComponents(item_, components));
}

bool ItemStack::operator==(const ItemStack &other) const {
  if (empty() && other.empty())
    return true;
  if (empty() || other.empty() || item_ != other.item_ || count != other.count)
    return false;
  return effectiveComponentsEqualForItem(item_, components, other.components);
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

namespace {

struct EffectiveTool {
  const Item *item = nullptr;
  const nbt::Tag *override = nullptr;
};

EffectiveTool resolveTool(const ItemStack &stack) {
  if (stack.empty() || itemIsComponentRemoved(stack, kToolComponent))
    return {};
  return {stack.item(), extraComponentCompound(stack, kToolComponent)};
}

bool matchesToolRule(const nbt::Tag &rule, const BlockState &state,
                     const WorldTagBundle *tags) {
  const nbt::Tag *blocks = nbt_util::getField(rule, "blocks");
  if (!blocks)
    return false;
  const auto matchesBlock = [&state, tags](const nbt::Tag &idTag) {
    std::string_view id = idTag.asStringView();
    if (id.empty())
      return false;
    if (id.front() == '#') {
      id.remove_prefix(1);
      const WorldTagBundle &bundle = tags ? *tags : *vanillaTagBundle();
      return bundle.blocks.contains(id, state.block().index()).value_or(false);
    }
    if (id.find(':') == std::string_view::npos)
      return state.name().starts_with("minecraft:") && state.name().substr(10) == id;
    return state.name() == id;
  };
  return blocks->isList()
             ? std::any_of(blocks->asList().begin(), blocks->asList().end(),
                           matchesBlock)
             : matchesBlock(*blocks);
}

template <typename ReadField>
auto firstToolRuleValue(const nbt::Tag &tool, const BlockState &state,
                        const WorldTagBundle *tags, ReadField readField) {
  using Result = decltype(readField(tool));
  if (const auto *rules = tool.get("rules"); rules && rules->isList()) {
    for (const auto &rule : rules->asList()) {
      if (const auto value = readField(rule);
          value && matchesToolRule(rule, state, tags)) {
        return value;
      }
    }
  }
  return Result{};
}

} // namespace

float itemDestroySpeed(const ItemStack &stack, const BlockState &state,
                       const WorldTagBundle *tags) {
  const auto tool = resolveTool(stack);
  if (!tool.override)
    return tool.item ? tool.item->destroySpeed(state, tags) : 1.0f;
  const auto speed = firstToolRuleValue(
      *tool.override, state, tags, [](const nbt::Tag &rule) {
        return nbt_util::getReal(rule, "speed");
      });
  return speed ? static_cast<float>(*speed) : toolDefaultSpeed(*tool.override);
}

bool itemIsCorrectToolForDrops(const ItemStack &stack, const BlockState &state,
                               const WorldTagBundle *tags) {
  const auto tool = resolveTool(stack);
  if (!tool.override)
    return tool.item && tool.item->isCorrectToolForDrops(state, tags);
  return firstToolRuleValue(
             *tool.override, state, tags, [](const nbt::Tag &rule) {
               return nbt_util::getBool(rule, "correct_for_drops");
             }).value_or(false);
}

int effectiveToolDamagePerBlock(const ItemStack &stack) {
  const auto tool = resolveTool(stack);
  if (tool.override)
    return toolMiningWear(*tool.override);
  return tool.item ? tool.item->toolDamagePerBlock() : 0;
}

bool canDestroyBlocksInCreative(const ItemStack &stack) {
  const auto tool = resolveTool(stack);
  if (tool.override)
    return toolAllowsCreativeBreaking(*tool.override);
  return !tool.item || tool.item->canDestroyInCreative();
}

int effectiveWeaponDamagePerAttack(const ItemStack &stack) {
  if (stack.empty() || itemIsComponentRemoved(stack, kWeaponComponent))
    return 0;
  if (const auto *weapon = extraComponentCompound(stack, kWeaponComponent))
    return weaponMeleeWear(*weapon);
  return stack.item()->weaponDamagePerAttack();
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
  return prototypeComponent(it, key) != nullptr;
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
    if (c.explicitEmptyComponents.contains(key))
      return true;
    if (hasModeledComponentValue(c, key))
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
  const int limit = stack.maxDamage();
  data->damage = limit > 0 ? std::clamp(damage, 0, limit) : std::max(0, damage);
  data->hasExplicitDamage =
      data->damage == 0 && stack.item()->maxDamage() <= 0;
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
    data->explicitEmptyComponents.erase("minecraft:enchantments");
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
  data->extraComponents.erase("minecraft:instrument");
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
  const std::string key = "minecraft:bundle_contents";
  data->unmarkComponentRemoved(key);
  data->extraComponents.erase(key);
  data->explicitEmptyComponents.erase(key);
  if (items.empty() && !itemPrototypeHasComponent(*stack.item(), key))
    data->explicitEmptyComponents.insert(key);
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
