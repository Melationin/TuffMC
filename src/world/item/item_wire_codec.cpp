#include "world/item/item_wire_codec_tables.hpp"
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
namespace wire_tables {
using namespace wire_tables;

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
  const auto *v = c.get<ComponentId::MaxStackSize>();
  if (!v)
    return;
  Writer w;
  w.varInt(*v);
  out.emplace_back(1, std::move(w));
}
void decodeMaxStackSizeWire(Reader &cr, const Registry &, ItemComponentData &out,
                            bool &, int) {
  out.set<ComponentId::MaxStackSize>(std::clamp(cr.varInt(), 1, 99));
}

// ---- 2: max_damage ---------------------------------------------------------
void encodeMaxDamageWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  const auto *v = c.get<ComponentId::MaxDamage>();
  if (!v)
    return;
  Writer w;
  w.varInt(*v);
  out.emplace_back(2, std::move(w));
}
void decodeMaxDamageWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &, int) {
  out.set<ComponentId::MaxDamage>(std::max(0, cr.varInt()));
}

// ---- 3: damage -------------------------------------------------------------
void encodeDamageWire(const Registry &, const ItemComponentData &c,
                      std::vector<std::pair<int, Writer>> &out) {
  const auto *v = c.get<ComponentId::Damage>();
  if (!v)
    return;
  Writer w;
  w.varInt(*v);
  out.emplace_back(3, std::move(w));
}
void decodeDamageWire(Reader &cr, const Registry &, ItemComponentData &out,
                      bool &, int) {
  out.set<ComponentId::Damage>(std::max(0, cr.varInt()));
}

// ---- 4: unbreakable --------------------------------------------------------
void encodeUnbreakableWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  if (!c.isUnbreakable())
    return;
  out.emplace_back(4, Writer{});
}
void decodeUnbreakableWire(Reader &, const Registry &, ItemComponentData &out,
                           bool &, int) {
  out.setUnbreakable(true);
}

// ---- 6: custom_name --------------------------------------------------------
void encodeCustomNameWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *tag = c.customNameTag();
  if (!tag)
    return;
  Writer w;
  writeWireNbtTag(w, *tag);
  out.emplace_back(6, std::move(w));
}
void decodeCustomNameWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  nbt::Tag tag;
  if (readWireTextComponentTag(cr, tag))
    out.setCustomNameTag(std::move(tag));
  else
    hasUnsupported = true;
}

// ---- 9: item_name ----------------------------------------------------------
void encodeItemNameWire(const Registry &, const ItemComponentData &c,
                        std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *tag = c.itemNameTag();
  if (!tag)
    return;
  Writer w;
  writeWireNbtTag(w, *tag);
  out.emplace_back(9, std::move(w));
}
void decodeItemNameWire(Reader &cr, const Registry &, ItemComponentData &out,
                        bool &hasUnsupported, int) {
  nbt::Tag tag;
  if (readWireTextComponentTag(cr, tag))
    out.setItemNameTag(std::move(tag));
  else
    hasUnsupported = true;
}

// ---- 13 / 42: enchantments / stored_enchantments ---------------------------
void writeEnchantmentMap(const Registry &registry,
                         const std::map<std::string, int> &src, int compId,
                         std::vector<std::pair<int, Writer>> &encoded) {
  Writer w;
  if (src.empty()) {
    w.varInt(0);
    encoded.emplace_back(compId, std::move(w));
    return;
  }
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
  if (const auto *m = c.get<ComponentId::Enchantments>())
    writeEnchantmentMap(registry, *m, 13, out);
}
void decodeEnchantmentsWire(Reader &cr, const Registry &registry,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  EnchantmentMap enchants;
  decodeEnchantmentMap(cr, registry, enchants, hasUnsupported);
  if (!hasUnsupported)
    out.set<ComponentId::Enchantments>(std::move(enchants));
}

// ---- 19: repair_cost -------------------------------------------------------
void encodeRepairCostWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const auto *v = c.get<ComponentId::RepairCost>();
  if (!v)
    return;
  Writer w;
  w.varInt(*v);
  out.emplace_back(19, std::move(w));
}
void decodeRepairCostWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &, int) {
  out.set<ComponentId::RepairCost>(std::max(0, cr.varInt()));
}

// ---- 26: use_cooldown ------------------------------------------------------
void encodeUseCooldownWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  const auto *cd = c.get<ComponentId::UseCooldown>();
  if (!cd || cd->seconds <= 0.0f)
    return;
  Writer w;
  w.f32(cd->seconds);
  const bool hasGroup = cd->cooldownGroup && !cd->cooldownGroup->empty();
  w.bool_(hasGroup);
  if (hasGroup)
    w.string(*cd->cooldownGroup);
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
  out.set<ComponentId::UseCooldown>(std::move(cd));
}

void encodeStoredEnchantmentsWire(const Registry &registry,
                                  const ItemComponentData &c,
                                  std::vector<std::pair<int, Writer>> &out) {
  if (const auto *m = c.get<ComponentId::StoredEnchantments>())
    writeEnchantmentMap(registry, *m, 42, out);
}
void decodeStoredEnchantmentsWire(Reader &cr, const Registry &registry,
                                  ItemComponentData &out, bool &hasUnsupported,
                                  int) {
  EnchantmentMap enchants;
  decodeEnchantmentMap(cr, registry, enchants, hasUnsupported);
  if (!hasUnsupported)
    out.set<ComponentId::StoredEnchantments>(std::move(enchants));
}

// ---- 44: dyed_color --------------------------------------------------------
void encodeDyedColorWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  const auto *v = c.get<ComponentId::DyedColor>();
  if (!v)
    return;
  Writer w;
  w.i32(static_cast<std::int32_t>(*v));
  out.emplace_back(44, std::move(w));
}
void decodeDyedColorWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &, int) {
  out.set<ComponentId::DyedColor>(static_cast<std::uint32_t>(cr.i32()));
}

