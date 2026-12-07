#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/world/item/potion.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tuff::net {
namespace {

std::string canonicalIdStr(std::string_view id) {
  if (id.empty())
    return {};
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}


void writeWireNbtTag(Writer &w, const nbt::Tag &tag);
bool readWireTextComponentTag(Reader &cr, nbt::Tag &out);

void writeWireTextComponent(Writer &out, std::string_view text,
                            const nbt::Tag *rich = nullptr) {
  if (rich) {
    writeWireNbtTag(out, *rich);
  } else {
    writeWireNbtTag(out, nbt::Tag::makeString(text));
  }
}

const nbt::Tag &unwrapNbtListEntry(const nbt::Tag &entry) {
  if (entry.isCompound() && entry.asCompound().size() == 1) {
    if (const auto *inner = entry.get(""))
      return *inner;
  }
  return entry;
}

void appendPlainText(const nbt::Tag &tag, std::string &out, int depth = 0) {
  if (depth >= 64)
    return;
  if (tag.isString()) {
    out.append(tag.asStringView());
  } else if (tag.isList()) {
    for (const nbt::Tag &entry : tag.asList())
      appendPlainText(unwrapNbtListEntry(entry), out, depth + 1);
  } else if (tag.isCompound()) {
    for (std::string_view key : {"text", "fallback", "translate", "selector",
                                 "keybind", "nbt"}) {
      if (const auto text = nbt_util::getString(tag, key)) {
        out.append(*text);
        break;
      }
    }
    if (const auto *extra = tag.get("extra"); extra && extra->isList())
      appendPlainText(*extra, out, depth + 1);
  }
}

bool readTextComponentString(Reader &cr, std::string &out,
                             std::optional<nbt::Tag> *rich = nullptr) {
  nbt::Tag tag;
  if (!readWireTextComponentTag(cr, tag))
    return false;
  appendPlainText(tag, out);
  if (rich) {
    if (tag.isString())
      rich->reset();
    else
      rich->emplace(std::move(tag));
  }
  return true;
}

template <typename T>
const T *optionalPageAt(const std::vector<std::optional<T>> &pages, std::size_t i) {
  return i < pages.size() && pages[i] ? &*pages[i] : nullptr;
}

void writeFilteredString(Writer &w, std::string_view raw,
                         const std::string *filtered) {
  w.string(raw);
  w.bool_(filtered != nullptr);
  if (filtered)
    w.string(*filtered);
}

void writeMobEffectDetails(Writer &w, const MobEffectInstance &eff) {
  w.varInt(std::clamp(eff.amplifier, 0, 255));
  w.varInt(eff.duration);
  w.bool_(eff.ambient);
  w.bool_(eff.visible);
  w.bool_(eff.showIcon);
  w.bool_(eff.hiddenEffect != nullptr);
  if (eff.hiddenEffect)
    writeMobEffectDetails(w, *eff.hiddenEffect);
}

std::optional<MobEffectInstance> readMobEffectDetails(Reader &cr, MobEffectId eid,
                                                      int hiddenDepth,
                                                      bool &hasUnsupported) {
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
    auto nested = readMobEffectDetails(cr, eid, hiddenDepth + 1, hasUnsupported);
    if (!nested)
      return std::nullopt;
    inst.hiddenEffect = std::make_unique<MobEffectInstance>(std::move(*nested));
  }
  return inst;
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
constexpr int kMaxComponentDepth = 4;

bool fitsWireCollection(const Reader &in, int count, std::size_t minBytes = 1) {
  return count >= 0 && static_cast<std::size_t>(count) <= in.remaining() / minBytes;
}

void writeWireCount(Writer &out, std::size_t count,
                    std::size_t max = std::numeric_limits<int>::max()) {
  if (count > max)
    throw ProtocolError("item component collection exceeds maximum size");
  out.varInt(static_cast<int>(count));
}

struct ComponentWireCodecEntry {
  int protocolId;
  void (*encode)(const Registry &registry, const ItemComponentData &c,
                 std::vector<std::pair<int, Writer>> &out);
  void (*decode)(Reader &cr, const Registry &registry, ItemComponentData &out,
                 bool &hasUnsupported, int depth);
  void (*encodeAtDepth)(const Registry &registry, const ItemComponentData &c,
                        std::vector<std::pair<int, Writer>> &out, int depth) = nullptr;
};

void encodeItemComponentsAtDepth(const Registry &registry,
                                 const ItemComponentData &components,
                                 std::vector<std::pair<int, Writer>> &encoded,
                                 int depth);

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
  if (c.damage <= 0 && !c.hasExplicitDamage)
    return;
  Writer w;
  w.varInt(c.damage);
  out.emplace_back(3, std::move(w));
}
void decodeDamageWire(Reader &cr, const Registry &, ItemComponentData &out,
                      bool &, int) {
  out.damage = std::max(0, cr.varInt());
  out.hasExplicitDamage = out.damage == 0;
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
  if (!c.customName && !c.customNameTag)
    return;
  Writer w;
  writeWireTextComponent(w, c.customName ? std::string_view(*c.customName) : "",
                         c.customNameTag ? &*c.customNameTag : nullptr);
  out.emplace_back(6, std::move(w));
}
void decodeCustomNameWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  std::string text;
  if (readTextComponentString(cr, text, &out.customNameTag))
    out.customName = std::move(text);
  else
    hasUnsupported = true;
}

// ---- 9: item_name ----------------------------------------------------------
void encodeItemNameWire(const Registry &, const ItemComponentData &c,
                        std::vector<std::pair<int, Writer>> &out) {
  if (!c.itemName && !c.itemNameTag)
    return;
  Writer w;
  writeWireTextComponent(w, c.itemName ? std::string_view(*c.itemName) : "",
                         c.itemNameTag ? &*c.itemNameTag : nullptr);
  out.emplace_back(9, std::move(w));
}
void decodeItemNameWire(Reader &cr, const Registry &, ItemComponentData &out,
                        bool &hasUnsupported, int) {
  std::string text;
  if (readTextComponentString(cr, text, &out.itemNameTag))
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
  writeWireCount(w, pairs.size());
  for (const auto &[eid, lvl] : pairs) {
    w.varInt(eid);
    w.varInt(lvl);
  }
  encoded.emplace_back(compId, std::move(w));
}

void decodeEnchantmentMap(Reader &cr, const Registry &registry,
                          std::map<std::string, int> &dst, bool &hasUnsupported) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n, 2)) {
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
  if (!hasUnsupported && out.enchantments.empty())
    out.extraComponents["minecraft:enchantments"] = nbt::Tag::makeCompound();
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
  if (!hasUnsupported && out.storedEnchantments.empty())
    out.extraComponents["minecraft:stored_enchantments"] = nbt::Tag::makeCompound();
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
void writeStackComponentPatch(Writer &out, const Registry &registry,
                              const ItemStack &stack, int depth);

void writeNestedItem(Writer &out, const Registry &registry,
                     const ItemStack &stack, int depth) {
  if (stack.count <= 0 || stack.count > 99)
    throw ProtocolError("invalid nested item count");
  out.varInt(registry.itemId(stack.item()));
  out.varInt(stack.count);
  writeStackComponentPatch(out, registry, stack, depth + 1);
}
void attachWirePatch(ItemStack &stack, ItemComponentData data);

void writeNestedStackList(const Registry &registry,
                          const std::vector<ItemStack> &stacks, int compId,
                          std::vector<std::pair<int, Writer>> &out, int depth) {
  if (stacks.empty())
    return;
  Writer w;
  const auto count = std::ranges::count_if(stacks, [](const ItemStack &stack) {
    return !stack.empty();
  });
  if (count == 0)
    return;
  writeWireCount(w, static_cast<std::size_t>(count));
  for (const ItemStack &entry : stacks) {
    if (!entry.empty())
      writeNestedItem(w, registry, entry, depth);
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
  attachWirePatch(sub, std::move(subComp));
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
                           int depth) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n, 4)) {
    hasUnsupported = true;
    return;
  }
  for (int j = 0; j < n; ++j) {
    ItemStack sub;
    if (!readNestedItem(cr, registry, sub, hasUnsupported))
      return;
    readNestedComponents(cr, registry, sub, hasUnsupported, depth);
    if (hasUnsupported)
      return;
    dst.push_back(std::move(sub));
  }
}

void encodeChargedProjectilesWire(const Registry &registry,
                                  const ItemComponentData &c,
                                  std::vector<std::pair<int, Writer>> &out, int depth) {
  writeNestedStackList(registry, c.chargedProjectiles, 49, out, depth);
}

void decodeChargedProjectilesWire(Reader &cr, const Registry &registry,
                                  ItemComponentData &out, bool &hasUnsupported,
                                  int depth) {
  decodeNestedStackList(cr, registry, out.chargedProjectiles, hasUnsupported,
                        depth);
  if (!hasUnsupported && out.chargedProjectiles.empty())
    out.extraComponents["minecraft:charged_projectiles"] = nbt::Tag::makeList();
}

void encodeBundleContentsWire(const Registry &registry,
                              const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out, int depth) {
  writeNestedStackList(registry, c.bundleContents, 50, out, depth);
}

void decodeBundleContentsWire(Reader &cr, const Registry &registry,
                              ItemComponentData &out, bool &hasUnsupported,
                              int depth) {
  decodeNestedStackList(cr, registry, out.bundleContents, hasUnsupported, depth);
  if (!hasUnsupported && out.bundleContents.empty())
    out.extraComponents["minecraft:bundle_contents"] = nbt::Tag::makeList();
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
  writeWireCount(w, c.potionCustomEffects.size());
  for (const MobEffectInstance &eff : c.potionCustomEffects) {
    w.varInt(mobEffectRegistryId(eff.effect));
    writeMobEffectDetails(w, eff);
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
  if (!fitsWireCollection(cr, customEffectCount, 7)) {
    hasUnsupported = true;
    return;
  }
  for (int j = 0; j < customEffectCount; ++j) {
    const int effId = cr.varInt();
    const auto eid = mobEffectByRegistryId(effId);
    if (!eid) {
      hasUnsupported = true;
      return;
    }
    auto inst = readMobEffectDetails(cr, *eid, 0, hasUnsupported);
    if (!inst)
      return;
    out.potionCustomEffects.push_back(std::move(*inst));
  }
  const bool hasCustomName = cr.bool_();
  if (hasCustomName)
    out.potionCustomName = cr.string();
  if (!hasPotion && !hasCustomColor && customEffectCount == 0 && !hasCustomName)
    out.extraComponents["minecraft:potion_contents"] = nbt::Tag::makeCompound();
}

// ---- 54: writable_book_content ---------------------------------------------
void encodeWritableBookWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  const std::size_t count =
      std::max(c.writableBookPages.size(), c.writableBookFilteredPages.size());
  if (count == 0)
    return;
  Writer w;
  writeWireCount(w, count, 100);
  for (std::size_t i = 0; i < count; ++i) {
    const std::string_view raw = i < c.writableBookPages.size()
                                     ? std::string_view(c.writableBookPages[i])
                                     : std::string_view{};
    writeFilteredString(w, raw, optionalPageAt(c.writableBookFilteredPages, i));
  }
  out.emplace_back(54, std::move(w));
}
void decodeWritableBookWire(Reader &cr, const Registry &,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n) || n > 100) {
    hasUnsupported = true;
    return;
  }
  for (int i = 0; i < n; ++i) {
    out.writableBookPages.push_back(cr.string(1024 * 3));
    if (cr.bool_()) {
      if (out.writableBookFilteredPages.empty())
        out.writableBookFilteredPages.resize(static_cast<std::size_t>(n));
      out.writableBookFilteredPages[static_cast<std::size_t>(i)] = cr.string(1024 * 3);
    }
  }
  if (n == 0)
    out.extraComponents["minecraft:writable_book_content"] = nbt::Tag::makeCompound();
}

// ---- 55: written_book_content ----------------------------------------------
void encodeWrittenBookWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  if (!c.writtenBookContent)
    return;
  const WrittenBookContent &wb = *c.writtenBookContent;
  Writer w;
  writeFilteredString(w, wb.title, wb.filteredTitle ? &*wb.filteredTitle : nullptr);
  w.string(wb.author);
  w.varInt(std::clamp(wb.generation, 0, 3));
  const auto pageCount = std::max(
      {wb.pages.size(), wb.rawPageTags.size(), wb.filteredPageTags.size()});
  writeWireCount(w, pageCount);
  for (std::size_t i = 0; i < pageCount; ++i) {
    const std::string_view raw = i < wb.pages.size() ? std::string_view(wb.pages[i])
                                                    : std::string_view{};
    writeWireTextComponent(w, raw, optionalPageAt(wb.rawPageTags, i));
    const nbt::Tag *filtered = optionalPageAt(wb.filteredPageTags, i);
    w.bool_(filtered != nullptr);
    if (filtered)
      writeWireNbtTag(w, *filtered);
  }
  w.bool_(wb.resolved);
  out.emplace_back(55, std::move(w));
}
void decodeWrittenBookWire(Reader &cr, const Registry &, ItemComponentData &out,
                           bool &hasUnsupported, int) {
  WrittenBookContent wb;
  wb.title = cr.string(32 * 3);
  if (cr.bool_())
    wb.filteredTitle = cr.string(32 * 3);
  wb.author = cr.string();
  wb.generation = cr.varInt();
  if (wb.generation < 0 || wb.generation > 3) {
    hasUnsupported = true;
    return;
  }
  const int pageCount = cr.varInt();
  if (!fitsWireCollection(cr, pageCount, 4)) {
    hasUnsupported = true;
    return;
  }
  wb.pages.reserve(static_cast<std::size_t>(pageCount));
  for (int i = 0; i < pageCount; ++i) {
    std::string page;
    std::optional<nbt::Tag> raw;
    if (!readTextComponentString(cr, page, &raw)) {
      hasUnsupported = true;
      return;
    }
    if (raw) {
      if (wb.rawPageTags.empty())
        wb.rawPageTags.resize(static_cast<std::size_t>(pageCount));
      wb.rawPageTags[static_cast<std::size_t>(i)] = std::move(raw);
    }
    if (cr.bool_()) {
      nbt::Tag filtered;
      if (!readWireTextComponentTag(cr, filtered)) {
        hasUnsupported = true;
        return;
      }
      if (wb.filteredPageTags.empty())
        wb.filteredPageTags.resize(static_cast<std::size_t>(pageCount));
      wb.filteredPageTags[static_cast<std::size_t>(i)] = std::move(filtered);
    }
    wb.pages.push_back(std::move(page));
  }
  wb.resolved = cr.bool_();
  out.writtenBookContent = std::move(wb);
}

// Registry-backed holders carry either id + 1 or a zero followed by the value.
bool writeRegistryHolder(Writer &w, const Registry &registry, const nbt::Tag &tag,
                         int (Registry::*lookup)(std::string_view) const,
                         bool (*writeDirect)(Writer &, const nbt::Tag &)) {
  if (tag.isCompound()) {
    w.varInt(0);
    return writeDirect(w, tag);
  }
  if (!tag.isString())
    return false;
  const int id = (registry.*lookup)(tag.asStringView());
  if (id < 0)
    return false;
  w.varInt(id + 1);
  return true;
}

bool readRegistryHolder(Reader &cr, const Registry &registry, nbt::Tag &tag,
                        std::string (Registry::*lookup)(int) const,
                        bool (*readDirect)(Reader &, nbt::Tag &)) {
  const int discriminator = cr.varInt();
  if (discriminator == 0)
    return readDirect(cr, tag);
  if (discriminator < 0)
    return false;
  const std::string name = (registry.*lookup)(discriminator - 1);
  if (name.empty())
    return false;
  tag = nbt_util::strTag(name);
  return true;
}

bool writeDirectTrimMaterial(Writer &w, const nbt::Tag &tag) {
  const auto assetName = nbt_util::getString(tag, "asset_name");
  const auto *description = tag.get("description");
  if (!assetName || assetName->empty() || !description)
    return false;
  w.string(*assetName);
  const auto *overrides = tag.get("override_armor_assets");
  if (overrides && !overrides->isCompound())
    return false;
  writeWireCount(w, overrides ? overrides->asCompound().size() : 0);
  if (overrides) {
    for (const auto &[asset, suffix] : overrides->asCompound()) {
      if (!suffix.isString())
        return false;
      w.string(canonicalIdStr(asset));
      w.string(suffix.asStringView());
    }
  }
  writeWireNbtTag(w, *description);
  return true;
}

bool readDirectTrimMaterial(Reader &cr, nbt::Tag &tag) {
  const std::string assetName = cr.string();
  const int count = cr.varInt();
  if (assetName.empty() || !fitsWireCollection(cr, count, 2))
    return false;
  nbt::Tag overrides = nbt_util::compoundTag();
  for (int i = 0; i < count; ++i) {
    const std::string asset = cr.string();
    nbt_util::putTag(overrides, canonicalIdStr(asset), nbt_util::strTag(cr.string()));
  }
  nbt::Tag description;
  if (!readWireTextComponentTag(cr, description))
    return false;
  tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "asset_name", nbt_util::strTag(assetName));
  if (count != 0)
    nbt_util::putTag(tag, "override_armor_assets", std::move(overrides));
  nbt_util::putTag(tag, "description", std::move(description));
  return true;
}

bool writeDirectTrimPattern(Writer &w, const nbt::Tag &tag) {
  const auto asset = nbt_util::getString(tag, "asset_id");
  const auto *description = tag.get("description");
  if (!asset || asset->empty() || !description)
    return false;
  w.string(canonicalIdStr(*asset));
  writeWireNbtTag(w, *description);
  w.bool_(nbt_util::getBool(tag, "decal").value_or(false));
  return true;
}

bool readDirectTrimPattern(Reader &cr, nbt::Tag &tag) {
  const std::string asset = cr.string();
  nbt::Tag description;
  if (asset.empty() || !readWireTextComponentTag(cr, description))
    return false;
  tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "asset_id", nbt_util::strTag(canonicalIdStr(asset)));
  nbt_util::putTag(tag, "description", std::move(description));
  if (cr.bool_())
    nbt_util::putTag(tag, "decal", nbt_util::byteTag(1));
  return true;
}

// ---- 56: trim --------------------------------------------------------------
void encodeTrimWire(const Registry &registry, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:trim");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const auto *material = it->second.get("material");
  const auto *pattern = it->second.get("pattern");
  Writer w;
  if (!material || !pattern ||
      !writeRegistryHolder(w, registry, *material, &Registry::trimMaterialId,
                           writeDirectTrimMaterial) ||
      !writeRegistryHolder(w, registry, *pattern, &Registry::trimPatternId,
                           writeDirectTrimPattern))
    return;
  out.emplace_back(56, std::move(w));
}

void decodeTrimWire(Reader &cr, const Registry &registry, ItemComponentData &out,
                    bool &hasUnsupported, int) {
  nbt::Tag material, pattern;
  if (!readRegistryHolder(cr, registry, material, &Registry::trimMaterialName,
                          readDirectTrimMaterial) ||
      !readRegistryHolder(cr, registry, pattern, &Registry::trimPatternName,
                          readDirectTrimPattern)) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag trim = nbt_util::compoundTag();
  nbt_util::putTag(trim, "material", std::move(material));
  nbt_util::putTag(trim, "pattern", std::move(pattern));
  out.extraComponents["minecraft:trim"] = std::move(trim);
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
  writeWireCount(w, exp.colors.size());
  for (std::int32_t color : exp.colors)
    w.i32(color);
  writeWireCount(w, exp.fadeColors.size());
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
  if (!fitsWireCollection(cr, colorCount, 4))
    return false;
  exp.colors.reserve(static_cast<std::size_t>(colorCount));
  for (int i = 0; i < colorCount; ++i)
    exp.colors.push_back(cr.i32());
  const int fadeCount = cr.varInt();
  if (!fitsWireCollection(cr, fadeCount, 4))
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
  writeWireCount(w, fw.explosions.size(), 256);
  for (const auto &explosion : fw.explosions)
    writeFireworkExplosionWire(w, explosion);
  out.emplace_back(69, std::move(w));
}
void decodeFireworksWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &hasUnsupported, int) {
  FireworksData fw;
  const int dur = cr.varInt();
  fw.flightDuration = static_cast<std::uint8_t>(std::clamp(dur, 0, 255));
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n) || n > 256) {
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

bool writeDirectBannerPattern(Writer &w, const nbt::Tag &tag) {
  const auto asset = nbt_util::getString(tag, "asset_id");
  const auto translation = nbt_util::getString(tag, "translation_key");
  if (!asset || asset->empty() || !translation)
    return false;
  w.string(canonicalIdStr(*asset));
  w.string(*translation);
  return true;
}

bool readDirectBannerPattern(Reader &cr, nbt::Tag &tag) {
  const std::string asset = cr.string();
  if (asset.empty())
    return false;
  tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "asset_id", nbt_util::strTag(canonicalIdStr(asset)));
  nbt_util::putTag(tag, "translation_key", nbt_util::strTag(cr.string()));
  return true;
}

void encodeBannerPatternsWire(const Registry &registry,
                              const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:banner_patterns");
  if (it == c.extraComponents.end() || !it->second.isList())
    return;
  const auto &list = it->second.asList();
  Writer w;
  writeWireCount(w, list.size());
  for (const nbt::Tag &entry : list) {
    const auto *pattern = nbt_util::getField(entry, "pattern");
    const auto color = nbt_util::getString(entry, "color");
    const int colorId = color ? bannerDyeColorIdFromName(*color) : -1;
    if (!pattern || colorId < 0 ||
        !writeRegistryHolder(w, registry, *pattern, &Registry::bannerPatternId,
                             writeDirectBannerPattern))
      return;
    w.varInt(colorId);
  }
  out.emplace_back(72, std::move(w));
}

void decodeBannerPatternsWire(Reader &cr, const Registry &registry,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n, 2)) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> layers;
  for (int i = 0; i < n; ++i) {
    nbt::Tag pattern;
    if (!readRegistryHolder(cr, registry, pattern, &Registry::bannerPatternName,
                            readDirectBannerPattern)) {
      hasUnsupported = true;
      return;
    }
    const int colorId = cr.varInt();
    if (colorId < 0 || colorId >= static_cast<int>(kBannerDyeColorNames.size())) {
      hasUnsupported = true;
      return;
    }
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "pattern", std::move(pattern));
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
                         std::vector<std::pair<int, Writer>> &out, int depth) {
  if (c.containerItems.empty())
    return;
  Writer w;
  writeWireCount(w, c.containerItems.size(), 256);
  for (const ItemStack &sub : c.containerItems) {
    if (sub.empty()) {
      w.bool_(false);
      continue;
    }
    w.bool_(true);
    writeNestedItem(w, registry, sub, depth);
  }
  out.emplace_back(75, std::move(w));
}

void decodeContainerWire(Reader &cr, const Registry &registry,
                         ItemComponentData &out, bool &hasUnsupported, int depth) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n) || n > 256) {
    hasUnsupported = true;
    return;
  }
  out.containerItems.resize(static_cast<std::size_t>(n));
  if (n == 0)
    out.extraComponents["minecraft:container"] = nbt::Tag::makeList();
  for (int j = 0; j < n; ++j) {
    if (!cr.bool_())
      continue;
    ItemStack sub;
    if (!readNestedItem(cr, registry, sub, hasUnsupported))
      return;
    readNestedComponents(cr, registry, sub, hasUnsupported, depth);
    if (hasUnsupported)
      return;
    out.containerItems[static_cast<std::size_t>(j)] = std::move(sub);
  }
}

// ---- 76: block_state -------------------------------------------------------
void encodeBlockStateWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  if (c.blockState.empty())
    return;
  Writer w;
  writeWireCount(w, c.blockState.size());
  for (const auto &[k, v] : c.blockState) {
    w.string(k);
    w.string(v);
  }
  out.emplace_back(76, std::move(w));
}
void decodeBlockStateWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n, 2)) {
    hasUnsupported = true;
    return;
  }
  if (n == 0)
    out.extraComponents["minecraft:block_state"] = nbt::Tag::makeCompound();
  for (int j = 0; j < n; ++j) {
    std::string k = cr.string();
    std::string v = cr.string();
    out.blockState.emplace(std::move(k), std::move(v));
  }
}

constexpr std::array<std::string_view, 35> kAttributeNames{{
    "minecraft:armor",
    "minecraft:armor_toughness",
    "minecraft:attack_damage",
    "minecraft:attack_knockback",
    "minecraft:attack_speed",
    "minecraft:block_break_speed",
    "minecraft:block_interaction_range",
    "minecraft:burning_time",
    "minecraft:camera_distance",
    "minecraft:explosion_knockback_resistance",
    "minecraft:entity_interaction_range",
    "minecraft:fall_damage_multiplier",
    "minecraft:flying_speed",
    "minecraft:follow_range",
    "minecraft:gravity",
    "minecraft:jump_strength",
    "minecraft:knockback_resistance",
    "minecraft:luck",
    "minecraft:max_absorption",
    "minecraft:max_health",
    "minecraft:mining_efficiency",
    "minecraft:movement_efficiency",
    "minecraft:movement_speed",
    "minecraft:oxygen_bonus",
    "minecraft:safe_fall_distance",
    "minecraft:scale",
    "minecraft:sneaking_speed",
    "minecraft:spawn_reinforcements",
    "minecraft:step_height",
    "minecraft:submerged_mining_speed",
    "minecraft:sweeping_damage_ratio",
    "minecraft:tempt_range",
    "minecraft:water_movement_efficiency",
    "minecraft:waypoint_transmit_range",
    "minecraft:waypoint_receive_range",
}};

constexpr std::array<std::string_view, 7> kVillagerTypeNames{{
    "minecraft:desert",
    "minecraft:jungle",
    "minecraft:plains",
    "minecraft:savanna",
    "minecraft:snow",
    "minecraft:swamp",
    "minecraft:taiga",
}};

constexpr std::array<std::string_view, 5> kConsumeEffectTypeNames{{
    "minecraft:apply_effects",
    "minecraft:remove_effects",
    "minecraft:clear_all_effects",
    "minecraft:teleport_randomly",
    "minecraft:play_sound",
}};

constexpr std::array<std::string_view, 15> kDataComponentPredicateTypeNames{{
    "minecraft:damage",
    "minecraft:enchantments",
    "minecraft:stored_enchantments",
    "minecraft:potion_contents",
    "minecraft:custom_data",
    "minecraft:container",
    "minecraft:bundle_contents",
    "minecraft:firework_explosion",
    "minecraft:fireworks",
    "minecraft:writable_book_content",
    "minecraft:written_book_content",
    "minecraft:attribute_modifiers",
    "minecraft:trim",
    "minecraft:jukebox_playable",
    "minecraft:villager/variant",
}};

constexpr std::array<std::string_view, 50> kDamageTypeNames{{
    "minecraft:arrow",
    "minecraft:bad_respawn_point",
    "minecraft:cactus",
    "minecraft:campfire",
    "minecraft:cramming",
    "minecraft:dragon_breath",
    "minecraft:drown",
    "minecraft:dry_out",
    "minecraft:ender_pearl",
    "minecraft:explosion",
    "minecraft:fall",
    "minecraft:falling_anvil",
    "minecraft:falling_block",
    "minecraft:falling_stalactite",
    "minecraft:fireball",
    "minecraft:fireworks",
    "minecraft:fly_into_wall",
    "minecraft:freeze",
    "minecraft:generic",
    "minecraft:generic_kill",
    "minecraft:hot_floor",
    "minecraft:in_fire",
    "minecraft:in_wall",
    "minecraft:indirect_magic",
    "minecraft:lava",
    "minecraft:lightning_bolt",
    "minecraft:mace_smash",
    "minecraft:magic",
    "minecraft:mob_attack",
    "minecraft:mob_attack_no_aggro",
    "minecraft:mob_projectile",
    "minecraft:on_fire",
    "minecraft:out_of_world",
    "minecraft:outside_border",
    "minecraft:player_attack",
    "minecraft:player_explosion",
    "minecraft:sonic_boom",
    "minecraft:spear",
    "minecraft:spit",
    "minecraft:stalagmite",
    "minecraft:starve",
    "minecraft:sting",
    "minecraft:sweet_berry_bush",
    "minecraft:thorns",
    "minecraft:thrown",
    "minecraft:trident",
    "minecraft:unattributed_fireball",
    "minecraft:wind_charge",
    "minecraft:wither",
    "minecraft:wither_skull",
}};

constexpr std::array<std::string_view, 21> kJukeboxSongNames{{
    "minecraft:11",
    "minecraft:13",
    "minecraft:5",
    "minecraft:blocks",
    "minecraft:cat",
    "minecraft:chirp",
    "minecraft:creator",
    "minecraft:creator_music_box",
    "minecraft:far",
    "minecraft:lava_chicken",
    "minecraft:mall",
    "minecraft:mellohi",
    "minecraft:otherside",
    "minecraft:pigstep",
    "minecraft:precipice",
    "minecraft:relic",
    "minecraft:stal",
    "minecraft:strad",
    "minecraft:tears",
    "minecraft:wait",
    "minecraft:ward",
}};

constexpr std::array<std::string_view, 51> kPaintingVariantNames{{
    "minecraft:alban",
    "minecraft:aztec",
    "minecraft:aztec2",
    "minecraft:backyard",
    "minecraft:baroque",
    "minecraft:bomb",
    "minecraft:bouquet",
    "minecraft:burning_skull",
    "minecraft:bust",
    "minecraft:cavebird",
    "minecraft:changing",
    "minecraft:cotan",
    "minecraft:courbet",
    "minecraft:creebet",
    "minecraft:dennis",
    "minecraft:donkey_kong",
    "minecraft:earth",
    "minecraft:endboss",
    "minecraft:fern",
    "minecraft:fighters",
    "minecraft:finding",
    "minecraft:fire",
    "minecraft:graham",
    "minecraft:humble",
    "minecraft:kebab",
    "minecraft:lowmist",
    "minecraft:match",
    "minecraft:meditative",
    "minecraft:orb",
    "minecraft:owlemons",
    "minecraft:passage",
    "minecraft:pigscene",
    "minecraft:plant",
    "minecraft:pointer",
    "minecraft:pond",
    "minecraft:pool",
    "minecraft:prairie_ride",
    "minecraft:sea",
    "minecraft:skeleton",
    "minecraft:skull_and_roses",
    "minecraft:stage",
    "minecraft:sunflowers",
    "minecraft:sunset",
    "minecraft:tides",
    "minecraft:unpacked",
    "minecraft:void",
    "minecraft:wanderer",
    "minecraft:wasteland",
    "minecraft:water",
    "minecraft:wind",
    "minecraft:wither",
}};

constexpr std::array<std::string_view, 9> kWolfVariantNames{{
    "minecraft:ashen",
    "minecraft:black",
    "minecraft:chestnut",
    "minecraft:pale",
    "minecraft:rusty",
    "minecraft:snowy",
    "minecraft:spotted",
    "minecraft:striped",
    "minecraft:woods",
}};

constexpr std::array<std::string_view, 7> kWolfSoundVariantNames{{
    "minecraft:angry",
    "minecraft:big",
    "minecraft:classic",
    "minecraft:cute",
    "minecraft:grumpy",
    "minecraft:puglin",
    "minecraft:sad",
}};

constexpr std::array<std::string_view, 3> kPigVariantNames{{
    "minecraft:cold",
    "minecraft:temperate",
    "minecraft:warm",
}};

constexpr std::array<std::string_view, 3> kPigSoundVariantNames{{
    "minecraft:big",
    "minecraft:classic",
    "minecraft:mini",
}};

constexpr std::array<std::string_view, 3> kCowVariantNames{{
    "minecraft:cold",
    "minecraft:temperate",
    "minecraft:warm",
}};

constexpr std::array<std::string_view, 2> kCowSoundVariantNames{{
    "minecraft:classic",
    "minecraft:moody",
}};

constexpr std::array<std::string_view, 3> kChickenVariantNames{{
    "minecraft:cold",
    "minecraft:temperate",
    "minecraft:warm",
}};

constexpr std::array<std::string_view, 2> kChickenSoundVariantNames{{
    "minecraft:classic",
    "minecraft:picky",
}};

constexpr std::array<std::string_view, 2> kZombieNautilusVariantNames{{
    "minecraft:temperate",
    "minecraft:warm",
}};

constexpr std::array<std::string_view, 3> kFrogVariantNames{{
    "minecraft:cold",
    "minecraft:temperate",
    "minecraft:warm",
}};

constexpr std::array<std::string_view, 11> kCatVariantNames{{
    "minecraft:all_black",
    "minecraft:black",
    "minecraft:british_shorthair",
    "minecraft:calico",
    "minecraft:jellie",
    "minecraft:persian",
    "minecraft:ragdoll",
    "minecraft:red",
    "minecraft:siamese",
    "minecraft:tabby",
    "minecraft:white",
}};

constexpr std::array<std::string_view, 2> kCatSoundVariantNames{{
    "minecraft:classic",
    "minecraft:royal",
}};

constexpr std::array<std::string_view, 157> kEntityTypeNames{{
    "minecraft:acacia_boat",
    "minecraft:acacia_chest_boat",
    "minecraft:allay",
    "minecraft:area_effect_cloud",
    "minecraft:armadillo",
    "minecraft:armor_stand",
    "minecraft:arrow",
    "minecraft:axolotl",
    "minecraft:bamboo_chest_raft",
    "minecraft:bamboo_raft",
    "minecraft:bat",
    "minecraft:bee",
    "minecraft:birch_boat",
    "minecraft:birch_chest_boat",
    "minecraft:blaze",
    "minecraft:block_display",
    "minecraft:bogged",
    "minecraft:breeze",
    "minecraft:breeze_wind_charge",
    "minecraft:camel",
    "minecraft:camel_husk",
    "minecraft:cat",
    "minecraft:cave_spider",
    "minecraft:cherry_boat",
    "minecraft:cherry_chest_boat",
    "minecraft:chest_minecart",
    "minecraft:chicken",
    "minecraft:cod",
    "minecraft:copper_golem",
    "minecraft:command_block_minecart",
    "minecraft:cow",
    "minecraft:creaking",
    "minecraft:creeper",
    "minecraft:dark_oak_boat",
    "minecraft:dark_oak_chest_boat",
    "minecraft:dolphin",
    "minecraft:donkey",
    "minecraft:dragon_fireball",
    "minecraft:drowned",
    "minecraft:egg",
    "minecraft:elder_guardian",
    "minecraft:enderman",
    "minecraft:endermite",
    "minecraft:ender_dragon",
    "minecraft:ender_pearl",
    "minecraft:end_crystal",
    "minecraft:evoker",
    "minecraft:evoker_fangs",
    "minecraft:experience_bottle",
    "minecraft:experience_orb",
    "minecraft:eye_of_ender",
    "minecraft:falling_block",
    "minecraft:fireball",
    "minecraft:firework_rocket",
    "minecraft:fox",
    "minecraft:frog",
    "minecraft:furnace_minecart",
    "minecraft:ghast",
    "minecraft:happy_ghast",
    "minecraft:giant",
    "minecraft:glow_item_frame",
    "minecraft:glow_squid",
    "minecraft:goat",
    "minecraft:guardian",
    "minecraft:hoglin",
    "minecraft:hopper_minecart",
    "minecraft:horse",
    "minecraft:husk",
    "minecraft:illusioner",
    "minecraft:interaction",
    "minecraft:iron_golem",
    "minecraft:item",
    "minecraft:item_display",
    "minecraft:item_frame",
    "minecraft:jungle_boat",
    "minecraft:jungle_chest_boat",
    "minecraft:leash_knot",
    "minecraft:lightning_bolt",
    "minecraft:llama",
    "minecraft:llama_spit",
    "minecraft:magma_cube",
    "minecraft:mangrove_boat",
    "minecraft:mangrove_chest_boat",
    "minecraft:mannequin",
    "minecraft:marker",
    "minecraft:minecart",
    "minecraft:mooshroom",
    "minecraft:mule",
    "minecraft:nautilus",
    "minecraft:oak_boat",
    "minecraft:oak_chest_boat",
    "minecraft:ocelot",
    "minecraft:ominous_item_spawner",
    "minecraft:painting",
    "minecraft:pale_oak_boat",
    "minecraft:pale_oak_chest_boat",
    "minecraft:panda",
    "minecraft:parched",
    "minecraft:parrot",
    "minecraft:phantom",
    "minecraft:pig",
    "minecraft:piglin",
    "minecraft:piglin_brute",
    "minecraft:pillager",
    "minecraft:polar_bear",
    "minecraft:splash_potion",
    "minecraft:lingering_potion",
    "minecraft:pufferfish",
    "minecraft:rabbit",
    "minecraft:ravager",
    "minecraft:salmon",
    "minecraft:sheep",
    "minecraft:shulker",
    "minecraft:shulker_bullet",
    "minecraft:silverfish",
    "minecraft:skeleton",
    "minecraft:skeleton_horse",
    "minecraft:slime",
    "minecraft:small_fireball",
    "minecraft:sniffer",
    "minecraft:snowball",
    "minecraft:snow_golem",
    "minecraft:spawner_minecart",
    "minecraft:spectral_arrow",
    "minecraft:spider",
    "minecraft:spruce_boat",
    "minecraft:spruce_chest_boat",
    "minecraft:squid",
    "minecraft:stray",
    "minecraft:strider",
    "minecraft:tadpole",
    "minecraft:text_display",
    "minecraft:tnt",
    "minecraft:tnt_minecart",
    "minecraft:trader_llama",
    "minecraft:trident",
    "minecraft:tropical_fish",
    "minecraft:turtle",
    "minecraft:vex",
    "minecraft:villager",
    "minecraft:vindicator",
    "minecraft:wandering_trader",
    "minecraft:warden",
    "minecraft:wind_charge",
    "minecraft:witch",
    "minecraft:wither",
    "minecraft:wither_skeleton",
    "minecraft:wither_skull",
    "minecraft:wolf",
    "minecraft:zoglin",
    "minecraft:zombie",
    "minecraft:zombie_horse",
    "minecraft:zombie_nautilus",
    "minecraft:zombie_villager",
    "minecraft:zombified_piglin",
    "minecraft:player",
    "minecraft:fishing_bobber",
}};

