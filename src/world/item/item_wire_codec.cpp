#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/item/potion.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>

namespace tuff::net {
namespace {

void writeWireTextComponent(Writer &out, const std::string &text) {
  out.u8(8);
  out.i16(static_cast<std::int16_t>(text.size()));
  out.raw({reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
}

bool readNetworkNbtPayload(Reader &cr, std::uint8_t tagType, nbt::Tag &out,
                           int depth) {
  if (depth > 32)
    return false;
  switch (tagType) {
  case 0:
    out = nbt::Tag::makeEnd();
    return true;
  case 1:
    out = nbt::Tag::makeByte(static_cast<std::int8_t>(cr.u8()));
    return true;
  case 2:
    out = nbt::Tag::makeShort(cr.i16());
    return true;
  case 3:
    out = nbt::Tag::makeInt(cr.i32());
    return true;
  case 4:
    out = nbt::Tag::makeLong(cr.i64());
    return true;
  case 5:
    out = nbt::Tag::makeFloat(cr.f32());
    return true;
  case 6:
    out = nbt::Tag::makeDouble(cr.f64());
    return true;
  case 7: {
    const std::int32_t n = cr.i32();
    if (n < 0 || static_cast<std::size_t>(n) > cr.remaining())
      return false;
    const auto bytes = cr.raw(static_cast<std::size_t>(n));
    std::vector<std::int8_t> vec;
    vec.assign(bytes.begin(), bytes.end());
    out = nbt::Tag::makeByteArray(std::move(vec));
    return true;
  }
  case 8: {
    const std::uint16_t len = static_cast<std::uint16_t>(cr.i16());
    const auto strBytes = cr.raw(len);
    out = nbt::Tag::makeString(std::string_view(
        reinterpret_cast<const char *>(strBytes.data()), strBytes.size()));
    return true;
  }
  case 9: {
    const std::uint8_t elemType = cr.u8();
    const std::int32_t n = cr.i32();
    if (n < 0 || elemType > 12 || (elemType == 0 && n > 0))
      return false;
    std::vector<nbt::Tag> elems;
    elems.reserve(static_cast<std::size_t>(n));
    for (std::int32_t i = 0; i < n; ++i) {
      nbt::Tag elem;
      if (!readNetworkNbtPayload(cr, elemType, elem, depth + 1))
        return false;
      elems.push_back(std::move(elem));
    }
    out = nbt::Tag::makeList(elemType, std::move(elems));
    return true;
  }
  case 10: {
    out = nbt::Tag::makeCompound();
    for (;;) {
      const std::uint8_t entryType = cr.u8();
      if (entryType == 0)
        return true;
      if (entryType > 12)
        return false;
      const std::uint16_t keyLen = static_cast<std::uint16_t>(cr.i16());
      const auto keyBytes = cr.raw(keyLen);
      std::string key(reinterpret_cast<const char *>(keyBytes.data()),
                      keyBytes.size());
      nbt::Tag val;
      if (!readNetworkNbtPayload(cr, entryType, val, depth + 1))
        return false;
      out.put(std::move(key), std::move(val));
    }
  }
  case 11: {
    const std::int32_t n = cr.i32();
    if (n < 0 || static_cast<std::size_t>(n) > cr.remaining() / 4)
      return false;
    std::vector<std::int32_t> ints;
    ints.reserve(static_cast<std::size_t>(n));
    for (std::int32_t i = 0; i < n; ++i)
      ints.push_back(cr.i32());
    out = nbt::Tag::makeIntArray(std::move(ints));
    return true;
  }
  case 12: {
    const std::int32_t n = cr.i32();
    if (n < 0 || static_cast<std::size_t>(n) > cr.remaining() / 8)
      return false;
    std::vector<std::int64_t> longs;
    longs.reserve(static_cast<std::size_t>(n));
    for (std::int32_t i = 0; i < n; ++i)
      longs.push_back(cr.i64());
    out = nbt::Tag::makeLongArray(std::move(longs));
    return true;
  }
  default:
    return false;
  }
}

bool readTextComponentString(Reader &cr, std::string &out) {
  const std::uint8_t tagType = cr.u8();
  nbt::Tag tag;
  if (!readNetworkNbtPayload(cr, tagType, tag, 0))
    return false;
  if (tag.isString()) {
    out = tag.asString();
    return true;
  }
  if (tag.isCompound()) {
    const nbt::Tag *textTag = tag.get("text");
    if (textTag && textTag->isString() && tag.asCompound().size() == 1) {
      out = textTag->asString();
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// DataComponent 的 Wire（协议 775）静态描述表
//
// 每个组件占一对短小的独立静态函数（encode/decode），注册到 `kComponentWireTable`；
// encode 侧按表顺序输出，decode 侧按协议 ID 查表。新增一个受支持组件只需
// 「加 1 对函数 + 1 行表项」，不再改动任何巨型 if/else 链。
//
// 协议 ID 一律来自 26.1 `DataComponents.java` 的注册顺序，**严禁改动**。
// ---------------------------------------------------------------------------
struct ComponentWireCodecEntry {
  int protocolId;
  void (*encode)(const Registry &registry, const ItemComponentData &c,
                 std::vector<std::pair<int, Writer>> &out);
  void (*decode)(Reader &cr, const Registry &registry, ItemComponentData &out,
                 bool &hasUnsupported, int depth);
};

// ---- 1: max_stack_size -----------------------------------------------------
void encodeMaxStackSizeWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  if (!c.maxStackSize)
    return;
  Writer w;
  w.varInt(*c.maxStackSize);
  out.emplace_back(1, std::move(w));
}
void decodeMaxStackSizeWire(Reader &cr, const Registry &, ItemComponentData &out,
                            bool &, int) {
  out.maxStackSize = std::clamp(cr.varInt(), 1, 99);
}

// ---- 2: max_damage ---------------------------------------------------------
void encodeMaxDamageWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  if (!c.maxDamage)
    return;
  Writer w;
  w.varInt(*c.maxDamage);
  out.emplace_back(2, std::move(w));
}
void decodeMaxDamageWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &, int) {
  out.maxDamage = std::max(0, cr.varInt());
}

// ---- 3: damage -------------------------------------------------------------
void encodeDamageWire(const Registry &, const ItemComponentData &c,
                      std::vector<std::pair<int, Writer>> &out) {
  if (c.damage <= 0)
    return;
  Writer w;
  w.varInt(c.damage);
  out.emplace_back(3, std::move(w));
}
void decodeDamageWire(Reader &cr, const Registry &, ItemComponentData &out,
                      bool &, int) {
  out.damage = std::max(0, cr.varInt());
}

// ---- 4: unbreakable --------------------------------------------------------
void encodeUnbreakableWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  if (!c.unbreakable)
    return;
  out.emplace_back(4, Writer{});
}
void decodeUnbreakableWire(Reader &, const Registry &, ItemComponentData &out,
                           bool &, int) {
  out.unbreakable = true;
}

// ---- 6: custom_name --------------------------------------------------------
void encodeCustomNameWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  if (!c.customName || c.customName->empty())
    return;
  Writer w;
  writeWireTextComponent(w, *c.customName);
  out.emplace_back(6, std::move(w));
}
void decodeCustomNameWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  std::string text;
  if (readTextComponentString(cr, text))
    out.customName = std::move(text);
  else
    hasUnsupported = true;
}

// ---- 9: item_name ----------------------------------------------------------
void encodeItemNameWire(const Registry &, const ItemComponentData &c,
                        std::vector<std::pair<int, Writer>> &out) {
  if (!c.itemName || c.itemName->empty())
    return;
  Writer w;
  writeWireTextComponent(w, *c.itemName);
  out.emplace_back(9, std::move(w));
}
void decodeItemNameWire(Reader &cr, const Registry &, ItemComponentData &out,
                        bool &hasUnsupported, int) {
  std::string text;
  if (readTextComponentString(cr, text))
    out.itemName = std::move(text);
  else
    hasUnsupported = true;
}

// ---- 13 / 42: enchantments / stored_enchantments ---------------------------
void writeEnchantmentMap(const Registry &registry,
                         const std::map<std::string, int> &src, int compId,
                         std::vector<std::pair<int, Writer>> &encoded) {
  if (src.empty())
    return;
  Writer w;
  std::vector<std::pair<int, int>> pairs;
  for (const auto &[enchKey, lvl] : src) {
    if (lvl <= 0)
      continue;
    const int eid = registry.enchantmentId(enchKey);
    if (eid >= 0)
      pairs.emplace_back(eid, lvl);
  }
  if (pairs.empty())
    return;
  w.varInt(static_cast<int>(pairs.size()));
  for (const auto &[eid, lvl] : pairs) {
    w.varInt(eid);
    w.varInt(lvl);
  }
  encoded.emplace_back(compId, std::move(w));
}

void decodeEnchantmentMap(Reader &cr, const Registry &registry,
                          std::map<std::string, int> &dst, bool &hasUnsupported) {
  const int n = cr.varInt();
  if (n < 0 || n > 256) {
    hasUnsupported = true;
    return;
  }
  for (int j = 0; j < n; ++j) {
    const int enchId = cr.varInt();
    const int lvl = cr.varInt();
    const std::string enchName = registry.enchantmentName(enchId);
    if (enchName.empty() || lvl < 0 || lvl > 255) {
      hasUnsupported = true;
    } else if (lvl > 0) {
      dst[enchName] = lvl;
    }
  }
}

void encodeEnchantmentsWire(const Registry &registry, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  writeEnchantmentMap(registry, c.enchantments, 13, out);
}
void decodeEnchantmentsWire(Reader &cr, const Registry &registry,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  decodeEnchantmentMap(cr, registry, out.enchantments, hasUnsupported);
}

// ---- 19: repair_cost -------------------------------------------------------
void encodeRepairCostWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  if (!c.repairCost)
    return;
  Writer w;
  w.varInt(*c.repairCost);
  out.emplace_back(19, std::move(w));
}
void decodeRepairCostWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &, int) {
  out.repairCost = std::max(0, cr.varInt());
}

