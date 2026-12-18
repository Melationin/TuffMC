#include "tuff/world/item/item_nbt_codec.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/commands/command_arguments.hpp"

// `ItemComponentData` 的完整定义在 `item.hpp` 中（后者 include 本文件的头以复用编码器），
// 因此实现文件必须额外包含它。这里不存在循环包含：头文件只依赖 `ItemStack`/`MobEffectInstance`。
#include "tuff/world/item/item.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace tuff {

std::optional<nbt::Tag> detail::parseItemCustomData(std::string_view snbt) {
  command::StringReader reader(snbt);
  auto compound = command::parseSnbtCompound(reader);
  reader.skipWhitespace();
  return reader.canRead() ? std::nullopt : std::move(compound);
}

namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;

/// 补齐 `minecraft:` 命名空间前缀，与物品/附魔/药水 ID 的规范化口径保持一致。
std::string canonicalId(std::string_view name) {
  if (name.empty())
    return {};
  if (name.find(':') != std::string_view::npos)
    return std::string(name);
  return std::string("minecraft:") + std::string(name);
}

/// 判定 NBT 数值类型（Byte/Short/Int/Long）。组件解码沿用迁移前「任一数值类型均可」的宽容口径。
bool isNumericTag(const nbt::Tag &tag) { return tag.isInteger(); }

/// 递归解码单条状态效果；`fallback` 仅用于 `hidden_effect` 缺省 `id` 时继承外层效果
/// （与迁移前 `decodeMobEffectDetails` 的语义完全一致）。
codec::CodecResult<MobEffectInstance>
decodeEffectDetails(const nbt::Tag &tag, std::optional<MobEffectId> fallback) {
  using codec::CodecErrorCode;
  using codec::CodecResult;
  if (!tag.isCompound())
    return CodecResult<MobEffectInstance>::fail(CodecErrorCode::InvalidType,
                                                "mob effect is not a compound");

  MobEffectId effect = MobEffectId::Speed;
  const nbt::Tag *idTag = nbt_util::getField(tag, "id");
  if (idTag) {
    if (!idTag->isString())
      return CodecResult<MobEffectInstance>::fail(CodecErrorCode::InvalidType,
                                                  "mob effect id is not a string");
    const auto resolved = mobEffectIdFromName(idTag->asStringView());
    if (!resolved)
      return CodecResult<MobEffectInstance>::fail(CodecErrorCode::InvalidValue,
                                                  "unknown mob effect id");
    effect = *resolved;
  } else if (fallback) {
    effect = *fallback;
  } else {
    return CodecResult<MobEffectInstance>::fail(CodecErrorCode::Missing,
                                                "missing mob effect id");
  }

  const int amplifier =
      std::clamp<int>(static_cast<int>(nbt_util::getInt(tag, "amplifier").value_or(0)),
                      0, 255);
  const int duration =
      static_cast<int>(nbt_util::getInt(tag, "duration").value_or(0));
  const bool ambient = nbt_util::getInt(tag, "ambient").value_or(0) != 0;
  const bool visible = nbt_util::getInt(tag, "show_particles").value_or(1) != 0;
  const bool showIcon =
      nbt_util::getInt(tag, "show_icon").value_or(visible ? 1 : 0) != 0;

  MobEffectInstance inst(effect, duration, amplifier, ambient, visible, showIcon);
  if (const nbt::Tag *hidden = nbt_util::getField(tag, "hidden_effect")) {
    // 保持迁移前的语义：嵌套 `hidden_effect` 无法解码时只丢弃该嵌套效果，
    // 主效果仍然可用；若把它当成整条失败会改变既有的药水存档读取行为。
    if (auto nested = decodeEffectDetails(*hidden, effect))
      inst.hiddenEffect = std::make_unique<MobEffectInstance>(std::move(nested.value()));
  }
  return CodecResult<MobEffectInstance>::ok(std::move(inst));
}

/// 编码单条状态效果（含递归 `hidden_effect`）。
nbt::Tag encodeEffectDetails(const MobEffectInstance &effect) {
  nbt::Tag entry = nbt_util::compoundTag();
  nbt_util::putTag(entry, "id",
                   nbt_util::strTag(std::string(mobEffectDef(effect.effect).name)));
  if (effect.amplifier > 0)
    nbt_util::putTag(entry, "amplifier", nbt_util::intTag(1, effect.amplifier));
  if (effect.duration != 0)
    nbt_util::putTag(entry, "duration", nbt_util::int32Tag(effect.duration));
  if (effect.ambient)
    nbt_util::putTag(entry, "ambient", nbt_util::byteTag(1));
  if (!effect.visible)
    nbt_util::putTag(entry, "show_particles", nbt_util::byteTag(0));
  if (effect.showIcon != effect.visible)
    nbt_util::putTag(entry, "show_icon",
                     nbt_util::byteTag(effect.showIcon ? 1 : 0));
  if (effect.hiddenEffect)
    nbt_util::putTag(entry, "hidden_effect", encodeEffectDetails(*effect.hiddenEffect));
  return entry;
}

/// 编码 `minecraft:potion_contents` 复合标签。
nbt::Tag encodePotionContents(const PotionContentsData &p) {
  nbt::Tag pot = nbt_util::compoundTag();
  if (!p.potionId.empty())
    nbt_util::putTag(pot, "potion", nbt_util::strTag(p.potionId));
  if (p.customColor)
    nbt_util::putTag(pot, "custom_color", nbt_util::int32Tag(*p.customColor));
  if (!p.customEffects.empty()) {
    nbt::Tag list = nbt::Tag::makeList(10);
    auto &elems = list.asList();
    for (const MobEffectInstance &eff : p.customEffects)
      elems.push_back(encodeEffectDetails(eff));
    nbt_util::putTag(pot, "custom_effects", std::move(list));
  }
  if (p.customName)
    nbt_util::putTag(pot, "custom_name", nbt_util::strTag(*p.customName));
  return pot;
}

/// 编码一个物品栈列表（`container`/`bundle_contents`/`charged_projectiles` 共用）。
void encodeStackList(nbt::Tag &out, const std::vector<ItemStack> &stacks) {
  out = nbt::Tag::makeList(10);
  auto &elems = out.asList();
  for (const ItemStack &entry : stacks) {
    if (!entry.empty())
      elems.push_back(codec::NbtCodec<ItemStack>::encode(entry));
  }
}

