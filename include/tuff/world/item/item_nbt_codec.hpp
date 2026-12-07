#pragma once
/// @file item_nbt_codec.hpp
/// @brief 26.1 物品堆叠与状态效果的 NBT 编解码器（`NbtCodec<ItemStack>` / `NbtCodec<MobEffectInstance>`）。
///
/// 本头文件属于 `tuff_core`：只依赖 `tuff/core/codec.hpp` 与领域层类型，
/// 严禁引入任何协议层（wire）头文件；网络线格式见同目录的 `item_wire_codec.hpp`。
///
/// 与 `item.hpp` 的循环依赖说明：编码/解码的**声明**只需要 `ItemStack` 与
/// `MobEffectInstance` 的完整定义，因此本文件只 include 这两个轻量头文件；
/// `ItemComponentData` 的完整定义留在 `item.hpp`，由 `item_nbt_codec.cpp` 额外 include。
/// `item.hpp` 反向 include 本文件，使 `ItemStack` 的使用方以单一 include 即可拿到编码器。

#include "tuff/core/codec.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <optional>
#include <string>

namespace tuff {

/// 物品堆叠 NBT 编码选项：`modernLowercase` 为 true 时写 26.1 的 `"count"`(Int)，
/// 为 false 时退回旧存档使用的 `"Count"`(Byte)。`id` 与 `components` 两者一致。
struct ItemStackNbtOptions {
  bool modernLowercase = true; // true: "count"(Int), false: "Count"(Byte)
};

/// 兼容旧入口：内部直接转发到 `codec::NbtCodec<ItemStack>`。
nbt::Tag encodeItemStackNbt(const ItemStack &stack, bool modernLowercase = true);
std::optional<ItemStack> decodeItemStackNbt(const nbt::Tag &tag);
/// Materializes a 26.1 ItemStackTemplate. An invalid effective stack is empty.
std::optional<ItemStack> decodeItemStackTemplateNbt(const nbt::Tag &tag);

namespace detail {
std::string itemTextComponentPlainText(const nbt::Tag &tag);
}

namespace codec {

/// 状态效果实例的 NBT 编解码：单条含 `id`/`amplifier`/`duration`/`ambient`/
/// `show_particles`/`show_icon`/`hidden_effect` 的复合标签（对齐 26.1
/// `potion_contents.custom_effects` 的元素格式）。
template <>
struct NbtCodec<MobEffectInstance> {
  static nbt::Tag encode(const MobEffectInstance &effect);
  static CodecResult<MobEffectInstance> decode(const nbt::Tag &tag);
};

/// 物品堆叠的 NBT 编解码：`id` + `count`/`Count` + `components` 复合标签。
/// Nested item templates accept a string ID or a compound with a count in 1..99.
/// Modern stacks require a registered non-air item and compound components.
/// An omitted modern count defaults to 1. Legacy Count keeps its import behavior.
template <>
struct NbtCodec<ItemStack> {
  static nbt::Tag encode(const ItemStack &stack);
  static nbt::Tag encode(const ItemStack &stack, const ItemStackNbtOptions &opts);
  static CodecResult<ItemStack> decode(const nbt::Tag &tag);
};

} // namespace codec
} // namespace tuff
