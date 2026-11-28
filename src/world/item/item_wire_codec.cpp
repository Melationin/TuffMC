#include "redstone/world/item/item_wire_codec.hpp"
#include "redstone/world/item/potion.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace redstone::net {
namespace {

void writeWireTextComponent(Writer &out, const std::string &text) {
  out.u8(8);
  out.i16(static_cast<std::int16_t>(text.size()));
  out.raw({reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
}

bool readTextComponentString(Reader &cr, std::string &out) {
  const std::uint8_t tagType = cr.u8();
  if (tagType == 8) {
    const std::uint16_t len = static_cast<std::uint16_t>(cr.i16());
    const auto strBytes = cr.raw(len);
    out = std::string(reinterpret_cast<const char *>(strBytes.data()),
                      strBytes.size());
    return true;
  }
  if (tagType == 10) {
    const auto rest = cr.raw(cr.remaining());
    Bytes wrapped;
    wrapped.reserve(rest.size() + 3);
    wrapped.push_back(10);
    wrapped.push_back(0);
    wrapped.push_back(0);
    wrapped.insert(wrapped.end(), rest.begin(), rest.end());
    const nbt::Tag root = nbt::parse(wrapped);
    const nbt::Tag *textTag = root.get("text");
    if (textTag && textTag->type == 8 && root.compound.size() == 1) {
      out = textTag->text;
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

// ---- 49: charged_projectiles -----------------------------------------------
void encodeChargedProjectilesWire(const Registry &registry,
                                  const ItemComponentData &c,
                                  std::vector<std::pair<int, Writer>> &out) {
  if (c.chargedProjectiles.empty())
    return;
  Writer w;
  std::vector<const ItemStack *> nonEmpty;
  for (const auto &proj : c.chargedProjectiles) {
    if (!proj.empty())
      nonEmpty.push_back(&proj);
  }
  if (nonEmpty.empty())
    return;
  w.varInt(static_cast<int>(nonEmpty.size()));
  for (const ItemStack *proj : nonEmpty) {
    w.varInt(registry.itemId(proj->item()));
    w.varInt(proj->count);
    if (proj->components) {
      writeComponentPatch(w, registry, *proj->components);
    } else {
      w.varInt(0);
      w.varInt(0);
    }
  }
  out.emplace_back(49, std::move(w));
}

// `depth` / 递归保护与 `decodeComponentPatchImpl` 共用同一计数（见后者的前向声明）。
bool decodeComponentPatchImpl(Reader &in, const Registry &registry,
                              bool delimited, ItemComponentData &compData,
                              bool &hasUnsupportedComponent, int depth);

/// 读取一个嵌套物品栈的组件补丁并附加到 `sub`（49/75 共用）。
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

void decodeChargedProjectilesWire(Reader &cr, const Registry &registry,
                                  ItemComponentData &out, bool &hasUnsupported,
                                  int depth) {
  const int n = cr.varInt();
  if (n < 0 || n > 64) {
    hasUnsupported = true;
    return;
  }
  for (int j = 0; j < n; ++j) {
    ItemStack sub;
    if (!readNestedItem(cr, registry, sub, hasUnsupported))
      return;
    readNestedComponents(cr, registry, sub, hasUnsupported, depth);
    out.chargedProjectiles.push_back(std::move(sub));
  }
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

/// 14 个受支持组件的 Wire 描述表（按协议 775 数值 ID 升序）。
/// `BundleContents` 暂无协议实现（计划标 // TODO：暂仅 NBT，不写 Wire）。
constexpr std::array<ComponentWireCodecEntry, 14> kComponentWireTable{{
    {1, encodeMaxStackSizeWire, decodeMaxStackSizeWire},
    {2, encodeMaxDamageWire, decodeMaxDamageWire},
    {3, encodeDamageWire, decodeDamageWire},
    {4, encodeUnbreakableWire, decodeUnbreakableWire},
    {6, encodeCustomNameWire, decodeCustomNameWire},
    {9, encodeItemNameWire, decodeItemNameWire},
    {13, encodeEnchantmentsWire, decodeEnchantmentsWire},
    {19, encodeRepairCostWire, decodeRepairCostWire},
    {42, encodeStoredEnchantmentsWire, decodeStoredEnchantmentsWire},
    {44, encodeDyedColorWire, decodeDyedColorWire},
    {49, encodeChargedProjectilesWire, decodeChargedProjectilesWire},
    {51, encodePotionContentsWire, decodePotionContentsWire},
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
  // TODO(Batch1): serialize remaining extraComponents (trim, instrument,
  // banner_patterns, etc.) when full DataComponent STREAM_CODECs are added.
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

void skipHashedStack(Reader &in) {
  if (!in.bool_())
    return;
  (void)in.varInt(); // item id
  (void)in.varInt(); // count
  const int added = in.varInt();
  if (added < 0 || added > 256)
    throw ProtocolError("invalid hashed stack components");
  for (int i = 0; i < added; ++i) {
    (void)in.varInt();
    (void)in.i32();
  }
  const int removed = in.varInt();
  if (removed < 0 || removed > 256)
    throw ProtocolError("invalid hashed stack removals");
  for (int i = 0; i < removed; ++i)
    (void)in.varInt();
}

} // namespace redstone::net