using StackDecodeResult = codec::CodecResult<ItemStack>;
using ComponentDecodeError = std::optional<codec::CodecError>;
using codec::CodecErrorCode;

StackDecodeResult decodeStackComponents(ItemStack stack,
                                       const nbt::Tag *components);

// Java's ListTag wraps non-compounds with an empty key in mixed NBT lists.
const nbt::Tag &unwrapListElement(const nbt::Tag &entry) {
  if (entry.isCompound() && entry.asCompound().size() == 1) {
    if (const nbt::Tag *wrapped = entry.get(""))
      return *wrapped;
  }
  return entry;
}

StackDecodeResult decodeModernStack(std::string_view id, const nbt::Tag *count,
                                   const nbt::Tag *components) {
  if (count && !count->isInteger())
    return StackDecodeResult::fail(CodecErrorCode::InvalidType,
                                   "item stack count is not an integer");
  const std::int64_t amount = count ? count->asNumber() : 1;
  if (amount < 1 || amount > 99)
    return StackDecodeResult::fail(CodecErrorCode::InvalidValue,
                                   "item stack count is outside 1..99");
  ItemStack stack = itemStack(id, static_cast<int>(amount));
  if (stack.empty())
    return StackDecodeResult::fail(CodecErrorCode::InvalidValue,
                                   "item stack has an invalid item id");
  if (components && !components->isCompound())
    return StackDecodeResult::fail(CodecErrorCode::InvalidType,
                                   "item stack components are not a compound");
  return decodeStackComponents(std::move(stack), components);
}

StackDecodeResult decodeStackTemplate(const nbt::Tag &tag) {
  if (!tag.isString() && !tag.isCompound())
    return StackDecodeResult::fail(CodecErrorCode::InvalidType,
                                   "item template is not a string or compound");
  const nbt::Tag *id = tag.isString() ? &tag : tag.get("id");
  if (!id)
    return StackDecodeResult::fail(CodecErrorCode::Missing,
                                   "item template is missing an id");
  if (!id->isString())
    return StackDecodeResult::fail(CodecErrorCode::InvalidType,
                                   "item template id is not a string");
  const nbt::Tag *count = nbt_util::getField(tag, "count");
  if (!count)
    count = nbt_util::getField(tag, "Count");
  auto decoded = decodeModernStack(id->asStringView(), count,
                                   nbt_util::getField(tag, "components"));
  if (decoded) {
    const ItemStack &stack = decoded.value();
    const int limit = stack.maxStackSize();
    if (stack.count > limit ||
        (limit > 1 && itemHasComponent(stack, "minecraft:max_damage")))
      return StackDecodeResult::ok(ItemStack{});
  }
  return decoded;
}

ComponentDecodeError decodeStackList(const nbt::Tag &listTag,
                                     std::vector<ItemStack> &out) {
  if (!listTag.isList())
    return codec::CodecError{CodecErrorCode::InvalidType,
                             "item templates are not a list"};
  std::vector<ItemStack> stacks;
  stacks.reserve(listTag.asList().size());
  for (const nbt::Tag &entry : listTag.asList()) {
    auto decoded = decodeStackTemplate(unwrapListElement(entry));
    if (!decoded)
      return decoded.error();
    if (!decoded.value().empty())
      stacks.push_back(std::move(decoded).value());
  }
  out = std::move(stacks);
  return std::nullopt;
}

/// 解码 `minecraft:potion_contents`，支持旧版直接以字符串表示药水 ID 的形式。
void decodePotionContents(const nbt::Tag &val, ItemComponentData &data) {
  if (val.isString()) {
    PotionContentsData p;
    p.potionId = canonicalId(val.asStringView());
    data.set<ComponentId::PotionContents>(std::move(p));
    return;
  }
  if (!val.isCompound())
    return;
  PotionContentsData p;
  if (const nbt::Tag *pot = nbt_util::getField(val, "potion");
      pot && pot->isString()) {
    p.potionId = canonicalId(pot->asStringView());
  }
  if (auto color = nbt_util::getInt(val, "custom_color"))
    p.customColor = static_cast<std::int32_t>(*color);
  if (const nbt::Tag *effects = nbt_util::getField(val, "custom_effects");
      effects && effects->isList()) {
    for (const nbt::Tag &entry : effects->asList()) {
      if (auto inst = codec::NbtCodec<MobEffectInstance>::decode(entry))
        p.customEffects.push_back(std::move(inst.value()));
    }
  }
  if (const nbt::Tag *name = nbt_util::getField(val, "custom_name");
      name && name->isString()) {
    p.customName = name->asString();
  }
  data.set<ComponentId::PotionContents>(std::move(p));
}

ComponentDecodeError decodeContainerContents(const nbt::Tag &listTag,
                                             std::vector<ItemStack> &out) {
  if (!listTag.isList())
    return codec::CodecError{CodecErrorCode::InvalidType,
                             "container slots are not a list"};
  std::vector<ItemStack> slots;
  for (const nbt::Tag &entry : listTag.asList()) {
    if (!entry.isCompound())
      return codec::CodecError{CodecErrorCode::InvalidType,
                               "container slot is not a compound"};
    const nbt::Tag *slotTag = nbt_util::getField(entry, "slot");
    const nbt::Tag *itemTag = nbt_util::getField(entry, "item");
    if (!slotTag || !itemTag)
      return codec::CodecError{CodecErrorCode::Missing,
                               "container entry is missing its slot or item"};
    if (!slotTag->isInteger())
      return codec::CodecError{CodecErrorCode::InvalidType,
                               "container slot index is not an integer"};
    auto decoded = decodeStackTemplate(*itemTag);
    if (!decoded)
      return decoded.error();
    // Legacy saves may contain valid items with slot indices outside the container.
    const std::int64_t slot = slotTag->asNumber();
    if (slot < 0 || slot > 255)
      continue;
    const auto index = static_cast<std::size_t>(slot);
    if (index >= slots.size())
      slots.resize(index + 1);
    slots[index] = std::move(decoded).value();
  }
  out = std::move(slots);
  return std::nullopt;
}