// ---- 26: use_cooldown ------------------------------------------------------
void encodeUseCooldownWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  if (!c.useCooldown || c.useCooldown->seconds <= 0.0f)
    return;
  Writer w;
  w.f32(c.useCooldown->seconds);
  const bool hasGroup =
      c.useCooldown->cooldownGroup && !c.useCooldown->cooldownGroup->empty();
  w.bool_(hasGroup);
  if (hasGroup)
    w.string(*c.useCooldown->cooldownGroup);
  out.emplace_back(26, std::move(w));
}
void decodeUseCooldownWire(Reader &cr, const Registry &, ItemComponentData &out,
                           bool &hasUnsupported, int) {
  const float sec = cr.f32();
  if (!std::isfinite(sec) || sec <= 0.0f) {
    hasUnsupported = true;
    return;
  }
  UseCooldownData cd;
  cd.seconds = sec;
  if (cr.bool_()) {
    std::string group = cr.string();
    if (!group.empty())
      cd.cooldownGroup = std::move(group);
  }
  out.useCooldown = std::move(cd);
}

void encodeStoredEnchantmentsWire(const Registry &registry,
                                  const ItemComponentData &c,
                                  std::vector<std::pair<int, Writer>> &out) {
  writeEnchantmentMap(registry, c.storedEnchantments, 42, out);
}
void decodeStoredEnchantmentsWire(Reader &cr, const Registry &registry,
                                  ItemComponentData &out, bool &hasUnsupported,
                                  int) {
  decodeEnchantmentMap(cr, registry, out.storedEnchantments, hasUnsupported);
}

// ---- 44: dyed_color --------------------------------------------------------
void encodeDyedColorWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  if (!c.dyedColor)
    return;
  Writer w;
  w.i32(static_cast<std::int32_t>(*c.dyedColor));
  out.emplace_back(44, std::move(w));
}
void decodeDyedColorWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &, int) {
  out.dyedColor = static_cast<std::uint32_t>(cr.i32());
}

// ---- 46: map_id -------------------------------------------------------------
void encodeMapIdWire(const Registry &, const ItemComponentData &c,
                     std::vector<std::pair<int, Writer>> &out) {
  if (!c.mapId)
    return;
  Writer w;
  w.varInt(*c.mapId);
  out.emplace_back(46, std::move(w));
}
void decodeMapIdWire(Reader &cr, const Registry &, ItemComponentData &out,
                     bool &, int) {
  out.mapId = cr.varInt();
}

// ---- 48: map_post_processing ------------------------------------------------
void encodeMapPostProcessingWire(const Registry &, const ItemComponentData &c,
                                 std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:map_post_processing");
  if (it == c.extraComponents.end())
    return;
  int id = -1;
  if (it->second.isInteger()) {
    id = static_cast<int>(it->second.asNumber());
  } else if (it->second.isString()) {
    if (it->second.asStringView() == "lock")
      id = 0;
    else if (it->second.asStringView() == "scale")
      id = 1;
  }
  if (id != 0 && id != 1)
    return;
  Writer w;
  w.varInt(id);
  out.emplace_back(48, std::move(w));
}
void decodeMapPostProcessingWire(Reader &cr, const Registry &,
                                 ItemComponentData &out, bool &hasUnsupported,
                                 int) {
  const int id = cr.varInt();
  if (id != 0 && id != 1) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:map_post_processing"] =
      nbt_util::int32Tag(id);
}

// ---- 49 / 50: charged_projectiles / bundle_contents ------------------------
void writeNestedStackList(const Registry &registry,
                          const std::vector<ItemStack> &stacks, int compId,
                          std::vector<std::pair<int, Writer>> &out) {
  if (stacks.empty())
    return;
  Writer w;
  std::vector<const ItemStack *> nonEmpty;
  for (const auto &entry : stacks) {
    if (!entry.empty())
      nonEmpty.push_back(&entry);
  }
  if (nonEmpty.empty())
    return;
  w.varInt(static_cast<int>(nonEmpty.size()));
  for (const ItemStack *entry : nonEmpty) {
    w.varInt(registry.itemId(entry->item()));
    w.varInt(entry->count);
    if (entry->components) {
      writeComponentPatch(w, registry, *entry->components);
    } else {
      w.varInt(0);
      w.varInt(0);
    }
  }
  out.emplace_back(compId, std::move(w));
}

// `depth` / 递归保护与 `decodeComponentPatchImpl` 共用同一计数（见后者的前向声明）。
bool decodeComponentPatchImpl(Reader &in, const Registry &registry,
                              bool delimited, ItemComponentData &compData,
                              bool &hasUnsupportedComponent, int depth);

/// 读取一个嵌套物品栈的组件补丁并附加到 `sub`（49/50/75 共用）。
void readNestedComponents(Reader &cr, const Registry &registry,
                          ItemStack &sub, bool &hasUnsupported, int depth) {
  ItemComponentData subComp;
  bool subUnsup = false;
  decodeComponentPatchImpl(cr, registry, false, subComp, subUnsup, depth + 1);
  if (subUnsup)
    hasUnsupported = true;
  if (!subComp.empty())
    sub = withItemComponents(std::move(sub), std::move(subComp));
}

/// 读取「物品数字 ID + 数量 >0」并构造子物品栈；越界返回 false 并标记不支持。
bool readNestedItem(Reader &cr, const Registry &registry, ItemStack &sub,
                    bool &hasUnsupported) {
  const int subItemId = cr.varInt();
  const int subCount = cr.varInt();
  if (subCount <= 0 || subCount > 99) {
    hasUnsupported = true;
    return false;
  }
  sub = itemStack(registry.itemName(subItemId), subCount);
  return true;
}

void decodeNestedStackList(Reader &cr, const Registry &registry,
                           std::vector<ItemStack> &dst, bool &hasUnsupported,
                           int depth, int maxCount) {
  const int n = cr.varInt();
  if (n < 0 || n > maxCount) {
    hasUnsupported = true;
    return;
  }
  for (int j = 0; j < n; ++j) {
    ItemStack sub;
    if (!readNestedItem(cr, registry, sub, hasUnsupported))
      return;
    readNestedComponents(cr, registry, sub, hasUnsupported, depth);
    dst.push_back(std::move(sub));
  }
}

void encodeChargedProjectilesWire(const Registry &registry,
                                  const ItemComponentData &c,
                                  std::vector<std::pair<int, Writer>> &out) {
  writeNestedStackList(registry, c.chargedProjectiles, 49, out);
}

void decodeChargedProjectilesWire(Reader &cr, const Registry &registry,
                                  ItemComponentData &out, bool &hasUnsupported,
                                  int depth) {
  decodeNestedStackList(cr, registry, out.chargedProjectiles, hasUnsupported,
                        depth, 64);
}

void encodeBundleContentsWire(const Registry &registry,
                              const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  writeNestedStackList(registry, c.bundleContents, 50, out);
}

void decodeBundleContentsWire(Reader &cr, const Registry &registry,
                              ItemComponentData &out, bool &hasUnsupported,
                              int depth) {
  decodeNestedStackList(cr, registry, out.bundleContents, hasUnsupported, depth,
                        256);
}

// ---- 51: potion_contents ---------------------------------------------------
void encodePotionContentsWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  if (c.potionId.empty() && !c.potionCustomColor &&
      c.potionCustomEffects.empty() && !c.potionCustomName)
    return;
  const PotionDef *def =
      !c.potionId.empty() ? potionByName(c.potionId) : nullptr;
  if (!def && !c.potionCustomColor && c.potionCustomEffects.empty() &&
      !c.potionCustomName)
    return;
  Writer w;
  w.bool_(def != nullptr);
  if (def)
    w.varInt(def->registryId);
  w.bool_(c.potionCustomColor.has_value());
  if (c.potionCustomColor)
    w.i32(*c.potionCustomColor);
  const std::size_t effLimit =
      std::min<std::size_t>(c.potionCustomEffects.size(), 256);
  w.varInt(static_cast<int>(effLimit));
  auto writeDetails = [&](const MobEffectInstance &eff, auto &self) -> void {
    w.varInt(std::clamp(eff.amplifier, 0, 255));
    w.varInt(eff.duration);
    w.bool_(eff.ambient);
    w.bool_(eff.visible);
    w.bool_(eff.showIcon);
    w.bool_(eff.hiddenEffect != nullptr);
    if (eff.hiddenEffect)
      self(*eff.hiddenEffect, self);
  };
  for (std::size_t i = 0; i < effLimit; ++i) {
    const MobEffectInstance &eff = c.potionCustomEffects[i];
    w.varInt(mobEffectRegistryId(eff.effect));
    writeDetails(eff, writeDetails);
  }
  w.bool_(c.potionCustomName.has_value());
  if (c.potionCustomName)
    w.string(*c.potionCustomName);
  out.emplace_back(51, std::move(w));
}

