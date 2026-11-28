#include "redstone/world/item/item_wire_codec.hpp"
#include "redstone/world/item/potion.hpp"
#include <algorithm>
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
    if (compId == 1) {
      compData.maxStackSize = std::clamp(cr.varInt(), 1, 99);
    } else if (compId == 2) {
      compData.maxDamage = std::max(0, cr.varInt());
    } else if (compId == 3) {
      compData.damage = std::max(0, cr.varInt());
    } else if (compId == 4) {
      compData.unbreakable = true;
    } else if (compId == 6) {
      std::string text;
      if (readTextComponentString(cr, text))
        compData.customName = std::move(text);
      else
        hasUnsupportedComponent = true;
    } else if (compId == 9) {
      std::string text;
      if (readTextComponentString(cr, text))
        compData.itemName = std::move(text);
      else
        hasUnsupportedComponent = true;
    } else if (compId == 13 || compId == 42) {
      const int n = cr.varInt();
      if (n < 0 || n > 256) {
        hasUnsupportedComponent = true;
        return;
      }
      auto &dst = (compId == 42) ? compData.storedEnchantments
                                 : compData.enchantments;
      for (int j = 0; j < n; ++j) {
        const int enchId = cr.varInt();
        const int lvl = cr.varInt();
        const std::string enchName = registry.enchantmentName(enchId);
        if (enchName.empty() || lvl < 0 || lvl > 255) {
          hasUnsupportedComponent = true;
        } else if (lvl > 0) {
          dst[enchName] = lvl;
        }
      }
    } else if (compId == 19) {
      compData.repairCost = std::max(0, cr.varInt());
    } else if (compId == 44) {
      compData.dyedColor = static_cast<std::uint32_t>(cr.i32());
    } else if (compId == 49) {
      const int n = cr.varInt();
      if (n < 0 || n > 64) {
        hasUnsupportedComponent = true;
        return;
      }
      for (int j = 0; j < n; ++j) {
        const int subItemId = cr.varInt();
        const int subCount = cr.varInt();
        if (subCount <= 0 || subCount > 99) {
          hasUnsupportedComponent = true;
          return;
        }
        ItemStack sub = itemStack(registry.itemName(subItemId), subCount);
        ItemComponentData subComp;
        bool subUnsup = false;
        decodeComponentPatchImpl(cr, registry, false, subComp, subUnsup,
                                 depth + 1);
        if (subUnsup)
          hasUnsupportedComponent = true;
        if (!subComp.empty())
          sub = withItemComponents(std::move(sub), std::move(subComp));
        compData.chargedProjectiles.push_back(std::move(sub));
      }
    } else if (compId == 51) {
      const bool hasPotion = cr.bool_();
      if (hasPotion) {
        const int potId = cr.varInt();
        if (const PotionDef *def = potionByRegistryId(potId))
          compData.potionId = std::string(def->name);
        else
          hasUnsupportedComponent = true;
      }
      const bool hasCustomColor = cr.bool_();
      if (hasCustomColor)
        compData.potionCustomColor = cr.i32();
      const int customEffectCount = cr.varInt();
      if (customEffectCount < 0 || customEffectCount > 256) {
        hasUnsupportedComponent = true;
        return;
      }
      auto readDetails = [&](MobEffectId eid, int hiddenDepth,
                             auto &self) -> std::optional<MobEffectInstance> {
        if (hiddenDepth > 8) {
          hasUnsupportedComponent = true;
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
          hasUnsupportedComponent = true;
          return;
        }
        auto inst = readDetails(*eid, 0, readDetails);
        if (!inst)
          return;
        compData.potionCustomEffects.push_back(std::move(*inst));
      }
      const bool hasCustomName = cr.bool_();
      if (hasCustomName)
        compData.potionCustomName = cr.string();
    } else if (compId == 75) {
      const int n = cr.varInt();
      if (n < 0 || n > 256) {
        hasUnsupportedComponent = true;
        return;
      }
      compData.containerItems.resize(static_cast<std::size_t>(n));
      for (int j = 0; j < n; ++j) {
        if (!cr.bool_())
          continue;
        const int subItemId = cr.varInt();
        const int subCount = cr.varInt();
        if (subCount <= 0 || subCount > 99) {
          hasUnsupportedComponent = true;
          return;
        }
        ItemStack sub = itemStack(registry.itemName(subItemId), subCount);
        ItemComponentData subComp;
        bool subUnsup = false;
        decodeComponentPatchImpl(cr, registry, false, subComp, subUnsup,
                                 depth + 1);
        if (subUnsup)
          hasUnsupportedComponent = true;
        if (!subComp.empty())
          sub = withItemComponents(std::move(sub), std::move(subComp));
        compData.containerItems[static_cast<std::size_t>(j)] = std::move(sub);
      }
    } else if (compId == 76) {
      const int n = cr.varInt();
      if (n < 0 || n > 256) {
        hasUnsupportedComponent = true;
        return;
      }
      for (int j = 0; j < n; ++j) {
        std::string k = cr.string();
        std::string v = cr.string();
        compData.blockState.emplace(std::move(k), std::move(v));
      }
    } else {
      hasUnsupportedComponent = true;
    }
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
  // Serialize primitive DataComponentType IDs matching 26.1 DataComponents.java.
  if (c.maxStackSize) {
    Writer w;
    w.varInt(*c.maxStackSize);
    encoded.emplace_back(1, std::move(w));
  }
  if (c.maxDamage) {
    Writer w;
    w.varInt(*c.maxDamage);
    encoded.emplace_back(2, std::move(w));
  }
  if (c.damage > 0) {
    Writer w;
    w.varInt(c.damage);
    encoded.emplace_back(3, std::move(w));
  }
  if (c.unbreakable) {
    encoded.emplace_back(4, Writer{});
  }
  if (c.customName && !c.customName->empty()) {
    Writer w;
    writeWireTextComponent(w, *c.customName);
    encoded.emplace_back(6, std::move(w));
  }
  if (c.itemName && !c.itemName->empty()) {
    Writer w;
    writeWireTextComponent(w, *c.itemName);
    encoded.emplace_back(9, std::move(w));
  }
  writeEnchantmentMap(registry, c.enchantments, 13, encoded);
  if (c.repairCost) {
    Writer w;
    w.varInt(*c.repairCost);
    encoded.emplace_back(19, std::move(w));
  }
  writeEnchantmentMap(registry, c.storedEnchantments, 42, encoded);
  if (c.dyedColor) {
    Writer w;
    w.i32(static_cast<std::int32_t>(*c.dyedColor));
    encoded.emplace_back(44, std::move(w));
  }
  if (!c.chargedProjectiles.empty()) {
    Writer w;
    std::vector<const ItemStack *> nonEmpty;
    for (const auto &proj : c.chargedProjectiles) {
      if (!proj.empty())
        nonEmpty.push_back(&proj);
    }
    if (!nonEmpty.empty()) {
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
      encoded.emplace_back(49, std::move(w));
    }
  }
  if (!c.potionId.empty() || c.potionCustomColor ||
      !c.potionCustomEffects.empty() || c.potionCustomName) {
    const PotionDef *def =
        !c.potionId.empty() ? potionByName(c.potionId) : nullptr;
    if (def || c.potionCustomColor || !c.potionCustomEffects.empty() ||
        c.potionCustomName) {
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
      encoded.emplace_back(51, std::move(w));
    }
  }
  if (!c.containerItems.empty()) {
    Writer w;
    const std::size_t limit = std::min<std::size_t>(c.containerItems.size(), 256);
    w.varInt(static_cast<int>(limit));
    for (std::size_t i = 0; i < limit; ++i) {
      const ItemStack &sub = c.containerItems[i];
      if (sub.empty()) {
        w.bool_(false);
      } else {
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
    }
    encoded.emplace_back(75, std::move(w));
  }
  if (!c.blockState.empty()) {
    Writer w;
    w.varInt(static_cast<int>(c.blockState.size()));
    for (const auto &[k, v] : c.blockState) {
      w.string(k);
      w.string(v);
    }
    encoded.emplace_back(76, std::move(w));
  }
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
