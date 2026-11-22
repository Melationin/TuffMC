#pragma once
/// @file entity_nbt_helpers.hpp
/// @brief 实体子类 `addAdditionalSaveData` / `readAdditionalSaveData` 共用的内部 NBT 读写辅助函数。

#include "redstone/core/nbt.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/item/item.hpp"

#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace redstone::entity_nbt {

inline void addTag(nbt::Tag &compound, std::string name, nbt::Tag value) {
  compound.compoundOrder.push_back(name);
  compound.compound.emplace(std::move(name), std::move(value));
}

inline nbt::Tag intTag(std::uint8_t type, std::int64_t value) {
  nbt::Tag t;
  t.type = type;
  t.number = value;
  return t;
}

inline nbt::Tag realTag(std::uint8_t type, double value) {
  nbt::Tag t;
  t.type = type;
  t.real = value;
  return t;
}

inline nbt::Tag strTag(std::string value) {
  nbt::Tag t;
  t.type = 8;
  t.text = std::move(value);
  return t;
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
  return compound.type == 10 ? compound.get(std::string(key)) : nullptr;
}

inline std::optional<std::int64_t> integerField(const nbt::Tag &compound,
                                                std::string_view key) {
  const nbt::Tag *t = field(compound, key);
  if (!t || t->type < 1 || t->type > 4)
    return std::nullopt;
  return t->number;
}

inline std::optional<double> realField(const nbt::Tag &compound,
                                       std::string_view key) {
  const nbt::Tag *t = field(compound, key);
  if (!t)
    return std::nullopt;
  if (t->type == 5 || t->type == 6)
    return t->real;
  if (t->type >= 1 && t->type <= 4)
    return static_cast<double>(t->number);
  return std::nullopt;
}

inline nbt::Tag encodeBlockStateTag(const BlockState &state) {
  nbt::Tag tag;
  tag.type = 10;
  const BlockState effective = state.isAir() ? airState() : state;
  addTag(tag, "Name",
         strTag(state.isAir() ? "minecraft:air" : state.name()));
  const auto props = effective.properties();
  if (!props.empty()) {
    nbt::Tag ptag;
    ptag.type = 10;
    for (const auto &[k, v] : props)
      addTag(ptag, k, strTag(v));
    addTag(tag, "Properties", std::move(ptag));
  }
  return tag;
}

inline bool decodeBlockStateTag(const nbt::Tag &tag, BlockState &out) {
  if (tag.type != 10)
    return false;
  const nbt::Tag *nameTag = field(tag, "Name");
  if (!nameTag || nameTag->type != 8 || nameTag->text.empty())
    return false;
  const Block *block = findBlockByName(nameTag->text);
  if (!block || !block->supported())
    return false;
  std::map<std::string, std::string> props;
  if (const nbt::Tag *ptag = field(tag, "Properties")) {
    if (ptag->type != 10)
      return false;
    for (const auto &[k, v] : ptag->compound) {
      if (v.type != 8)
        return false;
      props.emplace(k, v.text);
    }
  }
  std::uint32_t variant = 0;
  if (!block->stateDefinition().variantOf(props, variant))
    return false;
  out = BlockState::fromId(block->firstState() + variant);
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