void decodePotionContentsWire(Reader &cr, const Registry &,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  const bool hasPotion = cr.bool_();
  if (hasPotion) {
    const int potId = cr.varInt();
    if (const PotionDef *def = potionByRegistryId(potId))
      out.potionId = std::string(def->name);
    else
      hasUnsupported = true;
  }
  const bool hasCustomColor = cr.bool_();
  if (hasCustomColor)
    out.potionCustomColor = cr.i32();
  const int customEffectCount = cr.varInt();
  if (customEffectCount < 0 || customEffectCount > 256) {
    hasUnsupported = true;
    return;
  }
  auto readDetails = [&](MobEffectId eid, int hiddenDepth,
                         auto &self) -> std::optional<MobEffectInstance> {
    if (hiddenDepth > 8) {
      hasUnsupported = true;
      return std::nullopt;
    }
    const int amp = std::clamp(cr.varInt(), 0, 255);
    const int dur = cr.varInt();
    const bool amb = cr.bool_();
    const bool vis = cr.bool_();
    const bool icon = cr.bool_();
    MobEffectInstance inst(eid, dur, amp, amb, vis, icon);
    if (cr.bool_()) {
      auto nested = self(eid, hiddenDepth + 1, self);
      if (!nested)
        return std::nullopt;
      inst.hiddenEffect = std::make_unique<MobEffectInstance>(*nested);
    }
    return inst;
  };
  for (int j = 0; j < customEffectCount; ++j) {
    const int effId = cr.varInt();
    const auto eid = mobEffectByRegistryId(effId);
    if (!eid) {
      hasUnsupported = true;
      return;
    }
    auto inst = readDetails(*eid, 0, readDetails);
    if (!inst)
      return;
    out.potionCustomEffects.push_back(std::move(*inst));
  }
  const bool hasCustomName = cr.bool_();
  if (hasCustomName)
    out.potionCustomName = cr.string();
}

// ---- 54: writable_book_content ---------------------------------------------
void encodeWritableBookWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  if (c.writableBookPages.empty())
    return;
  Writer w;
  const std::size_t limit =
      std::min<std::size_t>(c.writableBookPages.size(), 100);
  w.varInt(static_cast<int>(limit));
  for (std::size_t i = 0; i < limit; ++i) {
    w.string(c.writableBookPages[i]);
    w.bool_(false);
  }
  out.emplace_back(54, std::move(w));
}
void decodeWritableBookWire(Reader &cr, const Registry &,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  const int n = cr.varInt();
  if (n < 0 || n > 100) {
    hasUnsupported = true;
    return;
  }
  for (int i = 0; i < n; ++i) {
    std::string raw = cr.string(1024 * 3);
    if (cr.bool_())
      (void)cr.string(1024 * 3);
    out.writableBookPages.push_back(std::move(raw));
  }
}

// ---- 55: written_book_content ----------------------------------------------
void encodeWrittenBookWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  if (!c.writtenBookContent)
    return;
  const WrittenBookContent &wb = *c.writtenBookContent;
  Writer w;
  w.string(wb.title);
  w.bool_(false);
  w.string(wb.author);
  w.varInt(std::clamp(wb.generation, 0, 3));
  w.varInt(static_cast<int>(wb.pages.size()));
  for (const std::string &page : wb.pages) {
    writeWireTextComponent(w, page);
    w.bool_(false);
  }
  w.bool_(wb.resolved);
  out.emplace_back(55, std::move(w));
}
void decodeWrittenBookWire(Reader &cr, const Registry &, ItemComponentData &out,
                           bool &hasUnsupported, int) {
  WrittenBookContent wb;
  wb.title = cr.string(32 * 3);
  if (cr.bool_())
    (void)cr.string(32 * 3);
  wb.author = cr.string();
  wb.generation = cr.varInt();
  if (wb.generation < 0 || wb.generation > 3) {
    hasUnsupported = true;
    return;
  }
  const int pageCount = cr.varInt();
  if (pageCount < 0 || pageCount > 1024) {
    hasUnsupported = true;
    return;
  }
  wb.pages.reserve(static_cast<std::size_t>(pageCount));
  for (int i = 0; i < pageCount; ++i) {
    std::string page;
    if (!readTextComponentString(cr, page)) {
      hasUnsupported = true;
      return;
    }
    if (cr.bool_()) {
      std::string filtered;
      if (!readTextComponentString(cr, filtered)) {
        hasUnsupported = true;
        return;
      }
    }
    wb.pages.push_back(std::move(page));
  }
  wb.resolved = cr.bool_();
  out.writtenBookContent = std::move(wb);
}

// ---- 56: trim --------------------------------------------------------------
void encodeTrimWire(const Registry &registry, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:trim");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const auto mat = nbt_util::getString(it->second, "material");
  const auto pat = nbt_util::getString(it->second, "pattern");
  if (!mat || !pat)
    return;
  const int matId = registry.trimMaterialId(*mat);
  const int patId = registry.trimPatternId(*pat);
  if (matId < 0 || patId < 0)
    return;
  Writer w;
  w.varInt(matId + 1);
  w.varInt(patId + 1);
  out.emplace_back(56, std::move(w));
}
void decodeTrimWire(Reader &cr, const Registry &registry, ItemComponentData &out,
                    bool &hasUnsupported, int) {
  const int matPlusOne = cr.varInt();
  if (matPlusOne <= 0) {
    hasUnsupported = true;
    return;
  }
  const std::string matName = registry.trimMaterialName(matPlusOne - 1);
  const int patPlusOne = cr.varInt();
  if (patPlusOne <= 0) {
    hasUnsupported = true;
    return;
  }
  const std::string patName = registry.trimPatternName(patPlusOne - 1);
  if (matName.empty() || patName.empty()) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag trimTag = nbt_util::compoundTag();
  nbt_util::putTag(trimTag, "material", nbt_util::strTag(matName));
  nbt_util::putTag(trimTag, "pattern", nbt_util::strTag(patName));
  out.extraComponents["minecraft:trim"] = std::move(trimTag);
}

// ---- 61: instrument --------------------------------------------------------
void encodeInstrumentWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  if (!c.instrumentId || c.instrumentId->empty())
    return;
  const int regId = registry.instrumentId(*c.instrumentId);
  if (regId < 0)
    return;
  Writer w;
  w.varInt(regId + 1);
  out.emplace_back(61, std::move(w));
}
void decodeInstrumentWire(Reader &cr, const Registry &registry,
                          ItemComponentData &out, bool &hasUnsupported, int) {
  const int idPlusOne = cr.varInt();
  if (idPlusOne > 0) {
    std::string name = registry.instrumentName(idPlusOne - 1);
    if (name.empty()) {
      hasUnsupported = true;
      return;
    }
    out.instrumentId = std::move(name);
    return;
  }
  if (idPlusOne == 0) {
    // DIRECT Instrument: Holder<SoundEvent> + float useDuration + float range + Component description.
    const int soundPlusOne = cr.varInt();
    if (soundPlusOne == 0) {
      (void)cr.string();
      if (cr.bool_())
        (void)cr.f32();
    }
    (void)cr.f32();
    (void)cr.f32();
    std::string desc;
    (void)readTextComponentString(cr, desc);
    hasUnsupported = true;
    return;
  }
  hasUnsupported = true;
}

// ---- 67: lodestone_tracker -------------------------------------------------
void encodeLodestoneTrackerWire(const Registry &, const ItemComponentData &c,
                                std::vector<std::pair<int, Writer>> &out) {
  if (!c.lodestoneTracker)
    return;
  const LodestoneTracker &lt = *c.lodestoneTracker;
  Writer w;
  w.bool_(lt.target.has_value());
  if (lt.target) {
    w.string(lt.target->dimension);
    w.position(lt.target->pos);
  }
  w.bool_(lt.tracked);
  out.emplace_back(67, std::move(w));
}
void decodeLodestoneTrackerWire(Reader &cr, const Registry &,
                                ItemComponentData &out, bool &, int) {
  LodestoneTracker lt;
  if (cr.bool_()) {
    LodestoneTracker::GlobalPos gp;
    gp.dimension = cr.string();
    gp.pos = cr.position();
    lt.target = std::move(gp);
  }
  lt.tracked = cr.bool_();
  out.lodestoneTracker = std::move(lt);
}

// ---- 68 / 69: firework_explosion / fireworks -------------------------------
void writeFireworkExplosionWire(Writer &w, const FireworkExplosionData &exp) {
  w.varInt(exp.shape <= 4 ? static_cast<int>(exp.shape) : 0);
  w.varInt(static_cast<int>(exp.colors.size()));
  for (std::int32_t color : exp.colors)
    w.i32(color);
  w.varInt(static_cast<int>(exp.fadeColors.size()));
  for (std::int32_t fade : exp.fadeColors)
    w.i32(fade);
  w.bool_(exp.hasTrail);
  w.bool_(exp.hasTwinkle);
}