// ---------------------------------------------------------------------------
// DataComponent 的 NBT 静态描述表
//
// 每个组件占一对短小的独立静态函数（encode/decode），注册到 `kComponentNbtTable`。
// 分发不再依赖巨型 if/else 链：新增一个 26.1 组件只需「加 1 对函数 + 1 行表项」。
//
// 表的**物理顺序**决定 `components` 复合标签的键序（该顺序会被
// `nbt::writeRoot` 原样写盘），因此它必须与重构前 `encodeItemStackNbt` 的写入顺序
// 逐字节一致；新组件一律追加到表尾，**不要**按协议 ID 或字母序重排既有项。
// 解码与顺序无关（按 key 查表）。
// ---------------------------------------------------------------------------
struct ComponentNbtCodecEntry {
  std::string_view nbtKey;
  void (*encode)(const ItemComponentData &c, nbt::Tag &compOut);
  bool (*accepts)(const nbt::Tag &val);
  ComponentDecodeError (*decode)(const nbt::Tag &val, ItemComponentData &out);
};

template <void (*Decode)(const nbt::Tag &, ItemComponentData &)>
ComponentDecodeError decodeComponentValue(const nbt::Tag &val,
                                          ItemComponentData &out) {
  Decode(val, out);
  return std::nullopt;
}

// 迁移前每条分支都把「Tag 类型是否符合」写进条件里，类型不符时就落到最末的 else 分支，
// 把整个组件原样存进 `extraComponents`。`accepts` 复刻这一判定，保证行为不漂移：
// 少数组件在旧实现里**没有**类型判断（unbreakable / potion_contents / dyed_color），
// 它们对任何 Tag 类型都「消费」该组件。
bool acceptsAnyTag(const nbt::Tag &) { return true; }
bool acceptsNumericTag(const nbt::Tag &val) { return isNumericTag(val); }
bool acceptsStringOrCompoundTag(const nbt::Tag &val) {
  return val.isString() || val.isCompound();
}
bool acceptsCompoundTag(const nbt::Tag &val) { return val.isCompound(); }

void encodeMaxStackSizeNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const auto *v = c.get<ComponentId::MaxStackSize>())
    nbt_util::putTag(compOut, "minecraft:max_stack_size", nbt_util::int32Tag(*v));
}
void decodeMaxStackSizeNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (isNumericTag(val))
    out.set<ComponentId::MaxStackSize>(
        std::clamp(static_cast<int>(val.asNumber()), 1, 99));
}

void encodeMaxDamageNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const auto *v = c.get<ComponentId::MaxDamage>())
    nbt_util::putTag(compOut, "minecraft:max_damage", nbt_util::int32Tag(*v));
}
void decodeMaxDamageNbt(const nbt::Tag &val, ItemComponentData &out) {
  out.set<ComponentId::MaxDamage>(static_cast<int>(std::clamp<std::int64_t>(
      val.asNumber(), 0, std::numeric_limits<int>::max())));
}

void encodeDamageNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const auto *v = c.get<ComponentId::Damage>())
    nbt_util::putTag(compOut, "minecraft:damage",
                     nbt_util::int32Tag(std::max(0, *v)));
}
void decodeDamageNbt(const nbt::Tag &val, ItemComponentData &out) {
  out.set<ComponentId::Damage>(static_cast<int>(std::clamp<std::int64_t>(
      val.asNumber(), 0, std::numeric_limits<int>::max())));
}

void encodeUnbreakableNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (c.has(ComponentId::Unbreakable))
    nbt_util::putTag(compOut, "minecraft:unbreakable", nbt_util::compoundTag());
}
void decodeUnbreakableNbt(const nbt::Tag &, ItemComponentData &out) {
  out.set<ComponentId::Unbreakable>(UnitComponent{});
}

bool acceptsTextComponentTag(const nbt::Tag &val) {
  return val.isString() || val.isCompound() || val.isList();
}

std::string plainText(const nbt::Tag &tag) {
  return ItemComponentData::extractPlainText(tag);
}

void encodeCustomNameNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const nbt::Tag *tag = c.get<ComponentId::CustomName>())
    nbt_util::putTag(compOut, "minecraft:custom_name", *tag);
}
void decodeCustomNameNbt(const nbt::Tag &val, ItemComponentData &out) {
  out.set<ComponentId::CustomName>(val);
}

void encodeItemNameNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const nbt::Tag *tag = c.get<ComponentId::ItemName>())
    nbt_util::putTag(compOut, "minecraft:item_name", *tag);
}
void decodeItemNameNbt(const nbt::Tag &val, ItemComponentData &out) {
  out.set<ComponentId::ItemName>(val);
}

void encodeRepairCostNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const auto *v = c.get<ComponentId::RepairCost>())
    nbt_util::putTag(compOut, "minecraft:repair_cost", nbt_util::int32Tag(*v));
}
void decodeRepairCostNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (isNumericTag(val))
    out.set<ComponentId::RepairCost>(static_cast<int>(val.asNumber()));
}

void encodeEnchantmentsNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *enchs = c.get<ComponentId::Enchantments>();
  if (!enchs)
    return;
  nbt::Tag out = nbt_util::compoundTag();
  for (const auto &[eid, lvl] : *enchs)
    nbt_util::putTag(out, eid, nbt_util::int32Tag(lvl));
  nbt_util::putTag(compOut, "minecraft:enchantments", std::move(out));
}

void decodeEnchantmentLevel(std::map<std::string, int> &levels,
                            std::string_view id, const nbt::Tag &tag) {
  if (tag.isInteger() && tag.asNumber() >= 1 && tag.asNumber() <= 255)
    levels[canonicalId(id)] = static_cast<int>(tag.asNumber());
}

void decodeEnchantmentsNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  EnchantmentMap enchs;
  for (const auto &[ek, ev] : val.asCompound()) {
    if (ek == "levels" && ev.isCompound()) {
      for (const auto &[lek, lev] : ev.asCompound())
        decodeEnchantmentLevel(enchs, lek, lev);
    } else {
      decodeEnchantmentLevel(enchs, ek, ev);
    }
  }
  out.set<ComponentId::Enchantments>(std::move(enchs));
}

void encodeStoredEnchantmentsNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *enchs = c.get<ComponentId::StoredEnchantments>();
  if (!enchs)
    return;
  nbt::Tag out = nbt_util::compoundTag();
  for (const auto &[eid, lvl] : *enchs)
    nbt_util::putTag(out, eid, nbt_util::int32Tag(lvl));
  nbt_util::putTag(compOut, "minecraft:stored_enchantments", std::move(out));
}
void decodeStoredEnchantmentsNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  EnchantmentMap enchs;
  for (const auto &[ek, ev] : val.asCompound())
    decodeEnchantmentLevel(enchs, ek, ev);
  out.set<ComponentId::StoredEnchantments>(std::move(enchs));
}

void encodeBlockStateNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *bs = c.get<ComponentId::BlockState>();
  if (!bs)
    return;
  nbt::Tag out = nbt_util::compoundTag();
  for (const auto &[k, v] : *bs)
    nbt_util::putTag(out, k, nbt_util::strTag(v));
  nbt_util::putTag(compOut, "minecraft:block_state", std::move(out));
}
void decodeBlockStateNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  BlockStateMap bs;
  for (const auto &[pk, pv] : val.asCompound()) {
    if (pv.isString())
      bs[pk] = pv.asString();
  }
  out.set<ComponentId::BlockState>(std::move(bs));
}

void encodePotionContentsNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *p = c.get<ComponentId::PotionContents>();
  if (!p)
    return;
  nbt_util::putTag(compOut, "minecraft:potion_contents", encodePotionContents(*p));
}
void decodePotionContentsNbt(const nbt::Tag &val, ItemComponentData &out) {
  decodePotionContents(val, out);
}

void encodeDyedColorNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const auto *v = c.get<ComponentId::DyedColor>())
    nbt_util::putTag(compOut, "minecraft:dyed_color",
                     nbt_util::int32Tag(static_cast<std::int32_t>(*v)));
}
void decodeDyedColorNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (isNumericTag(val)) {
    out.set<ComponentId::DyedColor>(static_cast<std::uint32_t>(val.asNumber()));
    return;
  }
  if (val.isCompound()) {
    if (auto rgb = nbt_util::getInt(val, "rgb"))
      out.set<ComponentId::DyedColor>(static_cast<std::uint32_t>(*rgb));
  }
}

void encodeContainerNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *items = c.get<ComponentId::Container>();
  if (!items)
    return;
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &elems = list.asList();
  for (int i = 0; i < static_cast<int>(items->size()); ++i) {
    if ((*items)[static_cast<std::size_t>(i)].empty())
      continue;
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "slot", nbt_util::int32Tag(i));
    nbt_util::putTag(entry, "item",
                     codec::NbtCodec<ItemStack>::encode(
                         (*items)[static_cast<std::size_t>(i)]));
    elems.push_back(std::move(entry));
  }
  nbt_util::putTag(compOut, "minecraft:container", std::move(list));
}
ComponentDecodeError decodeContainerNbt(const nbt::Tag &val,
                                        ItemComponentData &out) {
  ItemStackList items;
  const auto error = decodeContainerContents(val, items);
  if (!error)
    out.set<ComponentId::Container>(std::move(items));
  return error;
}

void encodeBundleContentsNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *items = c.get<ComponentId::BundleContents>();
  if (!items)
    return;
  nbt::Tag list;
  encodeStackList(list, *items);
  nbt_util::putTag(compOut, "minecraft:bundle_contents", std::move(list));
}
ComponentDecodeError decodeBundleContentsNbt(const nbt::Tag &val,
                                             ItemComponentData &out) {
  ItemStackList items;
  const auto error = decodeStackList(val, items);
  if (!error)
    out.set<ComponentId::BundleContents>(std::move(items));
  return error;
}

void encodeChargedProjectilesNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *items = c.get<ComponentId::ChargedProjectiles>();
  if (!items)
    return;
  nbt::Tag list;
  encodeStackList(list, *items);
  nbt_util::putTag(compOut, "minecraft:charged_projectiles", std::move(list));
}
ComponentDecodeError decodeChargedProjectilesNbt(const nbt::Tag &val,
                                                 ItemComponentData &out) {
  ItemStackList items;
  const auto error = decodeStackList(val, items);
  if (!error)
    out.set<ComponentId::ChargedProjectiles>(std::move(items));
  return error;
}

constexpr std::array<std::string_view, 5> kFireworkShapeNames{{
    "small_ball",
    "large_ball",
    "star",
    "creeper",
    "burst",
}};

std::string_view fireworkShapeName(std::uint8_t shape) noexcept {
  return shape < kFireworkShapeNames.size() ? kFireworkShapeNames[shape]
                                            : "small_ball";
}

std::uint8_t fireworkShapeFromName(std::string_view name) noexcept {
  for (std::uint8_t i = 0; i < kFireworkShapeNames.size(); ++i) {
    if (kFireworkShapeNames[i] == name)
      return i;
  }
  return 0;
}

void encodeInt32ListTag(nbt::Tag &out, const std::vector<std::int32_t> &vals) {
  out = nbt::Tag::makeList(3);
  auto &elems = out.asList();
  for (std::int32_t v : vals)
    elems.push_back(nbt_util::int32Tag(v));
}

void decodeInt32Seq(const nbt::Tag &tag, std::vector<std::int32_t> &out) {
  if (tag.isIntArray()) {
    const auto &ints = tag.asInts();
    out.assign(ints.begin(), ints.end());
  } else if (tag.isList()) {
    const auto &elems = tag.asList();
    out.reserve(elems.size());
    for (const nbt::Tag &elem : elems) {
      if (isNumericTag(elem))
        out.push_back(static_cast<std::int32_t>(elem.asNumber()));
    }
  }
}

nbt::Tag encodeFilterableTag(nbt::Tag raw, const nbt::Tag *filtered = nullptr) {
  nbt::Tag entry = nbt_util::compoundTag();
  nbt_util::putTag(entry, "raw", std::move(raw));
  if (filtered)
    nbt_util::putTag(entry, "filtered", *filtered);
  return entry;
}