constexpr std::array<std::string_view, 49> kBlockEntityTypeNames{{
    "minecraft:furnace",
    "minecraft:chest",
    "minecraft:trapped_chest",
    "minecraft:ender_chest",
    "minecraft:jukebox",
    "minecraft:dispenser",
    "minecraft:dropper",
    "minecraft:sign",
    "minecraft:hanging_sign",
    "minecraft:mob_spawner",
    "minecraft:creaking_heart",
    "minecraft:piston",
    "minecraft:brewing_stand",
    "minecraft:enchanting_table",
    "minecraft:end_portal",
    "minecraft:beacon",
    "minecraft:skull",
    "minecraft:daylight_detector",
    "minecraft:hopper",
    "minecraft:comparator",
    "minecraft:banner",
    "minecraft:structure_block",
    "minecraft:end_gateway",
    "minecraft:command_block",
    "minecraft:shulker_box",
    "minecraft:bed",
    "minecraft:conduit",
    "minecraft:barrel",
    "minecraft:smoker",
    "minecraft:blast_furnace",
    "minecraft:lectern",
    "minecraft:bell",
    "minecraft:jigsaw",
    "minecraft:campfire",
    "minecraft:beehive",
    "minecraft:sculk_sensor",
    "minecraft:calibrated_sculk_sensor",
    "minecraft:sculk_catalyst",
    "minecraft:sculk_shrieker",
    "minecraft:chiseled_bookshelf",
    "minecraft:shelf",
    "minecraft:brushable_block",
    "minecraft:decorated_pot",
    "minecraft:crafter",
    "minecraft:trial_spawner",
    "minecraft:vault",
    "minecraft:test_block",
    "minecraft:test_instance_block",
    "minecraft:copper_golem_statue",
}};