bool readFireworkExplosionWire(Reader &cr, FireworkExplosionData &exp) {
  const int rawShape = cr.varInt();
  exp.shape =
      (rawShape >= 0 && rawShape <= 4) ? static_cast<std::uint8_t>(rawShape) : 0;
  const int colorCount = cr.varInt();
  if (colorCount < 0 || colorCount > 256)
    return false;
  exp.colors.reserve(static_cast<std::size_t>(colorCount));
  for (int i = 0; i < colorCount; ++i)
    exp.colors.push_back(cr.i32());
  const int fadeCount = cr.varInt();
  if (fadeCount < 0 || fadeCount > 256)
    return false;
  exp.fadeColors.reserve(static_cast<std::size_t>(fadeCount));
  for (int i = 0; i < fadeCount; ++i)
    exp.fadeColors.push_back(cr.i32());
  exp.hasTrail = cr.bool_();
  exp.hasTwinkle = cr.bool_();
  return true;
}

void encodeFireworkExplosionWire(const Registry &, const ItemComponentData &c,
                                 std::vector<std::pair<int, Writer>> &out) {
  if (!c.fireworkExplosion)
    return;
  Writer w;
  writeFireworkExplosionWire(w, *c.fireworkExplosion);
  out.emplace_back(68, std::move(w));
}
void decodeFireworkExplosionWire(Reader &cr, const Registry &,
                                 ItemComponentData &out, bool &hasUnsupported,
                                 int) {
  FireworkExplosionData exp;
  if (!readFireworkExplosionWire(cr, exp)) {
    hasUnsupported = true;
    return;
  }
  out.fireworkExplosion = std::move(exp);
}

void encodeFireworksWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  if (!c.fireworks)
    return;
  const FireworksData &fw = *c.fireworks;
  Writer w;
  w.varInt(static_cast<int>(fw.flightDuration));
  const std::size_t limit = std::min<std::size_t>(fw.explosions.size(), 256);
  w.varInt(static_cast<int>(limit));
  for (std::size_t i = 0; i < limit; ++i)
    writeFireworkExplosionWire(w, fw.explosions[i]);
  out.emplace_back(69, std::move(w));
}
void decodeFireworksWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &hasUnsupported, int) {
  FireworksData fw;
  const int dur = cr.varInt();
  fw.flightDuration = static_cast<std::uint8_t>(std::clamp(dur, 0, 255));
  const int n = cr.varInt();
  if (n < 0 || n > 256) {
    hasUnsupported = true;
    return;
  }
  fw.explosions.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    FireworkExplosionData exp;
    if (!readFireworkExplosionWire(cr, exp)) {
      hasUnsupported = true;
      return;
    }
    fw.explosions.push_back(std::move(exp));
  }
  out.fireworks = std::move(fw);
}

// ---- 72: banner_patterns ----------------------------------------------------
constexpr std::array<std::string_view, 16> kBannerDyeColorNames{{
    "white",      "orange", "magenta", "light_blue", "yellow", "lime",
    "pink",       "gray",   "light_gray", "cyan",    "purple", "blue",
    "brown",      "green",  "red",     "black",
}};

int bannerDyeColorIdFromName(std::string_view name) {
  if (name.starts_with("minecraft:"))
    name.remove_prefix(10);
  for (std::size_t i = 0; i < kBannerDyeColorNames.size(); ++i) {
    if (kBannerDyeColorNames[i] == name)
      return static_cast<int>(i);
  }
  return -1;
}

void encodeBannerPatternsWire(const Registry &registry,
                              const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:banner_patterns");
  if (it == c.extraComponents.end() || !it->second.isList())
    return;
  struct EncodedLayer {
    int patternId;
    int colorId;
  };
  std::vector<EncodedLayer> layers;
  const auto &list = it->second.asList();
  layers.reserve(list.size());
  for (const nbt::Tag &entry : list) {
    if (!entry.isCompound())
      continue;
    const auto pat = nbt_util::getString(entry, "pattern");
    const auto col = nbt_util::getString(entry, "color");
    if (!pat || !col)
      continue;
    const int patId = registry.bannerPatternId(*pat);
    const int colId = bannerDyeColorIdFromName(*col);
    if (patId < 0 || colId < 0)
      continue;
    layers.push_back({patId, colId});
  }
  Writer w;
  w.varInt(static_cast<int>(layers.size()));
  for (const EncodedLayer &layer : layers) {
    w.varInt(layer.patternId + 1);
    w.varInt(layer.colorId);
  }
  out.emplace_back(72, std::move(w));
}

void decodeBannerPatternsWire(Reader &cr, const Registry &registry,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  const int n = cr.varInt();
  if (n < 0 || n > 256) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> layers;
  layers.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    const int patPlusOne = cr.varInt();
    std::string patName;
    if (patPlusOne > 0) {
      patName = registry.bannerPatternName(patPlusOne - 1);
      if (patName.empty()) {
        hasUnsupported = true;
        return;
      }
    } else if (patPlusOne == 0) {
      patName = cr.string();
      (void)cr.string(); // translation_key
      hasUnsupported = true;
    } else {
      hasUnsupported = true;
      return;
    }
    const int colorId = cr.varInt();
    if (colorId < 0 || colorId >= static_cast<int>(kBannerDyeColorNames.size())) {
      hasUnsupported = true;
      return;
    }
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "pattern", nbt_util::strTag(patName));
    nbt_util::putTag(
        entry, "color",
        nbt_util::strTag(kBannerDyeColorNames[static_cast<std::size_t>(colorId)]));
    layers.push_back(std::move(entry));
  }
  out.extraComponents["minecraft:banner_patterns"] =
      nbt::Tag::makeList(10, std::move(layers));
}

// ---- 75: container ---------------------------------------------------------
void encodeContainerWire(const Registry &registry, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  if (c.containerItems.empty())
    return;
  Writer w;
  const std::size_t limit = std::min<std::size_t>(c.containerItems.size(), 256);
  w.varInt(static_cast<int>(limit));
  for (std::size_t i = 0; i < limit; ++i) {
    const ItemStack &sub = c.containerItems[i];
    if (sub.empty()) {
      w.bool_(false);
      continue;
    }
    w.bool_(true);
    w.varInt(registry.itemId(sub.item()));
    w.varInt(sub.count);
    if (sub.components) {
      writeComponentPatch(w, registry, *sub.components);
    } else {
      w.varInt(0);
      w.varInt(0);
    }
  }
  out.emplace_back(75, std::move(w));
}

void decodeContainerWire(Reader &cr, const Registry &registry,
                         ItemComponentData &out, bool &hasUnsupported, int depth) {
  const int n = cr.varInt();
  if (n < 0 || n > 256) {
    hasUnsupported = true;
    return;
  }
  out.containerItems.resize(static_cast<std::size_t>(n));
  for (int j = 0; j < n; ++j) {
    if (!cr.bool_())
      continue;
    ItemStack sub;
    if (!readNestedItem(cr, registry, sub, hasUnsupported))
      return;
    readNestedComponents(cr, registry, sub, hasUnsupported, depth);
    out.containerItems[static_cast<std::size_t>(j)] = std::move(sub);
  }
}

// ---- 76: block_state -------------------------------------------------------
void encodeBlockStateWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  if (c.blockState.empty())
    return;
  Writer w;
  w.varInt(static_cast<int>(c.blockState.size()));
  for (const auto &[k, v] : c.blockState) {
    w.string(k);
    w.string(v);
  }
  out.emplace_back(76, std::move(w));
}
void decodeBlockStateWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  const int n = cr.varInt();
  if (n < 0 || n > 256) {
    hasUnsupported = true;
    return;
  }
  for (int j = 0; j < n; ++j) {
    std::string k = cr.string();
    std::string v = cr.string();
    out.blockState.emplace(std::move(k), std::move(v));
  }
}

/// 26 个受支持组件的 Wire 描述表（按协议 775 数值 ID 升序）。
constexpr std::array<ComponentWireCodecEntry, 26> kComponentWireTable{{
    {1, encodeMaxStackSizeWire, decodeMaxStackSizeWire},
    {2, encodeMaxDamageWire, decodeMaxDamageWire},
    {3, encodeDamageWire, decodeDamageWire},
    {4, encodeUnbreakableWire, decodeUnbreakableWire},
    {6, encodeCustomNameWire, decodeCustomNameWire},
    {9, encodeItemNameWire, decodeItemNameWire},
    {13, encodeEnchantmentsWire, decodeEnchantmentsWire},
    {19, encodeRepairCostWire, decodeRepairCostWire},
    {26, encodeUseCooldownWire, decodeUseCooldownWire},
    {42, encodeStoredEnchantmentsWire, decodeStoredEnchantmentsWire},
    {44, encodeDyedColorWire, decodeDyedColorWire},
    {46, encodeMapIdWire, decodeMapIdWire},
    {48, encodeMapPostProcessingWire, decodeMapPostProcessingWire},
    {49, encodeChargedProjectilesWire, decodeChargedProjectilesWire},
    {50, encodeBundleContentsWire, decodeBundleContentsWire},
    {51, encodePotionContentsWire, decodePotionContentsWire},
    {54, encodeWritableBookWire, decodeWritableBookWire},
    {55, encodeWrittenBookWire, decodeWrittenBookWire},
    {56, encodeTrimWire, decodeTrimWire},
    {61, encodeInstrumentWire, decodeInstrumentWire},
    {67, encodeLodestoneTrackerWire, decodeLodestoneTrackerWire},
    {68, encodeFireworkExplosionWire, decodeFireworkExplosionWire},
    {69, encodeFireworksWire, decodeFireworksWire},
    {72, encodeBannerPatternsWire, decodeBannerPatternsWire},
    {75, encodeContainerWire, decodeContainerWire},
    {76, encodeBlockStateWire, decodeBlockStateWire},
}};