// ---- 46: map_id -------------------------------------------------------------
void encodeMapIdWire(const Registry &, const ItemComponentData &c,
                     std::vector<std::pair<int, Writer>> &out) {
  const auto *v = c.get<ComponentId::MapId>();
  if (!v)
    return;
  Writer w;
  w.varInt(*v);
  out.emplace_back(46, std::move(w));
}
void decodeMapIdWire(Reader &cr, const Registry &, ItemComponentData &out,
                     bool &, int) {
  out.set<ComponentId::MapId>(cr.varInt());
}

// ---- 48: map_post_processing ------------------------------------------------
void encodeMapPostProcessingWire(const Registry &, const ItemComponentData &c,
                                 std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:map_post_processing");
  if (!it)
    return;
  int id = -1;
  if (it->isInteger()) {
    id = static_cast<int>(it->asNumber());
  } else if (it->isString()) {
    if (it->asStringView() == "lock")
      id = 0;
    else if (it->asStringView() == "scale")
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
  out.setExtra("minecraft:map_post_processing", nbt_util::int32Tag(id));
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
  Writer w;
  if (stacks.empty()) {
    w.varInt(0);
    out.emplace_back(compId, std::move(w));
    return;
  }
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
  if (const auto *list = c.get<ComponentId::ChargedProjectiles>())
    writeNestedStackList(registry, *list, 49, out, depth);
}

void decodeChargedProjectilesWire(Reader &cr, const Registry &registry,
                                  ItemComponentData &out, bool &hasUnsupported,
                                  int depth) {
  ItemStackList items;
  decodeNestedStackList(cr, registry, items, hasUnsupported, depth);
  if (!hasUnsupported)
    out.set<ComponentId::ChargedProjectiles>(std::move(items));
}

void encodeBundleContentsWire(const Registry &registry,
                              const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out, int depth) {
  if (const auto *list = c.get<ComponentId::BundleContents>())
    writeNestedStackList(registry, *list, 50, out, depth);
}

void decodeBundleContentsWire(Reader &cr, const Registry &registry,
                              ItemComponentData &out, bool &hasUnsupported,
                              int depth) {
  ItemStackList items;
  decodeNestedStackList(cr, registry, items, hasUnsupported, depth);
  if (!hasUnsupported)
    out.set<ComponentId::BundleContents>(std::move(items));
}

// ---- 51: potion_contents ---------------------------------------------------
void encodePotionContentsWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const auto *pc = c.get<ComponentId::PotionContents>();
  if (!pc)
    return;
  const PotionDef *def =
      !pc->potionId.empty() ? potionByName(pc->potionId) : nullptr;
  if (!pc->potionId.empty() && !def && !pc->customColor &&
      pc->customEffects.empty() && !pc->customName)
    return;
  Writer w;
  w.bool_(def != nullptr);
  if (def)
    w.varInt(def->registryId);
  w.bool_(pc->customColor.has_value());
  if (pc->customColor)
    w.i32(*pc->customColor);
  writeWireCount(w, pc->customEffects.size());
  for (const MobEffectInstance &eff : pc->customEffects) {
    w.varInt(mobEffectRegistryId(eff.effect));
    writeMobEffectDetails(w, eff);
  }
  w.bool_(pc->customName.has_value());
  if (pc->customName)
    w.string(*pc->customName);
  out.emplace_back(51, std::move(w));
}

void decodePotionContentsWire(Reader &cr, const Registry &,
                              ItemComponentData &out, bool &hasUnsupported,
                              int) {
  PotionContentsData pc;
  const bool hasPotion = cr.bool_();
  if (hasPotion) {
    const int potId = cr.varInt();
    if (const PotionDef *def = potionByRegistryId(potId))
      pc.potionId = std::string(def->name);
    else
      hasUnsupported = true;
  }
  const bool hasCustomColor = cr.bool_();
  if (hasCustomColor)
    pc.customColor = cr.i32();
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
    pc.customEffects.push_back(std::move(*inst));
  }
  const bool hasCustomName = cr.bool_();
  if (hasCustomName)
    pc.customName = cr.string();
  if (!hasUnsupported)
    out.set<ComponentId::PotionContents>(std::move(pc));
}

// ---- 54: writable_book_content ---------------------------------------------
void encodeWritableBookWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  const auto *wb = c.get<ComponentId::WritableBookContent>();
  if (!wb)
    return;
  const std::size_t count =
      std::max(wb->pages.size(), wb->filteredPages.size());
  Writer w;
  writeWireCount(w, count, 100);
  for (std::size_t i = 0; i < count; ++i) {
    const std::string_view raw = i < wb->pages.size()
                                     ? std::string_view(wb->pages[i])
                                     : std::string_view{};
    writeFilteredString(w, raw, optionalPageAt(wb->filteredPages, i));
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
  WritableBookContent wb;
  wb.pages.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    wb.pages.push_back(cr.string(1024 * 3));
    if (cr.bool_()) {
      if (wb.filteredPages.empty())
        wb.filteredPages.resize(static_cast<std::size_t>(n));
      wb.filteredPages[static_cast<std::size_t>(i)] = cr.string(1024 * 3);
    }
  }
  out.set<ComponentId::WritableBookContent>(std::move(wb));
}

// ---- 55: written_book_content ----------------------------------------------
void encodeWrittenBookWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  const auto *wbPtr = c.get<ComponentId::WrittenBookContent>();
  if (!wbPtr)
    return;
  const WrittenBookContent &wb = *wbPtr;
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
  out.set<ComponentId::WrittenBookContent>(std::move(wb));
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
  const nbt::Tag *it = c.getExtra("minecraft:trim");
  if (!it || !it->isCompound())
    return;
  const auto *material = it->get("material");
  const auto *pattern = it->get("pattern");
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
  out.setExtra("minecraft:trim", std::move(trim));
}

// ---- 67: lodestone_tracker -------------------------------------------------
void encodeLodestoneTrackerWire(const Registry &, const ItemComponentData &c,
                                std::vector<std::pair<int, Writer>> &out) {
  const auto *ltPtr = c.get<ComponentId::LodestoneTracker>();
  if (!ltPtr)
    return;
  const LodestoneTracker &lt = *ltPtr;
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
  out.set<ComponentId::LodestoneTracker>(std::move(lt));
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
  const auto *exp = c.get<ComponentId::FireworkExplosion>();
  if (!exp)
    return;
  Writer w;
  writeFireworkExplosionWire(w, *exp);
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
  out.set<ComponentId::FireworkExplosion>(std::move(exp));
}