nbt::Tag encodeFilterableString(std::string_view raw,
                                const std::string *filtered = nullptr) {
  nbt::Tag entry = encodeFilterableTag(nbt_util::strTag(raw));
  if (filtered)
    nbt_util::putTag(entry, "filtered", nbt_util::strTag(*filtered));
  return entry;
}

struct FilterableTags {
  const nbt::Tag &raw;
  const nbt::Tag *filtered;
};

FilterableTags decodeFilterableTags(const nbt::Tag &tag) {
  if (const nbt::Tag *raw = nbt_util::getField(tag, "raw"))
    return {*raw, nbt_util::getField(tag, "filtered")};
  return {tag, nullptr};
}

std::optional<std::string> decodeBookString(const nbt::Tag &tag) {
  if (tag.isString())
    return tag.asString();
  if (auto text = nbt_util::getString(tag, "text"))
    return std::string(*text);
  return std::nullopt;
}

template <typename T>
const T *optionalPageAt(const std::vector<std::optional<T>> &pages,
                        std::size_t index) {
  return index < pages.size() && pages[index] ? &*pages[index] : nullptr;
}

template <typename T>
void setOptionalPage(std::vector<std::optional<T>> &pages, std::size_t index,
                     T value) {
  pages.resize(index + 1);
  pages[index] = std::move(value);
}

nbt::Tag encodeFireworkExplosionTag(const FireworkExplosionData &exp) {
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "shape",
                   nbt_util::strTag(std::string(fireworkShapeName(exp.shape))));
  if (!exp.colors.empty()) {
    nbt::Tag list;
    encodeInt32ListTag(list, exp.colors);
    nbt_util::putTag(tag, "colors", std::move(list));
  }
  if (!exp.fadeColors.empty()) {
    nbt::Tag list;
    encodeInt32ListTag(list, exp.fadeColors);
    nbt_util::putTag(tag, "fade_colors", std::move(list));
  }
  if (exp.hasTrail)
    nbt_util::putTag(tag, "has_trail", nbt_util::byteTag(1));
  if (exp.hasTwinkle)
    nbt_util::putTag(tag, "has_twinkle", nbt_util::byteTag(1));
  return tag;
}

void decodeFireworkExplosionTag(const nbt::Tag &val,
                                FireworkExplosionData &out) {
  if (auto shape = nbt_util::getString(val, "shape"))
    out.shape = fireworkShapeFromName(*shape);
  if (const nbt::Tag *colors = nbt_util::getField(val, "colors"))
    decodeInt32Seq(*colors, out.colors);
  if (const nbt::Tag *fade = nbt_util::getField(val, "fade_colors"))
    decodeInt32Seq(*fade, out.fadeColors);
  out.hasTrail = nbt_util::getBool(val, "has_trail").value_or(false);
  out.hasTwinkle = nbt_util::getBool(val, "has_twinkle").value_or(false);
}

void encodeMapIdNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const auto *v = c.get<ComponentId::MapId>())
    nbt_util::putTag(compOut, "minecraft:map_id", nbt_util::int32Tag(*v));
}
void decodeMapIdNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (isNumericTag(val))
    out.set<ComponentId::MapId>(static_cast<int>(val.asNumber()));
}

void encodeWritableBookNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *wb = c.get<ComponentId::WritableBookContent>();
  if (!wb)
    return;
  const std::size_t limit =
      std::min<std::size_t>(100, std::max(wb->pages.size(),
                                          wb->filteredPages.size()));
  nbt::Tag book = nbt_util::compoundTag();
  nbt::Tag pages = nbt::Tag::makeList(10);
  auto &pageList = pages.asList();
  pageList.reserve(limit);
  for (std::size_t i = 0; i < limit; ++i) {
    const std::string_view raw = i < wb->pages.size()
                                     ? std::string_view(wb->pages[i])
                                     : std::string_view{};
    pageList.push_back(encodeFilterableString(
        raw, optionalPageAt(wb->filteredPages, i)));
  }
  nbt_util::putTag(book, "pages", std::move(pages));
  nbt_util::putTag(compOut, "minecraft:writable_book_content", std::move(book));
}
void decodeWritableBookNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  WritableBookContent wb;
  if (const nbt::Tag *pages = nbt_util::getField(val, "pages");
      pages && pages->isList()) {
    for (const nbt::Tag &entry : pages->asList()) {
      if (wb.pages.size() >= 100)
        break;
      const auto [raw, filtered] = decodeFilterableTags(unwrapListElement(entry));
      if (auto text = decodeBookString(raw)) {
        const std::size_t index = wb.pages.size();
        wb.pages.push_back(std::move(*text));
        if (filtered) {
          if (auto filteredText = decodeBookString(*filtered))
            setOptionalPage(wb.filteredPages, index, std::move(*filteredText));
        }
      }
    }
  }
  if (!wb.filteredPages.empty())
    wb.filteredPages.resize(wb.pages.size());
  out.set<ComponentId::WritableBookContent>(std::move(wb));
}

void encodeWrittenBookNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *wbPtr = c.get<ComponentId::WrittenBookContent>();
  if (!wbPtr)
    return;
  const WrittenBookContent &wb = *wbPtr;
  nbt::Tag tag = nbt_util::compoundTag();
  const std::string *filteredTitle = wb.filteredTitle ? &*wb.filteredTitle : nullptr;
  nbt_util::putTag(tag, "title", encodeFilterableString(wb.title, filteredTitle));
  nbt_util::putTag(tag, "author", nbt_util::strTag(wb.author));
  nbt_util::putTag(tag, "generation",
                   nbt_util::int32Tag(std::clamp(wb.generation, 0, 3)));
  const std::size_t pageCount =
      std::max({wb.pages.size(), wb.rawPageTags.size(), wb.filteredPageTags.size()});
  if (pageCount > 0) {
    nbt::Tag pages = nbt::Tag::makeList(10);
    auto &pageList = pages.asList();
    pageList.reserve(pageCount);
    for (std::size_t i = 0; i < pageCount; ++i) {
      const nbt::Tag *rawTag = optionalPageAt(wb.rawPageTags, i);
      const std::string_view rawText = i < wb.pages.size()
                                           ? std::string_view(wb.pages[i])
                                           : std::string_view{};
      pageList.push_back(encodeFilterableTag(
          rawTag ? *rawTag : nbt_util::strTag(rawText),
          optionalPageAt(wb.filteredPageTags, i)));
    }
    nbt_util::putTag(tag, "pages", std::move(pages));
  }
  nbt_util::putTag(tag, "resolved", nbt_util::byteTag(wb.resolved ? 1 : 0));
  nbt_util::putTag(compOut, "minecraft:written_book_content", std::move(tag));
}
void decodeWrittenBookNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  WrittenBookContent wb;
  if (const nbt::Tag *titleTag = nbt_util::getField(val, "title")) {
    const auto [raw, filtered] = decodeFilterableTags(*titleTag);
    if (auto title = decodeBookString(raw))
      wb.title = std::move(*title);
    if (filtered)
      wb.filteredTitle = decodeBookString(*filtered);
  }
  if (auto author = nbt_util::getString(val, "author"))
    wb.author = std::string(*author);
  wb.generation = static_cast<int>(std::clamp<std::int64_t>(
      nbt_util::getInt(val, "generation").value_or(0), 0, 3));
  if (const nbt::Tag *pages = nbt_util::getField(val, "pages");
      pages && pages->isList()) {
    for (const nbt::Tag &entry : pages->asList()) {
      const auto [raw, filtered] = decodeFilterableTags(unwrapListElement(entry));
      if (!acceptsTextComponentTag(raw))
        continue;
      const std::size_t index = wb.pages.size();
      wb.pages.push_back(plainText(raw));
      if (!raw.isString())
        setOptionalPage(wb.rawPageTags, index, raw);
      if (filtered && acceptsTextComponentTag(*filtered))
        setOptionalPage(wb.filteredPageTags, index, *filtered);
    }
  }
  if (!wb.rawPageTags.empty())
    wb.rawPageTags.resize(wb.pages.size());
  if (!wb.filteredPageTags.empty())
    wb.filteredPageTags.resize(wb.pages.size());
  wb.resolved = nbt_util::getBool(val, "resolved").value_or(false);
  out.set<ComponentId::WrittenBookContent>(std::move(wb));
}

void encodeInstrumentNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const nbt::Tag *direct = c.getExtra(ComponentId::Instrument);
      direct && direct->isCompound())
    nbt_util::putTag(compOut, "minecraft:instrument", *direct);
  else if (const std::string *inst = c.get<ComponentId::Instrument>();
           inst && !inst->empty())
    nbt_util::putTag(compOut, "minecraft:instrument", nbt_util::strTag(*inst));
}
void decodeInstrumentNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (val.isCompound())
    out.setExtra(ComponentId::Instrument, val);
  else if (!val.asStringView().empty())
    out.set<ComponentId::Instrument>(canonicalId(val.asStringView()));
}

void encodeLodestoneTrackerNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *ltPtr = c.get<ComponentId::LodestoneTracker>();
  if (!ltPtr)
    return;
  const LodestoneTracker &lt = *ltPtr;
  nbt::Tag tag = nbt_util::compoundTag();
  if (lt.target) {
    nbt::Tag target = nbt_util::compoundTag();
    nbt_util::putTag(target, "dimension",
                     nbt_util::strTag(lt.target->dimension));
    nbt::Tag posArr = nbt::Tag::makeIntArray(
        {lt.target->pos.x, lt.target->pos.y, lt.target->pos.z});
    nbt_util::putTag(target, "pos", std::move(posArr));
    nbt_util::putTag(tag, "target", std::move(target));
  }
  nbt_util::putTag(tag, "tracked", nbt_util::byteTag(lt.tracked ? 1 : 0));
  nbt_util::putTag(compOut, "minecraft:lodestone_tracker", std::move(tag));
}
void decodeLodestoneTrackerNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  LodestoneTracker lt;
  if (const nbt::Tag *targetTag = nbt_util::getField(val, "target");
      targetTag && targetTag->isCompound()) {
    LodestoneTracker::GlobalPos gp;
    if (auto dim = nbt_util::getString(*targetTag, "dimension"))
      gp.dimension = canonicalId(*dim);
    if (const nbt::Tag *posTag = nbt_util::getField(*targetTag, "pos")) {
      if (posTag->isIntArray() && posTag->asInts().size() == 3) {
        const auto &ints = posTag->asInts();
        gp.pos = Pos{ints[0], ints[1], ints[2]};
      } else if (posTag->isList() && posTag->asList().size() == 3) {
        const auto &list = posTag->asList();
        if (isNumericTag(list[0]) && isNumericTag(list[1]) &&
            isNumericTag(list[2])) {
          gp.pos = Pos{static_cast<int>(list[0].asNumber()),
                       static_cast<int>(list[1].asNumber()),
                       static_cast<int>(list[2].asNumber())};
        }
      }
    }
    lt.target = std::move(gp);
  }
  lt.tracked = nbt_util::getBool(val, "tracked").value_or(true);
  out.set<ComponentId::LodestoneTracker>(std::move(lt));
}

void encodeFireworkExplosionNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  if (const auto *exp = c.get<ComponentId::FireworkExplosion>())
    nbt_util::putTag(compOut, "minecraft:firework_explosion",
                     encodeFireworkExplosionTag(*exp));
}
void decodeFireworkExplosionNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  FireworkExplosionData exp;
  decodeFireworkExplosionTag(val, exp);
  out.set<ComponentId::FireworkExplosion>(std::move(exp));
}

void encodeFireworksNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *fwPtr = c.get<ComponentId::Fireworks>();
  if (!fwPtr)
    return;
  const FireworksData &fw = *fwPtr;
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "flight_duration",
                   nbt_util::byteTag(static_cast<std::int8_t>(fw.flightDuration)));
  if (!fw.explosions.empty()) {
    nbt::Tag list = nbt::Tag::makeList(10);
    auto &exps = list.asList();
    const std::size_t limit = std::min<std::size_t>(fw.explosions.size(), 256);
    exps.reserve(limit);
    for (std::size_t i = 0; i < limit; ++i)
      exps.push_back(encodeFireworkExplosionTag(fw.explosions[i]));
    nbt_util::putTag(tag, "explosions", std::move(list));
  }
  nbt_util::putTag(compOut, "minecraft:fireworks", std::move(tag));
}
void decodeFireworksNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  FireworksData fw;
  fw.flightDuration = 0;
  if (const nbt::Tag *duration = nbt_util::getField(val, "flight_duration");
      duration && duration->isInteger()) {
    const std::int64_t value = duration->asNumber();
    fw.flightDuration = static_cast<std::uint8_t>(
        duration->isByte() ? value : std::clamp<std::int64_t>(value, 0, 255));
  }
  if (const nbt::Tag *exps = nbt_util::getField(val, "explosions");
      exps && exps->isList()) {
    for (const nbt::Tag &entry : exps->asList()) {
      if (fw.explosions.size() >= 256)
        break;
      if (!entry.isCompound())
        continue;
      FireworkExplosionData exp;
      decodeFireworkExplosionTag(entry, exp);
      fw.explosions.push_back(std::move(exp));
    }
  }
  out.set<ComponentId::Fireworks>(std::move(fw));
}

