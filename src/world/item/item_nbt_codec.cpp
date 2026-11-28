#include "redstone/world/item/item_nbt_codec.hpp"

// `ItemComponentData` 的完整定义在 `item.hpp` 中（后者 include 本文件的头以复用编码器），
// 因此实现文件必须额外包含它。这里不存在循环包含：头文件只依赖 `ItemStack`/`MobEffectInstance`。
#include "redstone/world/item/item.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace redstone {
namespace {

/// 补齐 `minecraft:` 命名空间前缀，与物品/附魔/药水 ID 的规范化口径保持一致。
std::string canonicalId(std::string_view name) {
  if (name.empty())
    return {};
  if (name.find(':') != std::string_view::npos)
    return std::string(name);
  return std::string("minecraft:") + std::string(name);
}

/// 递归解码单条状态效果；`fallback` 仅用于 `hidden_effect` 缺省 `id` 时继承外层效果
/// （与迁移前 `decodeMobEffectDetails` 的语义完全一致）。
codec::CodecResult<MobEffectInstance>
decodeEffectDetails(const nbt::Tag &tag, std::optional<MobEffectId> fallback) {
  using codec::CodecErrorCode;
  using codec::CodecResult;
  if (tag.type != 10)
    return CodecResult<MobEffectInstance>::fail(CodecErrorCode::InvalidType,
                                                "mob effect is not a compound");

  MobEffectId effect = MobEffectId::Speed;
  const nbt::Tag *idTag = nbt_util::getField(tag, "id");
  if (idTag) {
    if (idTag->type != 8)
      return CodecResult<MobEffectInstance>::fail(CodecErrorCode::InvalidType,
                                                  "mob effect id is not a string");
    const auto resolved = mobEffectIdFromName(idTag->text);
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
nbt::Tag encodePotionContents(const ItemComponentData &c) {
  nbt::Tag pot = nbt_util::compoundTag();
  if (!c.potionId.empty())
    nbt_util::putTag(pot, "potion", nbt_util::strTag(c.potionId));
  if (c.potionCustomColor)
    nbt_util::putTag(pot, "custom_color", nbt_util::int32Tag(*c.potionCustomColor));
  if (!c.potionCustomEffects.empty()) {
    nbt::Tag list;
    list.type = 9;
    list.listElementType = 10;
    for (const MobEffectInstance &eff : c.potionCustomEffects)
      list.list.push_back(encodeEffectDetails(eff));
    nbt_util::putTag(pot, "custom_effects", std::move(list));
  }
  if (c.potionCustomName)
    nbt_util::putTag(pot, "custom_name", nbt_util::strTag(*c.potionCustomName));
  return pot;
}

/// 编码一个物品栈列表（`container`/`bundle_contents`/`charged_projectiles` 共用）。
void encodeStackList(nbt::Tag &out, const std::vector<ItemStack> &stacks) {
  out.type = 9;
  out.listElementType = 10;
  for (const ItemStack &entry : stacks) {
    if (!entry.empty())
      out.list.push_back(codec::NbtCodec<ItemStack>::encode(entry));
  }
}

/// 解码单个物品栈列表，跳过不可解码的元素（与迁移前一致）。
void decodeStackList(const nbt::Tag &listTag, std::vector<ItemStack> &out) {
  for (const nbt::Tag &entry : listTag.list) {
    if (auto decoded = codec::NbtCodec<ItemStack>::decode(entry))
      out.push_back(std::move(decoded.value()));
  }
}

/// 解码 `minecraft:potion_contents`，支持旧版直接以字符串表示药水 ID 的形式。
void decodePotionContents(const nbt::Tag &val, ItemComponentData &data) {
  if (val.type == 8) {
    data.potionId = canonicalId(val.text);
    return;
  }
  if (val.type != 10)
    return;
  if (const nbt::Tag *pot = nbt_util::getField(val, "potion");
      pot && pot->type == 8) {
    data.potionId = canonicalId(pot->text);
  }
  if (auto color = nbt_util::getInt(val, "custom_color"))
    data.potionCustomColor = static_cast<std::int32_t>(*color);
  if (const nbt::Tag *effects = nbt_util::getField(val, "custom_effects");
      effects && effects->type == 9) {
    for (const nbt::Tag &entry : effects->list) {
      if (auto inst = codec::NbtCodec<MobEffectInstance>::decode(entry))
        data.potionCustomEffects.push_back(std::move(inst.value()));
    }
  }
  if (const nbt::Tag *name = nbt_util::getField(val, "custom_name");
      name && name->type == 8) {
    data.potionCustomName = name->text;
  }
}

/// 解码 `minecraft:container` 的槽位列表（槽位按 `slot` 索引落位，越界元素跳过）。
void decodeContainerContents(const nbt::Tag &listTag,
                             std::vector<ItemStack> &slots) {
  for (const nbt::Tag &entry : listTag.list) {
    if (entry.type != 10)
      continue;
    const auto slot = nbt_util::getInt(entry, "slot");
    const nbt::Tag *itemTag = nbt_util::getField(entry, "item");
    if (!slot || !itemTag || *slot < 0 || *slot > 255)
      continue;
    auto decoded = codec::NbtCodec<ItemStack>::decode(*itemTag);
    if (!decoded)
      continue;
    if (static_cast<std::size_t>(*slot) >= slots.size())
      slots.resize(static_cast<std::size_t>(*slot) + 1);
    slots[static_cast<std::size_t>(*slot)] = std::move(decoded.value());
  }
}

/// 解码 `components` 复合标签中的单个组件；未建模的组件原样保留到 `extraComponents`。
void decodeComponent(const std::string &rawKey, const nbt::Tag &val,
                     ItemComponentData &data) {
  const std::string key = canonicalId(rawKey);
  if (key == "minecraft:max_stack_size" && val.type >= 1 && val.type <= 4) {
    data.maxStackSize = std::clamp(static_cast<int>(val.number), 1, 99);
  } else if (key == "minecraft:max_damage" && val.type >= 1 && val.type <= 4) {
    data.maxDamage = std::max(0, static_cast<int>(val.number));
  } else if (key == "minecraft:damage" && val.type >= 1 && val.type <= 4) {
    data.damage = std::max(0, static_cast<int>(val.number));
  } else if (key == "minecraft:unbreakable") {
    data.unbreakable = true;
  } else if (key == "minecraft:custom_name" && val.type == 8) {
    data.customName = val.text;
  } else if (key == "minecraft:item_name" && val.type == 8) {
    data.itemName = val.text;
  } else if (key == "minecraft:repair_cost" && val.type >= 1 && val.type <= 4) {
    data.repairCost = static_cast<int>(val.number);
  } else if (key == "minecraft:enchantments" && val.type == 10) {
    for (const auto &[ek, ev] : val.compound) {
      if (ek == "levels" && ev.type == 10) {
        for (const auto &[lek, lev] : ev.compound) {
          if (lev.type >= 1 && lev.type <= 4)
            data.enchantments[canonicalId(lek)] = static_cast<int>(lev.number);
        }
      } else if (ev.type >= 1 && ev.type <= 4) {
        data.enchantments[canonicalId(ek)] = static_cast<int>(ev.number);
      }
    }
  } else if (key == "minecraft:stored_enchantments" && val.type == 10) {
    for (const auto &[ek, ev] : val.compound) {
      if (ev.type >= 1 && ev.type <= 4)
        data.storedEnchantments[canonicalId(ek)] = static_cast<int>(ev.number);
    }
  } else if (key == "minecraft:block_state" && val.type == 10) {
    for (const auto &[pk, pv] : val.compound) {
      if (pv.type == 8)
        data.blockState[pk] = pv.text;
    }
  } else if (key == "minecraft:potion_contents") {
    decodePotionContents(val, data);
  } else if (key == "minecraft:dyed_color") {
    if (val.type >= 1 && val.type <= 4) {
      data.dyedColor = static_cast<std::uint32_t>(val.number);
    } else if (val.type == 10) {
      if (auto rgb = nbt_util::getInt(val, "rgb"))
        data.dyedColor = static_cast<std::uint32_t>(*rgb);
    }
  } else if (key == "minecraft:container" && val.type == 9) {
    decodeContainerContents(val, data.containerItems);
  } else if (key == "minecraft:bundle_contents" && val.type == 9) {
    decodeStackList(val, data.bundleContents);
  } else if (key == "minecraft:charged_projectiles" && val.type == 9) {
    decodeStackList(val, data.chargedProjectiles);
  } else {
    // 未知组件必须原样保留并回写，避免往返丢失 26.1 尚未建模的 DataComponent。
    data.extraComponents.emplace(key, val);
  }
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

  if (!stack.components || stack.components->empty())
    return tag;

  const ItemComponentData &c = *stack.components;
  nbt::Tag comp = nbt_util::compoundTag();
  if (c.maxStackSize)
    nbt_util::putTag(comp, "minecraft:max_stack_size",
                     nbt_util::int32Tag(*c.maxStackSize));
  if (c.maxDamage)
    nbt_util::putTag(comp, "minecraft:max_damage",
                     nbt_util::int32Tag(*c.maxDamage));
  if (c.damage > 0)
    nbt_util::putTag(comp, "minecraft:damage", nbt_util::int32Tag(c.damage));
  if (c.unbreakable)
    nbt_util::putTag(comp, "minecraft:unbreakable", nbt_util::compoundTag());
  if (c.customName)
    nbt_util::putTag(comp, "minecraft:custom_name",
                     nbt_util::strTag(*c.customName));
  if (c.itemName)
    nbt_util::putTag(comp, "minecraft:item_name", nbt_util::strTag(*c.itemName));
  if (c.repairCost)
    nbt_util::putTag(comp, "minecraft:repair_cost",
                     nbt_util::int32Tag(*c.repairCost));
  if (!c.enchantments.empty()) {
    nbt::Tag enchs = nbt_util::compoundTag();
    for (const auto &[eid, lvl] : c.enchantments)
      nbt_util::putTag(enchs, eid, nbt_util::int32Tag(lvl));
    nbt_util::putTag(comp, "minecraft:enchantments", std::move(enchs));
  }
  if (!c.storedEnchantments.empty()) {
    nbt::Tag enchs = nbt_util::compoundTag();
    for (const auto &[eid, lvl] : c.storedEnchantments)
      nbt_util::putTag(enchs, eid, nbt_util::int32Tag(lvl));
    nbt_util::putTag(comp, "minecraft:stored_enchantments", std::move(enchs));
  }
  if (!c.blockState.empty()) {
    nbt::Tag bs = nbt_util::compoundTag();
    for (const auto &[k, v] : c.blockState)
      nbt_util::putTag(bs, k, nbt_util::strTag(v));
    nbt_util::putTag(comp, "minecraft:block_state", std::move(bs));
  }
  if (!c.potionId.empty() || c.potionCustomColor ||
      !c.potionCustomEffects.empty() || c.potionCustomName) {
    nbt_util::putTag(comp, "minecraft:potion_contents",
                     encodePotionContents(c));
  }
  if (c.dyedColor)
    nbt_util::putTag(comp, "minecraft:dyed_color",
                     nbt_util::int32Tag(static_cast<std::int32_t>(*c.dyedColor)));
  if (!c.containerItems.empty()) {
    nbt::Tag list;
    list.type = 9;
    list.listElementType = 10;
    for (int i = 0; i < static_cast<int>(c.containerItems.size()); ++i) {
      if (c.containerItems[static_cast<std::size_t>(i)].empty())
        continue;
      nbt::Tag entry = nbt_util::compoundTag();
      nbt_util::putTag(entry, "slot", nbt_util::int32Tag(i));
      nbt_util::putTag(entry, "item",
                       NbtCodec<ItemStack>::encode(
                           c.containerItems[static_cast<std::size_t>(i)]));
      list.list.push_back(std::move(entry));
    }
    nbt_util::putTag(comp, "minecraft:container", std::move(list));
  }
  if (!c.bundleContents.empty()) {
    nbt::Tag list;
    encodeStackList(list, c.bundleContents);
    nbt_util::putTag(comp, "minecraft:bundle_contents", std::move(list));
  }
  if (!c.chargedProjectiles.empty()) {
    nbt::Tag list;
    encodeStackList(list, c.chargedProjectiles);
    nbt_util::putTag(comp, "minecraft:charged_projectiles", std::move(list));
  }
  // 未建模组件只在没有同名已建模值时回写，保证已建模组件优先且不产生重复键。
  for (const auto &[k, v] : c.extraComponents) {
    if (comp.compound.find(k) == comp.compound.end())
      nbt_util::putTag(comp, k, v);
  }
  if (!comp.compound.empty())
    nbt_util::putTag(tag, "components", std::move(comp));
  return tag;
}

CodecResult<ItemStack> NbtCodec<ItemStack>::decode(const nbt::Tag &tag) {
  // 契约（计划 2.2）：非 Compound 或**空标签**一律 InvalidType；只有「是 Compound
  // 但缺少 id 字段」才归为 Missing。空 Compound 是「空标签」而非「缺字段」，
  // 这样 `decodeItemStackNbt({})` 仍与迁移前一致地返回 `std::nullopt`。
  if (tag.type != 10)
    return CodecResult<ItemStack>::fail(CodecErrorCode::InvalidType,
                                        "item stack is not a compound");
  if (tag.compound.empty())
    return CodecResult<ItemStack>::fail(CodecErrorCode::InvalidType,
                                        "item stack tag is empty");

  const nbt::Tag *idTag = nbt_util::getField(tag, "id");
  if (!idTag)
    return CodecResult<ItemStack>::fail(CodecErrorCode::Missing,
                                        "missing item id");
  if (idTag->type != 8)
    return CodecResult<ItemStack>::fail(CodecErrorCode::InvalidType,
                                        "item id is not a string");
  if (idTag->text.empty())
    return CodecResult<ItemStack>::fail(CodecErrorCode::InvalidValue,
                                        "empty item id");

  const auto countModern = nbt_util::getInt(tag, "count");
  const auto countLegacy = nbt_util::getInt(tag, "Count");
  const int count = static_cast<int>(countModern ? *countModern
                                                 : countLegacy.value_or(1));
  if (count <= 0)
    return CodecResult<ItemStack>::ok(ItemStack{});

  // 未知物品 ID 保持既有语义：`itemStack()` 返回空栈，后续组件不再附加。
  ItemStack stack = itemStack(idTag->text, count);
  const nbt::Tag *components = nbt_util::getField(tag, "components");
  if (!components || components->type != 10 || components->compound.empty())
    return CodecResult<ItemStack>::ok(std::move(stack));

  ItemComponentData data;
  for (const auto &[key, val] : components->compound)
    decodeComponent(key, val, data);
  return CodecResult<ItemStack>::ok(
      withItemComponents(std::move(stack), std::move(data)));
}

} // namespace codec

nbt::Tag encodeItemStackNbt(const ItemStack &stack, bool modernLowercase) {
  return codec::NbtCodec<ItemStack>::encode(stack,
                                            ItemStackNbtOptions{modernLowercase});
}

std::optional<ItemStack> decodeItemStackNbt(const nbt::Tag &tag) {
  return codec::NbtCodec<ItemStack>::decode(tag).toOptional();
}

} // namespace redstone