void encodeFireworksWire(const Registry &, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out) {
  const auto *fwPtr = c.get<ComponentId::Fireworks>();
  if (!fwPtr)
    return;
  const FireworksData &fw = *fwPtr;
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
  out.set<ComponentId::Fireworks>(std::move(fw));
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
  const nbt::Tag *it = c.getExtra("minecraft:banner_patterns");
  if (!it || !it->isList())
    return;
  const auto &list = it->asList();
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
  out.setExtra("minecraft:banner_patterns", nbt::Tag::makeList(10, std::move(layers)));
}

// ---- 75: container ---------------------------------------------------------
void encodeContainerWire(const Registry &registry, const ItemComponentData &c,
                         std::vector<std::pair<int, Writer>> &out, int depth) {
  const auto *items = c.get<ComponentId::Container>();
  if (!items)
    return;
  Writer w;
  writeWireCount(w, items->size(), 256);
  for (const ItemStack &sub : *items) {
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
  ItemStackList items(static_cast<std::size_t>(n));
  for (int j = 0; j < n; ++j) {
    if (!cr.bool_())
      continue;
    ItemStack sub;
    if (!readNestedItem(cr, registry, sub, hasUnsupported))
      return;
    readNestedComponents(cr, registry, sub, hasUnsupported, depth);
    if (hasUnsupported)
      return;
    items[static_cast<std::size_t>(j)] = std::move(sub);
  }
  out.set<ComponentId::Container>(std::move(items));
}

// ---- 76: block_state -------------------------------------------------------
void encodeBlockStateWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const auto *bs = c.get<ComponentId::BlockState>();
  if (!bs)
    return;
  Writer w;
  writeWireCount(w, bs->size());
  for (const auto &[k, v] : *bs) {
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
  BlockStateMap bs;
  for (int j = 0; j < n; ++j) {
    std::string k = cr.string();
    std::string v = cr.string();
    bs.emplace(std::move(k), std::move(v));
  }
  out.set<ComponentId::BlockState>(std::move(bs));
}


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
  if (const nbt::Tag *instTag = c.getExtra(ComponentId::Instrument);
      instTag && instTag->isCompound()) {
    const nbt::Tag &instrument = *instTag;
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
    const auto *instId = c.get<ComponentId::Instrument>();
    if (!instId || instId->empty())
      return;
    const int id = registry.instrumentId(*instId);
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
        out.set<ComponentId::Instrument>(std::move(name));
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
  out.setExtra(ComponentId::Instrument, std::move(instrument));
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
  const nbt::Tag *it = c.getExtra(key);
  if (!it)
    return;
  int id = -1;
  if (it->isString()) {
    id = lookupEnumId(enumTable, it->asStringView());
  } else if (it->isInteger()) {
    const int cand = static_cast<int>(it->asNumber());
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
  out.setExtra(key, nbt_util::strTag(name));
}

template <std::size_t N>
void encodeRegistryRefExtra(const ItemComponentData &c, int compId,
                            std::string_view key,
                            const std::array<std::string_view, N> &regTable,
                            std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra(key);
  if (!it || !it->isString())
    return;
  const int id = lookupStaticId(regTable, it->asStringView());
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
  out.setExtra(key, nbt_util::strTag(name));
}

// ---- 5: use_effects --------------------------------------------------------
void encodeUseEffectsWire(const Registry &, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:use_effects");
  if (!it || !it->isCompound())
    return;
  const bool canSprint =
      nbt_util::getBool((*it), "can_sprint").value_or(false);
  const bool interactVib =
      nbt_util::getBool((*it), "interact_vibrations").value_or(true);
  const float speedMult =
      getFloatField((*it), "speed_multiplier").value_or(0.2f);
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
  out.setExtra("minecraft:use_effects", std::move(tag));
}

// ---- 7: minimum_attack_charge ----------------------------------------------
void encodeMinAttackChargeWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:minimum_attack_charge");
  if (!it)
    return;
  const auto v = tagAsFloat((*it));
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
  out.setExtra("minecraft:minimum_attack_charge", nbt_util::floatTag(v));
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
  const nbt::Tag *it = c.getExtra("minecraft:item_model");
  if (!it || !it->isString() ||
      it->asStringView().empty())
    return;
  Writer w;
  w.string(canonicalIdStr(it->asStringView()));
  out.emplace_back(10, std::move(w));
}
void decodeItemModelWire(Reader &cr, const Registry &, ItemComponentData &out,
                         bool &hasUnsupported, int) {
  const std::string s = cr.string();
  if (s.empty()) {
    hasUnsupported = true;
    return;
  }
  out.setExtra("minecraft:item_model", nbt_util::strTag(canonicalIdStr(s)));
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
  const nbt::Tag *it = c.getExtra("minecraft:lore");
  if (!it || !it->isList())
    return;
  const auto &list = it->asList();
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
  out.setExtra("minecraft:lore", makeLoreListTag(std::move(elems)));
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
                     nbt_util::int32Tag(tmp.damageOrZero()));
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
  const nbt::Tag *it = c.getExtra(key);
  if (!it)
    return;
  Writer w;
  if (it->isCompound()) {
    w.varInt(1);
    if (!writeBlockPredicate(w, registry, (*it), depth))
      return;
  } else if (it->isList()) {
    const auto &list = it->asList();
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
  out.setExtra(key, nbt::Tag::makeList(10, std::move(preds)));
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
  const nbt::Tag *it = c.getExtra("minecraft:attribute_modifiers");
  if (!it)
    return;
  const nbt::Tag *listTag = nullptr;
  if (it->isList()) {
    listTag = &(*it);
  } else if (it->isCompound()) {
    listTag = nbt_util::getField((*it), "modifiers");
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
  out.setExtra("minecraft:attribute_modifiers", nbt::Tag::makeList(10, std::move(entries)));
}

// ---- 17: custom_model_data -------------------------------------------------
void encodeCustomModelDataWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:custom_model_data");
  if (!it || !it->isCompound())
    return;
  Writer w;
  const nbt::Tag *floats = nbt_util::getField((*it), "floats");
  if (floats && floats->isList()) {
    writeWireCount(w, floats->asList().size());
    for (const nbt::Tag &el : floats->asList())
      w.f32(tagAsFloat(el).value_or(0.0f));
  } else {
    w.varInt(0);
  }
  const nbt::Tag *flags = nbt_util::getField((*it), "flags");
  if (flags && flags->isList()) {
    writeWireCount(w, flags->asList().size());
    for (const nbt::Tag &el : flags->asList())
      w.bool_(el.isInteger() && el.asNumber() != 0);
  } else {
    w.varInt(0);
  }
  const nbt::Tag *strings = nbt_util::getField((*it), "strings");
  if (strings && strings->isList()) {
    writeWireCount(w, strings->asList().size());
    for (const nbt::Tag &el : strings->asList())
      w.string(el.isString() ? el.asStringView() : std::string_view{});
  } else {
    w.varInt(0);
  }
  const nbt::Tag *colors = nbt_util::getField((*it), "colors");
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
  out.setExtra("minecraft:custom_model_data", std::move(tag));
}

// ---- 18: tooltip_display ---------------------------------------------------
void encodeTooltipDisplayWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:tooltip_display");
  if (!it || !it->isCompound())
    return;
  const bool hide =
      nbt_util::getBool((*it), "hide_tooltip").value_or(false);
  std::vector<int> hiddenIds;
  if (const nbt::Tag *hc = nbt_util::getField((*it), "hidden_components");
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
  out.setExtra("minecraft:tooltip_display", std::move(tag));
}

// ---- 20: creative_slot_lock ------------------------------------------------
void encodeCreativeSlotLockWire(const Registry &, const ItemComponentData &c,
                                std::vector<std::pair<int, Writer>> &out) {
  if (!c.hasExtra("minecraft:creative_slot_lock"))
    return;
  out.emplace_back(20, Writer{});
}
void decodeCreativeSlotLockWire(Reader &, const Registry &,
                                ItemComponentData &out, bool &, int) {
  out.setExtra("minecraft:creative_slot_lock", nbt_util::compoundTag());
}

// ---- 21: enchantment_glint_override ----------------------------------------
void encodeEnchantmentGlintOverrideWire(
    const Registry &, const ItemComponentData &c,
    std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:enchantment_glint_override");
  if (!it || !it->isInteger())
    return;
  Writer w;
  w.bool_(it->asNumber() != 0);
  out.emplace_back(21, std::move(w));
}
void decodeEnchantmentGlintOverrideWire(Reader &cr, const Registry &,
                                        ItemComponentData &out, bool &, int) {
  out.setExtra("minecraft:enchantment_glint_override", nbt_util::byteTag(cr.bool_() ? 1 : 0));
}

// ---- 23: food --------------------------------------------------------------
void encodeFoodWire(const Registry &, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:food");
  if (!it || !it->isCompound())
    return;
  const auto nutrition = nbt_util::getInt((*it), "nutrition");
  const auto saturation = getFloatField((*it), "saturation");
  if (!nutrition || *nutrition < 0 || !saturation || !std::isfinite(*saturation))
    return;
  const bool always =
      nbt_util::getBool((*it), "can_always_eat").value_or(false);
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
  out.setExtra("minecraft:food", std::move(tag));
}

// ---- 24: consumable --------------------------------------------------------
void encodeConsumableWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:consumable");
  if (!it || !it->isCompound())
    return;
  const float sec = getFloatField((*it), "consume_seconds").value_or(1.6f);
  if (!std::isfinite(sec))
    return;
  const std::string_view animStr =
      nbt_util::getString((*it), "animation").value_or("eat");
  const int animId = lookupEnumId(kItemUseAnimEnum, animStr);
  if (animId < 0)
    return;
  Writer w;
  w.f32(sec);
  w.varInt(animId);
  if (const nbt::Tag *snd = nbt_util::getField((*it), "sound")) {
    if (!writeHolderSoundEvent(w, registry, *snd))
      return;
  } else {
    if (!writeHolderSoundEvent(w, registry,
                               nbt_util::strTag("minecraft:entity.generic.eat")))
      return;
  }
  w.bool_(
      nbt_util::getBool((*it), "has_consume_particles").value_or(true));
  if (const nbt::Tag *effs =
          nbt_util::getField((*it), "on_consume_effects")) {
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
  out.setExtra("minecraft:consumable", std::move(tag));
}

// ---- 25: use_remainder -----------------------------------------------------
void encodeUseRemainderWire(const Registry &registry,
                            const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out, int depth) {
  const nbt::Tag *it = c.getExtra("minecraft:use_remainder");
  if (!it)
    return;
  ItemStack sub;
  if (it->isString()) {
    sub = itemStack(it->asStringView(), 1);
  } else {
    auto dec = codec::NbtCodec<ItemStack>::decode((*it));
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
  out.setExtra("minecraft:use_remainder", codec::NbtCodec<ItemStack>::encode(sub, ItemStackNbtOptions{true}));
}

// ---- 27: damage_resistant --------------------------------------------------
void encodeDamageResistantWire(const Registry &, const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:damage_resistant");
  if (!it || !it->isCompound())
    return;
  const nbt::Tag *types = nbt_util::getField((*it), "types");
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
  out.setExtra("minecraft:damage_resistant", std::move(tag));
}

// ---- 28: tool --------------------------------------------------------------
void encodeToolWire(const Registry &, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:tool");
  if (!it || !it->isCompound())
    return;
  const nbt::Tag *rules = nbt_util::getField((*it), "rules");
  if (!rules || !rules->isList())
    return;
  const float defSpeed =
      getFloatField((*it), "default_mining_speed").value_or(1.0f);
  const int dmgPerBlock = static_cast<int>(
      nbt_util::getInt((*it), "damage_per_block").value_or(1));
  const bool creativeDestroy =
      nbt_util::getBool((*it), "can_destroy_blocks_in_creative")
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
  out.setExtra("minecraft:tool", std::move(tag));
}

// ---- 29: weapon ------------------------------------------------------------
void encodeWeaponWire(const Registry &, const ItemComponentData &c,
                      std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:weapon");
  if (!it || !it->isCompound())
    return;
  const int dmg = static_cast<int>(
      nbt_util::getInt((*it), "item_damage_per_attack").value_or(1));
  const float disable =
      getFloatField((*it), "disable_blocking_for_seconds").value_or(0.0f);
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
  out.setExtra("minecraft:weapon", std::move(tag));
}

// ---- 30: attack_range ------------------------------------------------------
void encodeAttackRangeWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:attack_range");
  if (!it || !it->isCompound())
    return;
  const float minR = getFloatField((*it), "min_reach").value_or(0.0f);
  const float maxR = getFloatField((*it), "max_reach").value_or(3.0f);
  const float minCR =
      getFloatField((*it), "min_creative_reach").value_or(0.0f);
  const float maxCR =
      getFloatField((*it), "max_creative_reach").value_or(5.0f);
  const float margin =
      getFloatField((*it), "hitbox_margin").value_or(0.3f);
  const float mobF = getFloatField((*it), "mob_factor").value_or(1.0f);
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
  out.setExtra("minecraft:attack_range", std::move(tag));
}

// ---- 31: enchantable -------------------------------------------------------
void encodeEnchantableWire(const Registry &, const ItemComponentData &c,
                           std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:enchantable");
  if (!it)
    return;
  int val = 0;
  if (it->isCompound())
    val = static_cast<int>(nbt_util::getInt((*it), "value").value_or(0));
  else if (it->isInteger())
    val = static_cast<int>(it->asNumber());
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
  out.setExtra("minecraft:enchantable", std::move(tag));
}

// ---- 32: equippable --------------------------------------------------------
void encodeEquippableWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:equippable");
  if (!it || !it->isCompound())
    return;
  const auto slotStr = nbt_util::getString((*it), "slot");
  if (!slotStr)
    return;
  const int slotId = lookupEnumId(kEquipmentSlotEnum, *slotStr);
  if (slotId < 0)
    return;
  Writer w;
  w.varInt(slotId);
  if (const nbt::Tag *es = nbt_util::getField((*it), "equip_sound")) {
    if (!writeHolderSoundEvent(w, registry, *es))
      return;
  } else {
    if (!writeHolderSoundEvent(
            w, registry, nbt_util::strTag("minecraft:item.armor.equip_generic")))
      return;
  }
  const auto assetId = nbt_util::getString((*it), "asset_id");
  w.bool_(assetId.has_value());
  if (assetId)
    w.string(canonicalIdStr(*assetId));
  const auto overlay = nbt_util::getString((*it), "camera_overlay");
  w.bool_(overlay.has_value());
  if (overlay)
    w.string(canonicalIdStr(*overlay));
  const nbt::Tag *allowed = nbt_util::getField((*it), "allowed_entities");
  w.bool_(allowed != nullptr);
  if (allowed && !writeHolderSet(w, *allowed, [&](std::string_view n) {
        return entityTypeProtocolId(registry, n);
      }))
    return;
  w.bool_(nbt_util::getBool((*it), "dispensable").value_or(true));
  w.bool_(nbt_util::getBool((*it), "swappable").value_or(true));
  w.bool_(nbt_util::getBool((*it), "damage_on_hurt").value_or(true));
  w.bool_(nbt_util::getBool((*it), "equip_on_interact").value_or(false));
  w.bool_(nbt_util::getBool((*it), "can_be_sheared").value_or(false));
  if (const nbt::Tag *ss = nbt_util::getField((*it), "shearing_sound")) {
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
  out.setExtra("minecraft:equippable", std::move(tag));
}

// ---- 33: repairable --------------------------------------------------------
void encodeRepairableWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:repairable");
  if (!it || !it->isCompound())
    return;
  const nbt::Tag *items = nbt_util::getField((*it), "items");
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
  out.setExtra("minecraft:repairable", std::move(tag));
}