constexpr std::array<std::string_view, 1902> kSoundEventNames{{
    "minecraft:entity.allay.ambient_with_item",
    "minecraft:entity.allay.ambient_without_item",
    "minecraft:entity.allay.death",
    "minecraft:entity.allay.hurt",
    "minecraft:entity.allay.item_given",
    "minecraft:entity.allay.item_taken",
    "minecraft:entity.allay.item_thrown",
    "minecraft:ambient.cave",
    "minecraft:ambient.basalt_deltas.additions",
    "minecraft:ambient.basalt_deltas.loop",
    "minecraft:ambient.basalt_deltas.mood",
    "minecraft:ambient.crimson_forest.additions",
    "minecraft:ambient.crimson_forest.loop",
    "minecraft:ambient.crimson_forest.mood",
    "minecraft:ambient.nether_wastes.additions",
    "minecraft:ambient.nether_wastes.loop",
    "minecraft:ambient.nether_wastes.mood",
    "minecraft:ambient.soul_sand_valley.additions",
    "minecraft:ambient.soul_sand_valley.loop",
    "minecraft:ambient.soul_sand_valley.mood",
    "minecraft:ambient.warped_forest.additions",
    "minecraft:ambient.warped_forest.loop",
    "minecraft:ambient.warped_forest.mood",
    "minecraft:ambient.underwater.enter",
    "minecraft:ambient.underwater.exit",
    "minecraft:ambient.underwater.loop",
    "minecraft:ambient.underwater.loop.additions",
    "minecraft:ambient.underwater.loop.additions.rare",
    "minecraft:ambient.underwater.loop.additions.ultra_rare",
    "minecraft:block.amethyst_block.break",
    "minecraft:block.amethyst_block.chime",
    "minecraft:block.amethyst_block.fall",
    "minecraft:block.amethyst_block.hit",
    "minecraft:block.amethyst_block.place",
    "minecraft:block.amethyst_block.resonate",
    "minecraft:block.amethyst_block.step",
    "minecraft:block.amethyst_cluster.break",
    "minecraft:block.amethyst_cluster.fall",
    "minecraft:block.amethyst_cluster.hit",
    "minecraft:block.amethyst_cluster.place",
    "minecraft:block.amethyst_cluster.step",
    "minecraft:block.ancient_debris.break",
    "minecraft:block.ancient_debris.step",
    "minecraft:block.ancient_debris.place",
    "minecraft:block.ancient_debris.hit",
    "minecraft:block.ancient_debris.fall",
    "minecraft:block.anvil.break",
    "minecraft:block.anvil.destroy",
    "minecraft:block.anvil.fall",
    "minecraft:block.anvil.hit",
    "minecraft:block.anvil.land",
    "minecraft:block.anvil.place",
    "minecraft:block.anvil.step",
    "minecraft:block.anvil.use",
    "minecraft:entity.armadillo.eat",
    "minecraft:entity.armadillo.hurt",
    "minecraft:entity.armadillo.hurt_reduced",
    "minecraft:entity.armadillo.ambient",
    "minecraft:entity.armadillo.step",
    "minecraft:entity.armadillo.death",
    "minecraft:entity.armadillo.roll",
    "minecraft:entity.armadillo.land",
    "minecraft:entity.armadillo.scute_drop",
    "minecraft:entity.armadillo.unroll_finish",
    "minecraft:entity.armadillo.peek",
    "minecraft:entity.armadillo.unroll_start",
    "minecraft:entity.armadillo.brush",
    "minecraft:item.armor.equip_chain",
    "minecraft:item.armor.equip_diamond",
    "minecraft:item.armor.equip_elytra",
    "minecraft:item.armor.equip_generic",
    "minecraft:item.armor.equip_gold",
    "minecraft:item.armor.equip_iron",
    "minecraft:item.armor.equip_leather",
    "minecraft:item.armor.equip_copper",
    "minecraft:item.armor.equip_netherite",
    "minecraft:item.armor.equip_turtle",
    "minecraft:item.armor.equip_wolf",
    "minecraft:item.armor.unequip_wolf",
    "minecraft:item.armor.equip_nautilus",
    "minecraft:item.armor.unequip_nautilus",
    "minecraft:entity.armor_stand.break",
    "minecraft:entity.armor_stand.fall",
    "minecraft:entity.armor_stand.hit",
    "minecraft:entity.armor_stand.place",
    "minecraft:entity.arrow.hit",
    "minecraft:entity.arrow.hit_player",
    "minecraft:entity.arrow.shoot",
    "minecraft:item.axe.strip",
    "minecraft:item.axe.scrape",
    "minecraft:item.axe.wax_off",
    "minecraft:entity.axolotl.attack",
    "minecraft:entity.axolotl.death",
    "minecraft:entity.axolotl.hurt",
    "minecraft:entity.axolotl.idle_air",
    "minecraft:entity.axolotl.idle_water",
    "minecraft:entity.axolotl.splash",
    "minecraft:entity.axolotl.swim",
    "minecraft:block.azalea.break",
    "minecraft:block.azalea.fall",
    "minecraft:block.azalea.hit",
    "minecraft:block.azalea.place",
    "minecraft:block.azalea.step",
    "minecraft:block.azalea_leaves.break",
    "minecraft:block.azalea_leaves.fall",
    "minecraft:block.azalea_leaves.hit",
    "minecraft:block.azalea_leaves.place",
    "minecraft:block.azalea_leaves.step",
    "minecraft:entity.baby_nautilus.ambient",
    "minecraft:entity.baby_nautilus.ambient_land",
    "minecraft:entity.baby_nautilus.death",
    "minecraft:entity.baby_nautilus.death_land",
    "minecraft:entity.baby_nautilus.eat",
    "minecraft:entity.baby_nautilus.hurt",
    "minecraft:entity.baby_nautilus.hurt_land",
    "minecraft:entity.nautilus.riding",
    "minecraft:entity.baby_nautilus.swim",
    "minecraft:block.bamboo.break",
    "minecraft:block.bamboo.fall",
    "minecraft:block.bamboo.hit",
    "minecraft:block.bamboo.place",
    "minecraft:block.bamboo.step",
    "minecraft:block.bamboo_sapling.break",
    "minecraft:block.bamboo_sapling.hit",
    "minecraft:block.bamboo_sapling.place",
    "minecraft:block.bamboo_wood.break",
    "minecraft:block.bamboo_wood.fall",
    "minecraft:block.bamboo_wood.hit",
    "minecraft:block.bamboo_wood.place",
    "minecraft:block.bamboo_wood.step",
    "minecraft:block.bamboo_wood_door.close",
    "minecraft:block.bamboo_wood_door.open",
    "minecraft:block.bamboo_wood_trapdoor.close",
    "minecraft:block.bamboo_wood_trapdoor.open",
    "minecraft:block.bamboo_wood_button.click_off",
    "minecraft:block.bamboo_wood_button.click_on",
    "minecraft:block.bamboo_wood_pressure_plate.click_off",
    "minecraft:block.bamboo_wood_pressure_plate.click_on",
    "minecraft:block.bamboo_wood_fence_gate.close",
    "minecraft:block.bamboo_wood_fence_gate.open",
    "minecraft:block.barrel.close",
    "minecraft:block.barrel.open",
    "minecraft:block.basalt.break",
    "minecraft:block.basalt.step",
    "minecraft:block.basalt.place",
    "minecraft:block.basalt.hit",
    "minecraft:block.basalt.fall",
    "minecraft:entity.bat.ambient",
    "minecraft:entity.bat.death",
    "minecraft:entity.bat.hurt",
    "minecraft:entity.bat.loop",
    "minecraft:entity.bat.takeoff",
    "minecraft:block.beacon.activate",
    "minecraft:block.beacon.ambient",
    "minecraft:block.beacon.deactivate",
    "minecraft:block.beacon.power_select",
    "minecraft:entity.bee.death",
    "minecraft:entity.bee.hurt",
    "minecraft:entity.bee.loop_aggressive",
    "minecraft:entity.bee.loop",
    "minecraft:entity.bee.sting",
    "minecraft:entity.bee.pollinate",
    "minecraft:block.beehive.drip",
    "minecraft:block.beehive.enter",
    "minecraft:block.beehive.exit",
    "minecraft:block.beehive.shear",
    "minecraft:block.beehive.work",
    "minecraft:block.bell.use",
    "minecraft:block.bell.resonate",
    "minecraft:block.big_dripleaf.break",
    "minecraft:block.big_dripleaf.fall",
    "minecraft:block.big_dripleaf.hit",
    "minecraft:block.big_dripleaf.place",
    "minecraft:block.big_dripleaf.step",
    "minecraft:entity.blaze.ambient",
    "minecraft:entity.blaze.burn",
    "minecraft:entity.blaze.death",
    "minecraft:entity.blaze.hurt",
    "minecraft:entity.blaze.shoot",
    "minecraft:entity.boat.paddle_land",
    "minecraft:entity.boat.paddle_water",
    "minecraft:entity.bogged.ambient",
    "minecraft:entity.bogged.death",
    "minecraft:entity.bogged.hurt",
    "minecraft:entity.bogged.shear",
    "minecraft:entity.bogged.step",
    "minecraft:block.bone_block.break",
    "minecraft:block.bone_block.fall",
    "minecraft:block.bone_block.hit",
    "minecraft:block.bone_block.place",
    "minecraft:block.bone_block.step",
    "minecraft:item.bone_meal.use",
    "minecraft:item.book.page_turn",
    "minecraft:item.book.put",
    "minecraft:block.blastfurnace.fire_crackle",
    "minecraft:item.bottle.empty",
    "minecraft:item.bottle.fill",
    "minecraft:item.bottle.fill_dragonbreath",
    "minecraft:entity.breeze.charge",
    "minecraft:entity.breeze.deflect",
    "minecraft:entity.breeze.inhale",
    "minecraft:entity.breeze.idle_ground",
    "minecraft:entity.breeze.idle_air",
    "minecraft:entity.breeze.shoot",
    "minecraft:entity.breeze.jump",
    "minecraft:entity.breeze.land",
    "minecraft:entity.breeze.slide",
    "minecraft:entity.breeze.death",
    "minecraft:entity.breeze.hurt",
    "minecraft:entity.breeze.whirl",
    "minecraft:entity.breeze.wind_burst",
    "minecraft:block.brewing_stand.brew",
    "minecraft:item.brush.brushing.generic",
    "minecraft:item.brush.brushing.sand",
    "minecraft:item.brush.brushing.gravel",
    "minecraft:item.brush.brushing.sand.complete",
    "minecraft:item.brush.brushing.gravel.complete",
    "minecraft:block.bubble_column.bubble_pop",
    "minecraft:block.bubble_column.upwards_ambient",
    "minecraft:block.bubble_column.upwards_inside",
    "minecraft:block.bubble_column.whirlpool_ambient",
    "minecraft:block.bubble_column.whirlpool_inside",
    "minecraft:ui.hud.bubble_pop",
    "minecraft:item.bucket.empty",
    "minecraft:item.bucket.empty_axolotl",
    "minecraft:item.bucket.empty_fish",
    "minecraft:item.bucket.empty_lava",
    "minecraft:item.bucket.empty_powder_snow",
    "minecraft:item.bucket.empty_tadpole",
    "minecraft:item.bucket.fill",
    "minecraft:item.bucket.fill_axolotl",
    "minecraft:item.bucket.fill_fish",
    "minecraft:item.bucket.fill_lava",
    "minecraft:item.bucket.fill_powder_snow",
    "minecraft:item.bucket.fill_tadpole",
    "minecraft:item.bundle.drop_contents",
    "minecraft:item.bundle.insert",
    "minecraft:item.bundle.insert_fail",
    "minecraft:item.bundle.remove_one",
    "minecraft:block.cactus_flower.break",
    "minecraft:block.cactus_flower.place",
    "minecraft:block.cake.add_candle",
    "minecraft:block.calcite.break",
    "minecraft:block.calcite.step",
    "minecraft:block.calcite.place",
    "minecraft:block.calcite.hit",
    "minecraft:block.calcite.fall",
    "minecraft:entity.camel_husk.ambient",
    "minecraft:entity.camel_husk.dash",
    "minecraft:entity.camel_husk.dash_ready",
    "minecraft:entity.camel_husk.death",
    "minecraft:entity.camel_husk.eat",
    "minecraft:entity.camel_husk.hurt",
    "minecraft:entity.camel_husk.saddle",
    "minecraft:entity.camel_husk.sit",
    "minecraft:entity.camel_husk.stand",
    "minecraft:entity.camel_husk.step",
    "minecraft:entity.camel_husk.step_sand",
    "minecraft:entity.camel.ambient",
    "minecraft:entity.camel.dash",
    "minecraft:entity.camel.dash_ready",
    "minecraft:entity.camel.death",
    "minecraft:entity.camel.eat",
    "minecraft:entity.camel.hurt",
    "minecraft:entity.camel.saddle",
    "minecraft:entity.camel.sit",
    "minecraft:entity.camel.stand",
    "minecraft:entity.camel.step",
    "minecraft:entity.camel.step_sand",
    "minecraft:block.campfire.crackle",
    "minecraft:block.candle.ambient",
    "minecraft:block.candle.break",
    "minecraft:block.candle.extinguish",
    "minecraft:block.candle.fall",
    "minecraft:block.candle.hit",
    "minecraft:block.candle.place",
    "minecraft:block.candle.step",
    "minecraft:entity.baby_cat.ambient",
    "minecraft:entity.baby_cat.stray_ambient",
    "minecraft:entity.baby_cat.death",
    "minecraft:entity.baby_cat.eat",
    "minecraft:entity.baby_cat.hiss",
    "minecraft:entity.baby_cat.beg_for_food",
    "minecraft:entity.baby_cat.hurt",
    "minecraft:entity.baby_cat.purr",
    "minecraft:entity.baby_cat.purreow",
    "minecraft:entity.cat.ambient",
    "minecraft:entity.cat.stray_ambient",
    "minecraft:entity.cat.hiss",
    "minecraft:entity.cat.hurt",
    "minecraft:entity.cat.death",
    "minecraft:entity.cat.eat",
    "minecraft:entity.cat.beg_for_food",
    "minecraft:entity.cat.purr",
    "minecraft:entity.cat.purreow",
    "minecraft:entity.cat_royal.ambient",
    "minecraft:entity.cat_royal.stray_ambient",
    "minecraft:entity.cat_royal.hiss",
    "minecraft:entity.cat_royal.hurt",
    "minecraft:entity.cat_royal.death",
    "minecraft:entity.cat_royal.eat",
    "minecraft:entity.cat_royal.beg_for_food",
    "minecraft:entity.cat_royal.purr",
    "minecraft:entity.cat_royal.purreow",
    "minecraft:block.cave_vines.break",
    "minecraft:block.cave_vines.fall",
    "minecraft:block.cave_vines.hit",
    "minecraft:block.cave_vines.place",
    "minecraft:block.cave_vines.step",
    "minecraft:block.cave_vines.pick_berries",
    "minecraft:block.chain.break",
    "minecraft:block.chain.fall",
    "minecraft:block.chain.hit",
    "minecraft:block.chain.place",
    "minecraft:block.chain.step",
    "minecraft:block.cherry_wood.break",
    "minecraft:block.cherry_wood.fall",
    "minecraft:block.cherry_wood.hit",
    "minecraft:block.cherry_wood.place",
    "minecraft:block.cherry_wood.step",
    "minecraft:block.cherry_sapling.break",
    "minecraft:block.cherry_sapling.fall",
    "minecraft:block.cherry_sapling.hit",
    "minecraft:block.cherry_sapling.place",
    "minecraft:block.cherry_sapling.step",
    "minecraft:block.cherry_leaves.break",
    "minecraft:block.cherry_leaves.fall",
    "minecraft:block.cherry_leaves.hit",
    "minecraft:block.cherry_leaves.place",
    "minecraft:block.cherry_leaves.step",
    "minecraft:block.cherry_wood_hanging_sign.step",
    "minecraft:block.cherry_wood_hanging_sign.break",
    "minecraft:block.cherry_wood_hanging_sign.fall",
    "minecraft:block.cherry_wood_hanging_sign.hit",
    "minecraft:block.cherry_wood_hanging_sign.place",
    "minecraft:block.cherry_wood_door.close",
    "minecraft:block.cherry_wood_door.open",
    "minecraft:block.cherry_wood_trapdoor.close",
    "minecraft:block.cherry_wood_trapdoor.open",
    "minecraft:block.cherry_wood_button.click_off",
    "minecraft:block.cherry_wood_button.click_on",
    "minecraft:block.cherry_wood_pressure_plate.click_off",
    "minecraft:block.cherry_wood_pressure_plate.click_on",
    "minecraft:block.cherry_wood_fence_gate.close",
    "minecraft:block.cherry_wood_fence_gate.open",
    "minecraft:block.chest.close",
    "minecraft:block.chest.locked",
    "minecraft:block.chest.open",
    "minecraft:entity.baby_chicken.ambient",
    "minecraft:entity.baby_chicken.death",
    "minecraft:entity.chicken.egg",
    "minecraft:entity.baby_chicken.hurt",
    "minecraft:entity.chicken.step",
    "minecraft:entity.baby_chicken.step",
    "minecraft:entity.chicken.ambient",
    "minecraft:entity.chicken.hurt",
    "minecraft:entity.chicken.death",
    "minecraft:entity.chicken_picky.ambient",
    "minecraft:entity.chicken_picky.hurt",
    "minecraft:entity.chicken_picky.death",
    "minecraft:block.chiseled_bookshelf.break",
    "minecraft:block.chiseled_bookshelf.fall",
    "minecraft:block.chiseled_bookshelf.hit",
    "minecraft:block.chiseled_bookshelf.insert",
    "minecraft:block.chiseled_bookshelf.insert.enchanted",
    "minecraft:block.chiseled_bookshelf.step",
    "minecraft:block.chiseled_bookshelf.pickup",
    "minecraft:block.chiseled_bookshelf.pickup.enchanted",
    "minecraft:block.chiseled_bookshelf.place",
    "minecraft:block.chorus_flower.death",
    "minecraft:block.chorus_flower.grow",
    "minecraft:item.chorus_fruit.teleport",
    "minecraft:block.cobweb.break",
    "minecraft:block.cobweb.step",
    "minecraft:block.cobweb.place",
    "minecraft:block.cobweb.hit",
    "minecraft:block.cobweb.fall",
    "minecraft:entity.cod.ambient",
    "minecraft:entity.cod.death",
    "minecraft:entity.cod.flop",
    "minecraft:entity.cod.hurt",
    "minecraft:block.comparator.click",
    "minecraft:block.composter.empty",
    "minecraft:block.composter.fill",
    "minecraft:block.composter.fill_success",
    "minecraft:block.composter.ready",
    "minecraft:block.conduit.activate",
    "minecraft:block.conduit.ambient",
    "minecraft:block.conduit.ambient.short",
    "minecraft:block.conduit.attack.target",
    "minecraft:block.conduit.deactivate",
    "minecraft:block.copper_bulb.break",
    "minecraft:block.copper_bulb.step",
    "minecraft:block.copper_bulb.place",
    "minecraft:block.copper_bulb.hit",
    "minecraft:block.copper_bulb.fall",
    "minecraft:block.copper_bulb.turn_on",
    "minecraft:block.copper_bulb.turn_off",
    "minecraft:block.copper.break",
    "minecraft:block.copper.step",
    "minecraft:block.copper.place",
    "minecraft:block.copper.hit",
    "minecraft:block.copper.fall",
    "minecraft:block.copper_chest.close",
    "minecraft:block.copper_chest.open",
    "minecraft:block.copper_chest_weathered.close",
    "minecraft:block.copper_chest_weathered.open",
    "minecraft:block.copper_chest_oxidized.close",
    "minecraft:block.copper_chest_oxidized.open",
    "minecraft:block.copper_door.close",
    "minecraft:block.copper_door.open",
    "minecraft:entity.copper_golem.step",
    "minecraft:entity.copper_golem.hurt",
    "minecraft:entity.copper_golem.death",
    "minecraft:entity.copper_golem_weathered.step",
    "minecraft:entity.copper_golem_weathered.hurt",
    "minecraft:entity.copper_golem_weathered.death",
    "minecraft:entity.copper_golem_oxidized.step",
    "minecraft:entity.copper_golem_oxidized.hurt",
    "minecraft:entity.copper_golem_oxidized.death",
    "minecraft:entity.copper_golem.spin",
    "minecraft:entity.copper_golem_weathered.spin",
    "minecraft:entity.copper_golem_oxidized.spin",
    "minecraft:entity.copper_golem.no_item_get",
    "minecraft:entity.copper_golem.no_item_no_get",
    "minecraft:entity.copper_golem.item_drop",
    "minecraft:entity.copper_golem.item_no_drop",
    "minecraft:entity.copper_golem_become_statue",
    "minecraft:block.copper_golem_statue.break",
    "minecraft:block.copper_golem_statue.place",
    "minecraft:block.copper_golem_statue.hit",
    "minecraft:block.copper_golem_statue.step",
    "minecraft:block.copper_golem_statue.fall",
    "minecraft:entity.copper_golem.spawn",
    "minecraft:entity.copper_golem.shear",
    "minecraft:block.copper_grate.break",
    "minecraft:block.copper_grate.step",
    "minecraft:block.copper_grate.place",
    "minecraft:block.copper_grate.hit",
    "minecraft:block.copper_grate.fall",
    "minecraft:block.copper_trapdoor.close",
    "minecraft:block.copper_trapdoor.open",
    "minecraft:block.coral_block.break",
    "minecraft:block.coral_block.fall",
    "minecraft:block.coral_block.hit",
    "minecraft:block.coral_block.place",
    "minecraft:block.coral_block.step",
    "minecraft:entity.cow.milk",
    "minecraft:entity.cow.ambient",
    "minecraft:entity.cow.hurt",
    "minecraft:entity.cow.death",
    "minecraft:entity.cow.step",
    "minecraft:entity.cow_moody.ambient",
    "minecraft:entity.cow_moody.hurt",
    "minecraft:entity.cow_moody.death",
    "minecraft:entity.cow_moody.step",
    "minecraft:block.crafter.craft",
    "minecraft:block.crafter.fail",
    "minecraft:entity.creaking.ambient",
    "minecraft:entity.creaking.activate",
    "minecraft:entity.creaking.deactivate",
    "minecraft:entity.creaking.attack",
    "minecraft:entity.creaking.death",
    "minecraft:entity.creaking.step",
    "minecraft:entity.creaking.freeze",
    "minecraft:entity.creaking.unfreeze",
    "minecraft:entity.creaking.spawn",
    "minecraft:entity.creaking.sway",
    "minecraft:entity.creaking.twitch",
    "minecraft:block.creaking_heart.break",
    "minecraft:block.creaking_heart.fall",
    "minecraft:block.creaking_heart.hit",
    "minecraft:block.creaking_heart.hurt",
    "minecraft:block.creaking_heart.place",
    "minecraft:block.creaking_heart.step",
    "minecraft:block.creaking_heart.idle",
    "minecraft:block.creaking_heart.spawn",
    "minecraft:entity.creeper.death",
    "minecraft:entity.creeper.hurt",
    "minecraft:entity.creeper.primed",
    "minecraft:block.crop.break",
    "minecraft:item.crop.plant",
    "minecraft:item.crossbow.hit",
    "minecraft:item.crossbow.loading_end",
    "minecraft:item.crossbow.loading_middle",
    "minecraft:item.crossbow.loading_start",
    "minecraft:item.crossbow.quick_charge_1",
    "minecraft:item.crossbow.quick_charge_2",
    "minecraft:item.crossbow.quick_charge_3",
    "minecraft:item.crossbow.shoot",
    "minecraft:block.deadbush.idle",
    "minecraft:block.decorated_pot.break",
    "minecraft:block.decorated_pot.fall",
    "minecraft:block.decorated_pot.hit",
    "minecraft:block.decorated_pot.insert",
    "minecraft:block.decorated_pot.insert_fail",
    "minecraft:block.decorated_pot.step",
    "minecraft:block.decorated_pot.place",
    "minecraft:block.decorated_pot.shatter",
    "minecraft:block.deepslate_bricks.break",
    "minecraft:block.deepslate_bricks.fall",
    "minecraft:block.deepslate_bricks.hit",
    "minecraft:block.deepslate_bricks.place",
    "minecraft:block.deepslate_bricks.step",
    "minecraft:block.deepslate.break",
    "minecraft:block.deepslate.fall",
    "minecraft:block.deepslate.hit",
    "minecraft:block.deepslate.place",
    "minecraft:block.deepslate.step",
    "minecraft:block.deepslate_tiles.break",
    "minecraft:block.deepslate_tiles.fall",
    "minecraft:block.deepslate_tiles.hit",
    "minecraft:block.deepslate_tiles.place",
    "minecraft:block.deepslate_tiles.step",
    "minecraft:block.dispenser.dispense",
    "minecraft:block.dispenser.fail",
    "minecraft:block.dispenser.launch",
    "minecraft:entity.dolphin.ambient",
    "minecraft:entity.dolphin.ambient_water",
    "minecraft:entity.dolphin.attack",
    "minecraft:entity.dolphin.death",
    "minecraft:entity.dolphin.eat",
    "minecraft:entity.dolphin.hurt",
    "minecraft:entity.dolphin.jump",
    "minecraft:entity.dolphin.play",
    "minecraft:entity.dolphin.splash",
    "minecraft:entity.dolphin.swim",
    "minecraft:entity.donkey.ambient",
    "minecraft:entity.donkey.angry",
    "minecraft:entity.donkey.chest",
    "minecraft:entity.donkey.death",
    "minecraft:entity.donkey.eat",
    "minecraft:entity.donkey.hurt",
    "minecraft:entity.donkey.jump",
    "minecraft:block.dried_ghast.break",
    "minecraft:block.dried_ghast.step",
    "minecraft:block.dried_ghast.fall",
    "minecraft:block.dried_ghast.ambient",
    "minecraft:block.dried_ghast.ambient_water",
    "minecraft:block.dried_ghast.place",
    "minecraft:block.dried_ghast.place_in_water",
    "minecraft:block.dried_ghast.transition",
    "minecraft:block.dripstone_block.break",
    "minecraft:block.dripstone_block.step",
    "minecraft:block.dripstone_block.place",
    "minecraft:block.dripstone_block.hit",
    "minecraft:block.dripstone_block.fall",
    "minecraft:block.dry_grass.ambient",
    "minecraft:block.pointed_dripstone.break",
    "minecraft:block.pointed_dripstone.step",
    "minecraft:block.pointed_dripstone.place",
    "minecraft:block.pointed_dripstone.hit",
    "minecraft:block.pointed_dripstone.fall",
    "minecraft:block.pointed_dripstone.land",
    "minecraft:block.pointed_dripstone.drip_lava",
    "minecraft:block.pointed_dripstone.drip_water",
    "minecraft:block.pointed_dripstone.drip_lava_into_cauldron",
    "minecraft:block.pointed_dripstone.drip_water_into_cauldron",
    "minecraft:block.big_dripleaf.tilt_down",
    "minecraft:block.big_dripleaf.tilt_up",
    "minecraft:entity.drowned.ambient",
    "minecraft:entity.drowned.ambient_water",
    "minecraft:entity.drowned.death",
    "minecraft:entity.drowned.death_water",
    "minecraft:entity.drowned.hurt",
    "minecraft:entity.drowned.hurt_water",
    "minecraft:entity.drowned.shoot",
    "minecraft:entity.drowned.step",
    "minecraft:entity.drowned.swim",
    "minecraft:item.dye.use",
    "minecraft:entity.egg.throw",
    "minecraft:entity.elder_guardian.ambient",
    "minecraft:entity.elder_guardian.ambient_land",
    "minecraft:entity.elder_guardian.curse",
    "minecraft:entity.elder_guardian.death",
    "minecraft:entity.elder_guardian.death_land",
    "minecraft:entity.elder_guardian.flop",
    "minecraft:entity.elder_guardian.hurt",
    "minecraft:entity.elder_guardian.hurt_land",
    "minecraft:item.elytra.flying",
    "minecraft:block.enchantment_table.use",
    "minecraft:block.ender_chest.close",
    "minecraft:block.ender_chest.open",
    "minecraft:entity.ender_dragon.ambient",
    "minecraft:entity.ender_dragon.death",
    "minecraft:entity.dragon_fireball.explode",
    "minecraft:entity.ender_dragon.flap",
    "minecraft:entity.ender_dragon.growl",
    "minecraft:entity.ender_dragon.hurt",
    "minecraft:entity.ender_dragon.shoot",
    "minecraft:entity.ender_eye.death",
    "minecraft:entity.ender_eye.launch",
    "minecraft:entity.enderman.ambient",
    "minecraft:entity.enderman.death",
    "minecraft:entity.enderman.hurt",
    "minecraft:entity.enderman.scream",
    "minecraft:entity.enderman.stare",
    "minecraft:entity.enderman.teleport",
    "minecraft:entity.endermite.ambient",
    "minecraft:entity.endermite.death",
    "minecraft:entity.endermite.hurt",
    "minecraft:entity.endermite.step",
    "minecraft:entity.ender_pearl.throw",
    "minecraft:block.end_gateway.spawn",
    "minecraft:block.end_portal_frame.fill",
    "minecraft:block.end_portal.spawn",
    "minecraft:entity.evoker.ambient",
    "minecraft:entity.evoker.cast_spell",
    "minecraft:entity.evoker.celebrate",
    "minecraft:entity.evoker.death",
    "minecraft:entity.evoker_fangs.attack",
    "minecraft:entity.evoker.hurt",
    "minecraft:entity.evoker.prepare_attack",
    "minecraft:entity.evoker.prepare_summon",
    "minecraft:entity.evoker.prepare_wololo",
    "minecraft:entity.experience_bottle.throw",
    "minecraft:entity.experience_orb.pickup",
    "minecraft:block.eyeblossom.open_long",
    "minecraft:block.eyeblossom.open",
    "minecraft:block.eyeblossom.close_long",
    "minecraft:block.eyeblossom.close",
    "minecraft:block.eyeblossom.idle",
    "minecraft:block.fence_gate.close",
    "minecraft:block.fence_gate.open",
    "minecraft:item.firecharge.use",
    "minecraft:block.firefly_bush.idle",
    "minecraft:entity.firework_rocket.blast",
    "minecraft:entity.firework_rocket.blast_far",
    "minecraft:entity.firework_rocket.large_blast",
    "minecraft:entity.firework_rocket.large_blast_far",
    "minecraft:entity.firework_rocket.launch",
    "minecraft:entity.firework_rocket.shoot",
    "minecraft:entity.firework_rocket.twinkle",
    "minecraft:entity.firework_rocket.twinkle_far",
    "minecraft:block.fire.ambient",
    "minecraft:block.fire.extinguish",
    "minecraft:entity.fish.swim",
    "minecraft:entity.fishing_bobber.retrieve",
    "minecraft:entity.fishing_bobber.splash",
    "minecraft:entity.fishing_bobber.throw",
    "minecraft:item.flintandsteel.use",
    "minecraft:block.flowering_azalea.break",
    "minecraft:block.flowering_azalea.fall",
    "minecraft:block.flowering_azalea.hit",
    "minecraft:block.flowering_azalea.place",
    "minecraft:block.flowering_azalea.step",
    "minecraft:entity.fox.aggro",
    "minecraft:entity.fox.ambient",
    "minecraft:entity.fox.bite",
    "minecraft:entity.fox.death",
    "minecraft:entity.fox.eat",
    "minecraft:entity.fox.hurt",
    "minecraft:entity.fox.screech",
    "minecraft:entity.fox.sleep",
    "minecraft:entity.fox.sniff",
    "minecraft:entity.fox.spit",
    "minecraft:entity.fox.teleport",
    "minecraft:block.suspicious_sand.break",
    "minecraft:block.suspicious_sand.step",
    "minecraft:block.suspicious_sand.place",
    "minecraft:block.suspicious_sand.hit",
    "minecraft:block.suspicious_sand.fall",
    "minecraft:block.suspicious_gravel.break",
    "minecraft:block.suspicious_gravel.step",
    "minecraft:block.suspicious_gravel.place",
    "minecraft:block.suspicious_gravel.hit",
    "minecraft:block.suspicious_gravel.fall",
    "minecraft:block.froglight.break",
    "minecraft:block.froglight.fall",
    "minecraft:block.froglight.hit",
    "minecraft:block.froglight.place",
    "minecraft:block.froglight.step",
    "minecraft:block.frogspawn.step",
    "minecraft:block.frogspawn.break",
    "minecraft:block.frogspawn.fall",
    "minecraft:block.frogspawn.hatch",
    "minecraft:block.frogspawn.hit",
    "minecraft:block.frogspawn.place",
    "minecraft:entity.frog.ambient",
    "minecraft:entity.frog.death",
    "minecraft:entity.frog.eat",
    "minecraft:entity.frog.hurt",
    "minecraft:entity.frog.lay_spawn",
    "minecraft:entity.frog.long_jump",
    "minecraft:entity.frog.step",
    "minecraft:entity.frog.tongue",
    "minecraft:block.roots.break",
    "minecraft:block.roots.step",
    "minecraft:block.roots.place",
    "minecraft:block.roots.hit",
    "minecraft:block.roots.fall",
    "minecraft:block.furnace.fire_crackle",
    "minecraft:entity.generic.big_fall",
    "minecraft:entity.generic.burn",
    "minecraft:entity.generic.death",
    "minecraft:entity.generic.drink",
    "minecraft:entity.generic.eat",
    "minecraft:entity.generic.explode",
    "minecraft:entity.generic.extinguish_fire",
    "minecraft:entity.generic.hurt",
    "minecraft:entity.generic.small_fall",
    "minecraft:entity.generic.splash",
    "minecraft:entity.generic.swim",
    "minecraft:entity.ghast.ambient",
    "minecraft:entity.ghast.death",
    "minecraft:entity.ghast.hurt",
    "minecraft:entity.ghast.scream",
    "minecraft:entity.ghast.shoot",
    "minecraft:entity.ghast.warn",
    "minecraft:entity.ghastling.ambient",
    "minecraft:entity.ghastling.death",
    "minecraft:entity.ghastling.hurt",
    "minecraft:entity.ghastling.spawn",
    "minecraft:block.gilded_blackstone.break",
    "minecraft:block.gilded_blackstone.fall",
    "minecraft:block.gilded_blackstone.hit",
    "minecraft:block.gilded_blackstone.place",
    "minecraft:block.gilded_blackstone.step",
    "minecraft:block.glass.break",
    "minecraft:block.glass.fall",
    "minecraft:block.glass.hit",
    "minecraft:block.glass.place",
    "minecraft:block.glass.step",
    "minecraft:item.glow_ink_sac.use",
    "minecraft:entity.glow_item_frame.add_item",
    "minecraft:entity.glow_item_frame.break",
    "minecraft:entity.glow_item_frame.place",
    "minecraft:entity.glow_item_frame.remove_item",
    "minecraft:entity.glow_item_frame.rotate_item",
    "minecraft:entity.glow_squid.ambient",
    "minecraft:entity.glow_squid.death",
    "minecraft:entity.glow_squid.hurt",
    "minecraft:entity.glow_squid.squirt",
    "minecraft:entity.goat.ambient",
    "minecraft:entity.goat.death",
    "minecraft:entity.goat.eat",
    "minecraft:entity.goat.hurt",
    "minecraft:entity.goat.long_jump",
    "minecraft:entity.goat.milk",
    "minecraft:entity.goat.prepare_ram",
    "minecraft:entity.goat.ram_impact",
    "minecraft:entity.goat.horn_break",
    "minecraft:entity.goat.screaming.ambient",
    "minecraft:entity.goat.screaming.death",
    "minecraft:entity.goat.screaming.eat",
    "minecraft:entity.goat.screaming.hurt",
    "minecraft:entity.goat.screaming.long_jump",
    "minecraft:entity.goat.screaming.milk",
    "minecraft:entity.goat.screaming.prepare_ram",
    "minecraft:entity.goat.screaming.ram_impact",
    "minecraft:entity.goat.step",
    "minecraft:item.golden_dandelion.use",
    "minecraft:item.golden_dandelion.unuse",
    "minecraft:block.grass.break",
    "minecraft:block.grass.fall",
    "minecraft:block.grass.hit",
    "minecraft:block.grass.place",
    "minecraft:block.grass.step",
    "minecraft:block.gravel.break",
    "minecraft:block.gravel.fall",
    "minecraft:block.gravel.hit",
    "minecraft:block.gravel.place",
    "minecraft:block.gravel.step",
    "minecraft:block.grindstone.use",
    "minecraft:block.growing_plant.crop",
    "minecraft:entity.guardian.ambient",
    "minecraft:entity.guardian.ambient_land",
    "minecraft:entity.guardian.attack",
    "minecraft:entity.guardian.death",
    "minecraft:entity.guardian.death_land",
    "minecraft:entity.guardian.flop",
    "minecraft:entity.guardian.hurt",
    "minecraft:entity.guardian.hurt_land",
    "minecraft:block.hanging_roots.break",
    "minecraft:block.hanging_roots.fall",
    "minecraft:block.hanging_roots.hit",
    "minecraft:block.hanging_roots.place",
    "minecraft:block.hanging_roots.step",
    "minecraft:block.hanging_sign.step",
    "minecraft:block.hanging_sign.break",
    "minecraft:block.hanging_sign.fall",
    "minecraft:block.hanging_sign.hit",
    "minecraft:block.hanging_sign.place",
    "minecraft:entity.happy_ghast.ambient",
    "minecraft:entity.happy_ghast.death",
    "minecraft:entity.happy_ghast.hurt",
    "minecraft:entity.happy_ghast.riding",
    "minecraft:block.heavy_core.break",
    "minecraft:block.heavy_core.fall",
    "minecraft:block.heavy_core.hit",
    "minecraft:block.heavy_core.place",
    "minecraft:block.heavy_core.step",
    "minecraft:block.nether_wood_hanging_sign.step",
    "minecraft:block.nether_wood_hanging_sign.break",
    "minecraft:block.nether_wood_hanging_sign.fall",
    "minecraft:block.nether_wood_hanging_sign.hit",
    "minecraft:block.nether_wood_hanging_sign.place",
    "minecraft:block.bamboo_wood_hanging_sign.step",
    "minecraft:block.bamboo_wood_hanging_sign.break",
    "minecraft:block.bamboo_wood_hanging_sign.fall",
    "minecraft:block.bamboo_wood_hanging_sign.hit",
    "minecraft:block.bamboo_wood_hanging_sign.place",
    "minecraft:block.trial_spawner.break",
    "minecraft:block.trial_spawner.step",
    "minecraft:block.trial_spawner.place",
    "minecraft:block.trial_spawner.hit",
    "minecraft:block.trial_spawner.fall",
    "minecraft:block.trial_spawner.spawn_mob",
    "minecraft:block.trial_spawner.about_to_spawn_item",
    "minecraft:block.trial_spawner.spawn_item",
    "minecraft:block.trial_spawner.spawn_item_begin",
    "minecraft:block.trial_spawner.detect_player",
    "minecraft:block.trial_spawner.ominous_activate",
    "minecraft:block.trial_spawner.ambient",
    "minecraft:block.trial_spawner.ambient_ominous",
    "minecraft:block.trial_spawner.open_shutter",
    "minecraft:block.trial_spawner.close_shutter",
    "minecraft:block.trial_spawner.eject_item",
    "minecraft:entity.happy_ghast.equip",
    "minecraft:entity.happy_ghast.unequip",
    "minecraft:entity.happy_ghast.harness_goggles_up",
    "minecraft:entity.happy_ghast.harness_goggles_down",
    "minecraft:item.hoe.till",
    "minecraft:entity.hoglin.ambient",
    "minecraft:entity.hoglin.angry",
    "minecraft:entity.hoglin.attack",
    "minecraft:entity.hoglin.converted_to_zombified",
    "minecraft:entity.hoglin.death",
    "minecraft:entity.hoglin.hurt",
    "minecraft:entity.hoglin.retreat",
    "minecraft:entity.hoglin.step",
    "minecraft:block.honey_block.break",
    "minecraft:block.honey_block.fall",
    "minecraft:block.honey_block.hit",
    "minecraft:block.honey_block.place",
    "minecraft:block.honey_block.slide",
    "minecraft:block.honey_block.step",
    "minecraft:item.honeycomb.wax_on",
    "minecraft:item.honey_bottle.drink",
    "minecraft:item.goat_horn.sound.0",
    "minecraft:item.goat_horn.sound.1",
    "minecraft:item.goat_horn.sound.2",
    "minecraft:item.goat_horn.sound.3",
    "minecraft:item.goat_horn.sound.4",
    "minecraft:item.goat_horn.sound.5",
    "minecraft:item.goat_horn.sound.6",
    "minecraft:item.goat_horn.sound.7",
    "minecraft:entity.horse.ambient",
    "minecraft:entity.baby_horse.ambient",
    "minecraft:entity.horse.angry",
    "minecraft:entity.baby_horse.angry",
    "minecraft:entity.horse.armor",
    "minecraft:item.horse_armor.unequip",
    "minecraft:entity.horse.breathe",
    "minecraft:entity.baby_horse.breathe",
    "minecraft:entity.horse.death",
    "minecraft:entity.baby_horse.death",
    "minecraft:entity.horse.eat",
    "minecraft:entity.baby_horse.eat",
    "minecraft:entity.horse.gallop",
    "minecraft:entity.horse.hurt",
    "minecraft:entity.baby_horse.hurt",
    "minecraft:entity.horse.jump",
    "minecraft:entity.horse.land",
    "minecraft:entity.baby_horse.land",
    "minecraft:entity.horse.saddle",
    "minecraft:entity.horse.step",
    "minecraft:entity.baby_horse.step",
    "minecraft:entity.horse.step_wood",
    "minecraft:entity.hostile.big_fall",
    "minecraft:entity.hostile.death",
    "minecraft:entity.hostile.hurt",
    "minecraft:entity.hostile.small_fall",
    "minecraft:entity.hostile.splash",
    "minecraft:entity.hostile.swim",
    "minecraft:entity.husk.ambient",
    "minecraft:entity.husk.converted_to_zombie",
    "minecraft:entity.husk.death",
    "minecraft:entity.husk.hurt",
    "minecraft:entity.husk.step",
    "minecraft:entity.illusioner.ambient",
    "minecraft:entity.illusioner.cast_spell",
    "minecraft:entity.illusioner.death",
    "minecraft:entity.illusioner.hurt",
    "minecraft:entity.illusioner.mirror_move",
    "minecraft:entity.illusioner.prepare_blindness",
    "minecraft:entity.illusioner.prepare_mirror",
    "minecraft:item.ink_sac.use",
    "minecraft:block.iron.break",
    "minecraft:block.iron.step",
    "minecraft:block.iron.place",
    "minecraft:block.iron.hit",
    "minecraft:block.iron.fall",
    "minecraft:block.iron_door.close",
    "minecraft:block.iron_door.open",
    "minecraft:entity.iron_golem.attack",
    "minecraft:entity.iron_golem.damage",
    "minecraft:entity.iron_golem.death",
    "minecraft:entity.iron_golem.hurt",
    "minecraft:entity.iron_golem.repair",
    "minecraft:entity.iron_golem.step",
    "minecraft:block.iron_trapdoor.close",
    "minecraft:block.iron_trapdoor.open",
    "minecraft:entity.item_frame.add_item",
    "minecraft:entity.item_frame.break",
    "minecraft:entity.item_frame.place",
    "minecraft:entity.item_frame.remove_item",
    "minecraft:entity.item_frame.rotate_item",
    "minecraft:entity.item.break",
    "minecraft:entity.item.pickup",
    "minecraft:block.ladder.break",
    "minecraft:block.ladder.fall",
    "minecraft:block.ladder.hit",
    "minecraft:block.ladder.place",
    "minecraft:block.ladder.step",
    "minecraft:block.lantern.break",
    "minecraft:block.lantern.fall",
    "minecraft:block.lantern.hit",
    "minecraft:block.lantern.place",
    "minecraft:block.lantern.step",
    "minecraft:block.large_amethyst_bud.break",
    "minecraft:block.large_amethyst_bud.place",
    "minecraft:block.lava.ambient",
    "minecraft:block.lava.extinguish",
    "minecraft:block.lava.pop",
    "minecraft:block.leaf_litter.break",
    "minecraft:block.leaf_litter.step",
    "minecraft:block.leaf_litter.place",
    "minecraft:block.leaf_litter.hit",
    "minecraft:block.leaf_litter.fall",
    "minecraft:item.lead.untied",
    "minecraft:item.lead.tied",
    "minecraft:item.lead.break",
    "minecraft:block.lever.click",
    "minecraft:entity.lightning_bolt.impact",
    "minecraft:entity.lightning_bolt.thunder",
    "minecraft:entity.lingering_potion.throw",
    "minecraft:entity.llama.ambient",
    "minecraft:entity.llama.angry",
    "minecraft:entity.llama.chest",
    "minecraft:entity.llama.death",
    "minecraft:entity.llama.eat",
    "minecraft:entity.llama.hurt",
    "minecraft:entity.llama.spit",
    "minecraft:entity.llama.step",
    "minecraft:entity.llama.swag",
    "minecraft:item.llama_carpet.unequip",
    "minecraft:entity.magma_cube.death_small",
    "minecraft:block.lodestone.break",
    "minecraft:block.lodestone.step",
    "minecraft:block.lodestone.place",
    "minecraft:block.lodestone.hit",
    "minecraft:block.lodestone.fall",
    "minecraft:item.lodestone_compass.lock",
    "minecraft:item.spear.lunge_1",
    "minecraft:item.spear.lunge_2",
    "minecraft:item.spear.lunge_3",
    "minecraft:item.mace.smash_air",
    "minecraft:item.mace.smash_ground",
    "minecraft:item.mace.smash_ground_heavy",
    "minecraft:entity.magma_cube.death",
    "minecraft:entity.magma_cube.hurt",
    "minecraft:entity.magma_cube.hurt_small",
    "minecraft:entity.magma_cube.jump",
    "minecraft:entity.magma_cube.squish",
    "minecraft:entity.magma_cube.squish_small",
    "minecraft:block.mangrove_roots.break",
    "minecraft:block.mangrove_roots.fall",
    "minecraft:block.mangrove_roots.hit",
    "minecraft:block.mangrove_roots.place",
    "minecraft:block.mangrove_roots.step",
    "minecraft:block.medium_amethyst_bud.break",
    "minecraft:block.medium_amethyst_bud.place",
    "minecraft:block.metal.break",
    "minecraft:block.metal.fall",
    "minecraft:block.metal.hit",
    "minecraft:block.metal.place",
    "minecraft:block.metal_pressure_plate.click_off",
    "minecraft:block.metal_pressure_plate.click_on",
    "minecraft:block.metal.step",
    "minecraft:entity.minecart.inside.underwater",
    "minecraft:entity.minecart.inside",
    "minecraft:entity.minecart.riding",
    "minecraft:entity.mooshroom.convert",
    "minecraft:entity.mooshroom.eat",
    "minecraft:entity.mooshroom.milk",
    "minecraft:entity.mooshroom.suspicious_milk",
    "minecraft:entity.mooshroom.shear",
    "minecraft:block.moss_carpet.break",
    "minecraft:block.moss_carpet.fall",
    "minecraft:block.moss_carpet.hit",
    "minecraft:block.moss_carpet.place",
    "minecraft:block.moss_carpet.step",
    "minecraft:block.pink_petals.break",
    "minecraft:block.pink_petals.fall",
    "minecraft:block.pink_petals.hit",
    "minecraft:block.pink_petals.place",
    "minecraft:block.pink_petals.step",
    "minecraft:block.moss.break",
    "minecraft:block.moss.fall",
    "minecraft:block.moss.hit",
    "minecraft:block.moss.place",
    "minecraft:block.moss.step",
    "minecraft:block.mud.break",
    "minecraft:block.mud.fall",
    "minecraft:block.mud.hit",
    "minecraft:block.mud.place",
    "minecraft:block.mud.step",
    "minecraft:block.mud_bricks.break",
    "minecraft:block.mud_bricks.fall",
    "minecraft:block.mud_bricks.hit",
    "minecraft:block.mud_bricks.place",
    "minecraft:block.mud_bricks.step",
    "minecraft:block.muddy_mangrove_roots.break",
    "minecraft:block.muddy_mangrove_roots.fall",
    "minecraft:block.muddy_mangrove_roots.hit",
    "minecraft:block.muddy_mangrove_roots.place",
    "minecraft:block.muddy_mangrove_roots.step",
    "minecraft:entity.mule.ambient",
    "minecraft:entity.mule.angry",
    "minecraft:entity.mule.chest",
    "minecraft:entity.mule.death",
    "minecraft:entity.mule.eat",
    "minecraft:entity.mule.hurt",
    "minecraft:entity.mule.jump",
    "minecraft:music.creative",
    "minecraft:music.credits",
    "minecraft:music_disc.5",
    "minecraft:music_disc.11",
    "minecraft:music_disc.13",
    "minecraft:music_disc.blocks",
    "minecraft:music_disc.cat",
    "minecraft:music_disc.chirp",
    "minecraft:music_disc.far",
    "minecraft:music_disc.lava_chicken",
    "minecraft:music_disc.mall",
    "minecraft:music_disc.mellohi",
    "minecraft:music_disc.pigstep",
    "minecraft:music_disc.stal",
    "minecraft:music_disc.strad",
    "minecraft:music_disc.wait",
    "minecraft:music_disc.ward",
    "minecraft:music_disc.otherside",
    "minecraft:music_disc.relic",
    "minecraft:music_disc.creator",
    "minecraft:music_disc.creator_music_box",
    "minecraft:music_disc.precipice",
    "minecraft:music_disc.tears",
    "minecraft:music.dragon",
    "minecraft:music.end",
    "minecraft:music.game",
    "minecraft:music.menu",
    "minecraft:music.nether.basalt_deltas",
    "minecraft:music.nether.crimson_forest",
    "minecraft:music.overworld.deep_dark",
    "minecraft:music.overworld.dripstone_caves",
    "minecraft:music.overworld.grove",
    "minecraft:music.overworld.jagged_peaks",
    "minecraft:music.overworld.lush_caves",
    "minecraft:music.overworld.swamp",
    "minecraft:music.overworld.forest",
    "minecraft:music.overworld.old_growth_taiga",
    "minecraft:music.overworld.meadow",
    "minecraft:music.overworld.cherry_grove",
    "minecraft:music.nether.nether_wastes",
    "minecraft:music.overworld.frozen_peaks",
    "minecraft:music.overworld.snowy_slopes",
    "minecraft:music.nether.soul_sand_valley",
    "minecraft:music.overworld.stony_peaks",
    "minecraft:music.nether.warped_forest",
    "minecraft:music.overworld.flower_forest",
    "minecraft:music.overworld.desert",
    "minecraft:music.overworld.badlands",
    "minecraft:music.overworld.jungle",
    "minecraft:music.overworld.sparse_jungle",
    "minecraft:music.overworld.bamboo_jungle",
    "minecraft:music.under_water",
    "minecraft:entity.nautilus.ambient",
    "minecraft:entity.nautilus.ambient_land",
    "minecraft:entity.nautilus.dash",
    "minecraft:entity.nautilus.dash_land",
    "minecraft:entity.nautilus.dash_ready",
    "minecraft:entity.nautilus.dash_ready_land",
    "minecraft:entity.nautilus.death",
    "minecraft:entity.nautilus.death_land",
    "minecraft:entity.nautilus.eat",
    "minecraft:entity.nautilus.hurt",
    "minecraft:entity.nautilus.hurt_land",
    "minecraft:entity.nautilus.swim",
    "minecraft:block.nether_bricks.break",
    "minecraft:block.nether_bricks.step",
    "minecraft:block.nether_bricks.place",
    "minecraft:block.nether_bricks.hit",
    "minecraft:block.nether_bricks.fall",
    "minecraft:block.nether_wart.break",
    "minecraft:item.nether_wart.plant",
    "minecraft:block.nether_wood.break",
    "minecraft:block.nether_wood.fall",
    "minecraft:block.nether_wood.hit",
    "minecraft:block.nether_wood.place",
    "minecraft:block.nether_wood.step",
    "minecraft:block.nether_wood_door.close",
    "minecraft:block.nether_wood_door.open",
    "minecraft:block.nether_wood_trapdoor.close",
    "minecraft:block.nether_wood_trapdoor.open",
    "minecraft:block.nether_wood_button.click_off",
    "minecraft:block.nether_wood_button.click_on",
    "minecraft:block.nether_wood_pressure_plate.click_off",
    "minecraft:block.nether_wood_pressure_plate.click_on",
    "minecraft:block.nether_wood_fence_gate.close",
    "minecraft:block.nether_wood_fence_gate.open",
    "minecraft:intentionally_empty",
    "minecraft:block.packed_mud.break",
    "minecraft:block.packed_mud.fall",
    "minecraft:block.packed_mud.hit",
    "minecraft:block.packed_mud.place",
    "minecraft:block.packed_mud.step",
    "minecraft:block.stem.break",
    "minecraft:block.stem.step",
    "minecraft:block.stem.place",
    "minecraft:block.stem.hit",
    "minecraft:block.stem.fall",
    "minecraft:block.nylium.break",
    "minecraft:block.nylium.step",
    "minecraft:block.nylium.place",
    "minecraft:block.nylium.hit",
    "minecraft:block.nylium.fall",
    "minecraft:block.nether_sprouts.break",
    "minecraft:block.nether_sprouts.step",
    "minecraft:block.nether_sprouts.place",
    "minecraft:block.nether_sprouts.hit",
    "minecraft:block.nether_sprouts.fall",
    "minecraft:block.fungus.break",
    "minecraft:block.fungus.step",
    "minecraft:block.fungus.place",
    "minecraft:block.fungus.hit",
    "minecraft:block.fungus.fall",
    "minecraft:block.weeping_vines.break",
    "minecraft:block.weeping_vines.step",
    "minecraft:block.weeping_vines.place",
    "minecraft:block.weeping_vines.hit",
    "minecraft:block.weeping_vines.fall",
    "minecraft:block.wart_block.break",
    "minecraft:block.wart_block.step",
    "minecraft:block.wart_block.place",
    "minecraft:block.wart_block.hit",
    "minecraft:block.wart_block.fall",
    "minecraft:block.netherite_block.break",
    "minecraft:block.netherite_block.step",
    "minecraft:block.netherite_block.place",
    "minecraft:block.netherite_block.hit",
    "minecraft:block.netherite_block.fall",
    "minecraft:block.netherrack.break",
    "minecraft:block.netherrack.step",
    "minecraft:block.netherrack.place",
    "minecraft:block.netherrack.hit",
    "minecraft:block.netherrack.fall",
    "minecraft:block.note_block.basedrum",
    "minecraft:block.note_block.bass",
    "minecraft:block.note_block.bell",
    "minecraft:block.note_block.chime",
    "minecraft:block.note_block.flute",
    "minecraft:block.note_block.guitar",
    "minecraft:block.note_block.harp",
    "minecraft:block.note_block.hat",
    "minecraft:block.note_block.pling",
    "minecraft:block.note_block.snare",
    "minecraft:block.note_block.trumpet",
    "minecraft:block.note_block.trumpet_exposed",
    "minecraft:block.note_block.trumpet_oxidized",
    "minecraft:block.note_block.trumpet_weathered",
    "minecraft:block.note_block.xylophone",
    "minecraft:block.note_block.iron_xylophone",
    "minecraft:block.note_block.cow_bell",
    "minecraft:block.note_block.didgeridoo",
    "minecraft:block.note_block.bit",
    "minecraft:block.note_block.banjo",
    "minecraft:block.note_block.imitate.zombie",
    "minecraft:block.note_block.imitate.skeleton",
    "minecraft:block.note_block.imitate.creeper",
    "minecraft:block.note_block.imitate.ender_dragon",
    "minecraft:block.note_block.imitate.wither_skeleton",
    "minecraft:block.note_block.imitate.piglin",
    "minecraft:entity.ocelot.hurt",
    "minecraft:entity.ocelot.ambient",
    "minecraft:entity.ocelot.death",
    "minecraft:item.ominous_bottle.dispose",
    "minecraft:entity.painting.break",
    "minecraft:entity.painting.place",
    "minecraft:block.pale_hanging_moss.idle",
    "minecraft:entity.panda.pre_sneeze",
    "minecraft:entity.panda.sneeze",
    "minecraft:entity.panda.ambient",
    "minecraft:entity.panda.death",
    "minecraft:entity.panda.eat",
    "minecraft:entity.panda.step",
    "minecraft:entity.panda.cant_breed",
    "minecraft:entity.panda.aggressive_ambient",
    "minecraft:entity.panda.worried_ambient",
    "minecraft:entity.panda.hurt",
    "minecraft:entity.panda.bite",
    "minecraft:entity.parched.ambient",
    "minecraft:entity.parched.death",
    "minecraft:entity.parched.hurt",
    "minecraft:entity.parched.step",
    "minecraft:entity.parrot.ambient",
    "minecraft:entity.parrot.death",
    "minecraft:entity.parrot.eat",
    "minecraft:entity.parrot.fly",
    "minecraft:entity.parrot.hurt",
    "minecraft:entity.parrot.imitate.blaze",
    "minecraft:entity.parrot.imitate.bogged",
    "minecraft:entity.parrot.imitate.breeze",
    "minecraft:entity.parrot.imitate.camel_husk",
    "minecraft:entity.parrot.imitate.creaking",
    "minecraft:entity.parrot.imitate.creeper",
    "minecraft:entity.parrot.imitate.drowned",
    "minecraft:entity.parrot.imitate.elder_guardian",
    "minecraft:entity.parrot.imitate.ender_dragon",
    "minecraft:entity.parrot.imitate.endermite",
    "minecraft:entity.parrot.imitate.evoker",
    "minecraft:entity.parrot.imitate.ghast",
    "minecraft:entity.parrot.imitate.guardian",
    "minecraft:entity.parrot.imitate.hoglin",
    "minecraft:entity.parrot.imitate.husk",
    "minecraft:entity.parrot.imitate.illusioner",
    "minecraft:entity.parrot.imitate.magma_cube",
    "minecraft:entity.parrot.imitate.phantom",
    "minecraft:entity.parrot.imitate.parched",
    "minecraft:entity.parrot.imitate.piglin",
    "minecraft:entity.parrot.imitate.piglin_brute",
    "minecraft:entity.parrot.imitate.pillager",
    "minecraft:entity.parrot.imitate.ravager",
    "minecraft:entity.parrot.imitate.shulker",
    "minecraft:entity.parrot.imitate.silverfish",
    "minecraft:entity.parrot.imitate.skeleton",
    "minecraft:entity.parrot.imitate.slime",
    "minecraft:entity.parrot.imitate.spider",
    "minecraft:entity.parrot.imitate.stray",
    "minecraft:entity.parrot.imitate.vex",
    "minecraft:entity.parrot.imitate.vindicator",
    "minecraft:entity.parrot.imitate.warden",
    "minecraft:entity.parrot.imitate.witch",
    "minecraft:entity.parrot.imitate.wither",
    "minecraft:entity.parrot.imitate.wither_skeleton",
    "minecraft:entity.parrot.imitate.zoglin",
    "minecraft:entity.parrot.imitate.zombie",
    "minecraft:entity.parrot.imitate.zombie_horse",
    "minecraft:entity.parrot.imitate.zombie_nautilus",
    "minecraft:entity.parrot.imitate.zombie_villager",
    "minecraft:entity.parrot.step",
    "minecraft:entity.phantom.ambient",
    "minecraft:entity.phantom.bite",
    "minecraft:entity.phantom.death",
    "minecraft:entity.phantom.flap",
    "minecraft:entity.phantom.hurt",
    "minecraft:entity.phantom.swoop",
    "minecraft:entity.pig.saddle",
    "minecraft:entity.pig.step",
    "minecraft:entity.baby_pig.step",
    "minecraft:entity.baby_pig.ambient",
    "minecraft:entity.baby_pig.eat",
    "minecraft:entity.baby_pig.hurt",
    "minecraft:entity.baby_pig.death",
    "minecraft:entity.pig.ambient",
    "minecraft:entity.pig.hurt",
    "minecraft:entity.pig.death",
    "minecraft:entity.pig.eat",
    "minecraft:entity.pig_mini.ambient",
    "minecraft:entity.pig_mini.hurt",
    "minecraft:entity.pig_mini.death",
    "minecraft:entity.pig_mini.eat",
    "minecraft:entity.pig_big.ambient",
    "minecraft:entity.pig_big.hurt",
    "minecraft:entity.pig_big.death",
    "minecraft:entity.pig_big.eat",
    "minecraft:entity.piglin.admiring_item",
    "minecraft:entity.piglin.ambient",
    "minecraft:entity.piglin.angry",
    "minecraft:entity.piglin.celebrate",
    "minecraft:entity.piglin.death",
    "minecraft:entity.piglin.jealous",
    "minecraft:entity.piglin.hurt",
    "minecraft:entity.piglin.retreat",
    "minecraft:entity.piglin.step",
    "minecraft:entity.piglin.converted_to_zombified",
    "minecraft:entity.piglin_brute.ambient",
    "minecraft:entity.piglin_brute.angry",
    "minecraft:entity.piglin_brute.death",
    "minecraft:entity.piglin_brute.hurt",
    "minecraft:entity.piglin_brute.step",
    "minecraft:entity.piglin_brute.converted_to_zombified",
    "minecraft:entity.pillager.ambient",
    "minecraft:entity.pillager.celebrate",
    "minecraft:entity.pillager.death",
    "minecraft:entity.pillager.hurt",
    "minecraft:block.piston.contract",
    "minecraft:block.piston.extend",
    "minecraft:entity.player.attack.crit",
    "minecraft:entity.player.attack.knockback",
    "minecraft:entity.player.attack.nodamage",
    "minecraft:entity.player.attack.strong",
    "minecraft:entity.player.attack.sweep",
    "minecraft:entity.player.attack.weak",
    "minecraft:entity.player.big_fall",
    "minecraft:entity.player.breath",
    "minecraft:entity.player.burp",
    "minecraft:entity.player.death",
    "minecraft:entity.player.hurt",
    "minecraft:entity.player.hurt_drown",
    "minecraft:entity.player.hurt_freeze",
    "minecraft:entity.player.hurt_on_fire",
    "minecraft:entity.player.hurt_sweet_berry_bush",
    "minecraft:entity.player.levelup",
    "minecraft:entity.player.small_fall",
    "minecraft:entity.player.splash",
    "minecraft:entity.player.splash.high_speed",
    "minecraft:entity.player.swim",
    "minecraft:entity.player.teleport",
    "minecraft:entity.polar_bear.ambient",
    "minecraft:entity.polar_bear.ambient_baby",
    "minecraft:entity.polar_bear.death",
    "minecraft:entity.polar_bear.hurt",
    "minecraft:entity.polar_bear.step",
    "minecraft:entity.polar_bear.warning",
    "minecraft:block.polished_deepslate.break",
    "minecraft:block.polished_deepslate.fall",
    "minecraft:block.polished_deepslate.hit",
    "minecraft:block.polished_deepslate.place",
    "minecraft:block.polished_deepslate.step",
    "minecraft:block.portal.ambient",
    "minecraft:block.portal.travel",
    "minecraft:block.portal.trigger",
    "minecraft:block.powder_snow.break",
    "minecraft:block.powder_snow.fall",
    "minecraft:block.powder_snow.hit",
    "minecraft:block.powder_snow.place",
    "minecraft:block.powder_snow.step",
    "minecraft:entity.puffer_fish.blow_out",
    "minecraft:entity.puffer_fish.blow_up",
    "minecraft:entity.puffer_fish.death",
    "minecraft:entity.puffer_fish.flop",
    "minecraft:entity.puffer_fish.hurt",
    "minecraft:entity.puffer_fish.sting",
    "minecraft:block.pumpkin.carve",
    "minecraft:entity.rabbit.ambient",
    "minecraft:entity.rabbit.attack",
    "minecraft:entity.rabbit.death",
    "minecraft:entity.rabbit.hurt",
    "minecraft:entity.rabbit.jump",
    "minecraft:event.raid.horn",
    "minecraft:entity.ravager.ambient",
    "minecraft:entity.ravager.attack",
    "minecraft:entity.ravager.celebrate",
    "minecraft:entity.ravager.death",
    "minecraft:entity.ravager.hurt",
    "minecraft:entity.ravager.step",
    "minecraft:entity.ravager.stunned",
    "minecraft:entity.ravager.roar",
    "minecraft:block.nether_gold_ore.break",
    "minecraft:block.nether_gold_ore.fall",
    "minecraft:block.nether_gold_ore.hit",
    "minecraft:block.nether_gold_ore.place",
    "minecraft:block.nether_gold_ore.step",
    "minecraft:block.nether_ore.break",
    "minecraft:block.nether_ore.fall",
    "minecraft:block.nether_ore.hit",
    "minecraft:block.nether_ore.place",
    "minecraft:block.nether_ore.step",
    "minecraft:block.redstone_torch.burnout",
    "minecraft:block.resin.break",
    "minecraft:block.resin.fall",
    "minecraft:block.resin.place",
    "minecraft:block.resin.step",
    "minecraft:block.resin_bricks.break",
    "minecraft:block.resin_bricks.fall",
    "minecraft:block.resin_bricks.hit",
    "minecraft:block.resin_bricks.place",
    "minecraft:block.resin_bricks.step",
    "minecraft:block.respawn_anchor.ambient",
    "minecraft:block.respawn_anchor.charge",
    "minecraft:block.respawn_anchor.deplete",
    "minecraft:block.respawn_anchor.set_spawn",
    "minecraft:block.rooted_dirt.break",
    "minecraft:block.rooted_dirt.fall",
    "minecraft:block.rooted_dirt.hit",
    "minecraft:block.rooted_dirt.place",
    "minecraft:block.rooted_dirt.step",
    "minecraft:entity.salmon.ambient",
    "minecraft:entity.salmon.death",
    "minecraft:entity.salmon.flop",
    "minecraft:entity.salmon.hurt",
    "minecraft:block.sand.break",
    "minecraft:block.sand.fall",
    "minecraft:block.sand.hit",
    "minecraft:block.sand.place",
    "minecraft:block.sand.step",
    "minecraft:block.sand.idle",
    "minecraft:block.scaffolding.break",
    "minecraft:block.scaffolding.fall",
    "minecraft:block.scaffolding.hit",
    "minecraft:block.scaffolding.place",
    "minecraft:block.scaffolding.step",
    "minecraft:block.sculk.spread",
    "minecraft:block.sculk.charge",
    "minecraft:block.sculk.break",
    "minecraft:block.sculk.fall",
    "minecraft:block.sculk.hit",
    "minecraft:block.sculk.place",
    "minecraft:block.sculk.step",
    "minecraft:block.sculk_catalyst.bloom",
    "minecraft:block.sculk_catalyst.break",
    "minecraft:block.sculk_catalyst.fall",
    "minecraft:block.sculk_catalyst.hit",
    "minecraft:block.sculk_catalyst.place",
    "minecraft:block.sculk_catalyst.step",
    "minecraft:block.sculk_sensor.clicking",
    "minecraft:block.sculk_sensor.clicking_stop",
    "minecraft:block.sculk_sensor.break",
    "minecraft:block.sculk_sensor.fall",
    "minecraft:block.sculk_sensor.hit",
    "minecraft:block.sculk_sensor.place",
    "minecraft:block.sculk_sensor.step",
    "minecraft:block.sculk_shrieker.break",
    "minecraft:block.sculk_shrieker.fall",
    "minecraft:block.sculk_shrieker.hit",
    "minecraft:block.sculk_shrieker.place",
    "minecraft:block.sculk_shrieker.shriek",
    "minecraft:block.sculk_shrieker.step",
    "minecraft:block.sculk_vein.break",
    "minecraft:block.sculk_vein.fall",
    "minecraft:block.sculk_vein.hit",
    "minecraft:block.sculk_vein.place",
    "minecraft:block.sculk_vein.step",
    "minecraft:entity.sheep.ambient",
    "minecraft:entity.sheep.death",
    "minecraft:entity.sheep.hurt",
    "minecraft:entity.sheep.shear",
    "minecraft:entity.sheep.step",
    "minecraft:item.shears.snip",
    "minecraft:block.shelf.activate",
    "minecraft:block.shelf.break",
    "minecraft:block.shelf.deactivate",
    "minecraft:block.shelf.fall",
    "minecraft:block.shelf.hit",
    "minecraft:block.shelf.multi_swap",
    "minecraft:block.shelf.place",
    "minecraft:block.shelf.place_item",
    "minecraft:block.shelf.single_swap",
    "minecraft:block.shelf.step",
    "minecraft:block.shelf.take_item",
    "minecraft:item.shield.block",
    "minecraft:item.shield.break",
    "minecraft:block.shroomlight.break",
    "minecraft:block.shroomlight.step",
    "minecraft:block.shroomlight.place",
    "minecraft:block.shroomlight.hit",
    "minecraft:block.shroomlight.fall",
    "minecraft:item.shovel.flatten",
    "minecraft:entity.shulker.ambient",
    "minecraft:block.shulker_box.close",
    "minecraft:block.shulker_box.open",
    "minecraft:entity.shulker_bullet.hit",
    "minecraft:entity.shulker_bullet.hurt",
    "minecraft:entity.shulker.close",
    "minecraft:entity.shulker.death",
    "minecraft:entity.shulker.hurt",
    "minecraft:entity.shulker.hurt_closed",
    "minecraft:entity.shulker.open",
    "minecraft:entity.shulker.shoot",
    "minecraft:entity.shulker.teleport",
    "minecraft:entity.silverfish.ambient",
    "minecraft:entity.silverfish.death",
    "minecraft:entity.silverfish.hurt",
    "minecraft:entity.silverfish.step",
    "minecraft:entity.skeleton.ambient",
    "minecraft:entity.skeleton.converted_to_stray",
    "minecraft:entity.skeleton.death",
    "minecraft:entity.skeleton_horse.ambient",
    "minecraft:entity.skeleton_horse.death",
    "minecraft:entity.skeleton_horse.hurt",
    "minecraft:entity.skeleton_horse.swim",
    "minecraft:entity.skeleton_horse.ambient_water",
    "minecraft:entity.skeleton_horse.gallop_water",
    "minecraft:entity.skeleton_horse.jump_water",
    "minecraft:entity.skeleton_horse.step_water",
    "minecraft:entity.skeleton.hurt",
    "minecraft:entity.skeleton.shoot",
    "minecraft:entity.skeleton.step",
    "minecraft:entity.slime.attack",
    "minecraft:entity.slime.death",
    "minecraft:entity.slime.hurt",
    "minecraft:entity.slime.jump",
    "minecraft:entity.slime.squish",
    "minecraft:block.slime_block.break",
    "minecraft:block.slime_block.fall",
    "minecraft:block.slime_block.hit",
    "minecraft:block.slime_block.place",
    "minecraft:block.slime_block.step",
    "minecraft:block.small_amethyst_bud.break",
    "minecraft:block.small_amethyst_bud.place",
    "minecraft:block.small_dripleaf.break",
    "minecraft:block.small_dripleaf.fall",
    "minecraft:block.small_dripleaf.hit",
    "minecraft:block.small_dripleaf.place",
    "minecraft:block.small_dripleaf.step",
    "minecraft:block.soul_sand.break",
    "minecraft:block.soul_sand.step",
    "minecraft:block.soul_sand.place",
    "minecraft:block.soul_sand.hit",
    "minecraft:block.soul_sand.fall",
    "minecraft:block.soul_soil.break",
    "minecraft:block.soul_soil.step",
    "minecraft:block.soul_soil.place",
    "minecraft:block.soul_soil.hit",
    "minecraft:block.soul_soil.fall",
    "minecraft:particle.soul_escape",
    "minecraft:block.spawner.break",
    "minecraft:block.spawner.fall",
    "minecraft:block.spawner.hit",
    "minecraft:block.spawner.place",
    "minecraft:block.spawner.step",
    "minecraft:item.spear.use",
    "minecraft:item.spear.hit",
    "minecraft:item.spear.attack",
    "minecraft:item.spear_wood.use",
    "minecraft:item.spear_wood.hit",
    "minecraft:item.spear_wood.attack",
    "minecraft:block.spore_blossom.break",
    "minecraft:block.spore_blossom.fall",
    "minecraft:block.spore_blossom.hit",
    "minecraft:block.spore_blossom.place",
    "minecraft:block.spore_blossom.step",
    "minecraft:entity.strider.ambient",
    "minecraft:entity.strider.happy",
    "minecraft:entity.strider.retreat",
    "minecraft:entity.strider.death",
    "minecraft:entity.strider.hurt",
    "minecraft:entity.strider.step",
    "minecraft:entity.strider.step_lava",
    "minecraft:entity.strider.eat",
    "minecraft:entity.strider.saddle",
    "minecraft:entity.slime.death_small",
    "minecraft:entity.slime.hurt_small",
    "minecraft:entity.slime.jump_small",
    "minecraft:entity.slime.squish_small",
    "minecraft:block.smithing_table.use",
    "minecraft:block.smoker.smoke",
    "minecraft:entity.sniffer.step",
    "minecraft:entity.sniffer.eat",
    "minecraft:entity.sniffer.idle",
    "minecraft:entity.sniffer.hurt",
    "minecraft:entity.sniffer.death",
    "minecraft:entity.sniffer.drop_seed",
    "minecraft:entity.sniffer.scenting",
    "minecraft:entity.sniffer.sniffing",
    "minecraft:entity.sniffer.searching",
    "minecraft:entity.sniffer.digging",
    "minecraft:entity.sniffer.digging_stop",
    "minecraft:entity.sniffer.happy",
    "minecraft:block.sniffer_egg.plop",
    "minecraft:block.sniffer_egg.crack",
    "minecraft:block.sniffer_egg.hatch",
    "minecraft:entity.snowball.throw",
    "minecraft:block.snow.break",
    "minecraft:block.snow.fall",
    "minecraft:entity.snow_golem.ambient",
    "minecraft:entity.snow_golem.death",
    "minecraft:entity.snow_golem.hurt",
    "minecraft:entity.snow_golem.shoot",
    "minecraft:entity.snow_golem.shear",
    "minecraft:block.snow.hit",
    "minecraft:block.snow.place",
    "minecraft:block.snow.step",
    "minecraft:entity.spider.ambient",
    "minecraft:entity.spider.death",
    "minecraft:entity.spider.hurt",
    "minecraft:entity.spider.step",
    "minecraft:entity.splash_potion.break",
    "minecraft:entity.splash_potion.throw",
    "minecraft:block.sponge.break",
    "minecraft:block.sponge.fall",
    "minecraft:block.sponge.hit",
    "minecraft:block.sponge.place",
    "minecraft:block.sponge.step",
    "minecraft:block.sponge.absorb",
    "minecraft:item.spyglass.use",
    "minecraft:item.spyglass.stop_using",
    "minecraft:entity.squid.ambient",
    "minecraft:entity.squid.death",
    "minecraft:entity.squid.hurt",
    "minecraft:entity.squid.squirt",
    "minecraft:block.stone.break",
    "minecraft:block.stone_button.click_off",
    "minecraft:block.stone_button.click_on",
    "minecraft:block.stone.fall",
    "minecraft:block.stone.hit",
    "minecraft:block.stone.place",
    "minecraft:block.stone_pressure_plate.click_off",
    "minecraft:block.stone_pressure_plate.click_on",
    "minecraft:block.stone.step",
    "minecraft:entity.stray.ambient",
    "minecraft:entity.stray.death",
    "minecraft:entity.stray.hurt",
    "minecraft:entity.stray.step",
    "minecraft:block.sweet_berry_bush.break",
    "minecraft:block.sweet_berry_bush.place",
    "minecraft:block.sweet_berry_bush.pick_berries",
    "minecraft:entity.tadpole.death",
    "minecraft:entity.tadpole.flop",
    "minecraft:entity.tadpole.grow_up",
    "minecraft:entity.tadpole.hurt",
    "minecraft:enchant.thorns.hit",
    "minecraft:entity.tnt.primed",
    "minecraft:item.totem.use",
    "minecraft:item.trident.hit",
    "minecraft:item.trident.hit_ground",
    "minecraft:item.trident.return",
    "minecraft:item.trident.riptide_1",
    "minecraft:item.trident.riptide_2",
    "minecraft:item.trident.riptide_3",
    "minecraft:item.trident.throw",
    "minecraft:item.trident.thunder",
    "minecraft:block.tripwire.attach",
    "minecraft:block.tripwire.click_off",
    "minecraft:block.tripwire.click_on",
    "minecraft:block.tripwire.detach",
    "minecraft:entity.tropical_fish.ambient",
    "minecraft:entity.tropical_fish.death",
    "minecraft:entity.tropical_fish.flop",
    "minecraft:entity.tropical_fish.hurt",
    "minecraft:block.tuff.break",
    "minecraft:block.tuff.step",
    "minecraft:block.tuff.place",
    "minecraft:block.tuff.hit",
    "minecraft:block.tuff.fall",
    "minecraft:block.tuff_bricks.break",
    "minecraft:block.tuff_bricks.fall",
    "minecraft:block.tuff_bricks.hit",
    "minecraft:block.tuff_bricks.place",
    "minecraft:block.tuff_bricks.step",
    "minecraft:block.polished_tuff.break",
    "minecraft:block.polished_tuff.fall",
    "minecraft:block.polished_tuff.hit",
    "minecraft:block.polished_tuff.place",
    "minecraft:block.polished_tuff.step",
    "minecraft:entity.turtle.ambient_land",
    "minecraft:entity.turtle.death",
    "minecraft:entity.turtle.death_baby",
    "minecraft:entity.turtle.egg_break",
    "minecraft:entity.turtle.egg_crack",
    "minecraft:entity.turtle.egg_hatch",
    "minecraft:entity.turtle.hurt",
    "minecraft:entity.turtle.hurt_baby",
    "minecraft:entity.turtle.lay_egg",
    "minecraft:entity.turtle.shamble",
    "minecraft:entity.turtle.shamble_baby",
    "minecraft:entity.turtle.swim",
    "minecraft:ui.button.click",
    "minecraft:ui.loom.select_pattern",
    "minecraft:ui.loom.take_result",
    "minecraft:ui.cartography_table.take_result",
    "minecraft:ui.stonecutter.take_result",
    "minecraft:ui.stonecutter.select_recipe",
    "minecraft:ui.toast.challenge_complete",
    "minecraft:ui.toast.in",
    "minecraft:ui.toast.out",
    "minecraft:block.vault.activate",
    "minecraft:block.vault.ambient",
    "minecraft:block.vault.break",
    "minecraft:block.vault.close_shutter",
    "minecraft:block.vault.deactivate",
    "minecraft:block.vault.eject_item",
    "minecraft:block.vault.reject_rewarded_player",
    "minecraft:block.vault.fall",
    "minecraft:block.vault.hit",
    "minecraft:block.vault.insert_item",
    "minecraft:block.vault.insert_item_fail",
    "minecraft:block.vault.open_shutter",
    "minecraft:block.vault.place",
    "minecraft:block.vault.step",
    "minecraft:entity.vex.ambient",
    "minecraft:entity.vex.charge",
    "minecraft:entity.vex.death",
    "minecraft:entity.vex.hurt",
    "minecraft:entity.villager.ambient",
    "minecraft:entity.villager.celebrate",
    "minecraft:entity.villager.death",
    "minecraft:entity.villager.hurt",
    "minecraft:entity.villager.no",
    "minecraft:entity.villager.trade",
    "minecraft:entity.villager.yes",
    "minecraft:entity.villager.work_armorer",
    "minecraft:entity.villager.work_butcher",
    "minecraft:entity.villager.work_cartographer",
    "minecraft:entity.villager.work_cleric",
    "minecraft:entity.villager.work_farmer",
    "minecraft:entity.villager.work_fisherman",
    "minecraft:entity.villager.work_fletcher",
    "minecraft:entity.villager.work_leatherworker",
    "minecraft:entity.villager.work_librarian",
    "minecraft:entity.villager.work_mason",
    "minecraft:entity.villager.work_shepherd",
    "minecraft:entity.villager.work_toolsmith",
    "minecraft:entity.villager.work_weaponsmith",
    "minecraft:entity.vindicator.ambient",
    "minecraft:entity.vindicator.celebrate",
    "minecraft:entity.vindicator.death",
    "minecraft:entity.vindicator.hurt",
    "minecraft:block.vine.break",
    "minecraft:block.vine.fall",
    "minecraft:block.vine.hit",
    "minecraft:block.vine.place",
    "minecraft:block.vine.step",
    "minecraft:block.lily_pad.place",
    "minecraft:entity.wandering_trader.ambient",
    "minecraft:entity.wandering_trader.death",
    "minecraft:entity.wandering_trader.disappeared",
    "minecraft:entity.wandering_trader.drink_milk",
    "minecraft:entity.wandering_trader.drink_potion",
    "minecraft:entity.wandering_trader.hurt",
    "minecraft:entity.wandering_trader.no",
    "minecraft:entity.wandering_trader.reappeared",
    "minecraft:entity.wandering_trader.trade",
    "minecraft:entity.wandering_trader.yes",
    "minecraft:entity.warden.agitated",
    "minecraft:entity.warden.ambient",
    "minecraft:entity.warden.angry",
    "minecraft:entity.warden.attack_impact",
    "minecraft:entity.warden.death",
    "minecraft:entity.warden.dig",
    "minecraft:entity.warden.emerge",
    "minecraft:entity.warden.heartbeat",
    "minecraft:entity.warden.hurt",
    "minecraft:entity.warden.listening",
    "minecraft:entity.warden.listening_angry",
    "minecraft:entity.warden.nearby_close",
    "minecraft:entity.warden.nearby_closer",
    "minecraft:entity.warden.nearby_closest",
    "minecraft:entity.warden.roar",
    "minecraft:entity.warden.sniff",
    "minecraft:entity.warden.sonic_boom",
    "minecraft:entity.warden.sonic_charge",
    "minecraft:entity.warden.step",
    "minecraft:entity.warden.tendril_clicks",
    "minecraft:block.hanging_sign.waxed_interact_fail",
    "minecraft:block.sign.waxed_interact_fail",
    "minecraft:block.water.ambient",
    "minecraft:weather.end_flash",
    "minecraft:weather.rain",
    "minecraft:weather.rain.above",
    "minecraft:block.wet_grass.break",
    "minecraft:block.wet_grass.fall",
    "minecraft:block.wet_grass.hit",
    "minecraft:block.wet_grass.place",
    "minecraft:block.wet_grass.step",
    "minecraft:block.wet_sponge.break",
    "minecraft:block.wet_sponge.dries",
    "minecraft:block.wet_sponge.fall",
    "minecraft:block.wet_sponge.hit",
    "minecraft:block.wet_sponge.place",
    "minecraft:block.wet_sponge.step",
    "minecraft:entity.wind_charge.wind_burst",
    "minecraft:entity.wind_charge.throw",
    "minecraft:entity.witch.ambient",
    "minecraft:entity.witch.celebrate",
    "minecraft:entity.witch.death",
    "minecraft:entity.witch.drink",
    "minecraft:entity.witch.hurt",
    "minecraft:entity.witch.throw",
    "minecraft:entity.wither.ambient",
    "minecraft:entity.wither.break_block",
    "minecraft:entity.wither.death",
    "minecraft:entity.wither.hurt",
    "minecraft:entity.wither.shoot",
    "minecraft:entity.wither_skeleton.ambient",
    "minecraft:entity.wither_skeleton.death",
    "minecraft:entity.wither_skeleton.hurt",
    "minecraft:entity.wither_skeleton.step",
    "minecraft:entity.wither.spawn",
    "minecraft:item.wolf_armor.break",
    "minecraft:entity.baby_wolf.ambient",
    "minecraft:item.wolf_armor.crack",
    "minecraft:item.wolf_armor.damage",
    "minecraft:item.wolf_armor.repair",
    "minecraft:entity.baby_wolf.death",
    "minecraft:entity.baby_wolf.growl",
    "minecraft:entity.baby_wolf.hurt",
    "minecraft:entity.baby_wolf.pant",
    "minecraft:entity.wolf.shake",
    "minecraft:entity.wolf.step",
    "minecraft:entity.baby_wolf.step",
    "minecraft:entity.baby_wolf.whine",
    "minecraft:entity.wolf.ambient",
    "minecraft:entity.wolf.death",
    "minecraft:entity.wolf.growl",
    "minecraft:entity.wolf.hurt",
    "minecraft:entity.wolf.pant",
    "minecraft:entity.wolf.whine",
    "minecraft:entity.wolf_puglin.ambient",
    "minecraft:entity.wolf_puglin.death",
    "minecraft:entity.wolf_puglin.growl",
    "minecraft:entity.wolf_puglin.hurt",
    "minecraft:entity.wolf_puglin.pant",
    "minecraft:entity.wolf_puglin.whine",
    "minecraft:entity.wolf_sad.ambient",
    "minecraft:entity.wolf_sad.death",
    "minecraft:entity.wolf_sad.growl",
    "minecraft:entity.wolf_sad.hurt",
    "minecraft:entity.wolf_sad.pant",
    "minecraft:entity.wolf_sad.whine",
    "minecraft:entity.wolf_angry.ambient",
    "minecraft:entity.wolf_angry.death",
    "minecraft:entity.wolf_angry.growl",
    "minecraft:entity.wolf_angry.hurt",
    "minecraft:entity.wolf_angry.pant",
    "minecraft:entity.wolf_angry.whine",
    "minecraft:entity.wolf_grumpy.ambient",
    "minecraft:entity.wolf_grumpy.death",
    "minecraft:entity.wolf_grumpy.growl",
    "minecraft:entity.wolf_grumpy.hurt",
    "minecraft:entity.wolf_grumpy.pant",
    "minecraft:entity.wolf_grumpy.whine",
    "minecraft:entity.wolf_big.ambient",
    "minecraft:entity.wolf_big.death",
    "minecraft:entity.wolf_big.growl",
    "minecraft:entity.wolf_big.hurt",
    "minecraft:entity.wolf_big.pant",
    "minecraft:entity.wolf_big.whine",
    "minecraft:entity.wolf_cute.ambient",
    "minecraft:entity.wolf_cute.death",
    "minecraft:entity.wolf_cute.growl",
    "minecraft:entity.wolf_cute.hurt",
    "minecraft:entity.wolf_cute.pant",
    "minecraft:entity.wolf_cute.whine",
    "minecraft:block.wooden_door.close",
    "minecraft:block.wooden_door.open",
    "minecraft:block.wooden_trapdoor.close",
    "minecraft:block.wooden_trapdoor.open",
    "minecraft:block.wooden_button.click_off",
    "minecraft:block.wooden_button.click_on",
    "minecraft:block.wooden_pressure_plate.click_off",
    "minecraft:block.wooden_pressure_plate.click_on",
    "minecraft:block.wood.break",
    "minecraft:block.wood.fall",
    "minecraft:block.wood.hit",
    "minecraft:block.wood.place",
    "minecraft:block.wood.step",
    "minecraft:block.wool.break",
    "minecraft:block.wool.fall",
    "minecraft:block.wool.hit",
    "minecraft:block.wool.place",
    "minecraft:block.wool.step",
    "minecraft:entity.zoglin.ambient",
    "minecraft:entity.zoglin.angry",
    "minecraft:entity.zoglin.attack",
    "minecraft:entity.zoglin.death",
    "minecraft:entity.zoglin.hurt",
    "minecraft:entity.zoglin.step",
    "minecraft:entity.zombie.ambient",
    "minecraft:entity.zombie.attack_wooden_door",
    "minecraft:entity.zombie.attack_iron_door",
    "minecraft:entity.zombie.break_wooden_door",
    "minecraft:entity.zombie.converted_to_drowned",
    "minecraft:entity.zombie.death",
    "minecraft:entity.zombie.destroy_egg",
    "minecraft:entity.zombie_horse.ambient",
    "minecraft:entity.zombie_horse.angry",
    "minecraft:entity.zombie_horse.death",
    "minecraft:entity.zombie_horse.eat",
    "minecraft:entity.zombie_horse.hurt",
    "minecraft:entity.zombie.hurt",
    "minecraft:entity.zombie.infect",
    "minecraft:entity.zombie_nautilus.ambient",
    "minecraft:entity.zombie_nautilus.ambient_land",
    "minecraft:entity.zombie_nautilus.dash",
    "minecraft:entity.zombie_nautilus.dash_land",
    "minecraft:entity.zombie_nautilus.dash_ready",
    "minecraft:entity.zombie_nautilus.dash_ready_land",
    "minecraft:entity.zombie_nautilus.death",
    "minecraft:entity.zombie_nautilus.death_land",
    "minecraft:entity.zombie_nautilus.eat",
    "minecraft:entity.zombie_nautilus.hurt",
    "minecraft:entity.zombie_nautilus.hurt_land",
    "minecraft:entity.zombie_nautilus.swim",
    "minecraft:entity.zombified_piglin.ambient",
    "minecraft:entity.zombified_piglin.angry",
    "minecraft:entity.zombified_piglin.death",
    "minecraft:entity.zombified_piglin.hurt",
    "minecraft:entity.zombie.step",
    "minecraft:entity.zombie_villager.ambient",
    "minecraft:entity.zombie_villager.converted",
    "minecraft:entity.zombie_villager.cure",
    "minecraft:entity.zombie_villager.death",
    "minecraft:entity.zombie_villager.hurt",
    "minecraft:entity.zombie_villager.step",
    "minecraft:event.mob_effect.bad_omen",
    "minecraft:event.mob_effect.trial_omen",
    "minecraft:event.mob_effect.raid_omen",
    "minecraft:item.saddle.unequip",
    "minecraft:item.nautilus_saddle_underwater_equip",
    "minecraft:item.nautilus_saddle_equip",
}};

