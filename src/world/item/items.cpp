#ifdef TUFF_CARPET
#include "mods/carpet/gameplay.hpp"
#endif
#include "tuff/world/item/item.hpp"
#include "world/item/items_internal.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace tuff {
namespace detail {
const nbt::Tag &itemPrototypeData();
}
namespace {

using item_internal::canonicalId;
using item_internal::extraComponentCompound;
using item_internal::kToolComponent;
using item_internal::resolveTool;
using item_internal::toolDefaultSpeed;

// Generated metadata views point at literals. Runtime callers can pass views
// into temporary buffers, so own their backing strings beside the stable Item.
struct DynamicItem {
  std::string primaryBlock, wallBlock, spawnEntity, useRemainder;
  std::string craftingRemainder, repairMaterial;
  Item item;

  DynamicItem(std::string name, ItemMetadata meta)
      : primaryBlock(meta.primaryBlockName), wallBlock(meta.wallBlockName),
        spawnEntity(meta.spawnEntityType), useRemainder(meta.useRemainderItem),
        craftingRemainder(meta.craftingRemainderItem),
        repairMaterial(meta.repairMaterial), item(std::move(name), [&] {
          meta.primaryBlockName = primaryBlock;
          meta.wallBlockName = wallBlock;
          meta.spawnEntityType = spawnEntity;
          meta.useRemainderItem = useRemainder;
          meta.craftingRemainderItem = craftingRemainder;
          meta.repairMaterial = repairMaterial;
          return meta;
        }()) {}
};

struct ItemRegistryStorage {
  std::vector<Item *> byId;
  std::vector<Item *> ordered;
  // Single-element insertion must leave the name index intact on bad_alloc.
  std::unordered_map<std::string, const Item *, AnkerlStringHash,
                     std::equal_to<>>
      byName;
  std::vector<ItemBinderFn> binders;
  std::deque<std::unique_ptr<DynamicItem>> owned;
  std::optional<std::vector<const Item *>> snapshot;
};

ItemRegistryStorage &registryStorage() {
  static ItemRegistryStorage *storage = new ItemRegistryStorage();
  return *storage;
}

std::atomic<detail::ItemCustomDataParserFn> gCustomDataParser{nullptr};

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

const nbt::Tag *prototypeComponent(const Item &item, std::string_view key) {
  const nbt::Tag &data = detail::itemPrototypeData();
  const nbt::Tag *itemPatch = data.get("items")->get(item.name());
  if (itemPatch) {
    if (const nbt::Tag *value = itemPatch->get(key))
      return value;
  }
  return data.get("common")->get(key);
}

const std::string kWeaponComponent = "minecraft:weapon";

int nonNegativeInt(const nbt::Tag &tag, std::string_view key, int fallback) {
  return static_cast<int>(std::clamp<std::int64_t>(
      nbt_util::getInt(tag, key).value_or(fallback), 0,
      std::numeric_limits<int>::max()));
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

bool isEmptyContainerEntry(const PatchEntry &e) noexcept {
  switch (e.kind) {
  case ComponentValueKind::EnchantmentMap:
    return e.rawPtr<CopyableBox<EnchantmentMap>>()->get()->empty();
  case ComponentValueKind::BlockStateMap:
    return e.rawPtr<CopyableBox<BlockStateMap>>()->get()->empty();
  case ComponentValueKind::PotionContents:
    return e.rawPtr<CopyableBox<PotionContentsData>>()->get()->empty();
  case ComponentValueKind::ItemStackList:
    return e.rawPtr<ItemStackList>()->empty();
  case ComponentValueKind::WritableBook:
    return e.rawPtr<CopyableBox<WritableBookContent>>()->get()->empty();
  default:
    return false;
  }
}

void normalizeComponentPatchForItem(ItemComponentData &data, const Item *item) {
  if (auto *cdEntry = data.findEntryMut(ComponentId::CustomData);
      cdEntry && cdEntry->kind == ComponentValueKind::NbtTag &&
      cdEntry->asNbt()->isString()) {
    if (const auto parser = gCustomDataParser.load(std::memory_order_acquire)) {
      if (auto parsed = parser(cdEntry->asNbt()->asStringView()))
        *cdEntry->asNbtMut() = std::move(*parsed);
    }
  }
  if (!item)
    return;

  // Iterate entries and erase entries that match prototype defaults or are
  // redundant removals.
  std::vector<ComponentId> toClear;
  for (const PatchEntry &e : data.entries) {
    const std::string_view key = componentNameById(e.id);
    if (e.isRemoved()) {
      if (!itemPrototypeHasComponent(*item, key))
        toClear.push_back(e.id);
      continue;
    }
    switch (e.id) {
    case ComponentId::MaxStackSize:
      if (const auto *v = e.asPtr<ComponentId::MaxStackSize>();
          v && *v == item->maxStackSize())
        toClear.push_back(e.id);
      break;
    case ComponentId::MaxDamage:
      if (item->maxDamage() > 0) {
        if (const auto *v = e.asPtr<ComponentId::MaxDamage>();
            v && *v == item->maxDamage())
          toClear.push_back(e.id);
      }
      break;
    case ComponentId::Damage:
      if (item->maxDamage() > 0) {
        if (const auto *v = e.asPtr<ComponentId::Damage>(); v && *v == 0)
          toClear.push_back(e.id);
      }
      break;
    case ComponentId::RepairCost:
      if (const auto *v = e.asPtr<ComponentId::RepairCost>(); v && *v == 0)
        toClear.push_back(e.id);
      break;
    case ComponentId::ItemName:
      if (const auto *tag = e.asNbt();
          tag && !tag->isString() &&
          matchesPrototype(*item, "minecraft:item_name", *tag))
        toClear.push_back(e.id);
      break;
    case ComponentId::BlockState:
      if (const auto *bs = e.asPtr<ComponentId::BlockState>()) {
        if (bs->empty()) {
          if (hasPrototypeDefaultEmpty(*item, key))
            toClear.push_back(e.id);
        } else {
          const auto *value = prototypeComponent(*item, "minecraft:block_state");
          if (value && value->isCompound() &&
              bs->size() == value->asCompound().size() &&
              std::all_of(bs->begin(), bs->end(), [value](const auto &entry) {
                const auto property = nbt_util::getString(*value, entry.first);
                return property && *property == entry.second;
              })) {
            toClear.push_back(e.id);
          }
        }
      }
      break;
    case ComponentId::Instrument:
      if (e.kind == ComponentValueKind::String) {
        const auto *inst = e.asPtr<ComponentId::Instrument>();
        const auto *value = prototypeComponent(*item, "minecraft:instrument");
        if (inst && value && value->isString() &&
            value->asStringView() == *inst)
          toClear.push_back(e.id);
      } else if (e.kind == ComponentValueKind::NbtTag) {
        if (matchesPrototype(*item, key, *e.asNbt()))
          toClear.push_back(e.id);
      }
      break;
    case ComponentId::Fireworks:
      if (item == &Items::FIREWORK_ROCKET) {
        if (const auto *fw = e.asPtr<ComponentId::Fireworks>();
            fw && *fw == FireworksData{1, {}})
          toClear.push_back(e.id);
      }
      break;
    case ComponentId::UseCooldown:
      if (item->useCooldownSeconds() > 0.0f) {
        if (const auto *cd = e.asPtr<ComponentId::UseCooldown>();
            cd && *cd == UseCooldownData{item->useCooldownSeconds(), {}})
          toClear.push_back(e.id);
      }
      break;
    default:
      if (e.kind == ComponentValueKind::NbtTag &&
          e.id != ComponentId::CustomName) {
        if (matchesPrototype(*item, key, *e.asNbt()))
          toClear.push_back(e.id);
      } else if (isEmptyContainerEntry(e) &&
                 hasPrototypeDefaultEmpty(*item, key)) {
        toClear.push_back(e.id);
      }
      break;
    }
  }
  for (ComponentId cid : toClear)
    data.clear(cid);

  if (data.unknownPatch) {
    std::erase_if(data.unknownPatch->removedComponents,
                  [item](const std::string &key) {
                    return !itemPrototypeHasComponent(*item, key);
                  });
    std::erase_if(data.unknownPatch->extraComponents,
                  [item](const auto &entry) {
                    return matchesPrototype(*item, entry.first, entry.second);
                  });
    if (data.unknownPatch->empty())
      data.unknownPatch = CopyableBox<UnknownPatchData>{};
  }
}

bool mayNeedItemComponentNormalization(const ItemComponentData &data) {
  return !data.entries.empty() || static_cast<bool>(data.unknownPatch);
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
  const nbt::Tag *tag = stack.components->getExtra(ComponentId::AttributeModifiers);
  if (!tag || !tag->isList())
    return 0.0f;
  float total = 0.0f;
  for (const nbt::Tag &entry : tag->asList()) {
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

void appendPlainTextFromTag(const nbt::Tag &tag, std::string &text,
                            int depth = 0) {
  if (depth >= 64)
    return;
  if (tag.isString()) {
    text.append(tag.asStringView());
  } else if (tag.isList()) {
    for (const nbt::Tag &entry : tag.asList()) {
      if (entry.isCompound() && entry.asCompound().size() == 1) {
        if (const nbt::Tag *inner = entry.get("")) {
          appendPlainTextFromTag(*inner, text, depth + 1);
          continue;
        }
      }
      appendPlainTextFromTag(entry, text, depth + 1);
    }
  } else if (tag.isCompound()) {
    for (std::string_view key :
         {"text", "fallback", "translate", "selector", "keybind", "nbt"}) {
      if (auto value = nbt_util::getString(tag, key)) {
        text.append(*value);
        break;
      }
    }
    if (const nbt::Tag *extra = tag.get("extra"); extra && extra->isList())
      appendPlainTextFromTag(*extra, text, depth + 1);
  }
}

} // namespace

namespace detail {
std::span<const ToolRuleDef> allItemToolRules() noexcept;
std::size_t blockToItemEntryCount() noexcept;
void forEachBlockToItemEntry(
    void (*fn)(std::string_view blockName, const Item *item, void *ctx),
    void *ctx);

void registerItemCustomDataParser(ItemCustomDataParserFn fn) noexcept {
  gCustomDataParser.store(fn, std::memory_order_release);
}

std::vector<Item *> snapshotMutableItems() {
  std::scoped_lock lock(tablesMutex());
  return registryStorage().ordered;
}
} // namespace detail

void registerItemBinder(ItemBinderFn fn) {
  if (!fn)
    return;
  std::scoped_lock lock(detail::tablesMutex());
  auto &storage = registryStorage();
  if (std::find(storage.binders.begin(), storage.binders.end(), fn) !=
      storage.binders.end()) {
    return;
  }
  storage.binders.push_back(fn);
  try {
    const std::size_t existingCount = storage.ordered.size();
    for (std::size_t i = 0; i < existingCount; ++i)
      fn(*storage.ordered[i]);
  } catch (...) {
    std::erase(storage.binders, fn);
    throw;
  }
}

std::vector<const Item *> registeredItems() {
  std::scoped_lock lock(detail::tablesMutex());
  const auto &ordered = registryStorage().ordered;
  return {ordered.begin(), ordered.end()};
}

Item::Item(std::string name, ItemMetadata meta)
    : name_(canonicalId(name)), meta_(meta) {
  std::scoped_lock lock(detail::tablesMutex());
  auto &storage = registryStorage();
  const auto checkAvailable = [&] {
    if (name_.empty() || storage.byName.contains(name_))
      throw std::invalid_argument("empty or duplicate item name");
    if (meta_.id < storage.byId.size() && storage.byId[meta_.id])
      throw std::invalid_argument("duplicate item id");
  };
  checkAvailable();

  // Bind before publication: even reentrant snapshots cannot capture a
  // partially constructed item. Nested binders also apply to this item once.
  for (std::size_t i = 0; i < storage.binders.size(); ++i)
    storage.binders[i](*this);
  checkAvailable();

  const auto oldSize = storage.byId.size();
  if (oldSize <= meta_.id)
    storage.byId.resize(meta_.id + 1u, nullptr);
  try {
    storage.ordered.push_back(this);
    try {
      storage.byName.emplace(name_, this);
    } catch (...) {
      storage.ordered.pop_back();
      throw;
    }
  } catch (...) {
    storage.byId.resize(oldSize);
    throw;
  }
  storage.byId[meta_.id] = this;
}

Item::~Item() {
  // Also covers legacy scoped construction and failure to commit ownership.
  std::scoped_lock lock(detail::tablesMutex());
  auto &storage = registryStorage();
  storage.byId[meta_.id] = nullptr;
  storage.byName.erase(name_);
  std::erase(storage.ordered, this);
  if (storage.snapshot)
    std::erase(*storage.snapshot, this);
}

const Item &registerDynamicItem(std::string name, ItemMetadata meta) {
  std::scoped_lock lock(detail::tablesMutex());
  auto owner = std::make_unique<DynamicItem>(std::move(name), meta);
  const Item &item = owner->item;
  registryStorage().owned.push_back(std::move(owner));
  return item;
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

// ---- PatchEntry lifecycle & equality ---------------------------------------

void PatchEntry::destroyValue() noexcept {
  switch (kind) {
  case ComponentValueKind::Removed:
  case ComponentValueKind::Unit:
  case ComponentValueKind::Int32:
  case ComponentValueKind::Uint32:
    break;
  case ComponentValueKind::String:
    rawPtr<std::string>()->~basic_string();
    break;
  case ComponentValueKind::NbtTag:
    rawPtr<nbt::Tag>()->~Tag();
    break;
  case ComponentValueKind::ItemStackList:
    rawPtr<ItemStackList>()->~ItemStackList();
    break;
  case ComponentValueKind::EnchantmentMap:
    rawPtr<CopyableBox<EnchantmentMap>>()->~CopyableBox();
    break;
  case ComponentValueKind::BlockStateMap:
    rawPtr<CopyableBox<BlockStateMap>>()->~CopyableBox();
    break;
  case ComponentValueKind::PotionContents:
    rawPtr<CopyableBox<PotionContentsData>>()->~CopyableBox();
    break;
  case ComponentValueKind::WritableBook:
    rawPtr<CopyableBox<WritableBookContent>>()->~CopyableBox();
    break;
  case ComponentValueKind::WrittenBook:
    rawPtr<CopyableBox<WrittenBookContent>>()->~CopyableBox();
    break;
  case ComponentValueKind::LodestoneTracker:
    rawPtr<CopyableBox<LodestoneTracker>>()->~CopyableBox();
    break;
  case ComponentValueKind::FireworkExplosion:
    rawPtr<CopyableBox<FireworkExplosionData>>()->~CopyableBox();
    break;
  case ComponentValueKind::Fireworks:
    rawPtr<CopyableBox<FireworksData>>()->~CopyableBox();
    break;
  case ComponentValueKind::UseCooldown:
    rawPtr<CopyableBox<UseCooldownData>>()->~CopyableBox();
    break;
  }
  kind = ComponentValueKind::Removed;
}

void PatchEntry::copyValueFrom(const PatchEntry &other) {
  switch (other.kind) {
  case ComponentValueKind::Removed:
  case ComponentValueKind::Unit:
    break;
  case ComponentValueKind::Int32:
    ::new (static_cast<void *>(storage))
        std::int32_t(*other.rawPtr<std::int32_t>());
    break;
  case ComponentValueKind::Uint32:
    ::new (static_cast<void *>(storage))
        std::uint32_t(*other.rawPtr<std::uint32_t>());
    break;
  case ComponentValueKind::String:
    ::new (static_cast<void *>(storage))
        std::string(*other.rawPtr<std::string>());
    break;
  case ComponentValueKind::NbtTag:
    ::new (static_cast<void *>(storage)) nbt::Tag(*other.rawPtr<nbt::Tag>());
    break;
  case ComponentValueKind::ItemStackList:
    ::new (static_cast<void *>(storage))
        ItemStackList(*other.rawPtr<ItemStackList>());
    break;
  case ComponentValueKind::EnchantmentMap:
    ::new (static_cast<void *>(storage)) CopyableBox<EnchantmentMap>(
        *other.rawPtr<CopyableBox<EnchantmentMap>>());
    break;
  case ComponentValueKind::BlockStateMap:
    ::new (static_cast<void *>(storage)) CopyableBox<BlockStateMap>(
        *other.rawPtr<CopyableBox<BlockStateMap>>());
    break;
  case ComponentValueKind::PotionContents:
    ::new (static_cast<void *>(storage)) CopyableBox<PotionContentsData>(
        *other.rawPtr<CopyableBox<PotionContentsData>>());
    break;
  case ComponentValueKind::WritableBook:
    ::new (static_cast<void *>(storage)) CopyableBox<WritableBookContent>(
        *other.rawPtr<CopyableBox<WritableBookContent>>());
    break;
  case ComponentValueKind::WrittenBook:
    ::new (static_cast<void *>(storage)) CopyableBox<WrittenBookContent>(
        *other.rawPtr<CopyableBox<WrittenBookContent>>());
    break;
  case ComponentValueKind::LodestoneTracker:
    ::new (static_cast<void *>(storage)) CopyableBox<LodestoneTracker>(
        *other.rawPtr<CopyableBox<LodestoneTracker>>());
    break;
  case ComponentValueKind::FireworkExplosion:
    ::new (static_cast<void *>(storage)) CopyableBox<FireworkExplosionData>(
        *other.rawPtr<CopyableBox<FireworkExplosionData>>());
    break;
  case ComponentValueKind::Fireworks:
    ::new (static_cast<void *>(storage))
        CopyableBox<FireworksData>(*other.rawPtr<CopyableBox<FireworksData>>());
    break;
  case ComponentValueKind::UseCooldown:
    ::new (static_cast<void *>(storage)) CopyableBox<UseCooldownData>(
        *other.rawPtr<CopyableBox<UseCooldownData>>());
    break;
  }
  id = other.id;
  kind = other.kind;
}

void PatchEntry::moveValueFrom(PatchEntry &&other) noexcept {
  switch (other.kind) {
  case ComponentValueKind::Removed:
  case ComponentValueKind::Unit:
    break;
  case ComponentValueKind::Int32:
    ::new (static_cast<void *>(storage))
        std::int32_t(*other.rawPtr<std::int32_t>());
    break;
  case ComponentValueKind::Uint32:
    ::new (static_cast<void *>(storage))
        std::uint32_t(*other.rawPtr<std::uint32_t>());
    break;
  case ComponentValueKind::String:
    ::new (static_cast<void *>(storage))
        std::string(std::move(*other.rawPtr<std::string>()));
    break;
  case ComponentValueKind::NbtTag:
    ::new (static_cast<void *>(storage))
        nbt::Tag(std::move(*other.rawPtr<nbt::Tag>()));
    break;
  case ComponentValueKind::ItemStackList:
    ::new (static_cast<void *>(storage))
        ItemStackList(std::move(*other.rawPtr<ItemStackList>()));
    break;
  case ComponentValueKind::EnchantmentMap:
    ::new (static_cast<void *>(storage)) CopyableBox<EnchantmentMap>(
        std::move(*other.rawPtr<CopyableBox<EnchantmentMap>>()));
    break;
  case ComponentValueKind::BlockStateMap:
    ::new (static_cast<void *>(storage)) CopyableBox<BlockStateMap>(
        std::move(*other.rawPtr<CopyableBox<BlockStateMap>>()));
    break;
  case ComponentValueKind::PotionContents:
    ::new (static_cast<void *>(storage)) CopyableBox<PotionContentsData>(
        std::move(*other.rawPtr<CopyableBox<PotionContentsData>>()));
    break;
  case ComponentValueKind::WritableBook:
    ::new (static_cast<void *>(storage)) CopyableBox<WritableBookContent>(
        std::move(*other.rawPtr<CopyableBox<WritableBookContent>>()));
    break;
  case ComponentValueKind::WrittenBook:
    ::new (static_cast<void *>(storage)) CopyableBox<WrittenBookContent>(
        std::move(*other.rawPtr<CopyableBox<WrittenBookContent>>()));
    break;
  case ComponentValueKind::LodestoneTracker:
    ::new (static_cast<void *>(storage)) CopyableBox<LodestoneTracker>(
        std::move(*other.rawPtr<CopyableBox<LodestoneTracker>>()));
    break;
  case ComponentValueKind::FireworkExplosion:
    ::new (static_cast<void *>(storage)) CopyableBox<FireworkExplosionData>(
        std::move(*other.rawPtr<CopyableBox<FireworkExplosionData>>()));
    break;
  case ComponentValueKind::Fireworks:
    ::new (static_cast<void *>(storage)) CopyableBox<FireworksData>(
        std::move(*other.rawPtr<CopyableBox<FireworksData>>()));
    break;
  case ComponentValueKind::UseCooldown:
    ::new (static_cast<void *>(storage)) CopyableBox<UseCooldownData>(
        std::move(*other.rawPtr<CopyableBox<UseCooldownData>>()));
    break;
  }
  id = other.id;
  kind = other.kind;
}

PatchEntry::PatchEntry(const PatchEntry &other) { copyValueFrom(other); }
PatchEntry::PatchEntry(PatchEntry &&other) noexcept {
  moveValueFrom(std::move(other));
}
PatchEntry &PatchEntry::operator=(const PatchEntry &other) {
  if (this == &other)
    return *this;
  destroyValue();
  copyValueFrom(other);
  return *this;
}
PatchEntry &PatchEntry::operator=(PatchEntry &&other) noexcept {
  if (this == &other)
    return *this;
  destroyValue();
  moveValueFrom(std::move(other));
  return *this;
}
PatchEntry::~PatchEntry() { destroyValue(); }

bool PatchEntry::operator==(const PatchEntry &other) const {
  if (id != other.id || kind != other.kind)
    return false;
  switch (kind) {
  case ComponentValueKind::Removed:
  case ComponentValueKind::Unit:
    return true;
  case ComponentValueKind::Int32:
    return *rawPtr<std::int32_t>() == *other.rawPtr<std::int32_t>();
  case ComponentValueKind::Uint32:
    return *rawPtr<std::uint32_t>() == *other.rawPtr<std::uint32_t>();
  case ComponentValueKind::String:
    return *rawPtr<std::string>() == *other.rawPtr<std::string>();
  case ComponentValueKind::NbtTag:
    return nbt_util::tagsEqual(*rawPtr<nbt::Tag>(), *other.rawPtr<nbt::Tag>());
  case ComponentValueKind::ItemStackList:
    return *rawPtr<ItemStackList>() == *other.rawPtr<ItemStackList>();
  case ComponentValueKind::EnchantmentMap:
    return *rawPtr<CopyableBox<EnchantmentMap>>() ==
           *other.rawPtr<CopyableBox<EnchantmentMap>>();
  case ComponentValueKind::BlockStateMap:
    return *rawPtr<CopyableBox<BlockStateMap>>() ==
           *other.rawPtr<CopyableBox<BlockStateMap>>();
  case ComponentValueKind::PotionContents:
    return *rawPtr<CopyableBox<PotionContentsData>>() ==
           *other.rawPtr<CopyableBox<PotionContentsData>>();
  case ComponentValueKind::WritableBook:
    return *rawPtr<CopyableBox<WritableBookContent>>() ==
           *other.rawPtr<CopyableBox<WritableBookContent>>();
  case ComponentValueKind::WrittenBook:
    return *rawPtr<CopyableBox<WrittenBookContent>>() ==
           *other.rawPtr<CopyableBox<WrittenBookContent>>();
  case ComponentValueKind::LodestoneTracker:
    return *rawPtr<CopyableBox<LodestoneTracker>>() ==
           *other.rawPtr<CopyableBox<LodestoneTracker>>();
  case ComponentValueKind::FireworkExplosion:
    return *rawPtr<CopyableBox<FireworkExplosionData>>() ==
           *other.rawPtr<CopyableBox<FireworkExplosionData>>();
  case ComponentValueKind::Fireworks:
    return *rawPtr<CopyableBox<FireworksData>>() ==
           *other.rawPtr<CopyableBox<FireworksData>>();
  case ComponentValueKind::UseCooldown:
    return *rawPtr<CopyableBox<UseCooldownData>>() ==
           *other.rawPtr<CopyableBox<UseCooldownData>>();
  }
  return false;
}

bool UnknownPatchData::operator==(const UnknownPatchData &other) const {
  if (removedComponents != other.removedComponents ||
      extraComponents.size() != other.extraComponents.size())
    return false;
  for (const auto &[k, v] : extraComponents) {
    const auto it = other.extraComponents.find(k);
    if (it == other.extraComponents.end() ||
        !nbt_util::tagsEqual(v, it->second))
      return false;
  }
  return true;
}

// ---- ItemComponentData methods ---------------------------------------------

const nbt::Tag *
ItemComponentData::getExtra(std::string_view key) const noexcept {
  if (key.empty())
    return nullptr;
  if (auto cid = componentIdByName(key)) {
    return getExtra(*cid);
  }
  if (!unknownPatch || unknownPatch->extraComponents.empty())
    return nullptr;
  const std::string canonical = canonicalId(key);
  const auto it = unknownPatch->extraComponents.find(canonical);
  return it != unknownPatch->extraComponents.end() ? &it->second : nullptr;
}

nbt::Tag &ItemComponentData::setExtra(std::string_view key, nbt::Tag value) {
  if (auto cid = componentIdByName(key)) {
    return setExtra(*cid, std::move(value));
  }
  auto &up = ensureUnknownPatch();
  const std::string canonical = canonicalId(key);
  std::erase(up.removedComponents, canonical);
  auto [it, _] = up.extraComponents.insert_or_assign(canonical, std::move(value));
  return it->second;
}

bool ItemComponentData::eraseExtra(std::string_view key) noexcept {
  if (key.empty())
    return false;
  if (auto cid = componentIdByName(key)) {
    return eraseExtra(*cid);
  }
  if (!unknownPatch || unknownPatch->extraComponents.empty())
    return false;
  const bool erased = unknownPatch->extraComponents.erase(canonicalId(key)) > 0;
  if (erased && unknownPatch->empty())
    unknownPatch = CopyableBox<UnknownPatchData>{};
  return erased;
}

bool ItemComponentData::hasAnyExtra() const noexcept {
  for (const PatchEntry &e : entries) {
    if (e.kind == ComponentValueKind::NbtTag &&
        e.id != ComponentId::CustomName && e.id != ComponentId::ItemName)
      return true;
  }
  return unknownPatch && !unknownPatch->extraComponents.empty();
}

std::size_t ItemComponentData::extraCount() const noexcept {
  std::size_t n = 0;
  for (const PatchEntry &e : entries) {
    if (e.kind == ComponentValueKind::NbtTag &&
        e.id != ComponentId::CustomName && e.id != ComponentId::ItemName)
      ++n;
  }
  if (unknownPatch)
    n += unknownPatch->extraComponents.size();
  return n;
}

bool ItemComponentData::isComponentRemoved(
    std::string_view componentId) const noexcept {
  if (componentId.empty())
    return false;
  if (componentId.front() == '!')
    componentId.remove_prefix(1);
  if (componentId.empty())
    return false;
  if (auto cid = componentIdByName(componentId)) {
    return isRemoved(*cid);
  }
  if (!unknownPatch || unknownPatch->removedComponents.empty())
    return false;
  const std::string key = canonicalId(componentId);
  return std::binary_search(unknownPatch->removedComponents.begin(),
                            unknownPatch->removedComponents.end(), key);
}

void ItemComponentData::markComponentRemoved(std::string_view componentId) {
  if (componentId.empty())
    return;
  if (componentId.front() == '!')
    componentId.remove_prefix(1);
  if (componentId.empty())
    return;
  if (auto cid = componentIdByName(componentId)) {
    markRemoved(*cid);
    return;
  }
  const std::string key = canonicalId(componentId);
  if (key.empty())
    return;
  auto &up = ensureUnknownPatch();
  up.extraComponents.erase(key);
  const auto it = std::lower_bound(up.removedComponents.begin(),
                                   up.removedComponents.end(), key);
  if (it == up.removedComponents.end() || *it != key)
    up.removedComponents.insert(it, key);
}

void ItemComponentData::unmarkComponentRemoved(std::string_view componentId) {
  if (componentId.empty())
    return;
  if (componentId.front() == '!')
    componentId.remove_prefix(1);
  if (componentId.empty())
    return;
  if (auto cid = componentIdByName(componentId)) {
    unmarkRemoved(*cid);
    return;
  }
  if (!unknownPatch || unknownPatch->removedComponents.empty())
    return;
  const std::string key = canonicalId(componentId);
  std::erase(unknownPatch->removedComponents, key);
  if (unknownPatch->empty())
    unknownPatch = CopyableBox<UnknownPatchData>{};
}

bool ItemComponentData::hasAnyRemoved() const noexcept {
  for (const PatchEntry &e : entries) {
    if (e.isRemoved())
      return true;
  }
  return unknownPatch && !unknownPatch->removedComponents.empty();
}

std::string ItemComponentData::extractPlainText(const nbt::Tag &tag) {
  std::string out;
  appendPlainTextFromTag(tag, out);
  return out;
}

std::optional<std::string> ItemComponentData::customNamePlain() const {
  const nbt::Tag *tag = get<ComponentId::CustomName>();
  if (!tag || (!tag->isString() && !tag->isCompound() && !tag->isList()))
    return std::nullopt;
  return extractPlainText(*tag);
}

std::optional<std::string> ItemComponentData::itemNamePlain() const {
  const nbt::Tag *tag = get<ComponentId::ItemName>();
  if (!tag || (!tag->isString() && !tag->isCompound() && !tag->isList()))
    return std::nullopt;
  return extractPlainText(*tag);
}

void ItemComponentData::setCustomName(std::string text) {
  set<ComponentId::CustomName>(nbt_util::strTag(std::move(text)));
}

void ItemComponentData::setItemName(std::string text) {
  set<ComponentId::ItemName>(nbt_util::strTag(std::move(text)));
}

bool ItemComponentData::operator==(const ItemComponentData &other) const {
  if (touchedMask != other.touchedMask || entries.size() != other.entries.size())
    return false;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (entries[i] != other.entries[i])
      return false;
  }
  const bool aEmpty = !unknownPatch || unknownPatch->empty();
  const bool bEmpty = !other.unknownPatch || other.unknownPatch->empty();
  if (aEmpty && bEmpty)
    return true;
  if (aEmpty != bEmpty)
    return false;
  return *unknownPatch == *other.unknownPatch;
}

const Item &airItem() { return Items::AIR; }

const Item *itemByName(std::string_view name) {
  if (name.empty())
    return nullptr;
  const std::string key = canonicalId(name);
  std::scoped_lock lock(detail::tablesMutex());
  const auto &m = registryStorage().byName;
  const auto it = m.find(key);
  return it == m.end() ? nullptr : it->second;
}

const Item *itemById(std::uint16_t id) {
  std::scoped_lock lock(detail::tablesMutex());
  const auto &v = registryStorage().byId;
  return id < v.size() ? v[id] : nullptr;
}

const std::vector<const Item *> &allItems() {
  std::scoped_lock lock(detail::tablesMutex());
  auto &storage = registryStorage();
  if (!storage.snapshot) {
    std::vector<const Item *> out;
    out.reserve(storage.byId.size());
    for (const Item *ptr : storage.byId) {
      if (ptr)
        out.push_back(ptr);
    }
    storage.snapshot.emplace(std::move(out));
  }
  return *storage.snapshot;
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
#ifdef TUFF_CARPET
  if (carpet::stackableShulkerBoxes != "false" && item_ &&
      id().ends_with("shulker_box")) {
    const int limit = carpet::shulkerStackLimit();
    const auto *block = item_->primaryBlock();
    if (limit > 1 && block && block->isShulkerBox()) {
      if (!components)
        return limit;
      const auto contents = components->query<ComponentId::Container>();
      if (!contents.isPresent() ||
          std::none_of(contents.value->begin(), contents.value->end(),
                       [](const ItemStack &slot) { return !slot.empty(); }))
        return limit;
    }
  }
#endif
  if (components) {
    const auto q = components->query<ComponentId::MaxStackSize>();
    if (q.isRemoved())
      return 1;
    if (q.isPresent())
      return std::clamp(*q.value, 1, 99);
  }
  if (const Item *it = item())
    return it->maxStackSize();
  return 64;
}

int ItemStack::maxDamage() const {
  if (components) {
    const auto q = components->query<ComponentId::MaxDamage>();
    if (q.isRemoved())
      return 0;
    if (q.isPresent())
      return std::max(0, *q.value);
  }
  if (const Item *it = item())
    return it->maxDamage();
  return 0;
}

int ItemStack::damageValue() const {
  if (!components)
    return 0;
  const auto *dmg = components->get<ComponentId::Damage>();
  if (!dmg)
    return 0;
  return std::clamp(*dmg, 0, maxDamage());
}

bool ItemStack::isDamaged() const {
  return isDamageableItem() && damageValue() > 0;
}

bool ItemStack::isDamageableItem() const {
  if (empty() || maxDamage() <= 0 || isUnbreakable())
    return false;
  if (components && components->isRemoved(ComponentId::Damage))
    return false;
  return item_->maxDamage() > 0 ||
         (components && components->has(ComponentId::Damage));
}

bool ItemStack::isUnbreakable() const {
  return components && components->has(ComponentId::Unbreakable);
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

int ItemStack::fuelBurnTime() const { return itemFuelBurnTime(*this); }

float ItemStack::compostChance() const {
  if (empty())
    return 0.0f;
  if (const Item *it = item())
    return it->compostChance();
  return 0.0f;
}

int ItemStack::enchantmentLevel(std::string_view enchantmentId) const {
  if (!components)
    return 0;
  const auto *enchs = components->get<ComponentId::Enchantments>();
  if (!enchs || enchs->empty())
    return 0;
  const std::string key = canonicalId(enchantmentId);
  const auto it = enchs->find(key);
  return it == enchs->end() ? 0 : std::max(0, it->second);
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
  if (auto cid = componentIdByName(componentId)) {
    if (stack.components) {
      if (stack.components->isRemoved(*cid))
        return false;
      if (stack.components->has(*cid))
        return true;
    }
    return itemPrototypeHasComponent(*stack.item(), componentNameById(*cid));
  }
  const std::string key = canonicalComponentId(componentId);
  if (key.empty())
    return false;
  if (stack.components) {
    if (stack.components->isComponentRemoved(key))
      return false;
    if (stack.components->hasExtra(key))
      return true;
  }
  return itemPrototypeHasComponent(*stack.item(), key);
}

bool itemIsFood(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return false;
  if (stack.components) {
    if (stack.components->isRemoved(ComponentId::Food))
      return false;
    if (stack.components->has(ComponentId::Food))
      return true;
  }
  return stack.item()->isFood();
}

int itemFoodNutrition(const ItemStack &stack) {
  if (!itemIsFood(stack))
    return 0;
  if (stack.components) {
    if (const nbt::Tag *food = stack.components->getExtra(ComponentId::Food);
        food && food->isCompound()) {
      return static_cast<int>(std::max<std::int64_t>(
          0, nbt_util::getInt(*food, "nutrition").value_or(0)));
    }
  }
  return stack.item()->nutrition();
}

float itemFoodSaturation(const ItemStack &stack) {
  if (!itemIsFood(stack))
    return 0.0f;
  if (stack.components) {
    if (const nbt::Tag *food = stack.components->getExtra(ComponentId::Food);
        food && food->isCompound()) {
      const nbt::Tag *satTag = nbt_util::getField(*food, "saturation");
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
    if (const nbt::Tag *food = stack.components->getExtra(ComponentId::Food);
        food && food->isCompound())
      return nbt_util::getBool(*food, "can_always_eat").value_or(false);
  }
  return stack.item()->canAlwaysEat();
}

bool itemIsConsumable(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return false;
  if (stack.components) {
    if (stack.components->isRemoved(ComponentId::Consumable))
      return false;
    if (stack.components->has(ComponentId::Consumable))
      return true;
  }
  return itemPrototypeHasComponent(*stack.item(), "minecraft:consumable");
}

float itemConsumeSeconds(const ItemStack &stack) {
  if (!itemIsConsumable(stack))
    return 0.0f;
  if (stack.components) {
    if (const nbt::Tag *cons =
            stack.components->getExtra(ComponentId::Consumable);
        cons && cons->isCompound()) {
      const nbt::Tag *secTag = nbt_util::getField(*cons, "consume_seconds");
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
  if (stack.components) {
    if (stack.components->isRemoved(ComponentId::AttributeModifiers))
      return 0.0f;
    if (stack.components->has(ComponentId::AttributeModifiers))
      return sumAttributeModifierExtra(stack, "minecraft:attack_damage");
  }
  return stack.item()->attackDamageBonus();
}

float itemAttackSpeedModifier(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (stack.components) {
    if (stack.components->isRemoved(ComponentId::AttributeModifiers))
      return 0.0f;
    if (stack.components->has(ComponentId::AttributeModifiers))
      return sumAttributeModifierExtra(stack, "minecraft:attack_speed");
  }
  return stack.item()->attackSpeedModifier();
}

float itemArmorValue(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (stack.components) {
    if (stack.components->isRemoved(ComponentId::AttributeModifiers))
      return 0.0f;
    if (stack.components->has(ComponentId::AttributeModifiers))
      return sumAttributeModifierExtra(stack, "minecraft:armor");
  }
  return stack.item()->armorValue();
}

float itemArmorToughness(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (stack.components) {
    if (stack.components->isRemoved(ComponentId::AttributeModifiers))
      return 0.0f;
    if (stack.components->has(ComponentId::AttributeModifiers))
      return sumAttributeModifierExtra(stack, "minecraft:armor_toughness");
  }
  return stack.item()->armorToughness();
}

float itemKnockbackResistance(const ItemStack &stack) {
  if (stack.empty() || !stack.item())
    return 0.0f;
  if (stack.components) {
    if (stack.components->isRemoved(ComponentId::AttributeModifiers))
      return 0.0f;
    if (stack.components->has(ComponentId::AttributeModifiers))
      return sumAttributeModifierExtra(stack, "minecraft:knockback_resistance");
  }
  return stack.item()->knockbackResistance();
}

ItemStack withItemDamage(ItemStack stack, int damage) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  const int limit = stack.maxDamage();
  const int clamped =
      limit > 0 ? std::clamp(damage, 0, limit) : std::max(0, damage);
  if (clamped == 0 && stack.item()->maxDamage() > 0)
    data->clear(ComponentId::Damage);
  else
    data->set<ComponentId::Damage>(clamped);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemUnbreakable(ItemStack stack, bool unbreakable) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->setUnbreakable(unbreakable);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemCustomName(ItemStack stack, std::string name) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->setCustomName(std::move(name));
  stack.components = std::move(data);
  return stack;
}

ItemStack withItemBlockState(ItemStack stack,
                             std::map<std::string, std::string> props) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (props.empty())
    data->clear(ComponentId::BlockState);
  else
    data->set<ComponentId::BlockState>(std::move(props));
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
    if (auto *enchs = data->getMut<ComponentId::Enchantments>()) {
      enchs->erase(key);
      if (enchs->empty())
        data->clear(ComponentId::Enchantments);
    }
  } else {
    data->getOrEmplace<ComponentId::Enchantments>()[key] = level;
  }
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemMapId(ItemStack stack, int mapId) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->set<ComponentId::MapId>(mapId);
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemWritableBook(ItemStack stack,
                               std::vector<std::string> pages) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (pages.empty()) {
    data->clear(ComponentId::WritableBookContent);
  } else {
    WritableBookContent book;
    book.pages = std::move(pages);
    data->set<ComponentId::WritableBookContent>(std::move(book));
  }
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemWrittenBook(ItemStack stack, WrittenBookContent content) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->set<ComponentId::WrittenBookContent>(std::move(content));
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemInstrument(ItemStack stack, std::string instrumentId) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (instrumentId.empty())
    data->clear(ComponentId::Instrument);
  else
    data->set<ComponentId::Instrument>(canonicalId(instrumentId));
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemLodestoneTracker(ItemStack stack, LodestoneTracker tracker) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->set<ComponentId::LodestoneTracker>(std::move(tracker));
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemFireworks(ItemStack stack, FireworksData fireworks) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  data->set<ComponentId::Fireworks>(std::move(fireworks));
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemUseCooldown(ItemStack stack, float seconds,
                              std::optional<std::string> cooldownGroup) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  if (seconds <= 0.0f) {
    data->clear(ComponentId::UseCooldown);
  } else {
    UseCooldownData cd;
    cd.seconds = seconds;
    if (cooldownGroup && !cooldownGroup->empty())
      cd.cooldownGroup = canonicalId(*cooldownGroup);
    data->set<ComponentId::UseCooldown>(std::move(cd));
  }
  stack.components = data->empty() ? nullptr : std::move(data);
  return stack;
}

ItemStack withItemBundleContents(ItemStack stack, std::vector<ItemStack> items) {
  if (stack.empty())
    return stack;
  auto data = cloneOrCreateComponents(stack);
  std::erase_if(items, [](const ItemStack &s) { return s.empty(); });
  if (items.empty() &&
      itemPrototypeHasComponent(*stack.item(), "minecraft:bundle_contents"))
    data->clear(ComponentId::BundleContents);
  else
    data->set<ComponentId::BundleContents>(std::move(items));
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