// ---- 34: glider ------------------------------------------------------------
void encodeGliderWire(const Registry &, const ItemComponentData &c,
                      std::vector<std::pair<int, Writer>> &out) {
  if (!c.hasExtra("minecraft:glider"))
    return;
  out.emplace_back(34, Writer{});
}
void decodeGliderWire(Reader &, const Registry &, ItemComponentData &out,
                      bool &, int) {
  out.setExtra("minecraft:glider", nbt_util::compoundTag());
}

// ---- 35: tooltip_style -----------------------------------------------------
void encodeTooltipStyleWire(const Registry &, const ItemComponentData &c,
                            std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:tooltip_style");
  if (!it || !it->isString() ||
      it->asStringView().empty())
    return;
  Writer w;
  w.string(canonicalIdStr(it->asStringView()));
  out.emplace_back(35, std::move(w));
}
void decodeTooltipStyleWire(Reader &cr, const Registry &,
                            ItemComponentData &out, bool &hasUnsupported, int) {
  const std::string s = cr.string();
  if (s.empty()) {
    hasUnsupported = true;
    return;
  }
  out.setExtra("minecraft:tooltip_style", nbt_util::strTag(canonicalIdStr(s)));
}

// ---- 36: death_protection --------------------------------------------------
void encodeDeathProtectionWire(const Registry &registry,
                               const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:death_protection");
  if (!it || !it->isCompound())
    return;
  Writer w;
  if (const nbt::Tag *effs = nbt_util::getField((*it), "death_effects")) {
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
  out.setExtra("minecraft:death_protection", std::move(tag));
}

// ---- 37: blocks_attacks ----------------------------------------------------
void encodeBlocksAttacksWire(const Registry &registry,
                             const ItemComponentData &c,
                             std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:blocks_attacks");
  if (!it || !it->isCompound())
    return;
  const float blockDelay =
      getFloatField((*it), "block_delay_seconds").value_or(0.0f);
  const float cooldownScale =
      getFloatField((*it), "disable_cooldown_scale").value_or(1.0f);
  if (!std::isfinite(blockDelay) || !std::isfinite(cooldownScale))
    return;
  Writer w;
  w.f32(blockDelay);
  w.f32(cooldownScale);
  if (const nbt::Tag *reds =
          nbt_util::getField((*it), "damage_reductions")) {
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
  if (const nbt::Tag *idmg = nbt_util::getField((*it), "item_damage")) {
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
  const nbt::Tag *byp = nbt_util::getField((*it), "bypassed_by");
  w.bool_(byp != nullptr);
  if (byp && !writeHolderSet(w, *byp, [](std::string_view n) {
        return lookupStaticId(kDamageTypeNames, n);
      }))
    return;
  const nbt::Tag *bs = nbt_util::getField((*it), "block_sound");
  w.bool_(bs != nullptr);
  if (bs && !writeHolderSoundEvent(w, registry, *bs))
    return;
  const nbt::Tag *ds = nbt_util::getField((*it), "disabled_sound");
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
  out.setExtra("minecraft:blocks_attacks", std::move(tag));
}

// ---- 38: piercing_weapon ---------------------------------------------------
void encodePiercingWeaponWire(const Registry &registry,
                              const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:piercing_weapon");
  if (!it || !it->isCompound())
    return;
  Writer w;
  w.bool_(nbt_util::getBool((*it), "deals_knockback").value_or(true));
  w.bool_(nbt_util::getBool((*it), "dismounts").value_or(false));
  const nbt::Tag *snd = nbt_util::getField((*it), "sound");
  w.bool_(snd != nullptr);
  if (snd && !writeHolderSoundEvent(w, registry, *snd))
    return;
  const nbt::Tag *hsnd = nbt_util::getField((*it), "hit_sound");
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
  out.setExtra("minecraft:piercing_weapon", std::move(tag));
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
  const nbt::Tag *it = c.getExtra("minecraft:kinetic_weapon");
  if (!it || !it->isCompound())
    return;
  const int contactCd = static_cast<int>(
      nbt_util::getInt((*it), "contact_cooldown_ticks").value_or(10));
  const int delayTicks =
      static_cast<int>(nbt_util::getInt((*it), "delay_ticks").value_or(0));
  const float fwd =
      getFloatField((*it), "forward_movement").value_or(0.0f);
  const float dmgMult =
      getFloatField((*it), "damage_multiplier").value_or(1.0f);
  if (contactCd < 0 || delayTicks < 0 || !std::isfinite(fwd) ||
      !std::isfinite(dmgMult))
    return;
  Writer w;
  w.varInt(contactCd);
  w.varInt(delayTicks);
  if (!writeKineticCondition(
          w, nbt_util::getField((*it), "dismount_conditions")))
    return;
  if (!writeKineticCondition(
          w, nbt_util::getField((*it), "knockback_conditions")))
    return;
  if (!writeKineticCondition(
          w, nbt_util::getField((*it), "damage_conditions")))
    return;
  w.f32(fwd);
  w.f32(dmgMult);
  const nbt::Tag *snd = nbt_util::getField((*it), "sound");
  w.bool_(snd != nullptr);
  if (snd && !writeHolderSoundEvent(w, registry, *snd))
    return;
  const nbt::Tag *hsnd = nbt_util::getField((*it), "hit_sound");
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
  out.setExtra("minecraft:kinetic_weapon", std::move(tag));
}

// ---- 40: swing_animation ---------------------------------------------------
void encodeSwingAnimationWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:swing_animation");
  if (!it || !it->isCompound())
    return;
  const std::string_view typeStr =
      nbt_util::getString((*it), "type").value_or("whack");
  const int typeId = lookupEnumId(kSwingAnimEnum, typeStr);
  const int dur =
      static_cast<int>(nbt_util::getInt((*it), "duration").value_or(6));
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
  out.setExtra("minecraft:swing_animation", std::move(tag));
}

// ---- 41: additional_trade_cost ---------------------------------------------
void encodeAdditionalTradeCostWire(const Registry &, const ItemComponentData &c,
                                   std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:additional_trade_cost");
  if (!it || !it->isInteger())
    return;
  Writer w;
  w.varInt(static_cast<int>(it->asNumber()));
  out.emplace_back(41, std::move(w));
}
void decodeAdditionalTradeCostWire(Reader &cr, const Registry &,
                                   ItemComponentData &out, bool &, int) {
  out.setExtra("minecraft:additional_trade_cost", nbt_util::int32Tag(cr.varInt()));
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
  const nbt::Tag *it = c.getExtra("minecraft:map_color");
  if (!it || !it->isInteger())
    return;
  Writer w;
  w.i32(static_cast<std::int32_t>(it->asNumber()));
  out.emplace_back(45, std::move(w));
}
void decodeMapColorWire(Reader &cr, const Registry &, ItemComponentData &out,
                        bool &, int) {
  out.setExtra("minecraft:map_color", nbt_util::int32Tag(cr.i32()));
}

// ---- 52: potion_duration_scale ---------------------------------------------
void encodePotionDurationScaleWire(const Registry &, const ItemComponentData &c,
                                   std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:potion_duration_scale");
  if (!it)
    return;
  const auto v = tagAsFloat((*it));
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
  out.setExtra("minecraft:potion_duration_scale", nbt_util::floatTag(v));
}

// ---- 53: suspicious_stew_effects -------------------------------------------
void encodeSuspiciousStewEffectsWire(const Registry &,
                                     const ItemComponentData &c,
                                     std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:suspicious_stew_effects");
  if (!it || !it->isList())
    return;
  const auto &list = it->asList();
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
  out.setExtra("minecraft:suspicious_stew_effects", nbt::Tag::makeList(10, std::move(entries)));
}

// ---- 58: entity_data -------------------------------------------------------
void encodeEntityDataWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:entity_data");
  if (!it)
    return;
  Writer w;
  if (!writeTypedEntityData(w, (*it), [&](std::string_view n) {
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
  out.setExtra("minecraft:entity_data", std::move(tag));
}

// ---- 59: bucket_entity_data ------------------------------------------------
void encodeBucketEntityDataWire(const Registry &, const ItemComponentData &c,
                                std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:bucket_entity_data");
  if (!it || !it->isCompound())
    return;
  Writer w;
  writeWireNbtCompound(w, (*it));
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
  out.setExtra("minecraft:bucket_entity_data", std::move(tag));
}

// ---- 60: block_entity_data -------------------------------------------------
void encodeBlockEntityDataWire(const Registry &registry,
                               const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:block_entity_data");
  if (!it)
    return;
  Writer w;
  if (!writeTypedEntityData(w, (*it), [&](std::string_view n) {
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
  out.setExtra("minecraft:block_entity_data", std::move(tag));
}

// ---- 62: provides_trim_material --------------------------------------------
void encodeProvidesTrimMaterialWire(const Registry &registry,
                                    const ItemComponentData &c,
                                    std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:provides_trim_material");
  if (!it)
    return;
  Writer w;
  if (writeRegistryHolder(w, registry, (*it), &Registry::trimMaterialId,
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
  out.setExtra("minecraft:provides_trim_material", std::move(material));
}

// ---- 63: ominous_bottle_amplifier ------------------------------------------
void encodeOminousBottleAmplifierWire(
    const Registry &, const ItemComponentData &c,
    std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:ominous_bottle_amplifier");
  if (!it || !it->isInteger())
    return;
  const int v = static_cast<int>(it->asNumber());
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
  out.setExtra("minecraft:ominous_bottle_amplifier", nbt_util::int32Tag(v));
}

// ---- 64: jukebox_playable --------------------------------------------------
void encodeJukeboxPlayableWire(const Registry &registry,
                               const ItemComponentData &c,
                               std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:jukebox_playable");
  if (!it)
    return;
  Writer w;
  if (it->isString()) {
    const int id = lookupStaticId(kJukeboxSongNames, it->asStringView());
    if (id < 0)
      return;
    w.varInt(id + 1);
  } else if (it->isCompound()) {
    const nbt::Tag *snd = nbt_util::getField((*it), "sound_event");
    const nbt::Tag *desc = nbt_util::getField((*it), "description");
    const auto len = getFloatField((*it), "length_in_seconds");
    const auto compOut = nbt_util::getInt((*it), "comparator_output");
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
    out.setExtra("minecraft:jukebox_playable", nbt_util::strTag(name));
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
    out.setExtra("minecraft:jukebox_playable", std::move(tag));
    return;
  }
  hasUnsupported = true;
}

// ---- 65: provides_banner_patterns ------------------------------------------
void encodeProvidesBannerPatternsWire(
    const Registry &registry, const ItemComponentData &c,
    std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:provides_banner_patterns");
  if (!it)
    return;
  Writer w;
  if (!writeHolderSet(w, (*it), [&](std::string_view n) {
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
  out.setExtra("minecraft:provides_banner_patterns", std::move(setTag));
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
  const nbt::Tag *it = c.getExtra("minecraft:profile");
  if (!it)
    return;
  Writer w;
  if (it->isString()) {
    w.bool_(false); // Partial
    w.bool_(true);
    w.string(it->asStringView());
    w.bool_(false);
    w.varInt(0);
    w.bool_(false);
    w.bool_(false);
    w.bool_(false);
    w.bool_(false);
    out.emplace_back(70, std::move(w));
    return;
  }
  if (!it->isCompound())
    return;
  const auto name = nbt_util::getString((*it), "name");
  const nbt::Tag *idTag = nbt_util::getField((*it), "id");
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
  if (!writeProfileProperties(w, nbt_util::getField((*it), "properties")))
    return;
  const auto texture = nbt_util::getString((*it), "texture");
  w.bool_(texture.has_value());
  if (texture)
    w.string(canonicalIdStr(*texture));
  const auto cape = nbt_util::getString((*it), "cape");
  w.bool_(cape.has_value());
  if (cape)
    w.string(canonicalIdStr(*cape));
  const auto elytra = nbt_util::getString((*it), "elytra");
  w.bool_(elytra.has_value());
  if (elytra)
    w.string(canonicalIdStr(*elytra));
  const auto model = nbt_util::getString((*it), "model");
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
  out.setExtra("minecraft:profile", std::move(tag));
}

// ---- 71: note_block_sound --------------------------------------------------
void encodeNoteBlockSoundWire(const Registry &, const ItemComponentData &c,
                              std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:note_block_sound");
  if (!it || !it->isString() ||
      it->asStringView().empty())
    return;
  Writer w;
  w.string(canonicalIdStr(it->asStringView()));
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
  out.setExtra("minecraft:note_block_sound", nbt_util::strTag(canonicalIdStr(s)));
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
  const nbt::Tag *it = c.getExtra("minecraft:pot_decorations");
  if (!it || !it->isList())
    return;
  const auto &list = it->asList();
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
  out.setExtra("minecraft:pot_decorations", nbt::Tag::makeList(8, std::move(elems)));
}

// ---- 77: bees --------------------------------------------------------------
void encodeBeesWire(const Registry &registry, const ItemComponentData &c,
                    std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:bees");
  if (!it || !it->isList())
    return;
  const auto &list = it->asList();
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
  out.setExtra("minecraft:bees", nbt::Tag::makeList(10, std::move(entries)));
}

// ---- 80: break_sound -------------------------------------------------------
void encodeBreakSoundWire(const Registry &registry, const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &out) {
  const nbt::Tag *it = c.getExtra("minecraft:break_sound");
  if (!it)
    return;
  Writer w;
  if (!writeHolderSoundEvent(w, registry, (*it)))
    return;
  out.emplace_back(80, std::move(w));
}
void decodeBreakSoundWire(Reader &cr, const Registry &, ItemComponentData &out,
                          bool &hasUnsupported, int) {
  nbt::Tag snd;
  if (!readHolderSoundEvent(cr, snd, hasUnsupported))
    return;
  out.setExtra("minecraft:break_sound", std::move(snd));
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
  const nbt::Tag *it = c.getExtra("minecraft:painting/variant");
  if (!it)
    return;
  Writer w;
  if (it->isString()) {
    const int id =
        lookupStaticId(kPaintingVariantNames, it->asStringView());
    if (id < 0)
      return;
    w.varInt(id + 1);
  } else if (it->isCompound()) {
    const auto width = nbt_util::getInt((*it), "width");
    const auto height = nbt_util::getInt((*it), "height");
    const auto assetId = nbt_util::getString((*it), "asset_id");
    if (!width || !height || *width <= 0 || *height <= 0 || !assetId ||
        assetId->empty())
      return;
    w.varInt(0);
    w.varInt(static_cast<int>(*width));
    w.varInt(static_cast<int>(*height));
    w.string(canonicalIdStr(*assetId));
    const nbt::Tag *title = nbt_util::getField((*it), "title");
    w.bool_(title != nullptr);
    if (title)
      writeWireNbtTag(w, *title);
    const nbt::Tag *author = nbt_util::getField((*it), "author");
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
    out.setExtra("minecraft:painting/variant", nbt_util::strTag(name));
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
    out.setExtra("minecraft:painting/variant", std::move(tag));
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
  const nbt::Tag *it = c.getExtra(dataComponentNameById(Id));
  if (!it)
    return;
  const nbt::Tag *value = &(*it);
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
  out.setExtra(dataComponentNameById(Id), std::move(tag));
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
  components.forEachRemoved([&](std::string_view name) {
    if (const auto id = dataComponentIdByName(name);
        id && (!item || hasWirePrototypeComponent(*item, *id)))
      ids.push_back(*id);
  });
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

void attachWirePatch(ItemStack &stack, ItemComponentData data) {
  if (stack.empty() || data.empty())
    return;
  const Item &item = *stack.item();
  std::vector<std::string> staleRemoved;
  data.forEachRemoved([&](std::string_view name) {
    const auto id = dataComponentIdByName(name);
    if (!id || !hasWirePrototypeComponent(item, *id))
      staleRemoved.emplace_back(name);
  });
  for (const auto &name : staleRemoved)
    data.unmarkComponentRemoved(name);

  std::vector<std::string> staleExtras;
  data.forEachExtra([&](std::string_view name, const nbt::Tag &tag) {
    const auto id = dataComponentIdByName(name);
    if (id && (matchesWirePrototype(item, *id, tag) ||
               (isExplicitEmptyComponent(*id, tag) &&
                hasEmptyWirePrototype(item, *id))))
      staleExtras.emplace_back(name);
  });
  for (const auto &name : staleExtras)
    data.eraseExtra(name);

  if (const auto *dmg = data.get<ComponentId::Damage>();
      dmg && *dmg == 0 && item.maxDamage() > 0)
    data.clear(ComponentId::Damage);

  if (const auto *m = data.get<ComponentId::Enchantments>();
      m && m->empty() && hasEmptyWirePrototype(item, 13))
    data.clear(ComponentId::Enchantments);
  if (const auto *m = data.get<ComponentId::StoredEnchantments>();
      m && m->empty() && hasEmptyWirePrototype(item, 42))
    data.clear(ComponentId::StoredEnchantments);
  if (const auto *v = data.get<ComponentId::ChargedProjectiles>();
      v && v->empty() && hasEmptyWirePrototype(item, 49))
    data.clear(ComponentId::ChargedProjectiles);
  if (const auto *v = data.get<ComponentId::BundleContents>();
      v && v->empty() && hasEmptyWirePrototype(item, 50))
    data.clear(ComponentId::BundleContents);
  if (const auto *p = data.get<ComponentId::PotionContents>();
      p && p->empty() && hasEmptyWirePrototype(item, 51))
    data.clear(ComponentId::PotionContents);
  if (const auto *w = data.get<ComponentId::WritableBookContent>();
      w && w->empty() && hasEmptyWirePrototype(item, 54))
    data.clear(ComponentId::WritableBookContent);
  if (const auto *v = data.get<ComponentId::Container>();
      v && v->empty() && hasEmptyWirePrototype(item, 75))
    data.clear(ComponentId::Container);

  if (!data.empty())
    stack.components = std::make_shared<ItemComponentData>(std::move(data));
}

} // namespace wire_tables
using namespace wire_tables;

namespace wire_tables {

void encodeItemComponentsAtDepth(const Registry &registry,
                                 const ItemComponentData &c,
                                 std::vector<std::pair<int, Writer>> &encoded,
                                 int depth) {
  if (depth > kMaxComponentDepth)
    throw ProtocolError("item component nesting exceeds maximum depth");
  // 26.1 DataComponentType 数字 ID 的序列化顺序由 kComponentWireTable 固定（协议 ID 升序）。
  for (const ComponentWireCodecEntry &entry : kComponentWireTable) {
    const int id = entry.protocolId;
    const auto cid = static_cast<ComponentId>(id);
    if (c.isRemoved(cid))
      continue;
    if (!c.hasTouch(cid))
      continue;
    const auto before = encoded.size();
    if (entry.encodeAtDepth)
      entry.encodeAtDepth(registry, c, encoded, depth);
    else
      entry.encode(registry, c, encoded);
    if (encoded.size() != before || !emptyComponentTagType(id))
      continue;
    if (const nbt::Tag *extra = c.getExtra(cid);
        extra && isExplicitEmptyComponent(id, *extra)) {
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
  if (c.hasAnyRemoved() && !encoded.empty()) {
    std::erase_if(encoded, [&](const auto &entry) {
      return isValidComponentId(entry.first) &&
             c.isRemoved(static_cast<ComponentId>(entry.first));
    });
  }
}

} // namespace wire_tables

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

namespace wire_tables {

void writeComponentPatchForItem(Writer &out, const Registry &registry,
                                const ItemComponentData &c, const Item *item,
                                int depth) {
  std::vector<std::pair<int, Writer>> encoded;
  encodeItemComponentsAtDepth(registry, c, encoded, depth);
  const auto removedIds = wireRemovalIds(c, item);
  if (item) {
    std::erase_if(encoded, [&](const auto &entry) {
      const int id = entry.first;
      if (id == 3) {
        const auto *dmg = c.get<ComponentId::Damage>();
        return dmg && *dmg == 0 && item->maxDamage() > 0;
      }
      if (id == 18 || id == 52) {
        if (const nbt::Tag *extra = c.getExtra(static_cast<ComponentId>(id));
            extra && matchesWirePrototype(*item, id, *extra))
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

} // namespace wire_tables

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


} // namespace tuff::net