// ---------------------------------------------------------------------------
// 其余 77 个网络同步 DataComponent 共用编码/解码原语与实现
// ---------------------------------------------------------------------------

std::string_view stripMinecraftNs(std::string_view name) noexcept {
  if (name.starts_with("minecraft:"))
    name.remove_prefix(10);
  return name;
}

std::optional<float> tagAsFloat(const nbt::Tag &tag) {
  if (tag.isFloat() || tag.isDouble())
    return static_cast<float>(tag.asReal());
  if (tag.isInteger())
    return static_cast<float>(tag.asNumber());
  return std::nullopt;
}

std::optional<float> getFloatField(const nbt::Tag &compound,
                                   std::string_view key) {
  if (const nbt::Tag *f = nbt_util::getField(compound, key))
    return tagAsFloat(*f);
  return std::nullopt;
}

void writeWireNbtTag(Writer &w, const nbt::Tag &tag) {
  try {
    w.raw(nbt::writeNetworkAny(tag));
  } catch (const nbt::Error &error) {
    throw ProtocolError(error.what());
  }
}

void writeWireNbtCompound(Writer &w, const nbt::Tag &tag) {
  if (!tag.isCompound())
    throw ProtocolError("expected NBT compound");
  const Bytes bytes = nbt::writeNetwork(tag);
  w.raw(bytes);
}

bool readWireNbtTag(Reader &cr, nbt::Tag &out) {
  std::size_t consumed = 0;
  try {
    out = nbt::readNetworkAny(cr.data.subspan(cr.pos), &consumed);
  } catch (const nbt::Error &) {
    return false;
  } catch (const std::bad_alloc &) {
    return false;
  }
  cr.pos += consumed;
  return true;
}

bool readWireNbtCompound(Reader &cr, nbt::Tag &out) {
  return readWireNbtTag(cr, out) && out.isCompound();
}

bool readWireTextComponentTag(Reader &cr, nbt::Tag &out) {
  return readWireNbtTag(cr, out) &&
         (out.isString() || out.isCompound() || out.isList());
}

bool readUuidFromTag(const nbt::Tag &tag, std::int64_t &msb,
                     std::int64_t &lsb) {
  if (!tag.isIntArray() || tag.asInts().size() != 4)
    return false;
  const auto &a = tag.asInts();
  msb = (static_cast<std::int64_t>(a[0]) << 32) |
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(a[1]));
  lsb = (static_cast<std::int64_t>(a[2]) << 32) |
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(a[3]));
  return true;
}

nbt::Tag uuidToIntArrayTag(std::int64_t msb, std::int64_t lsb) {
  const auto uMsb = static_cast<std::uint64_t>(msb);
  const auto uLsb = static_cast<std::uint64_t>(lsb);
  return nbt::Tag::makeIntArray({
      static_cast<std::int32_t>(uMsb >> 32),
      static_cast<std::int32_t>(uMsb & 0xFFFFFFFFu),
      static_cast<std::int32_t>(uLsb >> 32),
      static_cast<std::int32_t>(uLsb & 0xFFFFFFFFu),
  });
}

template <std::size_t N>
int lookupStaticId(const std::array<std::string_view, N> &table,
                   std::string_view name) {
  if (name.empty())
    return -1;
  const std::string canon = canonicalIdStr(name);
  for (std::size_t i = 0; i < N; ++i) {
    if (table[i] == canon)
      return static_cast<int>(i);
  }
  return -1;
}

template <std::size_t N>
std::string_view lookupStaticName(const std::array<std::string_view, N> &table,
                                  int id) noexcept {
  if (id < 0 || static_cast<std::size_t>(id) >= N)
    return {};
  return table[static_cast<std::size_t>(id)];
}

struct EnumNameEntry {
  int id;
  std::string_view name;
};

template <std::size_t N>
int lookupEnumId(const std::array<EnumNameEntry, N> &table,
                 std::string_view name) noexcept {
  const std::string_view bare = stripMinecraftNs(name);
  for (const EnumNameEntry &e : table) {
    if (e.name == bare)
      return e.id;
  }
  return -1;
}

template <std::size_t N>
std::string_view lookupEnumName(const std::array<EnumNameEntry, N> &table,
                                int id) noexcept {
  for (const EnumNameEntry &e : table) {
    if (e.id == id)
      return e.name;
  }
  return {};
}

// ---- 静态枚举表（严格对齐 26.1 Java 源码） --------------------------------
constexpr std::array<EnumNameEntry, 4> kRarityEnum{{
    {0, "common"},
    {1, "uncommon"},
    {2, "rare"},
    {3, "epic"},
}};

constexpr std::array<EnumNameEntry, 16> kDyeColorEnum{{
    {0, "white"},
    {1, "orange"},
    {2, "magenta"},
    {3, "light_blue"},
    {4, "yellow"},
    {5, "lime"},
    {6, "pink"},
    {7, "gray"},
    {8, "light_gray"},
    {9, "cyan"},
    {10, "purple"},
    {11, "blue"},
    {12, "brown"},
    {13, "green"},
    {14, "red"},
    {15, "black"},
}};

constexpr std::array<EnumNameEntry, 8> kEquipmentSlotEnum{{
    {0, "mainhand"},
    {1, "feet"},
    {2, "legs"},
    {3, "chest"},
    {4, "head"},
    {5, "offhand"},
    {6, "body"},
    {7, "saddle"},
}};

constexpr std::array<EnumNameEntry, 11> kEquipmentSlotGroupEnum{{
    {0, "any"},
    {1, "mainhand"},
    {2, "offhand"},
    {3, "hand"},
    {4, "feet"},
    {5, "legs"},
    {6, "chest"},
    {7, "head"},
    {8, "armor"},
    {9, "body"},
    {10, "saddle"},
}};

constexpr std::array<EnumNameEntry, 3> kAttrOpEnum{{
    {0, "add_value"},
    {1, "add_multiplied_base"},
    {2, "add_multiplied_total"},
}};

constexpr std::array<EnumNameEntry, 12> kItemUseAnimEnum{{
    {0, "none"},
    {1, "eat"},
    {2, "drink"},
    {3, "block"},
    {4, "bow"},
    {5, "trident"},
    {6, "crossbow"},
    {7, "spyglass"},
    {8, "toot_horn"},
    {9, "brush"},
    {10, "bundle"},
    {11, "spear"},
}};

constexpr std::array<EnumNameEntry, 3> kSwingAnimEnum{{
    {0, "none"},
    {1, "whack"},
    {2, "stab"},
}};

constexpr std::array<EnumNameEntry, 2> kFoxVariantEnum{{
    {0, "red"},
    {1, "snow"},
}};

constexpr std::array<EnumNameEntry, 3> kSalmonSizeEnum{{
    {0, "small"},
    {1, "medium"},
    {2, "large"},
}};

constexpr std::array<EnumNameEntry, 5> kParrotVariantEnum{{
    {0, "red_blue"},
    {1, "blue"},
    {2, "green"},
    {3, "yellow_blue"},
    {4, "gray"},
}};

constexpr std::array<EnumNameEntry, 12> kTropicalFishPatternEnum{{
    {0, "kob"},
    {256, "sunstreak"},
    {512, "snooper"},
    {768, "dasher"},
    {1024, "brinely"},
    {1280, "spotty"},
    {1, "flopper"},
    {257, "stripey"},
    {513, "glitter"},
    {769, "blockfish"},
    {1025, "betty"},
    {1281, "clayfish"},
}};

constexpr std::array<EnumNameEntry, 2> kMooshroomVariantEnum{{
    {0, "red"},
    {1, "brown"},
}};

constexpr std::array<EnumNameEntry, 7> kRabbitVariantEnum{{
    {0, "brown"},
    {1, "white"},
    {2, "black"},
    {3, "white_splotched"},
    {4, "gold"},
    {5, "salt"},
    {99, "evil"},
}};

constexpr std::array<EnumNameEntry, 7> kHorseVariantEnum{{
    {0, "white"},
    {1, "creamy"},
    {2, "chestnut"},
    {3, "brown"},
    {4, "black"},
    {5, "gray"},
    {6, "dark_brown"},
}};

constexpr std::array<EnumNameEntry, 4> kLlamaVariantEnum{{
    {0, "creamy"},
    {1, "white"},
    {2, "brown"},
    {3, "gray"},
}};

constexpr std::array<EnumNameEntry, 5> kAxolotlVariantEnum{{
    {0, "lucy"},
    {1, "wild"},
    {2, "gold"},
    {3, "cyan"},
    {4, "blue"},
}};

// ---- 方块 / 实体 / 方块实体 / 音效表查询 ----------------------------------
const phmap::flat_hash_map<std::string_view, int> &blockIdMap() {
  static const phmap::flat_hash_map<std::string_view, int> m = [] {
    phmap::flat_hash_map<std::string_view, int> out;
    const auto &regs = blockRegistry();
    out.reserve(regs.size());
    for (std::size_t i = 0; i < regs.size(); ++i)
      out.emplace(regs[i].name, static_cast<int>(i));
    return out;
  }();
  return m;
}

int blockProtocolId(std::string_view name) {
  if (name.empty())
    return -1;
  const auto &m = blockIdMap();
  if (auto it = m.find(name); it != m.end())
    return it->second;
  if (name.find(':') == std::string_view::npos) {
    const std::string canon = "minecraft:" + std::string(name);
    if (auto it = m.find(canon); it != m.end())
      return it->second;
  }
  return -1;
}

std::string_view blockProtocolName(int id) {
  const auto &regs = blockRegistry();
  if (id < 0 || static_cast<std::size_t>(id) >= regs.size())
    return {};
  return regs[static_cast<std::size_t>(id)].name;
}

int entityTypeProtocolId(const Registry &registry, std::string_view name) {
  const int staticId = lookupStaticId(kEntityTypeNames, name);
  if (staticId >= 0) {
    try {
      return registry.entityTypeId(canonicalIdStr(name));
    } catch (const ProtocolError &) {
      return staticId;
    }
  }
  if (name.empty())
    return -1;
  try {
    return registry.entityTypeId(canonicalIdStr(name));
  } catch (const ProtocolError &) {
    return -1;
  }
}

std::string_view entityTypeProtocolName(int id) noexcept {
  return lookupStaticName(kEntityTypeNames, id);
}

int blockEntityTypeProtocolId(const Registry &registry, std::string_view name) {
  if (name.empty())
    return -1;
  const int rid = registry.blockEntityTypeId(canonicalIdStr(name));
  if (rid >= 0)
    return rid;
  return lookupStaticId(kBlockEntityTypeNames, name);
}

std::string_view blockEntityTypeProtocolName(int id) noexcept {
  return lookupStaticName(kBlockEntityTypeNames, id);
}

std::string_view soundEventProtocolName(int id) noexcept {
  return lookupStaticName(kSoundEventNames, id);
}

// ---- Holder<SoundEvent> ----------------------------------------------------
bool writeHolderSoundEvent(Writer &w, const Registry &registry,
                           const nbt::Tag &tag) {
  if (tag.isString()) {
    const std::string_view name = tag.asStringView();
    if (name.empty())
      return false;
    const int sid = registry.soundEventId(name);
    if (sid >= 0) {
      w.varInt(sid + 1);
      return true;
    }
    w.varInt(0);
    w.string(canonicalIdStr(name));
    w.bool_(false);
    return true;
  }
  if (tag.isCompound()) {
    const auto soundId = nbt_util::getString(tag, "sound_id");
    if (!soundId || soundId->empty())
      return false;
    const auto range = getFloatField(tag, "range");
    w.varInt(0);
    w.string(canonicalIdStr(*soundId));
    w.bool_(range.has_value());
    if (range)
      w.f32(*range);
    return true;
  }
  return false;
}

bool readHolderSoundEvent(Reader &cr, nbt::Tag &out, bool &hasUnsupported) {
  const int idPlusOne = cr.varInt();
  if (idPlusOne > 0) {
    const std::string_view name = soundEventProtocolName(idPlusOne - 1);
    if (name.empty()) {
      hasUnsupported = true;
      return false;
    }
    out = nbt_util::strTag(name);
    return true;
  }
  if (idPlusOne == 0) {
    const std::string loc = cr.string();
    if (loc.empty()) {
      hasUnsupported = true;
      return false;
    }
    const bool hasRange = cr.bool_();
    float range = 0.0f;
    if (hasRange) {
      range = cr.f32();
      if (!std::isfinite(range)) {
        hasUnsupported = true;
        return false;
      }
    }
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "sound_id", nbt_util::strTag(canonicalIdStr(loc)));
    if (hasRange)
      nbt_util::putTag(c, "range", nbt_util::floatTag(range));
    out = std::move(c);
    return true;
  }
  hasUnsupported = true;
  return false;
}

// ---- 61: instrument --------------------------------------------------------
void encodeInstrumentWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  Writer w;
  if (const auto it = c.extraComponents.find("minecraft:instrument");
      it != c.extraComponents.end() && it->second.isCompound()) {
    const nbt::Tag &instrument = it->second;
    const auto *sound = instrument.get("sound_event");
    const auto duration = getFloatField(instrument, "use_duration");
    const auto range = getFloatField(instrument, "range");
    const auto *description = instrument.get("description");
    if (!sound || !duration || !range || !description ||
        !std::isfinite(*duration) || !std::isfinite(*range))
      return;
    w.varInt(0);
    if (!writeHolderSoundEvent(w, registry, *sound))
      return;
    w.f32(*duration);
    w.f32(*range);
    writeWireNbtTag(w, *description);
  } else {
    if (!c.instrumentId || c.instrumentId->empty())
      return;
    const int id = registry.instrumentId(*c.instrumentId);
    if (id < 0)
      return;
    w.varInt(id + 1);
  }
  out.emplace_back(61, std::move(w));
}

void decodeInstrumentWire(Reader &cr, const Registry &registry,
                          ItemComponentData &out, bool &hasUnsupported, int) {
  const int idPlusOne = cr.varInt();
  if (idPlusOne != 0) {
    if (idPlusOne > 0) {
      std::string name = registry.instrumentName(idPlusOne - 1);
      if (!name.empty()) {
        out.instrumentId = std::move(name);
        return;
      }
    }
    hasUnsupported = true;
    return;
  }

  nbt::Tag sound;
  if (!readHolderSoundEvent(cr, sound, hasUnsupported))
    return;
  const float duration = cr.f32();
  const float range = cr.f32();
  nbt::Tag description;
  if (!std::isfinite(duration) || !std::isfinite(range) ||
      !readWireTextComponentTag(cr, description)) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag instrument = nbt_util::compoundTag();
  nbt_util::putTag(instrument, "sound_event", std::move(sound));
  nbt_util::putTag(instrument, "use_duration", nbt_util::floatTag(duration));
  nbt_util::putTag(instrument, "range", nbt_util::floatTag(range));
  nbt_util::putTag(instrument, "description", std::move(description));
  out.extraComponents["minecraft:instrument"] = std::move(instrument);
}