bool decodeComponentPatchImpl(Reader &in, const Registry &registry,
                              bool delimited, ItemComponentData &compData,
                              bool &hasUnsupportedComponent, int depth) {
  const int added = in.varInt();
  const int removed = in.varInt();
  if (added < 0 || removed < 0 || added > 256 || removed > 256 || depth > 4)
    throw ProtocolError("invalid components");
  if (removed > 0)
    hasUnsupportedComponent = true;

  auto decodeSingle = [&](int compId, Reader &cr) {
    for (const ComponentWireCodecEntry &entry : kComponentWireTable) {
      if (entry.protocolId == compId) {
        entry.decode(cr, registry, compData, hasUnsupportedComponent, depth);
        return;
      }
    }
    hasUnsupportedComponent = true;
  };

  for (int i = 0; i < added; ++i) {
    const int compId = in.varInt();
    if (delimited) {
      const int size = in.varInt();
      if (size < 0)
        throw ProtocolError("invalid component size");
      auto rawBytes = in.raw(size);
      try {
        Reader cr{rawBytes};
        decodeSingle(compId, cr);
        if (!cr.empty())
          hasUnsupportedComponent = true;
      } catch (...) {
        hasUnsupportedComponent = true;
      }
    } else {
      decodeSingle(compId, in);
      if (hasUnsupportedComponent)
        return false;
    }
  }
  for (int i = 0; i < removed; ++i)
    (void)in.varInt();
  return true;
}

} // namespace

void encodeItemComponents(const Registry &registry,
                          const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &encoded) {
  // 26.1 DataComponentType 数字 ID 的序列化顺序由 kComponentWireTable 固定，
  // 与重构前逐字节一致（协议 ID 升序）。
  for (const ComponentWireCodecEntry &entry : kComponentWireTable)
    entry.encode(registry, c, encoded);
  // TODO(Batch1): serialize remaining extraComponents (etc.) when full
  // DataComponent STREAM_CODECs are added.
}

void writeExactComponents(Writer &out, const Registry &registry,
                          const ItemStack &item) {
  std::vector<std::pair<int, Writer>> encoded;
  if (item.components)
    encodeItemComponents(registry, *item.components, encoded);
  out.varInt(static_cast<int>(encoded.size()));
  for (const auto &[cid, w] : encoded) {
    out.varInt(cid);
    out.raw(w.data);
  }
}

void writeComponentPatch(Writer &out, const Registry &registry,
                         const ItemComponentData &c) {
  std::vector<std::pair<int, Writer>> encoded;
  encodeItemComponents(registry, c, encoded);
  out.varInt(static_cast<int>(encoded.size()));
  out.varInt(0);
  for (const auto &[cid, w] : encoded) {
    out.varInt(cid);
    out.raw(w.data);
  }
}

void writeItemStack(Writer &out, const Registry &registry,
                    const ItemStack &item) {
  if (item.empty()) {
    out.varInt(0);
    return;
  }
  out.varInt(item.count);
  out.varInt(registry.itemId(item.item()));
  if (item.components) {
    writeComponentPatch(out, registry, *item.components);
  } else {
    out.varInt(0);
    out.varInt(0);
  }
}

bool decodeComponentPatch(Reader &in, const Registry &registry, bool delimited,
                          ItemComponentData &compData) {
  bool hasUnsupported = false;
  return decodeComponentPatchImpl(in, registry, delimited, compData,
                                  hasUnsupported, 0) &&
         !hasUnsupported;
}

bool decodeComponentPatch(Reader &in, const Registry &registry, bool delimited,
                          ItemComponentData &compData,
                          bool &hasUnsupportedComponent) {
  return decodeComponentPatchImpl(in, registry, delimited, compData,
                                  hasUnsupportedComponent, 0);
}

ItemStack readItemStack(Reader &in, const Registry &registry) {
  const int count = in.varInt();
  if (count <= 0)
    return ItemStack{};
  const int itemId = in.varInt();
  ItemStack item = itemStack(registry.itemName(itemId), count);
  ItemComponentData compData;
  // 与 `writeComponentPatch` 对称：组件载荷不定长，因此 delimited=false。
  // 返回 false 表示载荷无法完整解析（未知组件/越界），此时读取位置已不可信。
  if (!decodeComponentPatch(in, registry, /*delimited=*/false, compData))
    throw ProtocolError("unsupported item components");
  if (!compData.empty())
    item = withItemComponents(std::move(item), std::move(compData));
  return item;
}

codec::CodecResult<ItemStack>
StreamCodec<ItemStack>::read(Reader &in, const Registry &registry) {
  try {
    return codec::CodecResult<ItemStack>::ok(readItemStack(in, registry));
  } catch (const ProtocolError &e) {
    return codec::CodecResult<ItemStack>::fail(codec::CodecErrorCode::Corrupt,
                                               e.what());
  }
}

namespace {

constexpr std::array<std::string_view, 110> kDataComponentNames{{
    "minecraft:custom_data",
    "minecraft:max_stack_size",
    "minecraft:max_damage",
    "minecraft:damage",
    "minecraft:unbreakable",
    "minecraft:use_effects",
    "minecraft:custom_name",
    "minecraft:minimum_attack_charge",
    "minecraft:damage_type",
    "minecraft:item_name",
    "minecraft:item_model",
    "minecraft:lore",
    "minecraft:rarity",
    "minecraft:enchantments",
    "minecraft:can_place_on",
    "minecraft:can_break",
    "minecraft:attribute_modifiers",
    "minecraft:custom_model_data",
    "minecraft:tooltip_display",
    "minecraft:repair_cost",
    "minecraft:creative_slot_lock",
    "minecraft:enchantment_glint_override",
    "minecraft:intangible_projectile",
    "minecraft:food",
    "minecraft:consumable",
    "minecraft:use_remainder",
    "minecraft:use_cooldown",
    "minecraft:damage_resistant",
    "minecraft:tool",
    "minecraft:weapon",
    "minecraft:attack_range",
    "minecraft:enchantable",
    "minecraft:equippable",
    "minecraft:repairable",
    "minecraft:glider",
    "minecraft:tooltip_style",
    "minecraft:death_protection",
    "minecraft:blocks_attacks",
    "minecraft:piercing_weapon",
    "minecraft:kinetic_weapon",
    "minecraft:swing_animation",
    "minecraft:additional_trade_cost",
    "minecraft:stored_enchantments",
    "minecraft:dye",
    "minecraft:dyed_color",
    "minecraft:map_color",
    "minecraft:map_id",
    "minecraft:map_decorations",
    "minecraft:map_post_processing",
    "minecraft:charged_projectiles",
    "minecraft:bundle_contents",
    "minecraft:potion_contents",
    "minecraft:potion_duration_scale",
    "minecraft:suspicious_stew_effects",
    "minecraft:writable_book_content",
    "minecraft:written_book_content",
    "minecraft:trim",
    "minecraft:debug_stick_state",
    "minecraft:entity_data",
    "minecraft:bucket_entity_data",
    "minecraft:block_entity_data",
    "minecraft:instrument",
    "minecraft:provides_trim_material",
    "minecraft:ominous_bottle_amplifier",
    "minecraft:jukebox_playable",
    "minecraft:provides_banner_patterns",
    "minecraft:recipes",
    "minecraft:lodestone_tracker",
    "minecraft:firework_explosion",
    "minecraft:fireworks",
    "minecraft:profile",
    "minecraft:note_block_sound",
    "minecraft:banner_patterns",
    "minecraft:base_color",
    "minecraft:pot_decorations",
    "minecraft:container",
    "minecraft:block_state",
    "minecraft:bees",
    "minecraft:lock",
    "minecraft:container_loot",
    "minecraft:break_sound",
    "minecraft:villager/variant",
    "minecraft:wolf/variant",
    "minecraft:wolf/sound_variant",
    "minecraft:wolf/collar",
    "minecraft:fox/variant",
    "minecraft:salmon/size",
    "minecraft:parrot/variant",
    "minecraft:tropical_fish/pattern",
    "minecraft:tropical_fish/base_color",
    "minecraft:tropical_fish/pattern_color",
    "minecraft:mooshroom/variant",
    "minecraft:rabbit/variant",
    "minecraft:pig/variant",
    "minecraft:pig/sound_variant",
    "minecraft:cow/variant",
    "minecraft:cow/sound_variant",
    "minecraft:chicken/variant",
    "minecraft:chicken/sound_variant",
    "minecraft:zombie_nautilus/variant",
    "minecraft:frog/variant",
    "minecraft:horse/variant",
    "minecraft:painting/variant",
    "minecraft:llama/variant",
    "minecraft:axolotl/variant",
    "minecraft:cat/variant",
    "minecraft:cat/sound_variant",
    "minecraft:cat/collar",
    "minecraft:sheep/color",
    "minecraft:shulker/color",
}};

constexpr std::array<std::uint32_t, 256> makeCrc32cTable() noexcept {
  std::array<std::uint32_t, 256> t{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t c = i;
    for (int b = 0; b < 8; ++b)
      c = (c & 1u) ? (0x82F63B78u ^ (c >> 1u)) : (c >> 1u);
    t[i] = c;
  }
  return t;
}
constexpr auto kCrc32cTable = makeCrc32cTable();

class Crc32cHasher {
public:
  void putByte(std::uint8_t b) noexcept {
    crc_ = kCrc32cTable[(crc_ ^ b) & 0xFFu] ^ (crc_ >> 8u);
  }
  void putBytes(std::span<const std::uint8_t> data) noexcept {
    for (std::uint8_t b : data)
      putByte(b);
  }
  void putInt16Le(std::int16_t v) noexcept {
    const auto u = static_cast<std::uint16_t>(v);
    putByte(static_cast<std::uint8_t>(u & 0xFFu));
    putByte(static_cast<std::uint8_t>((u >> 8u) & 0xFFu));
  }
  void putInt32Le(std::int32_t v) noexcept {
    const auto u = static_cast<std::uint32_t>(v);
    putByte(static_cast<std::uint8_t>(u & 0xFFu));
    putByte(static_cast<std::uint8_t>((u >> 8u) & 0xFFu));
    putByte(static_cast<std::uint8_t>((u >> 16u) & 0xFFu));
    putByte(static_cast<std::uint8_t>((u >> 24u) & 0xFFu));
  }
  void putInt64Le(std::int64_t v) noexcept {
    const auto u = static_cast<std::uint64_t>(v);
    for (int i = 0; i < 8; ++i)
      putByte(static_cast<std::uint8_t>((u >> (i * 8)) & 0xFFu));
  }
  void putUnencodedUtf8AsUtf16Le(std::string_view utf8) {
    std::vector<std::uint16_t> units;
    units.reserve(utf8.size());
    std::size_t i = 0;
    while (i < utf8.size()) {
      const std::uint8_t b0 = static_cast<std::uint8_t>(utf8[i]);
      std::uint32_t cp = 0xFFFDu;
      if (b0 < 0x80u) {
        cp = b0;
        ++i;
      } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < utf8.size()) {
        const std::uint8_t b1 = static_cast<std::uint8_t>(utf8[i + 1]);
        if ((b1 & 0xC0u) == 0x80u) {
          cp = ((b0 & 0x1Fu) << 6u) | (b1 & 0x3Fu);
          i += 2;
        } else {
          ++i;
        }
      } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < utf8.size()) {
        const std::uint8_t b1 = static_cast<std::uint8_t>(utf8[i + 1]);
        const std::uint8_t b2 = static_cast<std::uint8_t>(utf8[i + 2]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
          cp = ((b0 & 0x0Fu) << 12u) | ((b1 & 0x3Fu) << 6u) | (b2 & 0x3Fu);
          i += 3;
        } else {
          ++i;
        }
      } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < utf8.size()) {
        const std::uint8_t b1 = static_cast<std::uint8_t>(utf8[i + 1]);
        const std::uint8_t b2 = static_cast<std::uint8_t>(utf8[i + 2]);
        const std::uint8_t b3 = static_cast<std::uint8_t>(utf8[i + 3]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u &&
            (b3 & 0xC0u) == 0x80u) {
          cp = ((b0 & 0x07u) << 18u) | ((b1 & 0x3Fu) << 12u) |
               ((b2 & 0x3Fu) << 6u) | (b3 & 0x3Fu);
          i += 4;
        } else {
          ++i;
        }
      } else {
        ++i;
      }
      if (cp <= 0xFFFFu) {
        units.push_back(static_cast<std::uint16_t>(cp));
      } else {
        cp -= 0x10000u;
        units.push_back(static_cast<std::uint16_t>(0xD800u + (cp >> 10u)));
        units.push_back(static_cast<std::uint16_t>(0xDC00u + (cp & 0x3FFu)));
      }
    }
    putInt32Le(static_cast<std::int32_t>(units.size()));
    for (std::uint16_t u : units)
      putInt16Le(static_cast<std::int16_t>(u));
  }
  std::int32_t finishI32() const noexcept {
    return static_cast<std::int32_t>(crc_ ^ 0xFFFFFFFFu);
  }