void encodeUseCooldownNbt(const ItemComponentData &c, nbt::Tag &compOut) {
  const auto *cd = c.get<ComponentId::UseCooldown>();
  if (!cd || !std::isfinite(cd->seconds) || cd->seconds <= 0.0f)
    return;
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "seconds", nbt::Tag::makeFloat(cd->seconds));
  if (cd->cooldownGroup && !cd->cooldownGroup->empty()) {
    nbt_util::putTag(tag, "cooldown_group",
                     nbt_util::strTag(*cd->cooldownGroup));
  }
  nbt_util::putTag(compOut, "minecraft:use_cooldown", std::move(tag));
}
void decodeUseCooldownNbt(const nbt::Tag &val, ItemComponentData &out) {
  if (!val.isCompound())
    return;
  const double sec = nbt_util::getReal(val, "seconds").value_or(0.0);
  if (!std::isfinite(sec) || sec <= 0.0 ||
      sec > std::numeric_limits<float>::max())
    return;
  UseCooldownData cd;
  cd.seconds = static_cast<float>(sec);
  if (cd.seconds <= 0.0f)
    return;
  if (auto group = nbt_util::getString(val, "cooldown_group");
      group && !group->empty()) {
    cd.cooldownGroup = canonicalId(*group);
  }
  out.set<ComponentId::UseCooldown>(std::move(cd));
}

/// 26.1 DataComponent -> NBT 键描述表（23 项）。顺序即写盘顺序，新组件一律追加到表尾。
constexpr std::array<ComponentNbtCodecEntry, 23> kComponentNbtTable{{
    {"minecraft:max_stack_size", encodeMaxStackSizeNbt, acceptsNumericTag,
     decodeComponentValue<decodeMaxStackSizeNbt>},
    {"minecraft:max_damage", encodeMaxDamageNbt, acceptsNumericTag,
     decodeComponentValue<decodeMaxDamageNbt>},
    {"minecraft:damage", encodeDamageNbt, acceptsNumericTag,
     decodeComponentValue<decodeDamageNbt>},
    {"minecraft:unbreakable", encodeUnbreakableNbt, acceptsAnyTag,
     decodeComponentValue<decodeUnbreakableNbt>},
    {"minecraft:custom_name", encodeCustomNameNbt, acceptsTextComponentTag,
     decodeComponentValue<decodeCustomNameNbt>},
    {"minecraft:item_name", encodeItemNameNbt, acceptsTextComponentTag,
     decodeComponentValue<decodeItemNameNbt>},
    {"minecraft:repair_cost", encodeRepairCostNbt, acceptsNumericTag,
     decodeComponentValue<decodeRepairCostNbt>},
    {"minecraft:enchantments", encodeEnchantmentsNbt, acceptsCompoundTag,
     decodeComponentValue<decodeEnchantmentsNbt>},
    {"minecraft:stored_enchantments", encodeStoredEnchantmentsNbt, acceptsCompoundTag,
     decodeComponentValue<decodeStoredEnchantmentsNbt>},
    {"minecraft:block_state", encodeBlockStateNbt, acceptsCompoundTag,
     decodeComponentValue<decodeBlockStateNbt>},
    {"minecraft:potion_contents", encodePotionContentsNbt, acceptsAnyTag,
     decodeComponentValue<decodePotionContentsNbt>},
    {"minecraft:dyed_color", encodeDyedColorNbt, acceptsAnyTag,
     decodeComponentValue<decodeDyedColorNbt>},
    {"minecraft:container", encodeContainerNbt, acceptsAnyTag, decodeContainerNbt},
    {"minecraft:bundle_contents", encodeBundleContentsNbt, acceptsAnyTag,
     decodeBundleContentsNbt},
    {"minecraft:charged_projectiles", encodeChargedProjectilesNbt, acceptsAnyTag,
     decodeChargedProjectilesNbt},
    {"minecraft:map_id", encodeMapIdNbt, acceptsNumericTag,
     decodeComponentValue<decodeMapIdNbt>},
    {"minecraft:writable_book_content", encodeWritableBookNbt, acceptsCompoundTag,
     decodeComponentValue<decodeWritableBookNbt>},
    {"minecraft:written_book_content", encodeWrittenBookNbt, acceptsCompoundTag,
     decodeComponentValue<decodeWrittenBookNbt>},
    {"minecraft:instrument", encodeInstrumentNbt, acceptsStringOrCompoundTag,
     decodeComponentValue<decodeInstrumentNbt>},
    {"minecraft:lodestone_tracker", encodeLodestoneTrackerNbt, acceptsCompoundTag,
     decodeComponentValue<decodeLodestoneTrackerNbt>},
    {"minecraft:firework_explosion", encodeFireworkExplosionNbt, acceptsCompoundTag,
     decodeComponentValue<decodeFireworkExplosionNbt>},
    {"minecraft:fireworks", encodeFireworksNbt, acceptsCompoundTag,
     decodeComponentValue<decodeFireworksNbt>},
    {"minecraft:use_cooldown", encodeUseCooldownNbt, acceptsCompoundTag,
     decodeComponentValue<decodeUseCooldownNbt>},
}};