// ---- HolderSet<T> ----------------------------------------------------------
template <typename LookupIdFn>
bool writeHolderSet(Writer &w, const nbt::Tag &tag, LookupIdFn &&lookupId) {
  if (tag.isString()) {
    const std::string_view s = tag.asStringView();
    if (s.empty())
      return false;
    if (s.starts_with('#')) {
      if (s.size() <= 1)
        return false;
      w.varInt(0);
      w.string(canonicalIdStr(s.substr(1)));
      return true;
    }
    const int id = lookupId(s);
    if (id < 0)
      return false;
    w.varInt(2);
    w.varInt(id);
    return true;
  }
  if (tag.isList()) {
    std::vector<int> ids;
    ids.reserve(tag.asList().size());
    for (const nbt::Tag &el : tag.asList()) {
      if (!el.isString())
        return false;
      const int id = lookupId(el.asStringView());
      if (id < 0)
        return false;
      ids.push_back(id);
    }
    writeWireCount(w, ids.size() + 1);
    for (int id : ids)
      w.varInt(id);
    return true;
  }
  return false;
}

template <typename LookupNameFn>
bool readHolderSet(Reader &cr, nbt::Tag &out, bool &hasUnsupported,
                   LookupNameFn &&lookupName) {
  const int raw = cr.varInt();
  if (raw == 0) {
    const std::string tagName = cr.string();
    if (tagName.empty()) {
      hasUnsupported = true;
      return false;
    }
    out = nbt_util::strTag("#" + canonicalIdStr(tagName));
    return true;
  }
  if (raw > 0) {
    const int count = raw - 1;
    if (!fitsWireCollection(cr, count)) {
      hasUnsupported = true;
      return false;
    }
    std::vector<nbt::Tag> elems;
    elems.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
      const int id = cr.varInt();
      const std::string_view name = lookupName(id);
      if (name.empty()) {
        hasUnsupported = true;
        return false;
      }
      elems.push_back(nbt_util::strTag(canonicalIdStr(name)));
    }
    out = nbt::Tag::makeList(8, std::move(elems));
    return true;
  }
  hasUnsupported = true;
  return false;
}

// ---- ConsumeEffect ---------------------------------------------------------
bool writeConsumeEffectList(Writer &w, const Registry &registry,
                            const nbt::Tag &listTag) {
  if (!listTag.isList())
    return false;
  const auto &list = listTag.asList();
  Writer buf;
  writeWireCount(buf, list.size());
  for (const nbt::Tag &entry : list) {
    if (!entry.isCompound())
      return false;
    const auto typeName = nbt_util::getString(entry, "type");
    if (!typeName)
      return false;
    const int typeId = lookupStaticId(kConsumeEffectTypeNames, *typeName);
    if (typeId < 0)
      return false;
    buf.varInt(typeId);
    switch (typeId) {
    case 0: { // apply_effects
      const nbt::Tag *effs = nbt_util::getField(entry, "effects");
      if (!effs || !effs->isList())
        return false;
      writeWireCount(buf, effs->asList().size());
      for (const nbt::Tag &et : effs->asList()) {
        auto decoded = codec::NbtCodec<MobEffectInstance>::decode(et);
        if (!decoded)
          return false;
        buf.varInt(mobEffectRegistryId(decoded.value().effect));
        writeMobEffectDetails(buf, decoded.value());
      }
      const float prob = getFloatField(entry, "probability").value_or(1.0f);
      buf.f32(prob);
      break;
    }
    case 1: { // remove_effects
      const nbt::Tag *effs = nbt_util::getField(entry, "effects");
      if (!effs)
        return false;
      if (!writeHolderSet(buf, *effs, [](std::string_view n) -> int {
            auto id = mobEffectIdFromName(n);
            return id ? mobEffectRegistryId(*id) : -1;
          }))
        return false;
      break;
    }
    case 2: // clear_all_effects
      break;
    case 3: { // teleport_randomly
      const float diam = getFloatField(entry, "diameter").value_or(16.0f);
      buf.f32(diam);
      break;
    }
    case 4: { // play_sound
      const nbt::Tag *snd = nbt_util::getField(entry, "sound");
      if (!snd || !writeHolderSoundEvent(buf, registry, *snd))
        return false;
      break;
    }
    default:
      return false;
    }
  }
  w.raw(buf.data);
  return true;
}

bool readConsumeEffectList(Reader &cr, const Registry &, nbt::Tag &outList,
                           bool &hasUnsupported) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n)) {
    hasUnsupported = true;
    return false;
  }
  std::vector<nbt::Tag> entries;
  entries.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    const int typeId = cr.varInt();
    const std::string_view typeName =
        lookupStaticName(kConsumeEffectTypeNames, typeId);
    if (typeName.empty()) {
      hasUnsupported = true;
      return false;
    }
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "type", nbt_util::strTag(typeName));
    switch (typeId) {
    case 0: { // apply_effects
      const int effCount = cr.varInt();
      if (!fitsWireCollection(cr, effCount, 7)) {
        hasUnsupported = true;
        return false;
      }
      std::vector<nbt::Tag> effList;
      effList.reserve(static_cast<std::size_t>(effCount));
      for (int j = 0; j < effCount; ++j) {
        const auto eid = mobEffectByRegistryId(cr.varInt());
        if (!eid) {
          hasUnsupported = true;
          return false;
        }
        auto inst = readMobEffectDetails(cr, *eid, 0, hasUnsupported);
        if (!inst)
          return false;
        effList.push_back(codec::NbtCodec<MobEffectInstance>::encode(*inst));
      }
      const float prob = cr.f32();
      if (!std::isfinite(prob)) {
        hasUnsupported = true;
        return false;
      }
      nbt_util::putTag(entry, "effects",
                       nbt::Tag::makeList(10, std::move(effList)));
      nbt_util::putTag(entry, "probability", nbt_util::floatTag(prob));
      break;
    }
    case 1: { // remove_effects
      nbt::Tag effSet;
      if (!readHolderSet(cr, effSet, hasUnsupported, [](int id) -> std::string_view {
            auto eid = mobEffectByRegistryId(id);
            return eid ? mobEffectDef(*eid).name : std::string_view{};
          }))
        return false;
      nbt_util::putTag(entry, "effects", std::move(effSet));
      break;
    }
    case 2: // clear_all_effects
      break;
    case 3: { // teleport_randomly
      const float diam = cr.f32();
      if (!std::isfinite(diam)) {
        hasUnsupported = true;
        return false;
      }
      nbt_util::putTag(entry, "diameter", nbt_util::floatTag(diam));
      break;
    }
    case 4: { // play_sound
      nbt::Tag snd;
      if (!readHolderSoundEvent(cr, snd, hasUnsupported))
        return false;
      nbt_util::putTag(entry, "sound", std::move(snd));
      break;
    }
    default:
      hasUnsupported = true;
      return false;
    }
    entries.push_back(std::move(entry));
  }
  outList = nbt::Tag::makeList(10, std::move(entries));
  return true;
}

// ---- TypedEntityData<IdType> -----------------------------------------------
template <typename LookupIdFn>
bool writeTypedEntityData(Writer &w, const nbt::Tag &tag, LookupIdFn &&lookupId) {
  if (!tag.isCompound())
    return false;
  const auto idStr = nbt_util::getString(tag, "id");
  if (!idStr)
    return false;
  const int typeId = lookupId(*idStr);
  if (typeId < 0)
    return false;
  nbt::Tag withoutId = nbt_util::compoundTag();
  for (const auto &[k, v] : tag.asCompound()) {
    if (k != "id")
      nbt_util::putTag(withoutId, k, v);
  }
  w.varInt(typeId);
  writeWireNbtCompound(w, withoutId);
  return true;
}

template <typename LookupNameFn>
bool readTypedEntityData(Reader &cr, nbt::Tag &out, bool &hasUnsupported,
                         LookupNameFn &&lookupName) {
  const int typeId = cr.varInt();
  const std::string_view typeName = lookupName(typeId);
  if (typeName.empty()) {
    hasUnsupported = true;
    return false;
  }
  if (!readWireNbtCompound(cr, out)) {
    hasUnsupported = true;
    return false;
  }
  nbt_util::putTag(out, "id", nbt_util::strTag(typeName));
  return true;
}

// ---- 通用 extraComponents 模板编码器/解码器 --------------------------------
template <std::size_t N>
void encodeEnumExtra(const ItemComponentData &c, int compId,
                     std::string_view key,
                     const std::array<EnumNameEntry, N> &enumTable,
                     std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find(std::string(key));
  if (it == c.extraComponents.end())
    return;
  int id = -1;
  if (it->second.isString()) {
    id = lookupEnumId(enumTable, it->second.asStringView());
  } else if (it->second.isInteger()) {
    const int cand = static_cast<int>(it->second.asNumber());
    if (!lookupEnumName(enumTable, cand).empty())
      id = cand;
  }
  if (id < 0)
    return;
  Writer w;
  w.varInt(id);
  out.emplace_back(compId, std::move(w));
}

template <std::size_t N>
void decodeEnumExtra(Reader &cr, ItemComponentData &out, std::string_view key,
                     const std::array<EnumNameEntry, N> &enumTable,
                     bool &hasUnsupported) {
  const int id = cr.varInt();
  const std::string_view name = lookupEnumName(enumTable, id);
  if (name.empty()) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents[std::string(key)] = nbt_util::strTag(name);
}

template <std::size_t N>
void encodeRegistryRefExtra(const ItemComponentData &c, int compId,
                            std::string_view key,
                            const std::array<std::string_view, N> &regTable,
                            std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find(std::string(key));
  if (it == c.extraComponents.end() || !it->second.isString())
    return;
  const int id = lookupStaticId(regTable, it->second.asStringView());
  if (id < 0)
    return;
  Writer w;
  w.varInt(id);
  out.emplace_back(compId, std::move(w));
}

template <std::size_t N>
void decodeRegistryRefExtra(Reader &cr, ItemComponentData &out,
                            std::string_view key,
                            const std::array<std::string_view, N> &regTable,
                            bool &hasUnsupported) {
  const int id = cr.varInt();
  const std::string_view name = lookupStaticName(regTable, id);
  if (name.empty()) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents[std::string(key)] = nbt_util::strTag(name);
}

// ---- 5: use_effects --------------------------------------------------------
void encodeUseEffectsWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:use_effects");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const bool canSprint =
      nbt_util::getBool(it->second, "can_sprint").value_or(false);
  const bool interactVib =
      nbt_util::getBool(it->second, "interact_vibrations").value_or(true);
  const float speedMult =
      getFloatField(it->second, "speed_multiplier").value_or(0.2f);
  if (!std::isfinite(speedMult))
    return;
  Writer w;
  w.bool_(canSprint);
  w.bool_(interactVib);
  w.f32(speedMult);
  out.emplace_back(5, std::move(w));
}
void decodeUseEffectsWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  const bool canSprint = cr.bool_();
  const bool interactVib = cr.bool_();
  const float speedMult = cr.f32();
  if (!std::isfinite(speedMult)) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "can_sprint", nbt_util::byteTag(canSprint ? 1 : 0));
  nbt_util::putTag(tag, "interact_vibrations",
                   nbt_util::byteTag(interactVib ? 1 : 0));
  nbt_util::putTag(tag, "speed_multiplier", nbt_util::floatTag(speedMult));
  out.extraComponents["minecraft:use_effects"] = std::move(tag);
}

// ---- 7: minimum_attack_charge ----------------------------------------------
void encodeMinAttackChargeWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:minimum_attack_charge");
  if (it == c.extraComponents.end())
    return;
  const auto v = tagAsFloat(it->second);
  if (!v || !std::isfinite(*v))
    return;
  Writer w;
  w.f32(*v);
  out.emplace_back(7, std::move(w));
}
void decodeMinAttackChargeWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  const float v = cr.f32();
  if (!std::isfinite(v) || v < 0.0f || v > 1.0f) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:minimum_attack_charge"] =
      nbt_util::floatTag(v);
}

// ---- 8: damage_type --------------------------------------------------------
void encodeDamageTypeWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 8, "minecraft:damage_type", kDamageTypeNames, out);
}
void decodeDamageTypeWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  decodeRegistryRefExtra(cr, out, "minecraft:damage_type", kDamageTypeNames,
                         hasUnsupported);
}

// ---- 10: item_model --------------------------------------------------------
void encodeItemModelWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:item_model");
  if (it == c.extraComponents.end() || !it->second.isString() ||
      it->second.asStringView().empty())
    return;
  Writer w;
  w.string(canonicalIdStr(it->second.asStringView()));
  out.emplace_back(10, std::move(w));
}
void decodeItemModelWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &hasUnsupported, int) {
  const std::string s = cr.string();
  if (s.empty()) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:item_model"] =
      nbt_util::strTag(canonicalIdStr(s));
}

// ---- 11: lore --------------------------------------------------------------
nbt::Tag makeLoreListTag(std::vector<nbt::Tag> elems) {
  if (elems.empty())
    return nbt::Tag::makeList(8);
  const std::uint8_t firstType = elems.front().type();
  bool uniform = firstType != 0;
  for (const auto &el : elems) {
    if (el.type() != firstType) {
      uniform = false;
      break;
    }
  }
  if (uniform)
    return nbt::Tag::makeList(firstType, std::move(elems));
  std::vector<nbt::Tag> wrapped;
  wrapped.reserve(elems.size());
  for (auto &el : elems) {
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "", std::move(el));
    wrapped.push_back(std::move(c));
  }
  return nbt::Tag::makeList(10, std::move(wrapped));
}

void encodeLoreWire(const Registry &, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:lore");
  if (it == c.extraComponents.end() || !it->second.isList())
    return;
  const auto &list = it->second.asList();
  Writer w;
  writeWireCount(w, list.size(), 256);
  for (const nbt::Tag &el : list) {
    if (el.isCompound() && el.asCompound().size() == 1) {
      if (const nbt::Tag *inner = el.get("")) {
        writeWireNbtTag(w, *inner);
        continue;
      }
    }
    writeWireNbtTag(w, el);
  }
  out.emplace_back(11, std::move(w));
}
void decodeLoreWire(Reader &cr, const Registry &, ItemComponentData &out,
                    bool &hasUnsupported, int) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n) || n > 256) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> elems;
  elems.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    nbt::Tag line;
    if (!readWireTextComponentTag(cr, line)) {
      hasUnsupported = true;
      return;
    }
    elems.push_back(std::move(line));
  }
  out.extraComponents["minecraft:lore"] = makeLoreListTag(std::move(elems));
}

// ---- 12: rarity ------------------------------------------------------------
void encodeRarityWire(const Registry &, const ItemComponentData &c,
                      std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 12, "minecraft:rarity", kRarityEnum, out);
}
void decodeRarityWire(Reader &cr, const Registry &, ItemComponentData &out,
                      bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:rarity", kRarityEnum, hasUnsupported);
}

// ---- 14 / 15: can_place_on / can_break (AdventureModePredicate) ------------
// 前向声明：DataComponentExactPredicate 需回调单条组件编解码表。
bool decodeSingleWireComponent(int compId, Reader &cr, const Registry &registry,
                               ItemComponentData &compData,
                               bool &hasUnsupportedComponent, int depth);

bool encodeSingleExactComponentTag(const Registry &registry,
                                   const std::string &rawName,
                                   const nbt::Tag &val, int &outCid,
                                   Writer &outPayload, int depth) {
  const std::string key = canonicalIdStr(rawName);
  const auto cid = dataComponentIdByName(key);
  if (!cid)
    return false;
  if (depth >= kMaxComponentDepth)
    throw ProtocolError("item component nesting exceeds maximum depth");
  outCid = *cid;

  nbt::Tag fakeStack = nbt_util::compoundTag();
  nbt_util::putTag(fakeStack, "id", nbt_util::strTag("minecraft:stone"));
  nbt_util::putTag(fakeStack, "count", nbt_util::int32Tag(1));
  nbt::Tag comps = nbt_util::compoundTag();
  nbt_util::putTag(comps, key, val);
  nbt_util::putTag(fakeStack, "components", std::move(comps));
  auto decoded = codec::NbtCodec<ItemStack>::decode(fakeStack);
  if (!decoded)
    return false;

  if (decoded.value().components) {
    std::vector<std::pair<int, Writer>> encoded;
    encodeItemComponentsAtDepth(registry, *decoded.value().components, encoded,
                                depth + 1);
    for (auto &[eid, ew] : encoded) {
      if (eid == *cid) {
        outPayload = std::move(ew);
        return true;
      }
    }
  }
  // 处理默认值在 ItemStack 上常被省略但精确谓词可能显式指定的空/零值情况。
  if (*cid == 3 && val.isInteger() && val.asNumber() == 0) {
    outPayload.varInt(0);
    return true;
  }
  if (*cid == 13 || *cid == 42 || *cid == 49 || *cid == 50 || *cid == 75 ||
      *cid == 76) {
    outPayload.varInt(0);
    return true;
  }
  if (*cid == 51) {
    outPayload.bool_(false);
    outPayload.bool_(false);
    outPayload.varInt(0);
    outPayload.bool_(false);
    return true;
  }
  if (*cid == 54) {
    outPayload.varInt(0);
    return true;
  }
  return false;
}

bool decodeSingleExactComponentTag(Reader &cr, const Registry &registry,
                                   int cid, nbt::Tag &exactCompound,
                                   bool &hasUnsupported, int depth) {
  const std::string_view cname = dataComponentNameById(cid);
  if (cname.empty() || depth >= kMaxComponentDepth) {
    hasUnsupported = true;
    return false;
  }
  ItemComponentData tmp;
  if (!decodeSingleWireComponent(cid, cr, registry, tmp, hasUnsupported,
                                 depth + 1) ||
      hasUnsupported) {
    hasUnsupported = true;
    return false;
  }
  const ItemStack fake =
      withItemComponents(itemStack("minecraft:stone", 1), tmp);
  const nbt::Tag nbt =
      codec::NbtCodec<ItemStack>::encode(fake, ItemStackNbtOptions{true});
  const nbt::Tag *comps = nbt_util::getField(nbt, "components");
  if (comps && comps->isCompound()) {
    if (const nbt::Tag *v = comps->get(cname)) {
      nbt_util::putTag(exactCompound, std::string(cname), *v);
      return true;
    }
  }
  // 还原可能因默认/空值未进入 `components` 的组件。
  if (cid == 3) {
    nbt_util::putTag(exactCompound, std::string(cname),
                     nbt_util::int32Tag(tmp.damage));
    return true;
  }
  if (cid == 13 || cid == 42 || cid == 51 || cid == 76) {
    nbt_util::putTag(exactCompound, std::string(cname),
                     nbt_util::compoundTag());
    return true;
  }
  if (cid == 49 || cid == 50 || cid == 75) {
    nbt_util::putTag(exactCompound, std::string(cname), nbt::Tag::makeList(10));
    return true;
  }
  if (cid == 54) {
    nbt::Tag wb = nbt_util::compoundTag();
    nbt_util::putTag(wb, "pages", nbt::Tag::makeList(10));
    nbt_util::putTag(exactCompound, std::string(cname), std::move(wb));
    return true;
  }
  hasUnsupported = true;
  return false;
}

bool writeBlockPredicate(Writer &w, const Registry &registry,
                         const nbt::Tag &pred, int depth) {
  if (!pred.isCompound())
    return false;
  Writer buf;
  // 1. Optional<HolderSet<Block>> blocks
  const nbt::Tag *blocksTag = nbt_util::getField(pred, "blocks");
  buf.bool_(blocksTag != nullptr);
  if (blocksTag && !writeHolderSet(buf, *blocksTag, blockProtocolId))
    return false;

  // 2. Optional<StatePropertiesPredicate> state
  const nbt::Tag *stateTag = nbt_util::getField(pred, "state");
  buf.bool_(stateTag != nullptr);
  if (stateTag) {
    if (!stateTag->isCompound())
      return false;
    const auto &props = stateTag->asCompound();
    writeWireCount(buf, props.size());
    for (const auto &[pname, pval] : props) {
      buf.string(pname);
      if (pval.isString()) {
        buf.bool_(true); // ExactMatcher
        buf.string(pval.asStringView());
      } else if (pval.isCompound()) {
        buf.bool_(false); // RangedMatcher
        const auto mn = nbt_util::getString(pval, "min");
        const auto mx = nbt_util::getString(pval, "max");
        buf.bool_(mn.has_value());
        if (mn)
          buf.string(*mn);
        buf.bool_(mx.has_value());
        if (mx)
          buf.string(*mx);
      } else {
        return false;
      }
    }
  }

  // 3. Optional<NbtPredicate> nbt
  const nbt::Tag *nbtTag = nbt_util::getField(pred, "nbt");
  buf.bool_(nbtTag != nullptr);
  if (nbtTag) {
    if (!nbtTag->isCompound())
      return false;
    writeWireNbtCompound(buf, *nbtTag);
  }

  // 4. DataComponentMatchers: exact + partial
  const nbt::Tag *exactTag = nbt_util::getField(pred, "components");
  if (exactTag) {
    if (!exactTag->isCompound())
      return false;
    std::vector<std::pair<int, Writer>> exactPairs;
    for (const auto &[ek, ev] : exactTag->asCompound()) {
      int cid = -1;
      Writer payload;
      if (!encodeSingleExactComponentTag(registry, ek, ev, cid, payload, depth))
        return false;
      exactPairs.emplace_back(cid, std::move(payload));
    }
    writeWireCount(buf, exactPairs.size());
    for (const auto &[cid, pw] : exactPairs) {
      buf.varInt(cid);
      buf.raw(pw.data);
    }
  } else {
    buf.varInt(0);
  }

  const nbt::Tag *partialTag = nbt_util::getField(pred, "predicates");
  if (partialTag) {
    if (!partialTag->isCompound())
      return false;
    const auto &pmap = partialTag->asCompound();
    writeWireCount(buf, pmap.size(), 64);
    for (const auto &[pk, pv] : pmap) {
      const int predTypeId =
          lookupStaticId(kDataComponentPredicateTypeNames, pk);
      if (predTypeId >= 0) {
        buf.bool_(true);
        buf.varInt(predTypeId);
        writeWireNbtTag(buf, pv);
      } else {
        const auto compId = dataComponentIdByName(pk);
        if (!compId)
          return false;
        buf.bool_(false);
        buf.varInt(*compId);
        writeWireNbtTag(buf, pv);
      }
    }
  } else {
    buf.varInt(0);
  }

  w.raw(buf.data);
  return true;
}

bool readBlockPredicate(Reader &cr, const Registry &registry, nbt::Tag &out,
                        bool &hasUnsupported, int depth) {
  if (depth > kMaxComponentDepth) {
    hasUnsupported = true;
    return false;
  }
  out = nbt_util::compoundTag();

  // 1. blocks
  if (cr.bool_()) {
    nbt::Tag blocksTag;
    if (!readHolderSet(cr, blocksTag, hasUnsupported, blockProtocolName))
      return false;
    nbt_util::putTag(out, "blocks", std::move(blocksTag));
  }

  // 2. state
  if (cr.bool_()) {
    const int propCount = cr.varInt();
    if (!fitsWireCollection(cr, propCount, 3)) {
      hasUnsupported = true;
      return false;
    }
    nbt::Tag stateTag = nbt_util::compoundTag();
    for (int i = 0; i < propCount; ++i) {
      const std::string pname = cr.string();
      if (cr.bool_()) {
        nbt_util::putTag(stateTag, pname, nbt_util::strTag(cr.string()));
      } else {
        nbt::Tag rng = nbt_util::compoundTag();
        if (cr.bool_())
          nbt_util::putTag(rng, "min", nbt_util::strTag(cr.string()));
        if (cr.bool_())
          nbt_util::putTag(rng, "max", nbt_util::strTag(cr.string()));
        nbt_util::putTag(stateTag, pname, std::move(rng));
      }
    }
    nbt_util::putTag(out, "state", std::move(stateTag));
  }

  // 3. nbt
  if (cr.bool_()) {
    nbt::Tag nbtTag;
    if (!readWireNbtCompound(cr, nbtTag)) {
      hasUnsupported = true;
      return false;
    }
    nbt_util::putTag(out, "nbt", std::move(nbtTag));
  }

  // 4. exact components
  const int exactCount = cr.varInt();
  if (!fitsWireCollection(cr, exactCount)) {
    hasUnsupported = true;
    return false;
  }
  if (exactCount > 0) {
    nbt::Tag exactCompound = nbt_util::compoundTag();
    for (int i = 0; i < exactCount; ++i) {
      const int cid = cr.varInt();
      if (!decodeSingleExactComponentTag(cr, registry, cid, exactCompound,
                                         hasUnsupported, depth))
        return false;
    }
    nbt_util::putTag(out, "components", std::move(exactCompound));
  }

  // 5. partial predicates
  const int partialCount = cr.varInt();
  if (!fitsWireCollection(cr, partialCount) || partialCount > 64) {
    hasUnsupported = true;
    return false;
  }
  if (partialCount > 0) {
    nbt::Tag partialCompound = nbt_util::compoundTag();
    for (int i = 0; i < partialCount; ++i) {
      const bool isConcrete = cr.bool_();
      const int id = cr.varInt();
      const std::string_view name =
          isConcrete ? lookupStaticName(kDataComponentPredicateTypeNames, id)
                     : dataComponentNameById(id);
      if (name.empty()) {
        hasUnsupported = true;
        return false;
      }
      nbt::Tag val;
      if (!readWireNbtTag(cr, val)) {
        hasUnsupported = true;
        return false;
      }
      nbt_util::putTag(partialCompound, std::string(name), std::move(val));
    }
    nbt_util::putTag(out, "predicates", std::move(partialCompound));
  }

  return true;
}

void encodeAdventurePredicateWire(const Registry &registry,
                                  const ItemComponentData &c, int compId,
                                  std::string_view key,
                                  std::vector<std::pair<int, Writer>> &out,
                                  int depth) {
  const auto it = c.extraComponents.find(std::string(key));
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (it->second.isCompound()) {
    w.varInt(1);
    if (!writeBlockPredicate(w, registry, it->second, depth))
      return;
  } else if (it->second.isList()) {
    const auto &list = it->second.asList();
    writeWireCount(w, list.size());
    for (const nbt::Tag &el : list) {
      if (!writeBlockPredicate(w, registry, el, depth))
        return;
    }
  } else {
    return;
  }
  out.emplace_back(compId, std::move(w));
}

void decodeAdventurePredicateWire(Reader &cr, const Registry &registry,
                                  ItemComponentData &out, std::string_view key,
                                  bool &hasUnsupported, int depth) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n, 5)) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> preds;
  preds.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    nbt::Tag p;
    if (!readBlockPredicate(cr, registry, p, hasUnsupported, depth))
      return;
    preds.push_back(std::move(p));
  }
  out.extraComponents[std::string(key)] =
      nbt::Tag::makeList(10, std::move(preds));
}

void encodeCanPlaceOnWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out, int depth) {
  encodeAdventurePredicateWire(registry, c, 14, "minecraft:can_place_on", out, depth);
}
void decodeCanPlaceOnWire(Reader &cr, const Registry &registry,
                          ItemComponentData &out, bool &hasUnsupported,
                          int depth) {
  decodeAdventurePredicateWire(cr, registry, out, "minecraft:can_place_on",
                               hasUnsupported, depth);
}

void encodeCanBreakWire(const Registry &registry, const ItemComponentData &c,
                        std::vector<std::pair<int, Writer>> &out, int depth) {
  encodeAdventurePredicateWire(registry, c, 15, "minecraft:can_break", out, depth);
}
void decodeCanBreakWire(Reader &cr, const Registry &registry,
                        ItemComponentData &out, bool &hasUnsupported,
                        int depth) {
  decodeAdventurePredicateWire(cr, registry, out, "minecraft:can_break",
                               hasUnsupported, depth);
}

// ---- 16: attribute_modifiers -----------------------------------------------
void encodeAttributeModifiersWire(const Registry &, const ItemComponentData &c,
                                  std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:attribute_modifiers");
  if (it == c.extraComponents.end())
    return;
  const nbt::Tag *listTag = nullptr;
  if (it->second.isList()) {
    listTag = &it->second;
  } else if (it->second.isCompound()) {
    listTag = nbt_util::getField(it->second, "modifiers");
    if (!listTag || !listTag->isList())
      return;
  } else {
    return;
  }
  const auto &list = listTag->asList();
  Writer w;
  writeWireCount(w, list.size());
  for (const nbt::Tag &entry : list) {
    if (!entry.isCompound())
      return;
    const auto attrStr = nbt_util::getString(entry, "type");
    const auto modIdStr = nbt_util::getString(entry, "id");
    const auto amount = nbt_util::getReal(entry, "amount");
    const auto opStr = nbt_util::getString(entry, "operation");
    if (!attrStr || !modIdStr || modIdStr->empty() || !amount ||
        !std::isfinite(*amount) || !opStr)
      return;
    const int attrId = lookupStaticId(kAttributeNames, *attrStr);
    const int opId = lookupEnumId(kAttrOpEnum, *opStr);
    const std::string_view slotStr =
        nbt_util::getString(entry, "slot").value_or("any");
    const int slotId = lookupEnumId(kEquipmentSlotGroupEnum, slotStr);
    if (attrId < 0 || opId < 0 || slotId < 0)
      return;

    int dispType = 0;
    const nbt::Tag *dispValue = nullptr;
    if (const nbt::Tag *dispTag = nbt_util::getField(entry, "display")) {
      if (!dispTag->isCompound())
        return;
      const std::string_view dt =
          nbt_util::getString(*dispTag, "type").value_or("default");
      if (dt == "default")
        dispType = 0;
      else if (dt == "hidden")
        dispType = 1;
      else if (dt == "override") {
        dispType = 2;
        dispValue = nbt_util::getField(*dispTag, "value");
        if (!dispValue)
          return;
      } else {
        return;
      }
    }

    w.varInt(attrId);
    w.string(canonicalIdStr(*modIdStr));
    w.f64(*amount);
    w.varInt(opId);
    w.varInt(slotId);
    w.varInt(dispType);
    if (dispType == 2)
      writeWireNbtTag(w, *dispValue);
  }
  out.emplace_back(16, std::move(w));
}

void decodeAttributeModifiersWire(Reader &cr, const Registry &,
                                  ItemComponentData &out, bool &hasUnsupported,
                                  int) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n, 12)) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> entries;
  entries.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    const std::string_view attrName =
        lookupStaticName(kAttributeNames, cr.varInt());
    const std::string modId = cr.string();
    const double amount = cr.f64();
    const std::string_view opName = lookupEnumName(kAttrOpEnum, cr.varInt());
    const std::string_view slotName =
        lookupEnumName(kEquipmentSlotGroupEnum, cr.varInt());
    const int dispType = cr.varInt();
    if (attrName.empty() || modId.empty() || !std::isfinite(amount) ||
        opName.empty() || slotName.empty() || dispType < 0 || dispType > 2) {
      hasUnsupported = true;
      return;
    }
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "type", nbt_util::strTag(attrName));
    nbt_util::putTag(entry, "id", nbt_util::strTag(canonicalIdStr(modId)));
    nbt_util::putTag(entry, "amount", nbt_util::doubleTag(amount));
    nbt_util::putTag(entry, "operation", nbt_util::strTag(opName));
    nbt_util::putTag(entry, "slot", nbt_util::strTag(slotName));
    if (dispType == 1) {
      nbt::Tag disp = nbt_util::compoundTag();
      nbt_util::putTag(disp, "type", nbt_util::strTag("hidden"));
      nbt_util::putTag(entry, "display", std::move(disp));
    } else if (dispType == 2) {
      nbt::Tag val;
      if (!readWireTextComponentTag(cr, val)) {
        hasUnsupported = true;
        return;
      }
      nbt::Tag disp = nbt_util::compoundTag();
      nbt_util::putTag(disp, "type", nbt_util::strTag("override"));
      nbt_util::putTag(disp, "value", std::move(val));
      nbt_util::putTag(entry, "display", std::move(disp));
    }
    entries.push_back(std::move(entry));
  }
  out.extraComponents["minecraft:attribute_modifiers"] =
      nbt::Tag::makeList(10, std::move(entries));
}

// ---- 17: custom_model_data -------------------------------------------------
void encodeCustomModelDataWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:custom_model_data");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  Writer w;
  const nbt::Tag *floats = nbt_util::getField(it->second, "floats");
  if (floats && floats->isList()) {
    writeWireCount(w, floats->asList().size());
    for (const nbt::Tag &el : floats->asList())
      w.f32(tagAsFloat(el).value_or(0.0f));
  } else {
    w.varInt(0);
  }
  const nbt::Tag *flags = nbt_util::getField(it->second, "flags");
  if (flags && flags->isList()) {
    writeWireCount(w, flags->asList().size());
    for (const nbt::Tag &el : flags->asList())
      w.bool_(el.isInteger() && el.asNumber() != 0);
  } else {
    w.varInt(0);
  }
  const nbt::Tag *strings = nbt_util::getField(it->second, "strings");
  if (strings && strings->isList()) {
    writeWireCount(w, strings->asList().size());
    for (const nbt::Tag &el : strings->asList())
      w.string(el.isString() ? el.asStringView() : std::string_view{});
  } else {
    w.varInt(0);
  }
  const nbt::Tag *colors = nbt_util::getField(it->second, "colors");
  if (colors && colors->isList()) {
    writeWireCount(w, colors->asList().size());
    for (const nbt::Tag &el : colors->asList())
      w.i32(el.isInteger() ? static_cast<std::int32_t>(el.asNumber()) : 0);
  } else {
    w.varInt(0);
  }
  out.emplace_back(17, std::move(w));
}

void decodeCustomModelDataWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  nbt::Tag tag = nbt_util::compoundTag();
  const int fc = cr.varInt();
  if (!fitsWireCollection(cr, fc, 4)) {
    hasUnsupported = true;
    return;
  }
  if (fc > 0) {
    std::vector<nbt::Tag> v;
    v.reserve(static_cast<std::size_t>(fc));
    for (int i = 0; i < fc; ++i)
      v.push_back(nbt_util::floatTag(cr.f32()));
    nbt_util::putTag(tag, "floats", nbt::Tag::makeList(5, std::move(v)));
  }
  const int bc = cr.varInt();
  if (!fitsWireCollection(cr, bc)) {
    hasUnsupported = true;
    return;
  }
  if (bc > 0) {
    std::vector<nbt::Tag> v;
    v.reserve(static_cast<std::size_t>(bc));
    for (int i = 0; i < bc; ++i)
      v.push_back(nbt_util::byteTag(cr.bool_() ? 1 : 0));
    nbt_util::putTag(tag, "flags", nbt::Tag::makeList(1, std::move(v)));
  }
  const int sc = cr.varInt();
  if (!fitsWireCollection(cr, sc)) {
    hasUnsupported = true;
    return;
  }
  if (sc > 0) {
    std::vector<nbt::Tag> v;
    v.reserve(static_cast<std::size_t>(sc));
    for (int i = 0; i < sc; ++i)
      v.push_back(nbt_util::strTag(cr.string()));
    nbt_util::putTag(tag, "strings", nbt::Tag::makeList(8, std::move(v)));
  }
  const int cc = cr.varInt();
  if (!fitsWireCollection(cr, cc, 4)) {
    hasUnsupported = true;
    return;
  }
  if (cc > 0) {
    std::vector<nbt::Tag> v;
    v.reserve(static_cast<std::size_t>(cc));
    for (int i = 0; i < cc; ++i)
      v.push_back(nbt_util::int32Tag(cr.i32()));
    nbt_util::putTag(tag, "colors", nbt::Tag::makeList(3, std::move(v)));
  }
  out.extraComponents["minecraft:custom_model_data"] = std::move(tag);
}

// ---- 18: tooltip_display ---------------------------------------------------
void encodeTooltipDisplayWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:tooltip_display");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const bool hide =
      nbt_util::getBool(it->second, "hide_tooltip").value_or(false);
  std::vector<int> hiddenIds;
  if (const nbt::Tag *hc = nbt_util::getField(it->second, "hidden_components");
      hc && hc->isList()) {
    hiddenIds.reserve(hc->asList().size());
    for (const nbt::Tag &el : hc->asList()) {
      if (!el.isString())
        return;
      const auto cid = dataComponentIdByName(el.asStringView());
      if (!cid)
        return;
      hiddenIds.push_back(*cid);
    }
  }
  Writer w;
  w.bool_(hide);
  writeWireCount(w, hiddenIds.size());
  for (int cid : hiddenIds)
    w.varInt(cid);
  out.emplace_back(18, std::move(w));
}
void decodeTooltipDisplayWire(Reader &cr, const Registry &,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  const bool hide = cr.bool_();
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n)) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> hidden;
  hidden.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    const std::string_view name = dataComponentNameById(cr.varInt());
    if (name.empty()) {
      hasUnsupported = true;
      return;
    }
    hidden.push_back(nbt_util::strTag(name));
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "hide_tooltip", nbt_util::byteTag(hide ? 1 : 0));
  nbt_util::putTag(tag, "hidden_components",
                   nbt::Tag::makeList(8, std::move(hidden)));
  out.extraComponents["minecraft:tooltip_display"] = std::move(tag);
}