private:
  std::uint32_t crc_ = 0xFFFFFFFFu;
};

std::string canonicalIdStr(std::string_view id) {
  if (id.empty())
    return {};
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

std::int32_t hashFireworkExplosion(const FireworkExplosionData &exp) {
  static constexpr std::array<std::string_view, 5> kShapeNames{{
      "small_ball",
      "large_ball",
      "star",
      "creeper",
      "burst",
  }};
  const std::string_view shapeName =
      exp.shape < kShapeNames.size() ? kShapeNames[exp.shape] : "small_ball";
  std::vector<std::pair<std::int32_t, std::int32_t>> entries;
  entries.emplace_back(hash_ops::stringVal("shape"),
                       hash_ops::stringVal(shapeName));
  if (!exp.colors.empty()) {
    std::vector<std::int32_t> vals;
    vals.reserve(exp.colors.size());
    for (std::int32_t c : exp.colors)
      vals.push_back(hash_ops::intVal(c));
    entries.emplace_back(hash_ops::stringVal("colors"), hash_ops::list(vals));
  }
  if (!exp.fadeColors.empty()) {
    std::vector<std::int32_t> vals;
    vals.reserve(exp.fadeColors.size());
    for (std::int32_t c : exp.fadeColors)
      vals.push_back(hash_ops::intVal(c));
    entries.emplace_back(hash_ops::stringVal("fade_colors"),
                         hash_ops::list(vals));
  }
  if (exp.hasTrail) {
    entries.emplace_back(hash_ops::stringVal("has_trail"),
                         hash_ops::boolean(true));
  }
  if (exp.hasTwinkle) {
    entries.emplace_back(hash_ops::stringVal("has_twinkle"),
                         hash_ops::boolean(true));
  }
  return hash_ops::map(std::move(entries));
}

std::int32_t hashMobEffectDetailsMapEntries(
    const MobEffectInstance &eff,
    std::vector<std::pair<std::int32_t, std::int32_t>> &entries) {
  if (eff.amplifier != 0) {
    entries.emplace_back(
        hash_ops::stringVal("amplifier"),
        hash_ops::byteVal(static_cast<std::int8_t>(std::clamp(eff.amplifier, 0, 255))));
  }
  if (eff.duration != 0) {
    entries.emplace_back(hash_ops::stringVal("duration"),
                         hash_ops::intVal(eff.duration));
  }
  if (eff.ambient) {
    entries.emplace_back(hash_ops::stringVal("ambient"),
                         hash_ops::boolean(true));
  }
  if (!eff.visible) {
    entries.emplace_back(hash_ops::stringVal("show_particles"),
                         hash_ops::boolean(false));
  }
  // MobEffectInstance.Details.MAP_CODEC: Optional.of(d.showIcon()) always encodes show_icon.
  entries.emplace_back(hash_ops::stringVal("show_icon"),
                       hash_ops::boolean(eff.showIcon));
  if (eff.hiddenEffect) {
    std::vector<std::pair<std::int32_t, std::int32_t>> sub;
    const std::int32_t hiddenHash =
        hashMobEffectDetailsMapEntries(*eff.hiddenEffect, sub);
    entries.emplace_back(hash_ops::stringVal("hidden_effect"), hiddenHash);
  }
  return hash_ops::map(std::move(entries));
}

std::int32_t hashMobEffectInstance(const MobEffectInstance &eff) {
  std::vector<std::pair<std::int32_t, std::int32_t>> entries;
  entries.emplace_back(hash_ops::stringVal("id"),
                       hash_ops::stringVal(mobEffectDef(eff.effect).name));
  return hashMobEffectDetailsMapEntries(eff, entries);
}

std::int32_t hashItemStackTemplate(const Registry &registry,
                                   const ItemStack &sub) {
  std::vector<std::pair<std::int32_t, std::int32_t>> entries;
  const std::string itemName =
      sub.item() ? canonicalIdStr(sub.item()->name()) : "minecraft:air";
  entries.emplace_back(hash_ops::stringVal("id"),
                       hash_ops::stringVal(itemName));
  if (sub.count != 1) {
    entries.emplace_back(hash_ops::stringVal("count"),
                         hash_ops::intVal(sub.count));
  }
  if (sub.components) {
    const HashedPatchMap subPatch =
        hashItemComponents(registry, *sub.components);
    if (!subPatch.addedComponents.empty()) {
      std::vector<std::pair<std::int32_t, std::int32_t>> compEntries;
      compEntries.reserve(subPatch.addedComponents.size());
      for (const auto &[cid, h] : subPatch.addedComponents) {
        const std::string_view cname = dataComponentNameById(cid);
        if (!cname.empty())
          compEntries.emplace_back(hash_ops::stringVal(cname), h);
      }
      if (!compEntries.empty()) {
        entries.emplace_back(hash_ops::stringVal("components"),
                             hash_ops::map(std::move(compEntries)));
      }
    }
  }
  return hash_ops::map(std::move(entries));
}

std::optional<std::int32_t> hashNbtTag(const nbt::Tag &tag, int depth = 0) {
  if (depth > 32)
    return std::nullopt;
  switch (tag.type()) {
  case 0: // End
    return hash_ops::empty();
  case 1: // Byte
    return hash_ops::byteVal(static_cast<std::int8_t>(tag.asNumber()));
  case 2: // Short
    return hash_ops::shortVal(static_cast<std::int16_t>(tag.asNumber()));
  case 3: // Int
    return hash_ops::intVal(static_cast<std::int32_t>(tag.asNumber()));
  case 4: // Long
    return hash_ops::longVal(tag.asNumber());
  case 5: // Float
    return hash_ops::floatVal(static_cast<float>(tag.asReal()));
  case 6: // Double
    return hash_ops::doubleVal(tag.asReal());
  case 7: // ByteArray
    return hash_ops::byteArray(tag.asBytes());
  case 8: // String
    return hash_ops::stringVal(tag.asStringView());
  case 9: { // List
    std::vector<std::int32_t> elems;
    const auto &items = tag.asList();
    elems.reserve(items.size());
    for (const auto &el : items) {
      auto h = hashNbtTag(el, depth + 1);
      if (!h)
        return std::nullopt;
      elems.push_back(*h);
    }
    return hash_ops::list(elems);
  }
  case 10: { // Compound
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    for (const auto &[k, v] : tag.asCompound()) {
      auto h = hashNbtTag(v, depth + 1);
      if (!h)
        return std::nullopt;
      entries.emplace_back(hash_ops::stringVal(k), *h);
    }
    return hash_ops::map(std::move(entries));
  }
  case 11: // IntArray
    return hash_ops::intArray(tag.asInts());
  case 12: // LongArray
    return hash_ops::longArray(tag.asLongs());
  default:
    return std::nullopt;
  }
}

} // namespace