ComponentDecodeError decodeComponentEntry(const std::string &rawKey,
                                          const nbt::Tag &val,
                                          ItemComponentData &data) {
  if (!rawKey.empty() && rawKey.front() == '!') {
    const std::string_view stripped = std::string_view(rawKey).substr(1);
    if (!stripped.empty() && isItemComponentPersistent(stripped))
      data.markComponentRemoved(stripped);
    return std::nullopt;
  }
  const std::string key = canonicalId(rawKey);
  data.unmarkComponentRemoved(key);
  if (key == "minecraft:custom_data" && val.isString()) {
    auto compound = detail::parseItemCustomData(val.asStringView());
    if (!compound)
      return codec::CodecError{CodecErrorCode::InvalidValue,
                               "custom data is not an SNBT compound"};
    data.setExtra(ComponentId::CustomData, std::move(*compound));
    return std::nullopt;
  }
  for (const ComponentNbtCodecEntry &entry : kComponentNbtTable) {
    if (entry.nbtKey != key)
      continue;
    if (entry.accepts(val))
      return entry.decode(val, data);
    break;
  }
  data.setExtra(key, val);
  return std::nullopt;
}

StackDecodeResult decodeStackComponents(ItemStack stack,
                                       const nbt::Tag *components) {
  if (stack.empty() || !components || !components->isCompound() ||
      components->asCompound().empty())
    return StackDecodeResult::ok(std::move(stack));

  ItemComponentData data;
  for (const auto &[key, value] : components->asCompound()) {
    if (auto error = decodeComponentEntry(key, value, data))
      return StackDecodeResult::fail(error->code, key + ": " + error->message);
  }
  return StackDecodeResult::ok(
      withItemComponents(std::move(stack), std::move(data)));
}

nbt::Tag encodeComponents(const ItemComponentData &c) {
  nbt::Tag comp = nbt_util::compoundTag();
  for (const ComponentNbtCodecEntry &entry : kComponentNbtTable) {
    if (!c.isComponentRemoved(entry.nbtKey))
      entry.encode(c, comp);
  }
  c.forEachExtra([&](std::string_view k, const nbt::Tag &v) {
    if (!comp.contains(k) && !c.isComponentRemoved(k))
      nbt_util::putTag(comp, std::string(k), v);
  });
  c.forEachRemoved([&](std::string_view removedId) {
    if (removedId.empty() || !isItemComponentPersistent(removedId))
      return;
    const std::string canon = canonicalId(removedId);
    const std::string removedKey = "!" + canon;
    if (!comp.contains(canon) && !comp.contains(removedKey))
      nbt_util::putTag(comp, removedKey, nbt_util::compoundTag());
  });
  return comp;
}

} // namespace

namespace codec {

nbt::Tag NbtCodec<MobEffectInstance>::encode(const MobEffectInstance &effect) {
  return encodeEffectDetails(effect);
}

CodecResult<MobEffectInstance>
NbtCodec<MobEffectInstance>::decode(const nbt::Tag &tag) {
  return decodeEffectDetails(tag, std::nullopt);
}

nbt::Tag NbtCodec<ItemStack>::encode(const ItemStack &stack) {
  return encode(stack, ItemStackNbtOptions{});
}

nbt::Tag NbtCodec<ItemStack>::encode(const ItemStack &stack,
                                     const ItemStackNbtOptions &opts) {
  nbt::Tag tag = nbt_util::compoundTag();
  if (stack.empty())
    return tag;
  nbt_util::putTag(tag, "id", nbt_util::strTag(std::string(stack.id())));
  if (opts.modernLowercase)
    nbt_util::putTag(tag, "count", nbt_util::int32Tag(stack.count));
  else
    nbt_util::putTag(tag, "Count", nbt_util::intTag(1, stack.count));

  const ItemStack normalized(stack.item(), stack.count, stack.components);
  if (!normalized.components)
    return tag;

  nbt::Tag comp = encodeComponents(*normalized.components);
  if (!comp.asCompound().empty())
    nbt_util::putTag(tag, "components", std::move(comp));
  return tag;
}

CodecResult<ItemStack> NbtCodec<ItemStack>::decode(const nbt::Tag &tag) {
  // 契约（计划 2.2）：非 Compound 或**空标签**一律 InvalidType；只有「是 Compound
  // 但缺少 id 字段」才归为 Missing。空 Compound 是「空标签」而非「缺字段」，
  // 这样 `decodeItemStackNbt({})` 仍与迁移前一致地返回 `std::nullopt`。
  if (!tag.isCompound())
    return CodecResult<ItemStack>::fail(CodecErrorCode::InvalidType,
                                        "item stack is not a compound");
  if (tag.asCompound().empty())
    return CodecResult<ItemStack>::fail(CodecErrorCode::InvalidType,
                                        "item stack tag is empty");

  const nbt::Tag *idTag = nbt_util::getField(tag, "id");
  if (!idTag)
    return CodecResult<ItemStack>::fail(CodecErrorCode::Missing,
                                        "missing item id");
  if (!idTag->isString())
    return CodecResult<ItemStack>::fail(CodecErrorCode::InvalidType,
                                        "item id is not a string");
  if (idTag->asStringView().empty())
    return CodecResult<ItemStack>::fail(CodecErrorCode::InvalidValue,
                                        "empty item id");

  const nbt::Tag *count = nbt_util::getField(tag, "count");
  const nbt::Tag *components = nbt_util::getField(tag, "components");
  if (count || (!tag.contains("Count") && !tag.contains("tag")))
    return decodeModernStack(idTag->asStringView(), count, components);

  const int legacyCount =
      static_cast<int>(nbt_util::getInt(tag, "Count").value_or(1));
  return decodeStackComponents(itemStack(idTag->asStringView(), legacyCount),
                               components);
}

} // namespace codec

nbt::Tag encodeItemStackNbt(const ItemStack &stack, bool modernLowercase) {
  return codec::NbtCodec<ItemStack>::encode(stack,
                                            ItemStackNbtOptions{modernLowercase});
}

std::optional<ItemStack> decodeItemStackNbt(const nbt::Tag &tag) {
  return codec::NbtCodec<ItemStack>::decode(tag).toOptional();
}

std::optional<ItemStack> decodeItemStackTemplateNbt(const nbt::Tag &tag) {
  return decodeStackTemplate(tag).toOptional();
}

std::string detail::itemTextComponentPlainText(const nbt::Tag &tag) {
  return plainText(tag);
}

} // namespace tuff