// ---- 20: creative_slot_lock ------------------------------------------------
void encodeCreativeSlotLockWire(const Registry &, const ItemComponentData &c,
                                std::vector<std::pair<int, Writer>> &out) {
  if (!c.extraComponents.contains("minecraft:creative_slot_lock"))
    return;
  out.emplace_back(20, Writer{});
}
void decodeCreativeSlotLockWire(Reader &, const Registry &,
                                ItemComponentData &out, bool &, int) {
  out.extraComponents["minecraft:creative_slot_lock"] = nbt_util::compoundTag();
}

// ---- 21: enchantment_glint_override ----------------------------------------
void encodeEnchantmentGlintOverrideWire(
    const Registry &, const ItemComponentData &c,
    std::vector<std::pair<int, Writer>> &out) {
  const auto it =
      c.extraComponents.find("minecraft:enchantment_glint_override");
  if (it == c.extraComponents.end() || !it->second.isInteger())
    return;
  Writer w;
  w.bool_(it->second.asNumber() != 0);
  out.emplace_back(21, std::move(w));
}
void decodeEnchantmentGlintOverrideWire(Reader &cr, const Registry &,
                                        ItemComponentData &out, bool &, int) {
  out.extraComponents["minecraft:enchantment_glint_override"] =
      nbt_util::byteTag(cr.bool_() ? 1 : 0);
}

// ---- 23: food --------------------------------------------------------------
void encodeFoodWire(const Registry &, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:food");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const auto nutrition = nbt_util::getInt(it->second, "nutrition");
  const auto saturation = getFloatField(it->second, "saturation");
  if (!nutrition || *nutrition < 0 || !saturation || !std::isfinite(*saturation))
    return;
  const bool always =
      nbt_util::getBool(it->second, "can_always_eat").value_or(false);
  Writer w;
  w.varInt(static_cast<int>(*nutrition));
  w.f32(*saturation);
  w.bool_(always);
  out.emplace_back(23, std::move(w));
}
void decodeFoodWire(Reader &cr, const Registry &, ItemComponentData &out,
                    bool &hasUnsupported, int) {
  const int nutrition = cr.varInt();
  const float saturation = cr.f32();
  const bool always = cr.bool_();
  if (nutrition < 0 || !std::isfinite(saturation)) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "nutrition", nbt_util::int32Tag(nutrition));
  nbt_util::putTag(tag, "saturation", nbt_util::floatTag(saturation));
  nbt_util::putTag(tag, "can_always_eat", nbt_util::byteTag(always ? 1 : 0));
  out.extraComponents["minecraft:food"] = std::move(tag);
}

// ---- 24: consumable --------------------------------------------------------
void encodeConsumableWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:consumable");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const float sec = getFloatField(it->second, "consume_seconds").value_or(1.6f);
  if (!std::isfinite(sec))
    return;
  const std::string_view animStr =
      nbt_util::getString(it->second, "animation").value_or("eat");
  const int animId = lookupEnumId(kItemUseAnimEnum, animStr);
  if (animId < 0)
    return;
  Writer w;
  w.f32(sec);
  w.varInt(animId);
  if (const nbt::Tag *snd = nbt_util::getField(it->second, "sound")) {
    if (!writeHolderSoundEvent(w, registry, *snd))
      return;
  } else {
    if (!writeHolderSoundEvent(w, registry,
                               nbt_util::strTag("minecraft:entity.generic.eat")))
      return;
  }
  w.bool_(
      nbt_util::getBool(it->second, "has_consume_particles").value_or(true));
  if (const nbt::Tag *effs =
          nbt_util::getField(it->second, "on_consume_effects")) {
    if (!writeConsumeEffectList(w, registry, *effs))
      return;
  } else {
    w.varInt(0);
  }
  out.emplace_back(24, std::move(w));
}
void decodeConsumableWire(Reader &cr, const Registry &registry,
                          ItemComponentData &out, bool &hasUnsupported, int) {
  const float sec = cr.f32();
  const int animId = cr.varInt();
  const std::string_view animName = lookupEnumName(kItemUseAnimEnum, animId);
  if (!std::isfinite(sec) || animName.empty()) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag snd;
  if (!readHolderSoundEvent(cr, snd, hasUnsupported))
    return;
  const bool particles = cr.bool_();
  nbt::Tag effList;
  if (!readConsumeEffectList(cr, registry, effList, hasUnsupported))
    return;
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "consume_seconds", nbt_util::floatTag(sec));
  nbt_util::putTag(tag, "animation", nbt_util::strTag(animName));
  nbt_util::putTag(tag, "sound", std::move(snd));
  nbt_util::putTag(tag, "has_consume_particles",
                   nbt_util::byteTag(particles ? 1 : 0));
  nbt_util::putTag(tag, "on_consume_effects", std::move(effList));
  out.extraComponents["minecraft:consumable"] = std::move(tag);
}

// ---- 25: use_remainder -----------------------------------------------------
void encodeUseRemainderWire(const Registry &registry,
                            const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out, int depth) {
  const auto it = c.extraComponents.find("minecraft:use_remainder");
  if (it == c.extraComponents.end())
    return;
  ItemStack sub;
  if (it->second.isString()) {
    sub = itemStack(it->second.asStringView(), 1);
  } else {
    auto dec = codec::NbtCodec<ItemStack>::decode(it->second);
    if (!dec)
      return;
    sub = std::move(dec.value());
  }
  if (sub.empty())
    return;
  Writer w;
  writeNestedItem(w, registry, sub, depth);
  out.emplace_back(25, std::move(w));
}
void decodeUseRemainderWire(Reader &cr, const Registry &registry,
                            ItemComponentData &out, bool &hasUnsupported,
                            int depth) {
  ItemStack sub;
  if (!readNestedItem(cr, registry, sub, hasUnsupported))
    return;
  readNestedComponents(cr, registry, sub, hasUnsupported, depth);
  if (hasUnsupported || sub.empty())
    return;
  out.extraComponents["minecraft:use_remainder"] =
      codec::NbtCodec<ItemStack>::encode(sub, ItemStackNbtOptions{true});
}

// ---- 27: damage_resistant --------------------------------------------------
void encodeDamageResistantWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:damage_resistant");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const nbt::Tag *types = nbt_util::getField(it->second, "types");
  if (!types)
    return;
  Writer w;
  if (!writeHolderSet(w, *types, [](std::string_view n) {
        return lookupStaticId(kDamageTypeNames, n);
      }))
    return;
  out.emplace_back(27, std::move(w));
}
void decodeDamageResistantWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  nbt::Tag types;
  if (!readHolderSet(cr, types, hasUnsupported, [](int id) {
        return lookupStaticName(kDamageTypeNames, id);
      }))
    return;
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "types", std::move(types));
  out.extraComponents["minecraft:damage_resistant"] = std::move(tag);
}

// ---- 28: tool --------------------------------------------------------------
void encodeToolWire(const Registry &, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:tool");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const nbt::Tag *rules = nbt_util::getField(it->second, "rules");
  if (!rules || !rules->isList())
    return;
  const float defSpeed =
      getFloatField(it->second, "default_mining_speed").value_or(1.0f);
  const int dmgPerBlock = static_cast<int>(
      nbt_util::getInt(it->second, "damage_per_block").value_or(1));
  const bool creativeDestroy =
      nbt_util::getBool(it->second, "can_destroy_blocks_in_creative")
          .value_or(true);
  if (!std::isfinite(defSpeed) || dmgPerBlock < 0)
    return;
  Writer w;
  writeWireCount(w, rules->asList().size());
  for (const nbt::Tag &rule : rules->asList()) {
    if (!rule.isCompound())
      return;
    const nbt::Tag *blocks = nbt_util::getField(rule, "blocks");
    if (!blocks || !writeHolderSet(w, *blocks, blockProtocolId))
      return;
    const auto speed = getFloatField(rule, "speed");
    w.bool_(speed.has_value());
    if (speed)
      w.f32(*speed);
    const auto cfd = nbt_util::getBool(rule, "correct_for_drops");
    w.bool_(cfd.has_value());
    if (cfd)
      w.bool_(*cfd);
  }
  w.f32(defSpeed);
  w.varInt(dmgPerBlock);
  w.bool_(creativeDestroy);
  out.emplace_back(28, std::move(w));
}
void decodeToolWire(Reader &cr, const Registry &, ItemComponentData &out,
                    bool &hasUnsupported, int) {
  const int ruleCount = cr.varInt();
  if (!fitsWireCollection(cr, ruleCount, 3)) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> rules;
  rules.reserve(static_cast<std::size_t>(ruleCount));
  for (int i = 0; i < ruleCount; ++i) {
    nbt::Tag blocks;
    if (!readHolderSet(cr, blocks, hasUnsupported, blockProtocolName))
      return;
    nbt::Tag rule = nbt_util::compoundTag();
    nbt_util::putTag(rule, "blocks", std::move(blocks));
    if (cr.bool_()) {
      const float sp = cr.f32();
      if (!std::isfinite(sp)) {
        hasUnsupported = true;
        return;
      }
      nbt_util::putTag(rule, "speed", nbt_util::floatTag(sp));
    }
    if (cr.bool_()) {
      nbt_util::putTag(rule, "correct_for_drops",
                       nbt_util::byteTag(cr.bool_() ? 1 : 0));
    }
    rules.push_back(std::move(rule));
  }
  const float defSpeed = cr.f32();
  const int dmgPerBlock = cr.varInt();
  const bool creativeDestroy = cr.bool_();
  if (!std::isfinite(defSpeed) || dmgPerBlock < 0) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "rules", nbt::Tag::makeList(10, std::move(rules)));
  nbt_util::putTag(tag, "default_mining_speed", nbt_util::floatTag(defSpeed));
  nbt_util::putTag(tag, "damage_per_block", nbt_util::int32Tag(dmgPerBlock));
  nbt_util::putTag(tag, "can_destroy_blocks_in_creative",
                   nbt_util::byteTag(creativeDestroy ? 1 : 0));
  out.extraComponents["minecraft:tool"] = std::move(tag);
}

// ---- 29: weapon ------------------------------------------------------------
void encodeWeaponWire(const Registry &, const ItemComponentData &c,
                      std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:weapon");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const int dmg = static_cast<int>(
      nbt_util::getInt(it->second, "item_damage_per_attack").value_or(1));
  const float disable =
      getFloatField(it->second, "disable_blocking_for_seconds").value_or(0.0f);
  if (dmg < 0 || !std::isfinite(disable))
    return;
  Writer w;
  w.varInt(dmg);
  w.f32(disable);
  out.emplace_back(29, std::move(w));
}
void decodeWeaponWire(Reader &cr, const Registry &, ItemComponentData &out,
                      bool &hasUnsupported, int) {
  const int dmg = cr.varInt();
  const float disable = cr.f32();
  if (dmg < 0 || !std::isfinite(disable)) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "item_damage_per_attack", nbt_util::int32Tag(dmg));
  nbt_util::putTag(tag, "disable_blocking_for_seconds",
                   nbt_util::floatTag(disable));
  out.extraComponents["minecraft:weapon"] = std::move(tag);
}

// ---- 30: attack_range ------------------------------------------------------
void encodeAttackRangeWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:attack_range");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const float minR = getFloatField(it->second, "min_reach").value_or(0.0f);
  const float maxR = getFloatField(it->second, "max_reach").value_or(3.0f);
  const float minCR =
      getFloatField(it->second, "min_creative_reach").value_or(0.0f);
  const float maxCR =
      getFloatField(it->second, "max_creative_reach").value_or(5.0f);
  const float margin =
      getFloatField(it->second, "hitbox_margin").value_or(0.3f);
  const float mobF = getFloatField(it->second, "mob_factor").value_or(1.0f);
  if (!std::isfinite(minR) || !std::isfinite(maxR) || !std::isfinite(minCR) ||
      !std::isfinite(maxCR) || !std::isfinite(margin) || !std::isfinite(mobF))
    return;
  Writer w;
  w.f32(minR);
  w.f32(maxR);
  w.f32(minCR);
  w.f32(maxCR);
  w.f32(margin);
  w.f32(mobF);
  out.emplace_back(30, std::move(w));
}
void decodeAttackRangeWire(Reader &cr, const Registry &, ItemComponentData &out,
                           bool &hasUnsupported, int) {
  const float minR = cr.f32();
  const float maxR = cr.f32();
  const float minCR = cr.f32();
  const float maxCR = cr.f32();
  const float margin = cr.f32();
  const float mobF = cr.f32();
  if (!std::isfinite(minR) || !std::isfinite(maxR) || !std::isfinite(minCR) ||
      !std::isfinite(maxCR) || !std::isfinite(margin) || !std::isfinite(mobF)) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "min_reach", nbt_util::floatTag(minR));
  nbt_util::putTag(tag, "max_reach", nbt_util::floatTag(maxR));
  nbt_util::putTag(tag, "min_creative_reach", nbt_util::floatTag(minCR));
  nbt_util::putTag(tag, "max_creative_reach", nbt_util::floatTag(maxCR));
  nbt_util::putTag(tag, "hitbox_margin", nbt_util::floatTag(margin));
  nbt_util::putTag(tag, "mob_factor", nbt_util::floatTag(mobF));
  out.extraComponents["minecraft:attack_range"] = std::move(tag);
}

// ---- 31: enchantable -------------------------------------------------------
void encodeEnchantableWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:enchantable");
  if (it == c.extraComponents.end())
    return;
  int val = 0;
  if (it->second.isCompound())
    val = static_cast<int>(nbt_util::getInt(it->second, "value").value_or(0));
  else if (it->second.isInteger())
    val = static_cast<int>(it->second.asNumber());
  if (val <= 0)
    return;
  Writer w;
  w.varInt(val);
  out.emplace_back(31, std::move(w));
}
void decodeEnchantableWire(Reader &cr, const Registry &, ItemComponentData &out,
                           bool &hasUnsupported, int) {
  const int val = cr.varInt();
  if (val <= 0) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "value", nbt_util::int32Tag(val));
  out.extraComponents["minecraft:enchantable"] = std::move(tag);
}

// ---- 32: equippable --------------------------------------------------------
void encodeEquippableWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:equippable");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const auto slotStr = nbt_util::getString(it->second, "slot");
  if (!slotStr)
    return;
  const int slotId = lookupEnumId(kEquipmentSlotEnum, *slotStr);
  if (slotId < 0)
    return;
  Writer w;
  w.varInt(slotId);
  if (const nbt::Tag *es = nbt_util::getField(it->second, "equip_sound")) {
    if (!writeHolderSoundEvent(w, registry, *es))
      return;
  } else {
    if (!writeHolderSoundEvent(
            w, registry, nbt_util::strTag("minecraft:item.armor.equip_generic")))
      return;
  }
  const auto assetId = nbt_util::getString(it->second, "asset_id");
  w.bool_(assetId.has_value());
  if (assetId)
    w.string(canonicalIdStr(*assetId));
  const auto overlay = nbt_util::getString(it->second, "camera_overlay");
  w.bool_(overlay.has_value());
  if (overlay)
    w.string(canonicalIdStr(*overlay));
  const nbt::Tag *allowed = nbt_util::getField(it->second, "allowed_entities");
  w.bool_(allowed != nullptr);
  if (allowed && !writeHolderSet(w, *allowed, [&](std::string_view n) {
        return entityTypeProtocolId(registry, n);
      }))
    return;
  w.bool_(nbt_util::getBool(it->second, "dispensable").value_or(true));
  w.bool_(nbt_util::getBool(it->second, "swappable").value_or(true));
  w.bool_(nbt_util::getBool(it->second, "damage_on_hurt").value_or(true));
  w.bool_(nbt_util::getBool(it->second, "equip_on_interact").value_or(false));
  w.bool_(nbt_util::getBool(it->second, "can_be_sheared").value_or(false));
  if (const nbt::Tag *ss = nbt_util::getField(it->second, "shearing_sound")) {
    if (!writeHolderSoundEvent(w, registry, *ss))
      return;
  } else {
    if (!writeHolderSoundEvent(
            w, registry, nbt_util::strTag("minecraft:item.shears.snip")))
      return;
  }
  out.emplace_back(32, std::move(w));
}
void decodeEquippableWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  const std::string_view slotName =
      lookupEnumName(kEquipmentSlotEnum, cr.varInt());
  if (slotName.empty()) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag equipSound;
  if (!readHolderSoundEvent(cr, equipSound, hasUnsupported))
    return;
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "slot", nbt_util::strTag(slotName));
  nbt_util::putTag(tag, "equip_sound", std::move(equipSound));
  if (cr.bool_())
    nbt_util::putTag(tag, "asset_id",
                     nbt_util::strTag(canonicalIdStr(cr.string())));
  if (cr.bool_())
    nbt_util::putTag(tag, "camera_overlay",
                     nbt_util::strTag(canonicalIdStr(cr.string())));
  if (cr.bool_()) {
    nbt::Tag allowed;
    if (!readHolderSet(cr, allowed, hasUnsupported, entityTypeProtocolName))
      return;
    nbt_util::putTag(tag, "allowed_entities", std::move(allowed));
  }
  nbt_util::putTag(tag, "dispensable", nbt_util::byteTag(cr.bool_() ? 1 : 0));
  nbt_util::putTag(tag, "swappable", nbt_util::byteTag(cr.bool_() ? 1 : 0));
  nbt_util::putTag(tag, "damage_on_hurt",
                   nbt_util::byteTag(cr.bool_() ? 1 : 0));
  nbt_util::putTag(tag, "equip_on_interact",
                   nbt_util::byteTag(cr.bool_() ? 1 : 0));
  nbt_util::putTag(tag, "can_be_sheared",
                   nbt_util::byteTag(cr.bool_() ? 1 : 0));
  nbt::Tag shearingSound;
  if (!readHolderSoundEvent(cr, shearingSound, hasUnsupported))
    return;
  nbt_util::putTag(tag, "shearing_sound", std::move(shearingSound));
  out.extraComponents["minecraft:equippable"] = std::move(tag);
}

// ---- 33: repairable --------------------------------------------------------
void encodeRepairableWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:repairable");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const nbt::Tag *items = nbt_util::getField(it->second, "items");
  if (!items)
    return;
  Writer w;
  if (!writeHolderSet(w, *items, [&](std::string_view n) {
        return registry.tryItemId(n);
      }))
    return;
  out.emplace_back(33, std::move(w));
}
void decodeRepairableWire(Reader &cr, const Registry &registry,
                          ItemComponentData &out, bool &hasUnsupported, int) {
  nbt::Tag items;
  if (!readHolderSet(cr, items, hasUnsupported, [&](int id) -> std::string {
        try {
          return registry.itemName(id);
        } catch (const ProtocolError &) {
          return {};
        }
      }))
    return;
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "items", std::move(items));
  out.extraComponents["minecraft:repairable"] = std::move(tag);
}

// ---- 34: glider ------------------------------------------------------------
void encodeGliderWire(const Registry &, const ItemComponentData &c,
                      std::vector<std::pair<int, Writer>> &out) {
  if (!c.extraComponents.contains("minecraft:glider"))
    return;
  out.emplace_back(34, Writer{});
}
void decodeGliderWire(Reader &, const Registry &, ItemComponentData &out,
                      bool &, int) {
  out.extraComponents["minecraft:glider"] = nbt_util::compoundTag();
}

// ---- 35: tooltip_style -----------------------------------------------------
void encodeTooltipStyleWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:tooltip_style");
  if (it == c.extraComponents.end() || !it->second.isString() ||
      it->second.asStringView().empty())
    return;
  Writer w;
  w.string(canonicalIdStr(it->second.asStringView()));
  out.emplace_back(35, std::move(w));
}
void decodeTooltipStyleWire(Reader &cr, const Registry &,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  const std::string s = cr.string();
  if (s.empty()) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:tooltip_style"] =
      nbt_util::strTag(canonicalIdStr(s));
}

// ---- 36: death_protection --------------------------------------------------
void encodeDeathProtectionWire(const Registry &registry,
                               const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:death_protection");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  Writer w;
  if (const nbt::Tag *effs = nbt_util::getField(it->second, "death_effects")) {
    if (!writeConsumeEffectList(w, registry, *effs))
      return;
  } else {
    w.varInt(0);
  }
  out.emplace_back(36, std::move(w));
}
void decodeDeathProtectionWire(Reader &cr, const Registry &registry,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  nbt::Tag effList;
  if (!readConsumeEffectList(cr, registry, effList, hasUnsupported))
    return;
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "death_effects", std::move(effList));
  out.extraComponents["minecraft:death_protection"] = std::move(tag);
}

// ---- 37: blocks_attacks ----------------------------------------------------
void encodeBlocksAttacksWire(const Registry &registry,
                             const ItemComponentData &c,
                             std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:blocks_attacks");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const float blockDelay =
      getFloatField(it->second, "block_delay_seconds").value_or(0.0f);
  const float cooldownScale =
      getFloatField(it->second, "disable_cooldown_scale").value_or(1.0f);
  if (!std::isfinite(blockDelay) || !std::isfinite(cooldownScale))
    return;
  Writer w;
  w.f32(blockDelay);
  w.f32(cooldownScale);
  if (const nbt::Tag *reds =
          nbt_util::getField(it->second, "damage_reductions")) {
    if (!reds->isList())
      return;
    writeWireCount(w, reds->asList().size());
    for (const nbt::Tag &r : reds->asList()) {
      if (!r.isCompound())
        return;
      const float angle =
          getFloatField(r, "horizontal_blocking_angle").value_or(90.0f);
      const auto base = getFloatField(r, "base");
      const auto factor = getFloatField(r, "factor");
      if (!std::isfinite(angle) || !base || !std::isfinite(*base) || !factor ||
          !std::isfinite(*factor))
        return;
      w.f32(angle);
      const nbt::Tag *dt = nbt_util::getField(r, "type");
      w.bool_(dt != nullptr);
      if (dt && !writeHolderSet(w, *dt, [](std::string_view n) {
            return lookupStaticId(kDamageTypeNames, n);
          }))
        return;
      w.f32(*base);
      w.f32(*factor);
    }
  } else {
    w.varInt(1);
    w.f32(90.0f);
    w.bool_(false);
    w.f32(0.0f);
    w.f32(1.0f);
  }
  if (const nbt::Tag *idmg = nbt_util::getField(it->second, "item_damage")) {
    if (!idmg->isCompound())
      return;
    const auto thresh = getFloatField(*idmg, "threshold");
    const auto base = getFloatField(*idmg, "base");
    const auto factor = getFloatField(*idmg, "factor");
    if (!thresh || !base || !factor || !std::isfinite(*thresh) ||
        !std::isfinite(*base) || !std::isfinite(*factor))
      return;
    w.f32(*thresh);
    w.f32(*base);
    w.f32(*factor);
  } else {
    w.f32(1.0f);
    w.f32(0.0f);
    w.f32(1.0f);
  }
  const nbt::Tag *byp = nbt_util::getField(it->second, "bypassed_by");
  w.bool_(byp != nullptr);
  if (byp && !writeHolderSet(w, *byp, [](std::string_view n) {
        return lookupStaticId(kDamageTypeNames, n);
      }))
    return;
  const nbt::Tag *bs = nbt_util::getField(it->second, "block_sound");
  w.bool_(bs != nullptr);
  if (bs && !writeHolderSoundEvent(w, registry, *bs))
    return;
  const nbt::Tag *ds = nbt_util::getField(it->second, "disabled_sound");
  w.bool_(ds != nullptr);
  if (ds && !writeHolderSoundEvent(w, registry, *ds))
    return;
  out.emplace_back(37, std::move(w));
}
void decodeBlocksAttacksWire(Reader &cr, const Registry &,
                             ItemComponentData &out, bool &hasUnsupported,
                             int) {
  const float blockDelay = cr.f32();
  const float cooldownScale = cr.f32();
  const int redCount = cr.varInt();
  if (!std::isfinite(blockDelay) || !std::isfinite(cooldownScale) ||
      !fitsWireCollection(cr, redCount, 13)) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> reds;
  reds.reserve(static_cast<std::size_t>(redCount));
  for (int i = 0; i < redCount; ++i) {
    const float angle = cr.f32();
    nbt::Tag r = nbt_util::compoundTag();
    nbt_util::putTag(r, "horizontal_blocking_angle", nbt_util::floatTag(angle));
    if (cr.bool_()) {
      nbt::Tag dt;
      if (!readHolderSet(cr, dt, hasUnsupported, [](int id) {
            return lookupStaticName(kDamageTypeNames, id);
          }))
        return;
      nbt_util::putTag(r, "type", std::move(dt));
    }
    const float base = cr.f32();
    const float factor = cr.f32();
    if (!std::isfinite(angle) || !std::isfinite(base) ||
        !std::isfinite(factor)) {
      hasUnsupported = true;
      return;
    }
    nbt_util::putTag(r, "base", nbt_util::floatTag(base));
    nbt_util::putTag(r, "factor", nbt_util::floatTag(factor));
    reds.push_back(std::move(r));
  }
  const float thresh = cr.f32();
  const float ibase = cr.f32();
  const float ifactor = cr.f32();
  if (!std::isfinite(thresh) || !std::isfinite(ibase) ||
      !std::isfinite(ifactor)) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag idmg = nbt_util::compoundTag();
  nbt_util::putTag(idmg, "threshold", nbt_util::floatTag(thresh));
  nbt_util::putTag(idmg, "base", nbt_util::floatTag(ibase));
  nbt_util::putTag(idmg, "factor", nbt_util::floatTag(ifactor));

  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "block_delay_seconds", nbt_util::floatTag(blockDelay));
  nbt_util::putTag(tag, "disable_cooldown_scale",
                   nbt_util::floatTag(cooldownScale));
  nbt_util::putTag(tag, "damage_reductions",
                   nbt::Tag::makeList(10, std::move(reds)));
  nbt_util::putTag(tag, "item_damage", std::move(idmg));
  if (cr.bool_()) {
    nbt::Tag byp;
    if (!readHolderSet(cr, byp, hasUnsupported, [](int id) {
          return lookupStaticName(kDamageTypeNames, id);
        }))
      return;
    nbt_util::putTag(tag, "bypassed_by", std::move(byp));
  }
  if (cr.bool_()) {
    nbt::Tag bs;
    if (!readHolderSoundEvent(cr, bs, hasUnsupported))
      return;
    nbt_util::putTag(tag, "block_sound", std::move(bs));
  }
  if (cr.bool_()) {
    nbt::Tag ds;
    if (!readHolderSoundEvent(cr, ds, hasUnsupported))
      return;
    nbt_util::putTag(tag, "disabled_sound", std::move(ds));
  }
  out.extraComponents["minecraft:blocks_attacks"] = std::move(tag);
}

// ---- 38: piercing_weapon ---------------------------------------------------
void encodePiercingWeaponWire(const Registry &registry,
                              const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:piercing_weapon");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  Writer w;
  w.bool_(nbt_util::getBool(it->second, "deals_knockback").value_or(true));
  w.bool_(nbt_util::getBool(it->second, "dismounts").value_or(false));
  const nbt::Tag *snd = nbt_util::getField(it->second, "sound");
  w.bool_(snd != nullptr);
  if (snd && !writeHolderSoundEvent(w, registry, *snd))
    return;
  const nbt::Tag *hsnd = nbt_util::getField(it->second, "hit_sound");
  w.bool_(hsnd != nullptr);
  if (hsnd && !writeHolderSoundEvent(w, registry, *hsnd))
    return;
  out.emplace_back(38, std::move(w));
}
void decodePiercingWeaponWire(Reader &cr, const Registry &,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "deals_knockback",
                   nbt_util::byteTag(cr.bool_() ? 1 : 0));
  nbt_util::putTag(tag, "dismounts", nbt_util::byteTag(cr.bool_() ? 1 : 0));
  if (cr.bool_()) {
    nbt::Tag snd;
    if (!readHolderSoundEvent(cr, snd, hasUnsupported))
      return;
    nbt_util::putTag(tag, "sound", std::move(snd));
  }
  if (cr.bool_()) {
    nbt::Tag hsnd;
    if (!readHolderSoundEvent(cr, hsnd, hasUnsupported))
      return;
    nbt_util::putTag(tag, "hit_sound", std::move(hsnd));
  }
  out.extraComponents["minecraft:piercing_weapon"] = std::move(tag);
}

// ---- 39: kinetic_weapon ----------------------------------------------------
bool writeKineticCondition(Writer &w, const nbt::Tag *cond) {
  w.bool_(cond != nullptr);
  if (!cond)
    return true;
  if (!cond->isCompound())
    return false;
  const auto dur = nbt_util::getInt(*cond, "max_duration_ticks");
  if (!dur || *dur < 0)
    return false;
  const float minSpd = getFloatField(*cond, "min_speed").value_or(0.0f);
  const float minRel =
      getFloatField(*cond, "min_relative_speed").value_or(0.0f);
  if (!std::isfinite(minSpd) || !std::isfinite(minRel))
    return false;
  w.varInt(static_cast<int>(*dur));
  w.f32(minSpd);
  w.f32(minRel);
  return true;
}

bool readKineticCondition(Reader &cr, nbt::Tag &outCond, bool &hasUnsupported) {
  const int dur = cr.varInt();
  const float minSpd = cr.f32();
  const float minRel = cr.f32();
  if (dur < 0 || !std::isfinite(minSpd) || !std::isfinite(minRel)) {
    hasUnsupported = true;
    return false;
  }
  outCond = nbt_util::compoundTag();
  nbt_util::putTag(outCond, "max_duration_ticks", nbt_util::int32Tag(dur));
  nbt_util::putTag(outCond, "min_speed", nbt_util::floatTag(minSpd));
  nbt_util::putTag(outCond, "min_relative_speed", nbt_util::floatTag(minRel));
  return true;
}

void encodeKineticWeaponWire(const Registry &registry,
                             const ItemComponentData &c,
                             std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:kinetic_weapon");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const int contactCd = static_cast<int>(
      nbt_util::getInt(it->second, "contact_cooldown_ticks").value_or(10));
  const int delayTicks =
      static_cast<int>(nbt_util::getInt(it->second, "delay_ticks").value_or(0));
  const float fwd =
      getFloatField(it->second, "forward_movement").value_or(0.0f);
  const float dmgMult =
      getFloatField(it->second, "damage_multiplier").value_or(1.0f);
  if (contactCd < 0 || delayTicks < 0 || !std::isfinite(fwd) ||
      !std::isfinite(dmgMult))
    return;
  Writer w;
  w.varInt(contactCd);
  w.varInt(delayTicks);
  if (!writeKineticCondition(
          w, nbt_util::getField(it->second, "dismount_conditions")))
    return;
  if (!writeKineticCondition(
          w, nbt_util::getField(it->second, "knockback_conditions")))
    return;
  if (!writeKineticCondition(
          w, nbt_util::getField(it->second, "damage_conditions")))
    return;
  w.f32(fwd);
  w.f32(dmgMult);
  const nbt::Tag *snd = nbt_util::getField(it->second, "sound");
  w.bool_(snd != nullptr);
  if (snd && !writeHolderSoundEvent(w, registry, *snd))
    return;
  const nbt::Tag *hsnd = nbt_util::getField(it->second, "hit_sound");
  w.bool_(hsnd != nullptr);
  if (hsnd && !writeHolderSoundEvent(w, registry, *hsnd))
    return;
  out.emplace_back(39, std::move(w));
}
void decodeKineticWeaponWire(Reader &cr, const Registry &,
                             ItemComponentData &out, bool &hasUnsupported,
                             int) {
  const int contactCd = cr.varInt();
  const int delayTicks = cr.varInt();
  if (contactCd < 0 || delayTicks < 0) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "contact_cooldown_ticks",
                   nbt_util::int32Tag(contactCd));
  nbt_util::putTag(tag, "delay_ticks", nbt_util::int32Tag(delayTicks));
  if (cr.bool_()) {
    nbt::Tag cond;
    if (!readKineticCondition(cr, cond, hasUnsupported))
      return;
    nbt_util::putTag(tag, "dismount_conditions", std::move(cond));
  }
  if (cr.bool_()) {
    nbt::Tag cond;
    if (!readKineticCondition(cr, cond, hasUnsupported))
      return;
    nbt_util::putTag(tag, "knockback_conditions", std::move(cond));
  }
  if (cr.bool_()) {
    nbt::Tag cond;
    if (!readKineticCondition(cr, cond, hasUnsupported))
      return;
    nbt_util::putTag(tag, "damage_conditions", std::move(cond));
  }
  const float fwd = cr.f32();
  const float dmgMult = cr.f32();
  if (!std::isfinite(fwd) || !std::isfinite(dmgMult)) {
    hasUnsupported = true;
    return;
  }
  nbt_util::putTag(tag, "forward_movement", nbt_util::floatTag(fwd));
  nbt_util::putTag(tag, "damage_multiplier", nbt_util::floatTag(dmgMult));
  if (cr.bool_()) {
    nbt::Tag snd;
    if (!readHolderSoundEvent(cr, snd, hasUnsupported))
      return;
    nbt_util::putTag(tag, "sound", std::move(snd));
  }
  if (cr.bool_()) {
    nbt::Tag hsnd;
    if (!readHolderSoundEvent(cr, hsnd, hasUnsupported))
      return;
    nbt_util::putTag(tag, "hit_sound", std::move(hsnd));
  }
  out.extraComponents["minecraft:kinetic_weapon"] = std::move(tag);
}

// ---- 40: swing_animation ---------------------------------------------------
void encodeSwingAnimationWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:swing_animation");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  const std::string_view typeStr =
      nbt_util::getString(it->second, "type").value_or("whack");
  const int typeId = lookupEnumId(kSwingAnimEnum, typeStr);
  const int dur =
      static_cast<int>(nbt_util::getInt(it->second, "duration").value_or(6));
  if (typeId < 0 || dur <= 0)
    return;
  Writer w;
  w.varInt(typeId);
  w.varInt(dur);
  out.emplace_back(40, std::move(w));
}
void decodeSwingAnimationWire(Reader &cr, const Registry &,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  const std::string_view typeName =
      lookupEnumName(kSwingAnimEnum, cr.varInt());
  const int dur = cr.varInt();
  if (typeName.empty() || dur <= 0) {
    hasUnsupported = true;
    return;
  }
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "type", nbt_util::strTag(typeName));
  nbt_util::putTag(tag, "duration", nbt_util::int32Tag(dur));
  out.extraComponents["minecraft:swing_animation"] = std::move(tag);
}

// ---- 41: additional_trade_cost ---------------------------------------------
void encodeAdditionalTradeCostWire(const Registry &, const ItemComponentData &c,
                                   std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:additional_trade_cost");
  if (it == c.extraComponents.end() || !it->second.isInteger())
    return;
  Writer w;
  w.varInt(static_cast<int>(it->second.asNumber()));
  out.emplace_back(41, std::move(w));
}
void decodeAdditionalTradeCostWire(Reader &cr, const Registry &,
                                   ItemComponentData &out, bool &, int) {
  out.extraComponents["minecraft:additional_trade_cost"] =
      nbt_util::int32Tag(cr.varInt());
}

// ---- 43: dye ---------------------------------------------------------------
void encodeDyeWire(const Registry &, const ItemComponentData &c,
                   std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 43, "minecraft:dye", kDyeColorEnum, out);
}
void decodeDyeWire(Reader &cr, const Registry &, ItemComponentData &out,
                   bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:dye", kDyeColorEnum, hasUnsupported);
}

// ---- 45: map_color ---------------------------------------------------------
void encodeMapColorWire(const Registry &, const ItemComponentData &c,
                        std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:map_color");
  if (it == c.extraComponents.end() || !it->second.isInteger())
    return;
  Writer w;
  w.i32(static_cast<std::int32_t>(it->second.asNumber()));
  out.emplace_back(45, std::move(w));
}
void decodeMapColorWire(Reader &cr, const Registry &, ItemComponentData &out,
                        bool &, int) {
  out.extraComponents["minecraft:map_color"] = nbt_util::int32Tag(cr.i32());
}