std::uint32_t crc32c(std::span<const std::uint8_t> data) noexcept {
  Crc32cHasher h;
  h.putBytes(data);
  return static_cast<std::uint32_t>(h.finishI32());
}

namespace hash_ops {

std::int32_t empty() {
  Crc32cHasher h;
  h.putByte(1);
  return h.finishI32();
}

std::int32_t boolean(bool value) {
  Crc32cHasher h;
  h.putByte(13);
  h.putByte(value ? 1u : 0u);
  return h.finishI32();
}

std::int32_t byteVal(std::int8_t value) {
  Crc32cHasher h;
  h.putByte(6);
  h.putByte(static_cast<std::uint8_t>(value));
  return h.finishI32();
}

std::int32_t shortVal(std::int16_t value) {
  Crc32cHasher h;
  h.putByte(7);
  h.putInt16Le(value);
  return h.finishI32();
}

std::int32_t intVal(std::int32_t value) {
  Crc32cHasher h;
  h.putByte(8);
  h.putInt32Le(value);
  return h.finishI32();
}

std::int32_t longVal(std::int64_t value) {
  Crc32cHasher h;
  h.putByte(9);
  h.putInt64Le(value);
  return h.finishI32();
}

std::int32_t floatVal(float value) {
  std::int32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  Crc32cHasher h;
  h.putByte(10);
  h.putInt32Le(bits);
  return h.finishI32();
}

std::int32_t doubleVal(double value) {
  std::int64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  Crc32cHasher h;
  h.putByte(11);
  h.putInt64Le(bits);
  return h.finishI32();
}

std::int32_t stringVal(std::string_view utf8) {
  Crc32cHasher h;
  h.putByte(12);
  h.putUnencodedUtf8AsUtf16Le(utf8);
  return h.finishI32();
}

std::int32_t list(std::span<const std::int32_t> elementHashes) {
  Crc32cHasher h;
  h.putByte(4);
  for (std::int32_t el : elementHashes)
    h.putInt32Le(el);
  h.putByte(5);
  return h.finishI32();
}

std::int32_t map(std::vector<std::pair<std::int32_t, std::int32_t>> entries) {
  std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
    const auto ak = static_cast<std::uint32_t>(a.first);
    const auto bk = static_cast<std::uint32_t>(b.first);
    if (ak != bk)
      return ak < bk;
    return static_cast<std::uint32_t>(a.second) <
           static_cast<std::uint32_t>(b.second);
  });
  Crc32cHasher h;
  h.putByte(2);
  for (const auto &[k, v] : entries) {
    h.putInt32Le(k);
    h.putInt32Le(v);
  }
  h.putByte(3);
  return h.finishI32();
}

std::int32_t byteArray(std::span<const std::int8_t> values) {
  Crc32cHasher h;
  h.putByte(14);
  for (std::int8_t v : values)
    h.putByte(static_cast<std::uint8_t>(v));
  h.putByte(15);
  return h.finishI32();
}

std::int32_t intArray(std::span<const std::int32_t> values) {
  Crc32cHasher h;
  h.putByte(16);
  for (std::int32_t v : values)
    h.putInt32Le(v);
  h.putByte(17);
  return h.finishI32();
}

std::int32_t longArray(std::span<const std::int64_t> values) {
  Crc32cHasher h;
  h.putByte(18);
  for (std::int64_t v : values)
    h.putInt64Le(v);
  h.putByte(19);
  return h.finishI32();
}

} // namespace hash_ops

std::optional<int> dataComponentIdByName(std::string_view name) {
  const std::string canonical = canonicalIdStr(name);
  for (std::size_t i = 0; i < kDataComponentNames.size(); ++i) {
    if (kDataComponentNames[i] == canonical)
      return static_cast<int>(i);
  }
  return std::nullopt;
}

std::string_view dataComponentNameById(int id) {
  if (id < 0 || static_cast<std::size_t>(id) >= kDataComponentNames.size())
    return {};
  return kDataComponentNames[static_cast<std::size_t>(id)];
}

void writeHashedStack(Writer &out, const HashedStack &stack) {
  out.bool_(stack.present);
  if (!stack.present)
    return;
  out.varInt(stack.itemId);
  out.varInt(stack.count);
  out.varInt(static_cast<int>(stack.components.addedComponents.size()));
  for (const auto &[cid, hash] : stack.components.addedComponents) {
    out.varInt(cid);
    out.i32(hash);
  }
  out.varInt(static_cast<int>(stack.components.removedComponents.size()));
  for (int cid : stack.components.removedComponents)
    out.varInt(cid);
}

HashedStack readHashedStack(Reader &in) {
  HashedStack out;
  out.present = in.bool_();
  if (!out.present)
    return out;
  out.itemId = in.varInt();
  out.count = in.varInt();
  const int added = in.varInt();
  if (added < 0 || added > 256)
    throw ProtocolError("invalid hashed stack components");
  for (int i = 0; i < added; ++i) {
    const int cid = in.varInt();
    const std::int32_t hash = in.i32();
    out.components.addedComponents[cid] = hash;
  }
  const int removed = in.varInt();
  if (removed < 0 || removed > 256)
    throw ProtocolError("invalid hashed stack removals");
  out.components.removedComponents.reserve(static_cast<std::size_t>(removed));
  for (int i = 0; i < removed; ++i)
    out.components.removedComponents.push_back(in.varInt());
  std::sort(out.components.removedComponents.begin(),
            out.components.removedComponents.end());
  out.components.removedComponents.erase(
      std::unique(out.components.removedComponents.begin(),
                  out.components.removedComponents.end()),
      out.components.removedComponents.end());
  return out;
}

