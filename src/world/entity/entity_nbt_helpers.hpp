#pragma once
/// @file entity_nbt_helpers.hpp
/// @brief 实体子类 `addAdditionalSaveData` / `readAdditionalSaveData` 共用的内部 NBT 读写辅助函数。
///
/// Phase 5 起，通用标签读写（`addTag` / `intTag` / `realTag` / `strTag` / `field` /
/// `integerField` / `realField`）与方块状态编解码（`encodeBlockStateTag` /
/// `decodeBlockStateTag`）全部**薄转发**到 `redstone::nbt_util::*` 与
/// `codec::NbtCodec<BlockState>`。保留 `entity_nbt::` 旧名称，避免大面积改动实体子类源码，
/// 同时保证仓库内只剩一份行为实现。

#include "redstone/core/codec.hpp"
#include "redstone/core/nbt.hpp"
#include "redstone/world/block/block_nbt_codec.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/item/item.hpp"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace redstone::entity_nbt {

/// 向 Compound 写入字段并维护 `compoundOrder`。
///
/// 旧实现是 `compoundOrder.push_back(name); compound.emplace(...)`；现转发到
/// `nbt_util::putTag`。对「键此前不存在」的写入两者逐字节等价（顺序表追加一项 +
/// map 插入一项）；对「键已存在」的写入新实现原地覆盖值且不追加顺序项，而旧实现会
/// 重复追加 `compoundOrder` 条目并让 `emplace` 静默失败保留旧值。仓库内所有
/// `entity_nbt::addTag` 调用点均已核实为不重复键（详见 Phase 5 交付报告），因此行为不变。
inline void addTag(nbt::Tag &compound, std::string name, nbt::Tag value) {
  nbt_util::putTag(compound, std::move(name), std::move(value));
}

inline nbt::Tag intTag(std::uint8_t type, std::int64_t value) {
  return nbt_util::intTag(type, value);
}

inline nbt::Tag realTag(std::uint8_t type, double value) {
  return nbt_util::realTag(type, value);
}

inline nbt::Tag strTag(std::string value) {
  return nbt_util::strTag(std::move(value));
}

inline nbt::Tag makeFloatList(std::initializer_list<float> values) {
  nbt::Tag list;
  list.type = 9;
  list.listElementType = 5;
  list.list.reserve(values.size());
  for (float v : values)
    list.list.push_back(realTag(5, v));
  return list;
}

inline nbt::Tag makeIntArray(std::initializer_list<std::int32_t> values) {
  nbt::Tag tag;
  tag.type = 11;
  tag.ints.assign(values.begin(), values.end());
  return tag;
}

inline const nbt::Tag *field(const nbt::Tag &compound, std::string_view key) {
  return nbt_util::getField(compound, key);
}

inline std::optional<std::int64_t> integerField(const nbt::Tag &compound,
                                                std::string_view key) {
  return nbt_util::getInt(compound, key);
}

inline std::optional<double> realField(const nbt::Tag &compound,
                                       std::string_view key) {
  return nbt_util::getReal(compound, key);
}

/// 方块状态 NBT 编码：直接转发到 `codec::NbtCodec<BlockState>`（`{Name, Properties?}`）。
inline nbt::Tag encodeBlockStateTag(const BlockState &state) {
  return codec::NbtCodec<BlockState>::encode(state);
}

/// 方块状态 NBT 解码：转发到 `codec::NbtCodec<BlockState>`，失败时保持 `out` 不被改写，
/// 与迁移前「翻译失败不写 out」的契约一致。
inline bool decodeBlockStateTag(const nbt::Tag &tag, BlockState &out) {
  codec::CodecResult<BlockState> decoded =
      codec::NbtCodec<BlockState>::decode(tag);
  if (!decoded)
    return false;
  out = decoded.value();
  return true;
}

inline nbt::Tag encodeItemStackTag(const ItemStack &stack) {
  return encodeItemStackNbt(stack, true);
}

inline bool decodeItemStackTag(const nbt::Tag &tag, ItemStack &out) {
  if (tag.type != 10)
    return false;
  const nbt::Tag *idTag = field(tag, "id");
  const auto cnt = integerField(tag, "count");
  if (!idTag || idTag->type != 8 || idTag->text.empty() || !cnt || *cnt <= 0 ||
      *cnt > 99) {
    return false;
  }
  auto decoded = decodeItemStackNbt(tag);
  if (!decoded)
    return false;
  out = std::move(*decoded);
  return true;
}

inline void encodeContainerItems(nbt::Tag &entityTag,
                                 const ContainerEntity &c) {
  nbt::Tag list;
  list.type = 9;
  list.listElementType = 10;
  for (int slot = 0; slot < c.containerSize(); ++slot) {
    const ItemStack &stack = c.getContainerItem(slot);
    if (stack.empty())
      continue;
    nbt::Tag entry = encodeItemStackTag(stack);
    addTag(entry, "Slot", intTag(1, slot));
    list.list.push_back(std::move(entry));
  }
  addTag(entityTag, "Items", std::move(list));
}

inline bool decodeContainerItems(const nbt::Tag &entityTag, ContainerEntity &c,
                                 World *world, std::string &error) {
  const nbt::Tag *list = field(entityTag, "Items");
  if (!list)
    return true;
  if (list->type != 9) {
    error = "container entity Items must be TAG_List";
    return false;
  }
  const int size = c.containerSize();
  for (const nbt::Tag &entry : list->list) {
    const auto slot = integerField(entry, "Slot");
    ItemStack stack;
    if (!slot || *slot < 0 || *slot >= size ||
        !decodeItemStackTag(entry, stack)) {
      error = "invalid container item slot entry";
      return false;
    }
    c.setContainerItem(static_cast<int>(*slot), std::move(stack));
  }
  if (world)
    c.setContainerChanged(*world);
  return true;
}

inline constexpr std::pair<EquipmentSlot, const char *> kEquipmentSlotNames[] = {
    {EquipmentSlot::MainHand, "mainhand"}, {EquipmentSlot::OffHand, "offhand"},
    {EquipmentSlot::Feet, "feet"},         {EquipmentSlot::Legs, "legs"},
    {EquipmentSlot::Chest, "chest"},       {EquipmentSlot::Head, "head"},
    {EquipmentSlot::Body, "body"},         {EquipmentSlot::Saddle, "saddle"},
};

} // namespace redstone::entity_nbt