// ---- 52: potion_duration_scale ---------------------------------------------
void encodePotionDurationScaleWire(const Registry &, const ItemComponentData &c,
                                   std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:potion_duration_scale");
  if (it == c.extraComponents.end())
    return;
  const auto v = tagAsFloat(it->second);
  if (!v || !std::isfinite(*v) || *v < 0.0f)
    return;
  Writer w;
  w.f32(*v);
  out.emplace_back(52, std::move(w));
}
void decodePotionDurationScaleWire(Reader &cr, const Registry &,
                                   ItemComponentData &out, bool &hasUnsupported,
                                   int) {
  const float v = cr.f32();
  if (!std::isfinite(v) || v < 0.0f) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:potion_duration_scale"] =
      nbt_util::floatTag(v);
}

// ---- 53: suspicious_stew_effects -------------------------------------------
void encodeSuspiciousStewEffectsWire(const Registry &,
                                     const ItemComponentData &c,
                                     std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:suspicious_stew_effects");
  if (it == c.extraComponents.end() || !it->second.isList())
    return;
  const auto &list = it->second.asList();
  Writer w;
  writeWireCount(w, list.size());
  for (const nbt::Tag &entry : list) {
    if (!entry.isCompound())
      return;
    const auto idStr = nbt_util::getString(entry, "id");
    if (!idStr)
      return;
    const auto eid = mobEffectIdFromName(*idStr);
    if (!eid)
      return;
    const int dur =
        static_cast<int>(nbt_util::getInt(entry, "duration").value_or(160));
    w.varInt(mobEffectRegistryId(*eid));
    w.varInt(dur);
  }
  out.emplace_back(53, std::move(w));
}
void decodeSuspiciousStewEffectsWire(Reader &cr, const Registry &,
                                     ItemComponentData &out,
                                     bool &hasUnsupported, int) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n, 2)) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> entries;
  entries.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    const auto eid = mobEffectByRegistryId(cr.varInt());
    const int dur = cr.varInt();
    if (!eid) {
      hasUnsupported = true;
      return;
    }
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "id", nbt_util::strTag(mobEffectDef(*eid).name));
    nbt_util::putTag(entry, "duration", nbt_util::int32Tag(dur));
    entries.push_back(std::move(entry));
  }
  out.extraComponents["minecraft:suspicious_stew_effects"] =
      nbt::Tag::makeList(10, std::move(entries));
}

// ---- 58: entity_data -------------------------------------------------------
void encodeEntityDataWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:entity_data");
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (!writeTypedEntityData(w, it->second, [&](std::string_view n) {
        return entityTypeProtocolId(registry, n);
      }))
    return;
  out.emplace_back(58, std::move(w));
}
void decodeEntityDataWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  nbt::Tag tag;
  if (!readTypedEntityData(cr, tag, hasUnsupported, entityTypeProtocolName))
    return;
  out.extraComponents["minecraft:entity_data"] = std::move(tag);
}

// ---- 59: bucket_entity_data ------------------------------------------------
void encodeBucketEntityDataWire(const Registry &, const ItemComponentData &c,
                                std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:bucket_entity_data");
  if (it == c.extraComponents.end() || !it->second.isCompound())
    return;
  Writer w;
  writeWireNbtCompound(w, it->second);
  out.emplace_back(59, std::move(w));
}
void decodeBucketEntityDataWire(Reader &cr, const Registry &,
                                ItemComponentData &out, bool &hasUnsupported,
                                int) {
  nbt::Tag tag;
  if (!readWireNbtCompound(cr, tag)) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:bucket_entity_data"] = std::move(tag);
}

// ---- 60: block_entity_data -------------------------------------------------
void encodeBlockEntityDataWire(const Registry &registry,
                               const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:block_entity_data");
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (!writeTypedEntityData(w, it->second, [&](std::string_view n) {
        return blockEntityTypeProtocolId(registry, n);
      }))
    return;
  out.emplace_back(60, std::move(w));
}
void decodeBlockEntityDataWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  nbt::Tag tag;
  if (!readTypedEntityData(cr, tag, hasUnsupported, blockEntityTypeProtocolName))
    return;
  out.extraComponents["minecraft:block_entity_data"] = std::move(tag);
}

// ---- 62: provides_trim_material --------------------------------------------
void encodeProvidesTrimMaterialWire(const Registry &registry,
                                    const ItemComponentData &c,
                                    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:provides_trim_material");
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (writeRegistryHolder(w, registry, it->second, &Registry::trimMaterialId,
                          writeDirectTrimMaterial))
    out.emplace_back(62, std::move(w));
}
void decodeProvidesTrimMaterialWire(Reader &cr, const Registry &registry,
                                    ItemComponentData &out,
                                    bool &hasUnsupported, int) {
  nbt::Tag material;
  if (!readRegistryHolder(cr, registry, material, &Registry::trimMaterialName,
                          readDirectTrimMaterial)) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:provides_trim_material"] = std::move(material);
}

// ---- 63: ominous_bottle_amplifier ------------------------------------------
void encodeOminousBottleAmplifierWire(
    const Registry &, const ItemComponentData &c,
    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:ominous_bottle_amplifier");
  if (it == c.extraComponents.end() || !it->second.isInteger())
    return;
  const int v = static_cast<int>(it->second.asNumber());
  if (v < 0 || v > 4)
    return;
  Writer w;
  w.varInt(v);
  out.emplace_back(63, std::move(w));
}
void decodeOminousBottleAmplifierWire(Reader &cr, const Registry &,
                                      ItemComponentData &out,
                                      bool &hasUnsupported, int) {
  const int v = cr.varInt();
  if (v < 0 || v > 4) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:ominous_bottle_amplifier"] =
      nbt_util::int32Tag(v);
}

// ---- 64: jukebox_playable --------------------------------------------------
void encodeJukeboxPlayableWire(const Registry &registry,
                               const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:jukebox_playable");
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (it->second.isString()) {
    const int id = lookupStaticId(kJukeboxSongNames, it->second.asStringView());
    if (id < 0)
      return;
    w.varInt(id + 1);
  } else if (it->second.isCompound()) {
    const nbt::Tag *snd = nbt_util::getField(it->second, "sound_event");
    const nbt::Tag *desc = nbt_util::getField(it->second, "description");
    const auto len = getFloatField(it->second, "length_in_seconds");
    const auto compOut = nbt_util::getInt(it->second, "comparator_output");
    if (!snd || !desc || !len || !std::isfinite(*len) || !compOut)
      return;
    w.varInt(0);
    if (!writeHolderSoundEvent(w, registry, *snd))
      return;
    writeWireNbtTag(w, *desc);
    w.f32(*len);
    w.varInt(static_cast<int>(*compOut));
  } else {
    return;
  }
  out.emplace_back(64, std::move(w));
}
void decodeJukeboxPlayableWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  const int idPlusOne = cr.varInt();
  if (idPlusOne > 0) {
    const std::string_view name =
        lookupStaticName(kJukeboxSongNames, idPlusOne - 1);
    if (name.empty()) {
      hasUnsupported = true;
      return;
    }
    out.extraComponents["minecraft:jukebox_playable"] = nbt_util::strTag(name);
    return;
  }
  if (idPlusOne == 0) {
    nbt::Tag snd;
    if (!readHolderSoundEvent(cr, snd, hasUnsupported))
      return;
    nbt::Tag desc;
    if (!readWireTextComponentTag(cr, desc)) {
      hasUnsupported = true;
      return;
    }
    const float len = cr.f32();
    const int compOut = cr.varInt();
    if (!std::isfinite(len) || len <= 0.0f || compOut < 0 || compOut > 15) {
      hasUnsupported = true;
      return;
    }
    nbt::Tag tag = nbt_util::compoundTag();
    nbt_util::putTag(tag, "sound_event", std::move(snd));
    nbt_util::putTag(tag, "description", std::move(desc));
    nbt_util::putTag(tag, "length_in_seconds", nbt_util::floatTag(len));
    nbt_util::putTag(tag, "comparator_output", nbt_util::int32Tag(compOut));
    out.extraComponents["minecraft:jukebox_playable"] = std::move(tag);
    return;
  }
  hasUnsupported = true;
}

// ---- 65: provides_banner_patterns ------------------------------------------
void encodeProvidesBannerPatternsWire(
    const Registry &registry, const ItemComponentData &c,
    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:provides_banner_patterns");
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (!writeHolderSet(w, it->second, [&](std::string_view n) {
        return registry.bannerPatternId(n);
      }))
    return;
  out.emplace_back(65, std::move(w));
}
void decodeProvidesBannerPatternsWire(Reader &cr, const Registry &registry,
                                      ItemComponentData &out,
                                      bool &hasUnsupported, int) {
  nbt::Tag setTag;
  if (!readHolderSet(cr, setTag, hasUnsupported, [&](int id) {
        return registry.bannerPatternName(id);
      }))
    return;
  out.extraComponents["minecraft:provides_banner_patterns"] = std::move(setTag);
}

// ---- 70: profile -----------------------------------------------------------
bool writeProfileProperties(Writer &w, const nbt::Tag *propsTag) {
  if (!propsTag) {
    w.varInt(0);
    return true;
  }
  if (propsTag->isList()) {
    const auto &list = propsTag->asList();
    writeWireCount(w, list.size(), 16);
    for (const nbt::Tag &el : list) {
      if (!el.isCompound())
        return false;
      const auto pname = nbt_util::getString(el, "name");
      const auto pval = nbt_util::getString(el, "value");
      if (!pname || !pval)
        return false;
      w.string(*pname);
      w.string(*pval);
      const auto sig = nbt_util::getString(el, "signature");
      w.bool_(sig.has_value());
      if (sig)
        w.string(*sig);
    }
    return true;
  }
  if (propsTag->isCompound()) {
    std::vector<std::pair<std::string_view, std::string_view>> flat;
    for (const auto &[k, v] : propsTag->asCompound()) {
      if (!v.isList())
        return false;
      for (const nbt::Tag &s : v.asList()) {
        if (!s.isString())
          return false;
        flat.emplace_back(k, s.asStringView());
      }
    }
    writeWireCount(w, flat.size(), 16);
    for (const auto &[k, v] : flat) {
      w.string(k);
      w.string(v);
      w.bool_(false);
    }
    return true;
  }
  return false;
}

bool readProfileProperties(Reader &cr, nbt::Tag &outProps,
                           bool &hasUnsupported) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n) || n > 16) {
    hasUnsupported = true;
    return false;
  }
  std::vector<nbt::Tag> entries;
  entries.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    const std::string name = cr.string(64 * 3);
    const std::string val = cr.string(32767 * 3);
    const bool hasSig = cr.bool_();
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "name", nbt_util::strTag(name));
    nbt_util::putTag(entry, "value", nbt_util::strTag(val));
    if (hasSig)
      nbt_util::putTag(entry, "signature",
                       nbt_util::strTag(cr.string(1024 * 3)));
    entries.push_back(std::move(entry));
  }
  outProps = nbt::Tag::makeList(10, std::move(entries));
  return true;
}

void encodeProfileWire(const Registry &, const ItemComponentData &c,
                       std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:profile");
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (it->second.isString()) {
    w.bool_(false); // Partial
    w.bool_(true);
    w.string(it->second.asStringView());
    w.bool_(false);
    w.varInt(0);
    w.bool_(false);
    w.bool_(false);
    w.bool_(false);
    w.bool_(false);
    out.emplace_back(70, std::move(w));
    return;
  }
  if (!it->second.isCompound())
    return;
  const auto name = nbt_util::getString(it->second, "name");
  const nbt::Tag *idTag = nbt_util::getField(it->second, "id");
  std::int64_t msb = 0, lsb = 0;
  const bool hasValidUuid = idTag && readUuidFromTag(*idTag, msb, lsb);
  if (idTag && !hasValidUuid)
    return;
  if (name && hasValidUuid) {
    w.bool_(true); // Full GameProfile
    w.i64(msb);
    w.i64(lsb);
    w.string(*name);
  } else {
    w.bool_(false); // Partial
    w.bool_(name.has_value());
    if (name)
      w.string(*name);
    w.bool_(hasValidUuid);
    if (hasValidUuid) {
      w.i64(msb);
      w.i64(lsb);
    }
  }
  if (!writeProfileProperties(w, nbt_util::getField(it->second, "properties")))
    return;
  const auto texture = nbt_util::getString(it->second, "texture");
  w.bool_(texture.has_value());
  if (texture)
    w.string(canonicalIdStr(*texture));
  const auto cape = nbt_util::getString(it->second, "cape");
  w.bool_(cape.has_value());
  if (cape)
    w.string(canonicalIdStr(*cape));
  const auto elytra = nbt_util::getString(it->second, "elytra");
  w.bool_(elytra.has_value());
  if (elytra)
    w.string(canonicalIdStr(*elytra));
  const auto model = nbt_util::getString(it->second, "model");
  w.bool_(model.has_value());
  if (model) {
    if (*model == "slim")
      w.bool_(true);
    else if (*model == "wide" || *model == "default")
      w.bool_(false);
    else
      return;
  }
  out.emplace_back(70, std::move(w));
}
void decodeProfileWire(Reader &cr, const Registry &, ItemComponentData &out,
                       bool &hasUnsupported, int) {
  nbt::Tag tag = nbt_util::compoundTag();
  const bool isFull = cr.bool_();
  if (isFull) {
    const std::int64_t msb = cr.i64();
    const std::int64_t lsb = cr.i64();
    const std::string name = cr.string(16 * 3);
    nbt_util::putTag(tag, "id", uuidToIntArrayTag(msb, lsb));
    nbt_util::putTag(tag, "name", nbt_util::strTag(name));
  } else {
    if (cr.bool_())
      nbt_util::putTag(tag, "name", nbt_util::strTag(cr.string(16 * 3)));
    if (cr.bool_()) {
      const std::int64_t msb = cr.i64();
      const std::int64_t lsb = cr.i64();
      nbt_util::putTag(tag, "id", uuidToIntArrayTag(msb, lsb));
    }
  }
  nbt::Tag props;
  if (!readProfileProperties(cr, props, hasUnsupported))
    return;
  if (!props.asList().empty())
    nbt_util::putTag(tag, "properties", std::move(props));
  if (cr.bool_())
    nbt_util::putTag(tag, "texture",
                     nbt_util::strTag(canonicalIdStr(cr.string())));
  if (cr.bool_())
    nbt_util::putTag(tag, "cape",
                     nbt_util::strTag(canonicalIdStr(cr.string())));
  if (cr.bool_())
    nbt_util::putTag(tag, "elytra",
                     nbt_util::strTag(canonicalIdStr(cr.string())));
  if (cr.bool_())
    nbt_util::putTag(tag, "model",
                     nbt_util::strTag(cr.bool_() ? "slim" : "wide"));
  out.extraComponents["minecraft:profile"] = std::move(tag);
}

// ---- 71: note_block_sound --------------------------------------------------
void encodeNoteBlockSoundWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:note_block_sound");
  if (it == c.extraComponents.end() || !it->second.isString() ||
      it->second.asStringView().empty())
    return;
  Writer w;
  w.string(canonicalIdStr(it->second.asStringView()));
  out.emplace_back(71, std::move(w));
}
void decodeNoteBlockSoundWire(Reader &cr, const Registry &,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  const std::string s = cr.string();
  if (s.empty()) {
    hasUnsupported = true;
    return;
  }
  out.extraComponents["minecraft:note_block_sound"] =
      nbt_util::strTag(canonicalIdStr(s));
}

// ---- 73: base_color --------------------------------------------------------
void encodeBaseColorWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 73, "minecraft:base_color", kDyeColorEnum, out);
}
void decodeBaseColorWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:base_color", kDyeColorEnum,
                  hasUnsupported);
}

// ---- 74: pot_decorations ---------------------------------------------------
void encodePotDecorationsWire(const Registry &registry,
                              const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:pot_decorations");
  if (it == c.extraComponents.end() || !it->second.isList())
    return;
  const auto &list = it->second.asList();
  Writer w;
  writeWireCount(w, list.size(), 4);
  for (const nbt::Tag &element : list) {
    if (!element.isString())
      return;
    const int itemId = registry.tryItemId(element.asStringView());
    if (itemId < 0)
      return;
    w.varInt(itemId);
  }
  out.emplace_back(74, std::move(w));
}
void decodePotDecorationsWire(Reader &cr, const Registry &registry,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n) || n > 4) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> elems;
  elems.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    const std::string name = registry.itemName(cr.varInt());
    elems.push_back(nbt_util::strTag(name));
  }
  out.extraComponents["minecraft:pot_decorations"] =
      nbt::Tag::makeList(8, std::move(elems));
}

// ---- 77: bees --------------------------------------------------------------
void encodeBeesWire(const Registry &registry, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:bees");
  if (it == c.extraComponents.end() || !it->second.isList())
    return;
  const auto &list = it->second.asList();
  Writer w;
  writeWireCount(w, list.size());
  for (const nbt::Tag &entry : list) {
    if (!entry.isCompound())
      return;
    const nbt::Tag *ed = nbt_util::getField(entry, "entity_data");
    const auto ticksInHive = nbt_util::getInt(entry, "ticks_in_hive");
    const auto minTicks = nbt_util::getInt(entry, "min_ticks_in_hive");
    if (!ed || !ticksInHive || !minTicks)
      return;
    if (!writeTypedEntityData(w, *ed, [&](std::string_view n) {
          return entityTypeProtocolId(registry, n);
        }))
      return;
    w.varInt(static_cast<int>(*ticksInHive));
    w.varInt(static_cast<int>(*minTicks));
  }
  out.emplace_back(77, std::move(w));
}
void decodeBeesWire(Reader &cr, const Registry &, ItemComponentData &out,
                    bool &hasUnsupported, int) {
  const int n = cr.varInt();
  if (!fitsWireCollection(cr, n, 5)) {
    hasUnsupported = true;
    return;
  }
  std::vector<nbt::Tag> entries;
  entries.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    nbt::Tag ed;
    if (!readTypedEntityData(cr, ed, hasUnsupported, entityTypeProtocolName))
      return;
    const int ticksInHive = cr.varInt();
    const int minTicks = cr.varInt();
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "entity_data", std::move(ed));
    nbt_util::putTag(entry, "ticks_in_hive", nbt_util::int32Tag(ticksInHive));
    nbt_util::putTag(entry, "min_ticks_in_hive", nbt_util::int32Tag(minTicks));
    entries.push_back(std::move(entry));
  }
  out.extraComponents["minecraft:bees"] =
      nbt::Tag::makeList(10, std::move(entries));
}

// ---- 80: break_sound -------------------------------------------------------
void encodeBreakSoundWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:break_sound");
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (!writeHolderSoundEvent(w, registry, it->second))
    return;
  out.emplace_back(80, std::move(w));
}
void decodeBreakSoundWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  nbt::Tag snd;
  if (!readHolderSoundEvent(cr, snd, hasUnsupported))
    return;
  out.extraComponents["minecraft:break_sound"] = std::move(snd);
}

// ---- 81..109: Mob / Painting Variant, Sound Variant, Collar & Color --------
void encodeVillagerVariantWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 81, "minecraft:villager/variant",
                         kVillagerTypeNames, out);
}
void decodeVillagerVariantWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  decodeRegistryRefExtra(cr, out, "minecraft:villager/variant",
                         kVillagerTypeNames, hasUnsupported);
}

void encodeWolfVariantWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 82, "minecraft:wolf/variant", kWolfVariantNames,
                         out);
}
void decodeWolfVariantWire(Reader &cr, const Registry &, ItemComponentData &out,
                           bool &hasUnsupported, int) {
  decodeRegistryRefExtra(cr, out, "minecraft:wolf/variant", kWolfVariantNames,
                         hasUnsupported);
}

void encodeWolfSoundVariantWire(const Registry &, const ItemComponentData &c,
                                std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 83, "minecraft:wolf/sound_variant",
                         kWolfSoundVariantNames, out);
}
void decodeWolfSoundVariantWire(Reader &cr, const Registry &,
                                ItemComponentData &out, bool &hasUnsupported,
                                int) {
  decodeRegistryRefExtra(cr, out, "minecraft:wolf/sound_variant",
                         kWolfSoundVariantNames, hasUnsupported);
}

void encodeWolfCollarWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 84, "minecraft:wolf/collar", kDyeColorEnum, out);
}
void decodeWolfCollarWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:wolf/collar", kDyeColorEnum,
                  hasUnsupported);
}

void encodeFoxVariantWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 85, "minecraft:fox/variant", kFoxVariantEnum, out);
}
void decodeFoxVariantWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:fox/variant", kFoxVariantEnum,
                  hasUnsupported);
}

void encodeSalmonSizeWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 86, "minecraft:salmon/size", kSalmonSizeEnum, out);
}
void decodeSalmonSizeWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:salmon/size", kSalmonSizeEnum,
                  hasUnsupported);
}

void encodeParrotVariantWire(const Registry &, const ItemComponentData &c,
                             std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 87, "minecraft:parrot/variant", kParrotVariantEnum, out);
}
void decodeParrotVariantWire(Reader &cr, const Registry &,
                             ItemComponentData &out, bool &hasUnsupported,
                             int) {
  decodeEnumExtra(cr, out, "minecraft:parrot/variant", kParrotVariantEnum,
                  hasUnsupported);
}

void encodeTropicalFishPatternWire(const Registry &, const ItemComponentData &c,
                                   std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 88, "minecraft:tropical_fish/pattern",
                  kTropicalFishPatternEnum, out);
}
void decodeTropicalFishPatternWire(Reader &cr, const Registry &,
                                   ItemComponentData &out, bool &hasUnsupported,
                                   int) {
  decodeEnumExtra(cr, out, "minecraft:tropical_fish/pattern",
                  kTropicalFishPatternEnum, hasUnsupported);
}

void encodeTropicalFishBaseColorWire(const Registry &,
                                     const ItemComponentData &c,
                                     std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 89, "minecraft:tropical_fish/base_color", kDyeColorEnum,
                  out);
}
void decodeTropicalFishBaseColorWire(Reader &cr, const Registry &,
                                     ItemComponentData &out,
                                     bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:tropical_fish/base_color",
                  kDyeColorEnum, hasUnsupported);
}

void encodeTropicalFishPatternColorWire(
    const Registry &, const ItemComponentData &c,
    std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 90, "minecraft:tropical_fish/pattern_color", kDyeColorEnum,
                  out);
}
void decodeTropicalFishPatternColorWire(Reader &cr, const Registry &,
                                        ItemComponentData &out,
                                        bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:tropical_fish/pattern_color",
                  kDyeColorEnum, hasUnsupported);
}

void encodeMooshroomVariantWire(const Registry &, const ItemComponentData &c,
                                std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 91, "minecraft:mooshroom/variant", kMooshroomVariantEnum,
                  out);
}
void decodeMooshroomVariantWire(Reader &cr, const Registry &,
                                ItemComponentData &out, bool &hasUnsupported,
                                int) {
  decodeEnumExtra(cr, out, "minecraft:mooshroom/variant", kMooshroomVariantEnum,
                  hasUnsupported);
}

void encodeRabbitVariantWire(const Registry &, const ItemComponentData &c,
                             std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 92, "minecraft:rabbit/variant", kRabbitVariantEnum, out);
}
void decodeRabbitVariantWire(Reader &cr, const Registry &,
                             ItemComponentData &out, bool &hasUnsupported,
                             int) {
  decodeEnumExtra(cr, out, "minecraft:rabbit/variant", kRabbitVariantEnum,
                  hasUnsupported);
}

void encodePigVariantWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 93, "minecraft:pig/variant", kPigVariantNames, out);
}
void decodePigVariantWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  decodeRegistryRefExtra(cr, out, "minecraft:pig/variant", kPigVariantNames,
                         hasUnsupported);
}

void encodePigSoundVariantWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 94, "minecraft:pig/sound_variant",
                         kPigSoundVariantNames, out);
}
void decodePigSoundVariantWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  decodeRegistryRefExtra(cr, out, "minecraft:pig/sound_variant",
                         kPigSoundVariantNames, hasUnsupported);
}

void encodeCowVariantWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 95, "minecraft:cow/variant", kCowVariantNames, out);
}
void decodeCowVariantWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  decodeRegistryRefExtra(cr, out, "minecraft:cow/variant", kCowVariantNames,
                         hasUnsupported);
}

void encodeCowSoundVariantWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 96, "minecraft:cow/sound_variant",
                         kCowSoundVariantNames, out);
}
void decodeCowSoundVariantWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  decodeRegistryRefExtra(cr, out, "minecraft:cow/sound_variant",
                         kCowSoundVariantNames, hasUnsupported);
}

void encodeChickenVariantWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 97, "minecraft:chicken/variant",
                         kChickenVariantNames, out);
}
void decodeChickenVariantWire(Reader &cr, const Registry &,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  decodeRegistryRefExtra(cr, out, "minecraft:chicken/variant",
                         kChickenVariantNames, hasUnsupported);
}

void encodeChickenSoundVariantWire(const Registry &, const ItemComponentData &c,
                                   std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 98, "minecraft:chicken/sound_variant",
                         kChickenSoundVariantNames, out);
}
void decodeChickenSoundVariantWire(Reader &cr, const Registry &,
                                   ItemComponentData &out, bool &hasUnsupported,
                                   int) {
  decodeRegistryRefExtra(cr, out, "minecraft:chicken/sound_variant",
                         kChickenSoundVariantNames, hasUnsupported);
}

void encodeZombieNautilusVariantWire(const Registry &,
                                     const ItemComponentData &c,
                                     std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 99, "minecraft:zombie_nautilus/variant",
                         kZombieNautilusVariantNames, out);
}
void decodeZombieNautilusVariantWire(Reader &cr, const Registry &,
                                     ItemComponentData &out,
                                     bool &hasUnsupported, int) {
  decodeRegistryRefExtra(cr, out, "minecraft:zombie_nautilus/variant",
                         kZombieNautilusVariantNames, hasUnsupported);
}

void encodeFrogVariantWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 100, "minecraft:frog/variant", kFrogVariantNames,
                         out);
}
void decodeFrogVariantWire(Reader &cr, const Registry &, ItemComponentData &out,
                           bool &hasUnsupported, int) {
  decodeRegistryRefExtra(cr, out, "minecraft:frog/variant", kFrogVariantNames,
                         hasUnsupported);
}

void encodeHorseVariantWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 101, "minecraft:horse/variant", kHorseVariantEnum, out);
}
void decodeHorseVariantWire(Reader &cr, const Registry &,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:horse/variant", kHorseVariantEnum,
                  hasUnsupported);
}

void encodePaintingVariantWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find("minecraft:painting/variant");
  if (it == c.extraComponents.end())
    return;
  Writer w;
  if (it->second.isString()) {
    const int id =
        lookupStaticId(kPaintingVariantNames, it->second.asStringView());
    if (id < 0)
      return;
    w.varInt(id + 1);
  } else if (it->second.isCompound()) {
    const auto width = nbt_util::getInt(it->second, "width");
    const auto height = nbt_util::getInt(it->second, "height");
    const auto assetId = nbt_util::getString(it->second, "asset_id");
    if (!width || !height || *width <= 0 || *height <= 0 || !assetId ||
        assetId->empty())
      return;
    w.varInt(0);
    w.varInt(static_cast<int>(*width));
    w.varInt(static_cast<int>(*height));
    w.string(canonicalIdStr(*assetId));
    const nbt::Tag *title = nbt_util::getField(it->second, "title");
    w.bool_(title != nullptr);
    if (title)
      writeWireNbtTag(w, *title);
    const nbt::Tag *author = nbt_util::getField(it->second, "author");
    w.bool_(author != nullptr);
    if (author)
      writeWireNbtTag(w, *author);
  } else {
    return;
  }
  out.emplace_back(102, std::move(w));
}
void decodePaintingVariantWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  const int idPlusOne = cr.varInt();
  if (idPlusOne > 0) {
    const std::string_view name =
        lookupStaticName(kPaintingVariantNames, idPlusOne - 1);
    if (name.empty()) {
      hasUnsupported = true;
      return;
    }
    out.extraComponents["minecraft:painting/variant"] = nbt_util::strTag(name);
    return;
  }
  if (idPlusOne == 0) {
    const int width = cr.varInt();
    const int height = cr.varInt();
    const std::string assetId = cr.string();
    if (width <= 0 || height <= 0 || assetId.empty()) {
      hasUnsupported = true;
      return;
    }
    nbt::Tag tag = nbt_util::compoundTag();
    nbt_util::putTag(tag, "width", nbt_util::int32Tag(width));
    nbt_util::putTag(tag, "height", nbt_util::int32Tag(height));
    nbt_util::putTag(tag, "asset_id",
                     nbt_util::strTag(canonicalIdStr(assetId)));
    if (cr.bool_()) {
      nbt::Tag title;
      if (!readWireTextComponentTag(cr, title)) {
        hasUnsupported = true;
        return;
      }
      nbt_util::putTag(tag, "title", std::move(title));
    }
    if (cr.bool_()) {
      nbt::Tag author;
      if (!readWireTextComponentTag(cr, author)) {
        hasUnsupported = true;
        return;
      }
      nbt_util::putTag(tag, "author", std::move(author));
    }
    out.extraComponents["minecraft:painting/variant"] = std::move(tag);
    return;
  }
  hasUnsupported = true;
}

void encodeLlamaVariantWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 103, "minecraft:llama/variant", kLlamaVariantEnum, out);
}
void decodeLlamaVariantWire(Reader &cr, const Registry &,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:llama/variant", kLlamaVariantEnum,
                  hasUnsupported);
}

void encodeAxolotlVariantWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 104, "minecraft:axolotl/variant", kAxolotlVariantEnum,
                  out);
}
void decodeAxolotlVariantWire(Reader &cr, const Registry &,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  decodeEnumExtra(cr, out, "minecraft:axolotl/variant", kAxolotlVariantEnum,
                  hasUnsupported);
}

void encodeCatVariantWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 105, "minecraft:cat/variant", kCatVariantNames,
                         out);
}
void decodeCatVariantWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  decodeRegistryRefExtra(cr, out, "minecraft:cat/variant", kCatVariantNames,
                         hasUnsupported);
}

void encodeCatSoundVariantWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  encodeRegistryRefExtra(c, 106, "minecraft:cat/sound_variant",
                         kCatSoundVariantNames, out);
}
void decodeCatSoundVariantWire(Reader &cr, const Registry &,
                               ItemComponentData &out, bool &hasUnsupported,
                               int) {
  decodeRegistryRefExtra(cr, out, "minecraft:cat/sound_variant",
                         kCatSoundVariantNames, hasUnsupported);
}

void encodeCatCollarWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 107, "minecraft:cat/collar", kDyeColorEnum, out);
}
void decodeCatCollarWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:cat/collar", kDyeColorEnum,
                  hasUnsupported);
}

void encodeSheepColorWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 108, "minecraft:sheep/color", kDyeColorEnum, out);
}
void decodeSheepColorWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:sheep/color", kDyeColorEnum,
                  hasUnsupported);
}

void encodeShulkerColorWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  encodeEnumExtra(c, 109, "minecraft:shulker/color", kDyeColorEnum, out);
}
void decodeShulkerColorWire(Reader &cr, const Registry &,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  decodeEnumExtra(cr, out, "minecraft:shulker/color", kDyeColorEnum,
                  hasUnsupported);
}

std::optional<nbt::Tag> parseCustomDataString(const nbt::Tag &tag) {
  command::StringReader reader(tag.asStringView());
  reader.skipWhitespace();
  auto compound = command::parseSnbtCompound(reader);
  reader.skipWhitespace();
  return reader.canRead() ? std::nullopt : std::move(compound);
}

template <int Id, std::uint8_t Type = 10>
void encodeNbtComponentWire(const Registry &, const ItemComponentData &c,
                             std::vector<std::pair<int, Writer>> &out) {
  const auto it = c.extraComponents.find(std::string(dataComponentNameById(Id)));
  if (it == c.extraComponents.end())
    return;
  const nbt::Tag *value = &it->second;
  std::optional<nbt::Tag> canonical;
  if constexpr (Id == 0) {
    if (value->isString()) {
      canonical = parseCustomDataString(*value);
      if (!canonical)
        return;
      value = &*canonical;
    }
  }
  if (value->type() != Type)
    return;
  Writer w;
  if constexpr (Id == 22)
    writeWireNbtTag(w, nbt::Tag::makeCompound());
  else
    writeWireNbtTag(w, *value);
  out.emplace_back(Id, std::move(w));
}

template <int Id, std::uint8_t Type = 10>
void decodeNbtComponentWire(Reader &cr, const Registry &, ItemComponentData &out,
                             bool &hasUnsupported, int) {
  nbt::Tag tag;
  if (!readWireNbtTag(cr, tag)) {
    hasUnsupported = true;
    return;
  }
  if constexpr (Id == 0) {
    if (tag.isString()) {
      if (auto compound = parseCustomDataString(tag))
        tag = std::move(*compound);
    }
  }
  if (tag.type() != Type) {
    hasUnsupported = true;
    return;
  }
  if constexpr (Id == 22)
    tag = nbt::Tag::makeCompound();
  out.extraComponents[std::string(dataComponentNameById(Id))] = std::move(tag);
}