HashedPatchMap hashItemComponents(const Registry &registry,
                                  const ItemComponentData &c) {
  HashedPatchMap out;
  if (c.maxStackSize)
    out.addedComponents[1] = hash_ops::intVal(*c.maxStackSize);
  if (c.maxDamage)
    out.addedComponents[2] = hash_ops::intVal(*c.maxDamage);
  if (c.damage > 0)
    out.addedComponents[3] = hash_ops::intVal(c.damage);
  if (c.unbreakable)
    out.addedComponents[4] = hash_ops::map({});
  if (c.customName)
    out.addedComponents[6] = hash_ops::stringVal(*c.customName);
  if (c.itemName)
    out.addedComponents[9] = hash_ops::stringVal(*c.itemName);
  auto addEnchants = [&](const std::map<std::string, int> &src, int cid) {
    if (src.empty())
      return;
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    for (const auto &[enchKey, lvl] : src) {
      if (lvl <= 0)
        continue;
      const int eid = registry.enchantmentId(enchKey);
      if (eid < 0)
        continue;
      const std::string canon = canonicalIdStr(registry.enchantmentName(eid));
      entries.emplace_back(hash_ops::stringVal(canon), hash_ops::intVal(lvl));
    }
    if (!entries.empty())
      out.addedComponents[cid] = hash_ops::map(std::move(entries));
  };
  addEnchants(c.enchantments, 13);
  if (c.repairCost)
    out.addedComponents[19] = hash_ops::intVal(*c.repairCost);
  if (c.useCooldown) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    entries.emplace_back(hash_ops::stringVal("seconds"),
                         hash_ops::floatVal(c.useCooldown->seconds));
    if (c.useCooldown->cooldownGroup && !c.useCooldown->cooldownGroup->empty()) {
      entries.emplace_back(
          hash_ops::stringVal("cooldown_group"),
          hash_ops::stringVal(canonicalIdStr(*c.useCooldown->cooldownGroup)));
    }
    out.addedComponents[26] = hash_ops::map(std::move(entries));
  }
  addEnchants(c.storedEnchantments, 42);
  if (c.dyedColor)
    out.addedComponents[44] =
        hash_ops::intVal(static_cast<std::int32_t>(*c.dyedColor));
  if (c.mapId)
    out.addedComponents[46] = hash_ops::intVal(*c.mapId);
  auto addStackList = [&](const std::vector<ItemStack> &items, int cid) {
    if (items.empty())
      return;
    std::vector<std::int32_t> elemHashes;
    for (const auto &sub : items) {
      if (!sub.empty())
        elemHashes.push_back(hashItemStackTemplate(registry, sub));
    }
    if (!elemHashes.empty())
      out.addedComponents[cid] = hash_ops::list(elemHashes);
  };
  addStackList(c.chargedProjectiles, 49);
  addStackList(c.bundleContents, 50);
  if (!c.potionId.empty() || c.potionCustomColor ||
      !c.potionCustomEffects.empty() || c.potionCustomName) {
    const PotionDef *def =
        !c.potionId.empty() ? potionByName(c.potionId) : nullptr;
    if (def || c.potionCustomColor || !c.potionCustomEffects.empty() ||
        c.potionCustomName) {
      std::vector<std::pair<std::int32_t, std::int32_t>> entries;
      if (def) {
        entries.emplace_back(hash_ops::stringVal("potion"),
                             hash_ops::stringVal(canonicalIdStr(def->name)));
      }
      if (c.potionCustomColor) {
        entries.emplace_back(hash_ops::stringVal("custom_color"),
                             hash_ops::intVal(*c.potionCustomColor));
      }
      if (!c.potionCustomEffects.empty()) {
        std::vector<std::int32_t> effHashes;
        const std::size_t limit =
            std::min<std::size_t>(c.potionCustomEffects.size(), 256);
        effHashes.reserve(limit);
        for (std::size_t i = 0; i < limit; ++i)
          effHashes.push_back(hashMobEffectInstance(c.potionCustomEffects[i]));
        entries.emplace_back(hash_ops::stringVal("custom_effects"),
                             hash_ops::list(effHashes));
      }
      if (c.potionCustomName) {
        entries.emplace_back(hash_ops::stringVal("custom_name"),
                             hash_ops::stringVal(*c.potionCustomName));
      }
      out.addedComponents[51] = hash_ops::map(std::move(entries));
    }
  }
  if (!c.writableBookPages.empty()) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    std::vector<std::int32_t> pageHashes;
    const std::size_t limit =
        std::min<std::size_t>(c.writableBookPages.size(), 100);
    pageHashes.reserve(limit);
    for (std::size_t i = 0; i < limit; ++i) {
      pageHashes.push_back(hash_ops::map(
          {{hash_ops::stringVal("raw"),
            hash_ops::stringVal(c.writableBookPages[i])}}));
    }
    entries.emplace_back(hash_ops::stringVal("pages"),
                         hash_ops::list(pageHashes));
    out.addedComponents[54] = hash_ops::map(std::move(entries));
  }
  if (c.writtenBookContent) {
    const auto &wb = *c.writtenBookContent;
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    entries.emplace_back(
        hash_ops::stringVal("title"),
        hash_ops::map({{hash_ops::stringVal("raw"),
                        hash_ops::stringVal(wb.title)}}));
    entries.emplace_back(hash_ops::stringVal("author"),
                         hash_ops::stringVal(wb.author));
    if (wb.generation != 0) {
      entries.emplace_back(hash_ops::stringVal("generation"),
                           hash_ops::intVal(wb.generation));
    }
    if (!wb.pages.empty()) {
      std::vector<std::int32_t> pageHashes;
      pageHashes.reserve(wb.pages.size());
      for (const auto &page : wb.pages) {
        pageHashes.push_back(hash_ops::map(
            {{hash_ops::stringVal("raw"), hash_ops::stringVal(page)}}));
      }
      entries.emplace_back(hash_ops::stringVal("pages"),
                           hash_ops::list(pageHashes));
    }
    if (wb.resolved) {
      entries.emplace_back(hash_ops::stringVal("resolved"),
                           hash_ops::boolean(true));
    }
    out.addedComponents[55] = hash_ops::map(std::move(entries));
  }
  if (auto it = c.extraComponents.find("minecraft:trim");
      it != c.extraComponents.end() && it->second.isCompound()) {
    const auto mat = nbt_util::getString(it->second, "material");
    const auto pat = nbt_util::getString(it->second, "pattern");
    if (mat && pat && registry.trimMaterialId(*mat) >= 0 &&
        registry.trimPatternId(*pat) >= 0) {
      out.addedComponents[56] = hash_ops::map({
          {hash_ops::stringVal("material"),
           hash_ops::stringVal(canonicalIdStr(*mat))},
          {hash_ops::stringVal("pattern"),
           hash_ops::stringVal(canonicalIdStr(*pat))},
      });
    }
  }
  if (c.instrumentId && !c.instrumentId->empty() &&
      registry.instrumentId(*c.instrumentId) >= 0) {
    out.addedComponents[61] =
        hash_ops::stringVal(canonicalIdStr(*c.instrumentId));
  }
  if (c.lodestoneTracker) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    if (c.lodestoneTracker->target) {
      const auto &t = *c.lodestoneTracker->target;
      const std::array<std::int32_t, 3> coords{t.pos.x, t.pos.y, t.pos.z};
      entries.emplace_back(
          hash_ops::stringVal("target"),
          hash_ops::map({
              {hash_ops::stringVal("dimension"),
               hash_ops::stringVal(canonicalIdStr(t.dimension))},
              {hash_ops::stringVal("pos"), hash_ops::intArray(coords)},
          }));
    }
    if (!c.lodestoneTracker->tracked) {
      entries.emplace_back(hash_ops::stringVal("tracked"),
                           hash_ops::boolean(false));
    }
    out.addedComponents[67] = hash_ops::map(std::move(entries));
  }
  if (c.fireworkExplosion)
    out.addedComponents[68] = hashFireworkExplosion(*c.fireworkExplosion);
  if (c.fireworks) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    if (c.fireworks->flightDuration != 0) {
      entries.emplace_back(
          hash_ops::stringVal("flight_duration"),
          hash_ops::byteVal(static_cast<std::int8_t>(c.fireworks->flightDuration)));
    }
    if (!c.fireworks->explosions.empty()) {
      std::vector<std::int32_t> exps;
      const std::size_t limit =
          std::min<std::size_t>(c.fireworks->explosions.size(), 256);
      exps.reserve(limit);
      for (std::size_t i = 0; i < limit; ++i)
        exps.push_back(hashFireworkExplosion(c.fireworks->explosions[i]));
      entries.emplace_back(hash_ops::stringVal("explosions"),
                           hash_ops::list(exps));
    }
    out.addedComponents[69] = hash_ops::map(std::move(entries));
  }
  if (auto it = c.extraComponents.find("minecraft:banner_patterns");
      it != c.extraComponents.end() && it->second.isList()) {
    std::vector<std::int32_t> layers;
    const auto &list = it->second.asList();
    const std::size_t limit = std::min<std::size_t>(list.size(), 256);
    for (std::size_t i = 0; i < limit; ++i) {
      const auto &el = list[i];
      if (!el.isCompound())
        continue;
      const auto pat = nbt_util::getString(el, "pattern");
      const auto col = nbt_util::getString(el, "color");
      if (!pat || !col)
        continue;
      layers.push_back(hash_ops::map({
          {hash_ops::stringVal("pattern"),
           hash_ops::stringVal(canonicalIdStr(*pat))},
          {hash_ops::stringVal("color"), hash_ops::stringVal(*col)},
      }));
    }
    if (!layers.empty())
      out.addedComponents[72] = hash_ops::list(layers);
  }
  if (!c.containerItems.empty()) {
    std::vector<std::int32_t> slotHashes;
    const std::size_t limit =
        std::min<std::size_t>(c.containerItems.size(), 256);
    for (std::size_t i = 0; i < limit; ++i) {
      if (c.containerItems[i].empty())
        continue;
      slotHashes.push_back(hash_ops::map({
          {hash_ops::stringVal("slot"),
           hash_ops::intVal(static_cast<std::int32_t>(i))},
          {hash_ops::stringVal("item"),
           hashItemStackTemplate(registry, c.containerItems[i])},
      }));
    }
    out.addedComponents[75] = hash_ops::list(slotHashes);
  }
  if (!c.blockState.empty()) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    entries.reserve(c.blockState.size());
    for (const auto &[k, v] : c.blockState)
      entries.emplace_back(hash_ops::stringVal(k), hash_ops::stringVal(v));
    out.addedComponents[76] = hash_ops::map(std::move(entries));
  }
  for (const auto &[name, tag] : c.extraComponents) {
    if (name == "minecraft:trim" || name == "minecraft:banner_patterns" ||
        name == "minecraft:map_post_processing" ||
        name == "minecraft:creative_slot_lock" ||
        name == "minecraft:additional_trade_cost") {
      continue;
    }
    const auto cid = dataComponentIdByName(name);
    if (!cid || out.addedComponents.contains(*cid))
      continue;
    if (const auto h = hashNbtTag(tag))
      out.addedComponents[*cid] = *h;
  }
  return out;
}

HashedStack hashItemStack(const Registry &registry, const ItemStack &item) {
  if (item.empty())
    return HashedStack{};
  HashedStack out;
  out.present = true;
  out.itemId = registry.itemId(item.item());
  out.count = item.count;
  if (item.components)
    out.components = hashItemComponents(registry, *item.components);
  return out;
}

bool hashedStackMatches(const Registry &registry, const HashedStack &hashed,
                        const ItemStack &authoritative) {
  if (!hashed.present)
    return authoritative.empty();
  if (authoritative.empty() || hashed.count != authoritative.count)
    return false;
  if (hashed.itemId != registry.itemId(authoritative.item()))
    return false;
  const HashedPatchMap authPatch =
      authoritative.components
          ? hashItemComponents(registry, *authoritative.components)
          : HashedPatchMap{};
  return hashed.components == authPatch;
}

void skipHashedStack(Reader &in) { (void)readHashedStack(in); }

} // namespace tuff::net