// DataComponentType.Builder falls back to a registry-aware NBT codec when
// no explicit stream codec is registered (0, 22, 47, 57, 66, 78, 79).
constexpr std::array<ComponentWireCodecEntry, 110> kComponentWireTable{{
    {0, encodeNbtComponentWire<0>, decodeNbtComponentWire<0>},
    {1, encodeMaxStackSizeWire, decodeMaxStackSizeWire},
    {2, encodeMaxDamageWire, decodeMaxDamageWire},
    {3, encodeDamageWire, decodeDamageWire},
    {4, encodeUnbreakableWire, decodeUnbreakableWire},
    {5, encodeUseEffectsWire, decodeUseEffectsWire},
    {6, encodeCustomNameWire, decodeCustomNameWire},
    {7, encodeMinAttackChargeWire, decodeMinAttackChargeWire},
    {8, encodeDamageTypeWire, decodeDamageTypeWire},
    {9, encodeItemNameWire, decodeItemNameWire},
    {10, encodeItemModelWire, decodeItemModelWire},
    {11, encodeLoreWire, decodeLoreWire},
    {12, encodeRarityWire, decodeRarityWire},
    {13, encodeEnchantmentsWire, decodeEnchantmentsWire},
    {14, nullptr, decodeCanPlaceOnWire, encodeCanPlaceOnWire},
    {15, nullptr, decodeCanBreakWire, encodeCanBreakWire},
    {16, encodeAttributeModifiersWire, decodeAttributeModifiersWire},
    {17, encodeCustomModelDataWire, decodeCustomModelDataWire},
    {18, encodeTooltipDisplayWire, decodeTooltipDisplayWire},
    {19, encodeRepairCostWire, decodeRepairCostWire},
    {20, encodeCreativeSlotLockWire, decodeCreativeSlotLockWire},
    {21, encodeEnchantmentGlintOverrideWire, decodeEnchantmentGlintOverrideWire},
    {22, encodeNbtComponentWire<22>, decodeNbtComponentWire<22>},
    {23, encodeFoodWire, decodeFoodWire},
    {24, encodeConsumableWire, decodeConsumableWire},
    {25, nullptr, decodeUseRemainderWire, encodeUseRemainderWire},
    {26, encodeUseCooldownWire, decodeUseCooldownWire},
    {27, encodeDamageResistantWire, decodeDamageResistantWire},
    {28, encodeToolWire, decodeToolWire},
    {29, encodeWeaponWire, decodeWeaponWire},
    {30, encodeAttackRangeWire, decodeAttackRangeWire},
    {31, encodeEnchantableWire, decodeEnchantableWire},
    {32, encodeEquippableWire, decodeEquippableWire},
    {33, encodeRepairableWire, decodeRepairableWire},
    {34, encodeGliderWire, decodeGliderWire},
    {35, encodeTooltipStyleWire, decodeTooltipStyleWire},
    {36, encodeDeathProtectionWire, decodeDeathProtectionWire},
    {37, encodeBlocksAttacksWire, decodeBlocksAttacksWire},
    {38, encodePiercingWeaponWire, decodePiercingWeaponWire},
    {39, encodeKineticWeaponWire, decodeKineticWeaponWire},
    {40, encodeSwingAnimationWire, decodeSwingAnimationWire},
    {41, encodeAdditionalTradeCostWire, decodeAdditionalTradeCostWire},
    {42, encodeStoredEnchantmentsWire, decodeStoredEnchantmentsWire},
    {43, encodeDyeWire, decodeDyeWire},
    {44, encodeDyedColorWire, decodeDyedColorWire},
    {45, encodeMapColorWire, decodeMapColorWire},
    {46, encodeMapIdWire, decodeMapIdWire},
    {47, encodeNbtComponentWire<47>, decodeNbtComponentWire<47>},
    {48, encodeMapPostProcessingWire, decodeMapPostProcessingWire},
    {49, nullptr, decodeChargedProjectilesWire, encodeChargedProjectilesWire},
    {50, nullptr, decodeBundleContentsWire, encodeBundleContentsWire},
    {51, encodePotionContentsWire, decodePotionContentsWire},
    {52, encodePotionDurationScaleWire, decodePotionDurationScaleWire},
    {53, encodeSuspiciousStewEffectsWire, decodeSuspiciousStewEffectsWire},
    {54, encodeWritableBookWire, decodeWritableBookWire},
    {55, encodeWrittenBookWire, decodeWrittenBookWire},
    {56, encodeTrimWire, decodeTrimWire},
    {57, encodeNbtComponentWire<57>, decodeNbtComponentWire<57>},
    {58, encodeEntityDataWire, decodeEntityDataWire},
    {59, encodeBucketEntityDataWire, decodeBucketEntityDataWire},
    {60, encodeBlockEntityDataWire, decodeBlockEntityDataWire},
    {61, encodeInstrumentWire, decodeInstrumentWire},
    {62, encodeProvidesTrimMaterialWire, decodeProvidesTrimMaterialWire},
    {63, encodeOminousBottleAmplifierWire, decodeOminousBottleAmplifierWire},
    {64, encodeJukeboxPlayableWire, decodeJukeboxPlayableWire},
    {65, encodeProvidesBannerPatternsWire, decodeProvidesBannerPatternsWire},
    {66, encodeNbtComponentWire<66, 9>, decodeNbtComponentWire<66, 9>},
    {67, encodeLodestoneTrackerWire, decodeLodestoneTrackerWire},
    {68, encodeFireworkExplosionWire, decodeFireworkExplosionWire},
    {69, encodeFireworksWire, decodeFireworksWire},
    {70, encodeProfileWire, decodeProfileWire},
    {71, encodeNoteBlockSoundWire, decodeNoteBlockSoundWire},
    {72, encodeBannerPatternsWire, decodeBannerPatternsWire},
    {73, encodeBaseColorWire, decodeBaseColorWire},
    {74, encodePotDecorationsWire, decodePotDecorationsWire},
    {75, nullptr, decodeContainerWire, encodeContainerWire},
    {76, encodeBlockStateWire, decodeBlockStateWire},
    {77, encodeBeesWire, decodeBeesWire},
    {78, encodeNbtComponentWire<78>, decodeNbtComponentWire<78>},
    {79, encodeNbtComponentWire<79>, decodeNbtComponentWire<79>},
    {80, encodeBreakSoundWire, decodeBreakSoundWire},
    {81, encodeVillagerVariantWire, decodeVillagerVariantWire},
    {82, encodeWolfVariantWire, decodeWolfVariantWire},
    {83, encodeWolfSoundVariantWire, decodeWolfSoundVariantWire},
    {84, encodeWolfCollarWire, decodeWolfCollarWire},
    {85, encodeFoxVariantWire, decodeFoxVariantWire},
    {86, encodeSalmonSizeWire, decodeSalmonSizeWire},
    {87, encodeParrotVariantWire, decodeParrotVariantWire},
    {88, encodeTropicalFishPatternWire, decodeTropicalFishPatternWire},
    {89, encodeTropicalFishBaseColorWire, decodeTropicalFishBaseColorWire},
    {90, encodeTropicalFishPatternColorWire, decodeTropicalFishPatternColorWire},
    {91, encodeMooshroomVariantWire, decodeMooshroomVariantWire},
    {92, encodeRabbitVariantWire, decodeRabbitVariantWire},
    {93, encodePigVariantWire, decodePigVariantWire},
    {94, encodePigSoundVariantWire, decodePigSoundVariantWire},
    {95, encodeCowVariantWire, decodeCowVariantWire},
    {96, encodeCowSoundVariantWire, decodeCowSoundVariantWire},
    {97, encodeChickenVariantWire, decodeChickenVariantWire},
    {98, encodeChickenSoundVariantWire, decodeChickenSoundVariantWire},
    {99, encodeZombieNautilusVariantWire, decodeZombieNautilusVariantWire},
    {100, encodeFrogVariantWire, decodeFrogVariantWire},
    {101, encodeHorseVariantWire, decodeHorseVariantWire},
    {102, encodePaintingVariantWire, decodePaintingVariantWire},
    {103, encodeLlamaVariantWire, decodeLlamaVariantWire},
    {104, encodeAxolotlVariantWire, decodeAxolotlVariantWire},
    {105, encodeCatVariantWire, decodeCatVariantWire},
    {106, encodeCatSoundVariantWire, decodeCatSoundVariantWire},
    {107, encodeCatCollarWire, decodeCatCollarWire},
    {108, encodeSheepColorWire, decodeSheepColorWire},
    {109, encodeShulkerColorWire, decodeShulkerColorWire},
}};

constexpr auto kComponentWireIds = [] {
  std::array<int, kComponentWireTable.size()> ids{};
  for (std::size_t i = 0; i < kComponentWireTable.size(); ++i)
    ids[i] = kComponentWireTable[i].protocolId;
  return ids;
}();

const ComponentWireCodecEntry *findWireCodecEntry(int compId) noexcept {
  const auto it = std::lower_bound(
      kComponentWireTable.begin(), kComponentWireTable.end(), compId,
      [](const ComponentWireCodecEntry &e, int id) {
        return e.protocolId < id;
      });
  if (it != kComponentWireTable.end() && it->protocolId == compId)
    return &(*it);
  return nullptr;
}

bool decodeSingleWireComponent(int compId, Reader &cr, const Registry &registry,
                               ItemComponentData &compData,
                               bool &hasUnsupportedComponent, int depth) {
  const ComponentWireCodecEntry *entry = findWireCodecEntry(compId);
  if (!entry) {
    hasUnsupportedComponent = true;
    return false;
  }
  entry->decode(cr, registry, compData, hasUnsupportedComponent, depth);
  return !hasUnsupportedComponent;
}

bool decodeComponentPatchImpl(Reader &in, const Registry &registry,
                              bool delimited, ItemComponentData &compData,
                              bool &hasUnsupportedComponent, int depth) {
  if (depth > kMaxComponentDepth)
    throw ProtocolError("item component nesting exceeds maximum depth");
  const int added = in.varInt();
  const int removed = in.varInt();
  if (added < 0 || removed < 0 ||
      static_cast<std::size_t>(added) + static_cast<std::size_t>(removed) >
          in.remaining())
    throw ProtocolError("invalid components");

  for (int i = 0; i < added; ++i) {
    const int compId = in.varInt();
    if (const std::string_view compName = dataComponentNameById(compId);
        !compName.empty()) {
      compData.unmarkComponentRemoved(compName);
    }
    if (delimited) {
      const int size = in.varInt();
      if (size < 0)
        throw ProtocolError("invalid component size");
      auto rawBytes = in.raw(size);
      try {
        Reader cr{rawBytes};
        (void)decodeSingleWireComponent(compId, cr, registry, compData,
                                        hasUnsupportedComponent, depth);
        if (!cr.empty())
          hasUnsupportedComponent = true;
      } catch (...) {
        hasUnsupportedComponent = true;
      }
    } else {
      (void)decodeSingleWireComponent(compId, in, registry, compData,
                                      hasUnsupportedComponent, depth);
      if (hasUnsupportedComponent)
        return false;
    }
  }
  for (int i = 0; i < removed; ++i) {
    const int compId = in.varInt();
    const std::string_view compName = dataComponentNameById(compId);
    if (compName.empty()) {
      hasUnsupportedComponent = true;
      if (!delimited)
        return false;
      continue;
    }
    compData.markComponentRemoved(compName);
  }
  return true;
}

bool hasWirePrototypeComponent(const Item &item, int id) {
  return itemPrototypeHasComponent(item, dataComponentNameById(id));
}

std::uint8_t emptyComponentTagType(int id) {
  switch (id) {
  case 13:
  case 42:
  case 51:
  case 54:
  case 76:
    return 10;
  case 49:
  case 50:
  case 75:
    return 9;
  default:
    return 0;
  }
}

bool isExplicitEmptyComponent(int id, const nbt::Tag &tag) {
  const auto type = emptyComponentTagType(id);
  return (type == 10 && tag.isCompound() && tag.asCompound().empty()) ||
         (type == 9 && tag.isList() && tag.asList().empty());
}

bool hasEmptyWirePrototype(const Item &item, int id) {
  switch (id) {
  case 13:
  case 42:
  case 49:
  case 50:
  case 51:
  case 54:
  case 75:
    return hasWirePrototypeComponent(item, id);
  default:
    return false;
  }
}

bool matchesWirePrototype(const Item &item, int id, const nbt::Tag &value) {
  if (id == 18 && value.isCompound()) {
    const auto *hidden = value.get("hidden_components");
    return !nbt_util::getBool(value, "hide_tooltip").value_or(false) &&
           (!hidden || (hidden->isList() && hidden->asList().empty()));
  }
  if (id == 52) {
    const auto scale = tagAsFloat(value);
    return (&item == &Items::TIPPED_ARROW && scale == 0.125f) ||
           (&item == &Items::LINGERING_POTION && scale == 0.25f);
  }
  return false;
}

std::vector<int> wireRemovalIds(const ItemComponentData &components,
                                 const Item *item) {
  std::vector<int> ids;
  ids.reserve(components.removedComponents.size());
  for (const auto &name : components.removedComponents) {
    if (const auto id = dataComponentIdByName(name);
        id && (!item || hasWirePrototypeComponent(*item, *id)))
      ids.push_back(*id);
  }
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

void attachWirePatch(ItemStack &stack, ItemComponentData data) {
  if (stack.empty() || data.empty())
    return;
  const Item &item = *stack.item();
  std::erase_if(data.removedComponents, [&](const std::string &name) {
    const auto id = dataComponentIdByName(name);
    return !id || !hasWirePrototypeComponent(item, *id);
  });
  std::erase_if(data.extraComponents, [&](const auto &entry) {
    const auto id = dataComponentIdByName(entry.first);
    return id && (matchesWirePrototype(item, *id, entry.second) ||
                  (isExplicitEmptyComponent(*id, entry.second) &&
                   hasEmptyWirePrototype(item, *id)));
  });
  if (data.damage == 0 && item.maxDamage() > 0)
    data.hasExplicitDamage = false;
  if (!data.empty())
    stack.components = std::make_shared<ItemComponentData>(std::move(data));
}

} // namespace

namespace {

void encodeItemComponentsAtDepth(const Registry &registry,
                                 const ItemComponentData &c,
                                 std::vector<std::pair<int, Writer>> &encoded,
                                 int depth) {
  if (depth > kMaxComponentDepth)
    throw ProtocolError("item component nesting exceeds maximum depth");
  // 26.1 DataComponentType 数字 ID 的序列化顺序由 kComponentWireTable 固定（协议 ID 升序）。
  for (const ComponentWireCodecEntry &entry : kComponentWireTable) {
    const int id = entry.protocolId;
    const auto name = dataComponentNameById(id);
    if (c.isComponentRemoved(name))
      continue;
    const auto before = encoded.size();
    if (entry.encodeAtDepth)
      entry.encodeAtDepth(registry, c, encoded, depth);
    else
      entry.encode(registry, c, encoded);
    if (encoded.size() != before || !emptyComponentTagType(id))
      continue;
    const auto it = c.extraComponents.find(std::string(name));
    if (c.explicitEmptyComponents.contains(name) ||
        (it != c.extraComponents.end() && isExplicitEmptyComponent(id, it->second))) {
      Writer w;
      if (id == 51) {
        w.bool_(false);
        w.bool_(false);
      }
      w.varInt(0);
      if (id == 51)
        w.bool_(false);
      encoded.emplace_back(id, std::move(w));
    }
  }
  if (!c.removedComponents.empty() && !encoded.empty()) {
    std::erase_if(encoded, [&](const auto &entry) {
      const std::string_view name = dataComponentNameById(entry.first);
      return !name.empty() && c.isComponentRemoved(name);
    });
  }
}

} // namespace

void encodeItemComponents(const Registry &registry,
                          const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &encoded) {
  encodeItemComponentsAtDepth(registry, c, encoded, 0);
}

std::span<const int> registeredComponentWireIds() noexcept {
  return kComponentWireIds;
}

bool isComponentWireSupported(int protocolId) noexcept {
  return findWireCodecEntry(protocolId) != nullptr;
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

namespace {

void writeComponentPatchForItem(Writer &out, const Registry &registry,
                                const ItemComponentData &c, const Item *item,
                                int depth) {
  std::vector<std::pair<int, Writer>> encoded;
  encodeItemComponentsAtDepth(registry, c, encoded, depth);
  const auto removedIds = wireRemovalIds(c, item);
  if (item) {
    std::erase_if(encoded, [&](const auto &entry) {
      const int id = entry.first;
      if (id == 3)
        return c.damage == 0 && item->maxDamage() > 0;
      if (id == 18 || id == 52) {
        const auto it = c.extraComponents.find(std::string(dataComponentNameById(id)));
        if (it != c.extraComponents.end() && matchesWirePrototype(*item, id, it->second))
          return true;
      }
      const auto &bytes = entry.second.data;
      const std::size_t emptySize = id == 51 ? 4 : 1;
      return bytes.size() == emptySize &&
             std::all_of(bytes.begin(), bytes.end(), [](auto byte) { return byte == 0; }) &&
             hasEmptyWirePrototype(*item, id);
    });
  }
  out.varInt(static_cast<int>(encoded.size()));
  out.varInt(static_cast<int>(removedIds.size()));
  for (const auto &[cid, w] : encoded) {
    out.varInt(cid);
    out.raw(w.data);
  }
  for (int cid : removedIds)
    out.varInt(cid);
}

void writeStackComponentPatch(Writer &out, const Registry &registry,
                              const ItemStack &stack, int depth) {
  if (depth > kMaxComponentDepth)
    throw ProtocolError("item component nesting exceeds maximum depth");
  if (stack.components) {
    writeComponentPatchForItem(out, registry, *stack.components, stack.item(), depth);
  } else {
    out.varInt(0);
    out.varInt(0);
  }
}

} // namespace

void writeComponentPatch(Writer &out, const Registry &registry,
                         const ItemComponentData &c) {
  writeComponentPatchForItem(out, registry, c, nullptr, 0);
}

void writeItemStack(Writer &out, const Registry &registry,
                    const ItemStack &item) {
  if (item.empty()) {
    out.varInt(0);
    return;
  }
  out.varInt(item.count);
  out.varInt(registry.itemId(item.item()));
  writeStackComponentPatch(out, registry, item, 0);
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
  if (count > 99)
    throw ProtocolError("invalid item stack count");
  const int itemId = in.varInt();
  ItemStack item = itemStack(registry.itemName(itemId), count);
  ItemComponentData compData;
  // 与 `writeComponentPatch` 对称：组件载荷不定长，因此 delimited=false。
  // 返回 false 表示载荷无法完整解析（未知组件/越界），此时读取位置已不可信。
  if (!decodeComponentPatch(in, registry, /*delimited=*/false, compData))
    throw ProtocolError("unsupported item components");
  attachWirePatch(item, std::move(compData));
  return item;
}

codec::CodecResult<ItemStack>
StreamCodec<ItemStack>::read(Reader &in, const Registry &registry) {
  try {
    return codec::CodecResult<ItemStack>::ok(readItemStack(in, registry));
  } catch (const ProtocolError &e) {
    return codec::CodecResult<ItemStack>::fail(codec::CodecErrorCode::Corrupt,
                                               e.what());
  } catch (const nbt::Error &e) {
    return codec::CodecResult<ItemStack>::fail(codec::CodecErrorCode::Corrupt,
                                               e.what());
  } catch (const std::bad_alloc &) {
    return codec::CodecResult<ItemStack>::fail(
        codec::CodecErrorCode::Corrupt, "out of memory decoding item stack");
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

HashedPatchMap hashComponentPatch(const Registry &registry,
                                  const ItemComponentData &c, const Item *item);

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
    const auto subPatch = hashComponentPatch(registry, *sub.components, sub.item());
    if (!subPatch.addedComponents.empty() ||
        !subPatch.removedComponents.empty()) {
      std::vector<std::pair<std::int32_t, std::int32_t>> compEntries;
      compEntries.reserve(subPatch.addedComponents.size() +
                          subPatch.removedComponents.size());
      for (const auto &[cid, h] : subPatch.addedComponents) {
        const std::string_view cname = dataComponentNameById(cid);
        if (!cname.empty())
          compEntries.emplace_back(hash_ops::stringVal(cname), h);
      }
      for (int cid : subPatch.removedComponents) {
        const std::string_view cname = dataComponentNameById(cid);
        if (!cname.empty()) {
          compEntries.emplace_back(
              hash_ops::stringVal("!" + std::string(cname)),
              hash_ops::map({}));
        }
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
  if (depth > nbt::kMaxDepth)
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
      auto h = hashNbtTag(unwrapNbtListEntry(el), depth + 1);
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

using HashEntries = std::vector<std::pair<std::int32_t, std::int32_t>>;

void addHash(HashEntries &entries, std::string_view field, std::int32_t value) {
  entries.emplace_back(hash_ops::stringVal(field), value);
}

std::int32_t hashTextComponent(const nbt::Tag &tag, int depth = 0,
                               std::span<const std::int32_t> siblings = {});

std::int32_t hashTextList(const nbt::Tag &tag, int depth) {
  std::vector<std::int32_t> items;
  for (const auto &entry : tag.asList())
    items.push_back(hashTextComponent(unwrapNbtListEntry(entry), depth + 1));
  return hash_ops::list(items);
}

std::int32_t hashTextComponent(const nbt::Tag &tag, int depth,
                               std::span<const std::int32_t> siblings) {
  if (depth > nbt::kMaxDepth)
    return hash_ops::empty();
  if (tag.isString()) {
    const auto text = hash_ops::stringVal(tag.asStringView());
    if (siblings.empty())
      return text;
    return hash_ops::map({{hash_ops::stringVal("text"), text},
                          {hash_ops::stringVal("extra"), hash_ops::list(siblings)}});
  }
  if (tag.isList() && !tag.asList().empty()) {
    const auto &list = tag.asList();
    std::vector<std::int32_t> extra;
    extra.reserve(list.size() - 1 + siblings.size());
    for (std::size_t i = 1; i < list.size(); ++i)
      extra.push_back(hashTextComponent(unwrapNbtListEntry(list[i]), depth + 1));
    extra.insert(extra.end(), siblings.begin(), siblings.end());
    return hashTextComponent(unwrapNbtListEntry(list.front()), depth + 1, extra);
  }
  if (!tag.isCompound())
    return hashNbtTag(tag).value_or(hash_ops::empty());
  HashEntries fields;
  for (const auto &[key, value] : tag.asCompound()) {
    if (key == "type")
      continue; // The persistent component codec emits the inferred form.
    if (key == "bold" || key == "italic" || key == "underlined" ||
        key == "strikethrough" || key == "obfuscated") {
      addHash(fields, key, hash_ops::boolean(value.asNumber() != 0));
    } else if (key == "extra" && !siblings.empty()) {
      continue;
    } else if ((key == "extra" || key == "with") && value.isList()) {
      if (!value.asList().empty())
        addHash(fields, key, hashTextList(value, depth));
    } else if (key == "separator") {
      addHash(fields, key, hashTextComponent(value, depth + 1));
    } else if (const auto hash = hashNbtTag(value, depth + 1)) {
      addHash(fields, key, *hash);
    }
  }
  if (!siblings.empty()) {
    const auto *existing = tag.get("extra");
    std::vector<std::int32_t> extra;
    if (existing && existing->isList()) {
      for (const auto &entry : existing->asList())
        extra.push_back(hashTextComponent(unwrapNbtListEntry(entry), depth + 1));
    }
    extra.insert(extra.end(), siblings.begin(), siblings.end());
    addHash(fields, "extra", hash_ops::list(extra));
  }
  if (fields.size() == 1) {
    if (const auto text = nbt_util::getString(tag, "text"))
      return hash_ops::stringVal(*text);
  }
  return hash_ops::map(std::move(fields));
}

std::int32_t hashFilterable(std::int32_t raw,
                            std::optional<std::int32_t> filtered = std::nullopt) {
  HashEntries fields{{hash_ops::stringVal("raw"), raw}};
  if (filtered)
    addHash(fields, "filtered", *filtered);
  return hash_ops::map(std::move(fields));
}

std::optional<std::int32_t> hashTrimMaterial(const nbt::Tag &tag) {
  if (tag.isString())
    return hash_ops::stringVal(canonicalIdStr(tag.asStringView()));
  const auto asset = nbt_util::getString(tag, "asset_name");
  const auto *description = tag.get("description");
  if (!asset || !description)
    return std::nullopt;
  HashEntries fields;
  addHash(fields, "asset_name", hash_ops::stringVal(*asset));
  addHash(fields, "description", hashTextComponent(*description));
  if (const auto *overrides = tag.get("override_armor_assets");
      overrides && overrides->isCompound() && !overrides->asCompound().empty()) {
    HashEntries entries;
    for (const auto &[key, suffix] : overrides->asCompound())
      addHash(entries, canonicalIdStr(key), hash_ops::stringVal(suffix.asStringView()));
    addHash(fields, "override_armor_assets", hash_ops::map(std::move(entries)));
  }
  return hash_ops::map(std::move(fields));
}

std::optional<std::int32_t> hashTrimPattern(const nbt::Tag &tag) {
  if (tag.isString())
    return hash_ops::stringVal(canonicalIdStr(tag.asStringView()));
  const auto asset = nbt_util::getString(tag, "asset_id");
  const auto *description = tag.get("description");
  if (!asset || !description)
    return std::nullopt;
  return hash_ops::map({
      {hash_ops::stringVal("asset_id"), hash_ops::stringVal(canonicalIdStr(*asset))},
      {hash_ops::stringVal("description"), hashTextComponent(*description)},
      {hash_ops::stringVal("decal"), hash_ops::boolean(nbt_util::getBool(tag, "decal").value_or(false))},
  });
}

std::optional<std::int32_t> hashDirectInstrument(const nbt::Tag &tag) {
  const auto *sound = tag.get("sound_event");
  const auto duration = getFloatField(tag, "use_duration");
  const auto range = getFloatField(tag, "range");
  const auto *description = tag.get("description");
  if (!sound || !duration || !range || !description)
    return std::nullopt;
  std::int32_t soundHash;
  if (sound->isString()) {
    soundHash = hash_ops::stringVal(canonicalIdStr(sound->asStringView()));
  } else {
    const auto id = nbt_util::getString(*sound, "sound_id");
    if (!id)
      return std::nullopt;
    HashEntries soundFields;
    addHash(soundFields, "sound_id", hash_ops::stringVal(canonicalIdStr(*id)));
    if (const auto fixedRange = getFloatField(*sound, "range"))
      addHash(soundFields, "range", hash_ops::floatVal(*fixedRange));
    soundHash = hash_ops::map(std::move(soundFields));
  }
  return hash_ops::map({
      {hash_ops::stringVal("sound_event"), soundHash},
      {hash_ops::stringVal("use_duration"), hash_ops::floatVal(*duration)},
      {hash_ops::stringVal("range"), hash_ops::floatVal(*range)},
      {hash_ops::stringVal("description"), hashTextComponent(*description)},
  });
}

std::int32_t hashEmptyComponent(int id) {
  if (emptyComponentTagType(id) == 9)
    return hash_ops::list({});
  return hash_ops::map({});
}

std::optional<std::int32_t> hashExtraComponent(int id, const nbt::Tag &tag) {
  if (id == 61)
    return hashDirectInstrument(tag);
  if (isExplicitEmptyComponent(id, tag))
    return hashEmptyComponent(id);
  if (id == 62)
    return hashTrimMaterial(tag);
  // These fields use typed DynamicOps calls. NbtOps stores Codec.BOOL as
  // TAG_Byte, which hashes differently when converted as an arbitrary tag.
  if (id == 21)
    return hash_ops::boolean(tag.asNumber() != 0);
  if (id == 7 || id == 52)
    return hash_ops::floatVal(tagAsFloat(tag).value_or(0.0f));
  if (id == 45 || id == 63)
    return hash_ops::intVal(static_cast<std::int32_t>(tag.asNumber()));
  if (id == 22 || id == 34)
    return hash_ops::map({});
  if (id == 0 && tag.isString()) {
    const auto compound = parseCustomDataString(tag);
    return compound ? hashNbtTag(*compound) : std::nullopt;
  }
  if (id == 11 && tag.isList())
    return hashTextList(tag, 0);
  if (id == 47 && tag.isCompound()) {
    HashEntries markers;
    for (const auto &[name, marker] : tag.asCompound()) {
      const auto type = nbt_util::getString(marker, "type");
      const auto x = nbt_util::getReal(marker, "x");
      const auto z = nbt_util::getReal(marker, "z");
      const auto rotation = getFloatField(marker, "rotation");
      if (!type || !x || !z || !rotation)
        return std::nullopt;
      HashEntries fields;
      addHash(fields, "type", hash_ops::stringVal(canonicalIdStr(*type)));
      addHash(fields, "x", hash_ops::doubleVal(*x));
      addHash(fields, "z", hash_ops::doubleVal(*z));
      addHash(fields, "rotation", hash_ops::floatVal(*rotation));
      addHash(markers, name, hash_ops::map(std::move(fields)));
    }
    return hash_ops::map(std::move(markers));
  }
  if (id == 57 && tag.isCompound()) {
    HashEntries entries;
    for (const auto &[block, property] : tag.asCompound())
      addHash(entries, canonicalIdStr(block), hash_ops::stringVal(property.asStringView()));
    return hash_ops::map(std::move(entries));
  }
  if (id == 66 && tag.isList()) {
    std::vector<std::int32_t> recipes;
    for (const auto &recipe : tag.asList())
      recipes.push_back(hash_ops::stringVal(canonicalIdStr(recipe.asStringView())));
    return hash_ops::list(recipes);
  }
  if ((id == 10 || id == 35 || id == 64 || id == 71 || id == 80) && tag.isString())
    return hash_ops::stringVal(canonicalIdStr(tag.asStringView()));
  if ((id == 5 || id == 17 || id == 18 || id == 23 || id == 29 || id == 79) &&
      tag.isCompound()) {
    HashEntries fields;
    const auto addBool = [&](std::string_view key, bool fallback) {
      const bool value = nbt_util::getBool(tag, key).value_or(fallback);
      if (value != fallback)
        addHash(fields, key, hash_ops::boolean(value));
    };
    const auto addFloat = [&](std::string_view key, float fallback) {
      const float value = getFloatField(tag, key).value_or(fallback);
      if (value != fallback)
        addHash(fields, key, hash_ops::floatVal(value));
    };
    switch (id) {
    case 5:
      addBool("can_sprint", false);
      addBool("interact_vibrations", true);
      addFloat("speed_multiplier", 0.2f);
      break;
    case 17:
      for (std::string_view key : {"floats", "flags", "strings", "colors"}) {
        const auto *list = tag.get(key);
        if (!list || !list->isList() || list->asList().empty())
          continue;
        std::vector<std::int32_t> values;
        for (const auto &value : list->asList()) {
          if (key == "flags")
            values.push_back(hash_ops::boolean(value.asNumber() != 0));
          else if (key == "floats")
            values.push_back(hash_ops::floatVal(tagAsFloat(value).value_or(0.0f)));
          else if (key == "colors")
            values.push_back(hash_ops::intVal(static_cast<std::int32_t>(value.asNumber())));
          else
            values.push_back(hash_ops::stringVal(value.asStringView()));
        }
        addHash(fields, key, hash_ops::list(values));
      }
      break;
    case 18:
      addBool("hide_tooltip", false);
      if (const auto *hidden = tag.get("hidden_components"); hidden && hidden->isList()) {
        std::array<bool, kComponentWireTable.size()> seen{};
        std::vector<std::int32_t> names;
        for (const auto &value : hidden->asList()) {
          const auto cid = dataComponentIdByName(value.asStringView());
          if (cid && !seen[*cid]) {
            seen[*cid] = true;
            names.push_back(hash_ops::stringVal(dataComponentNameById(*cid)));
          }
        }
        if (!names.empty())
          addHash(fields, "hidden_components", hash_ops::list(names));
      }
      break;
    case 23:
      if (const auto n = nbt_util::getInt(tag, "nutrition"))
        addHash(fields, "nutrition", hash_ops::intVal(static_cast<std::int32_t>(*n)));
      if (const auto saturation = getFloatField(tag, "saturation"))
        addHash(fields, "saturation", hash_ops::floatVal(*saturation));
      addBool("can_always_eat", false);
      break;
    case 29:
      if (const auto damage = nbt_util::getInt(tag, "item_damage_per_attack");
          damage && *damage != 1)
        addHash(fields, "item_damage_per_attack",
                hash_ops::intVal(static_cast<std::int32_t>(*damage)));
      addFloat("disable_blocking_for_seconds", 0.0f);
      break;
    case 79:
      if (const auto lootTable = nbt_util::getString(tag, "loot_table"))
        addHash(fields, "loot_table", hash_ops::stringVal(canonicalIdStr(*lootTable)));
      if (const auto seed = nbt_util::getInt(tag, "seed"); seed && *seed != 0)
        addHash(fields, "seed", hash_ops::longVal(*seed));
      break;
    }
    return hash_ops::map(std::move(fields));
  }
  // TODO: Model the remaining structured persistent codecs explicitly where
  // their typed encoding differs from the stored NBT (for example equippable).
  return hashNbtTag(tag);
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

namespace {

HashedPatchMap hashComponentPatch(const Registry &registry,
                                  const ItemComponentData &c, const Item *item) {
  HashedPatchMap out;
  if (c.maxStackSize)
    out.addedComponents[1] = hash_ops::intVal(*c.maxStackSize);
  if (c.maxDamage)
    out.addedComponents[2] = hash_ops::intVal(*c.maxDamage);
  if (c.damage > 0 || (c.hasExplicitDamage && (!item || item->maxDamage() <= 0)))
    out.addedComponents[3] = hash_ops::intVal(c.damage);
  if (c.unbreakable)
    out.addedComponents[4] = hash_ops::map({});
  if (c.customNameTag)
    out.addedComponents[6] = hashTextComponent(*c.customNameTag);
  else if (c.customName)
    out.addedComponents[6] = hash_ops::stringVal(*c.customName);
  if (c.itemNameTag)
    out.addedComponents[9] = hashTextComponent(*c.itemNameTag);
  else if (c.itemName)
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
        effHashes.reserve(c.potionCustomEffects.size());
        for (const auto &effect : c.potionCustomEffects)
          effHashes.push_back(hashMobEffectInstance(effect));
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
  const std::size_t writablePageCount = std::min<std::size_t>(
      100, std::max(c.writableBookPages.size(), c.writableBookFilteredPages.size()));
  if (writablePageCount > 0) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    std::vector<std::int32_t> pageHashes;
    pageHashes.reserve(writablePageCount);
    for (std::size_t i = 0; i < writablePageCount; ++i) {
      const std::string_view raw = i < c.writableBookPages.size()
                                       ? std::string_view(c.writableBookPages[i])
                                       : std::string_view{};
      const auto *filtered = optionalPageAt(c.writableBookFilteredPages, i);
      pageHashes.push_back(hashFilterable(
          hash_ops::stringVal(raw),
          filtered ? std::optional{hash_ops::stringVal(*filtered)} : std::nullopt));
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
        hashFilterable(hash_ops::stringVal(wb.title),
                       wb.filteredTitle
                           ? std::optional{hash_ops::stringVal(*wb.filteredTitle)}
                           : std::nullopt));
    entries.emplace_back(hash_ops::stringVal("author"),
                         hash_ops::stringVal(wb.author));
    if (wb.generation != 0) {
      entries.emplace_back(hash_ops::stringVal("generation"),
                           hash_ops::intVal(wb.generation));
    }
    const auto pageCount = std::max(
        {wb.pages.size(), wb.rawPageTags.size(), wb.filteredPageTags.size()});
    if (pageCount > 0) {
      std::vector<std::int32_t> pageHashes;
      pageHashes.reserve(pageCount);
      for (std::size_t i = 0; i < pageCount; ++i) {
        const auto *raw = optionalPageAt(wb.rawPageTags, i);
        const auto *filtered = optionalPageAt(wb.filteredPageTags, i);
        const std::string_view plain = i < wb.pages.size()
                                           ? std::string_view(wb.pages[i])
                                           : std::string_view{};
        pageHashes.push_back(hashFilterable(
            raw ? hashTextComponent(*raw) : hash_ops::stringVal(plain),
            filtered ? std::optional{hashTextComponent(*filtered)} : std::nullopt));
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
    const auto *material = it->second.get("material");
    const auto *pattern = it->second.get("pattern");
    if (material && pattern &&
        (!material->isString() || registry.trimMaterialId(material->asStringView()) >= 0) &&
        (!pattern->isString() || registry.trimPatternId(pattern->asStringView()) >= 0)) {
      const auto materialHash = hashTrimMaterial(*material);
      const auto patternHash = hashTrimPattern(*pattern);
      if (materialHash && patternHash) {
        out.addedComponents[56] = hash_ops::map({
            {hash_ops::stringVal("material"), *materialHash},
            {hash_ops::stringVal("pattern"), *patternHash},
        });
      }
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
    for (const auto &layer : it->second.asList()) {
      const auto *pattern = nbt_util::getField(layer, "pattern");
      const auto color = nbt_util::getString(layer, "color");
      if (!pattern || !color)
        continue;
      std::int32_t patternHash;
      if (pattern->isString()) {
        patternHash = hash_ops::stringVal(canonicalIdStr(pattern->asStringView()));
      } else {
        const auto asset = nbt_util::getString(*pattern, "asset_id");
        const auto translation = nbt_util::getString(*pattern, "translation_key");
        if (!asset || !translation)
          continue;
        patternHash = hash_ops::map({
            {hash_ops::stringVal("asset_id"), hash_ops::stringVal(canonicalIdStr(*asset))},
            {hash_ops::stringVal("translation_key"), hash_ops::stringVal(*translation)},
        });
      }
      layers.push_back(hash_ops::map({
          {hash_ops::stringVal("pattern"), patternHash},
          {hash_ops::stringVal("color"), hash_ops::stringVal(*color)},
      }));
    }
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
    const auto cid = dataComponentIdByName(name);
    if (!cid || *cid == 56 || !isItemComponentPersistent(name) ||
        out.addedComponents.contains(*cid))
      continue;
    if (item && (matchesWirePrototype(*item, *cid, tag) ||
                 (isExplicitEmptyComponent(*cid, tag) &&
                  hasEmptyWirePrototype(*item, *cid))))
      continue;
    if (const auto h = hashExtraComponent(*cid, tag))
      out.addedComponents[*cid] = *h;
  }
  for (const auto &name : c.explicitEmptyComponents) {
    const auto id = dataComponentIdByName(name);
    if (id && emptyComponentTagType(*id) &&
        (!item || !hasEmptyWirePrototype(*item, *id))) {
      out.addedComponents.try_emplace(*id, hashEmptyComponent(*id));
    }
  }
  for (int id : wireRemovalIds(c, nullptr))
    out.addedComponents.erase(id);
  out.removedComponents = wireRemovalIds(c, item);
  return out;
}

} // namespace

HashedPatchMap hashItemComponents(const Registry &registry,
                                  const ItemComponentData &c) {
  return hashComponentPatch(registry, c, nullptr);
}

HashedStack hashItemStack(const Registry &registry, const ItemStack &item) {
  if (item.empty())
    return HashedStack{};
  HashedStack out;
  out.present = true;
  out.itemId = registry.itemId(item.item());
  out.count = item.count;
  if (item.components)
    out.components = hashComponentPatch(registry, *item.components, item.item());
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
  return hashed.components ==
         (authoritative.components
              ? hashComponentPatch(registry, *authoritative.components,
                                   authoritative.item())
              : HashedPatchMap{});
}

void skipHashedStack(Reader &in) { (void)readHashedStack(in); }

} // namespace tuff::net
