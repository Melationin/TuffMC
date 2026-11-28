#pragma once
/// @file block_nbt_codec.hpp
/// @brief 26.1 方块状态的 NBT 编解码器（`codec::NbtCodec<BlockState>`）。
///
/// 本头文件属于 `redstone_core`：只依赖 `redstone/core/codec.hpp` 与方块注册表头
/// `redstone/world/block/block.hpp`，严禁引入任何协议层（wire）头文件。
///
/// 与 `block.hpp` 的依赖方向说明：`block.hpp` **不**反向 include 本文件，
/// 因此这里可以安全地 include 完整的 `BlockState`/`Block`/`StateDefinition` 定义。
/// 需要在实体或区块编解码中使用本方块状态编码器的翻译单元显式 include 本头即可。

#include "redstone/core/codec.hpp"
#include "redstone/world/block/block.hpp"

namespace redstone::codec {

/// 方块状态 NBT 编解码：单个复合标签 `{Name: String, Properties?: Compound<String,String>}`，
/// 与 26.1 `net.minecraft.world.level.block.state.BlockState.CODEC` 在 NbtOps 上的表示
/// 在已建模子集上逐字段一致：
/// - `Name` 写出方块注册名（含 `minecraft:` 前缀）；空气状态一律写作 `minecraft:air`。
/// - `Properties` 仅在该方块的属性表非空时写出，内部为属性名 -> 属性值字符串。
/// 与迁移前的 `entity_nbt::encodeBlockStateTag` / `decodeBlockStateTag` 行为完全一致
/// （见 `src/world/entity/entity_nbt_helpers.hpp` 与 `src/world/block/entity/block_entity.cpp`
/// 中同语义的内部实现）：解码要求方块已注册且 `supported()`，属性名/值必须落在该方块的
/// `StateDefinition` 内，否则整体失败；不在 schema 内的导入扩展状态不会被解码重建。
template <>
struct NbtCodec<BlockState> {
  static nbt::Tag encode(const BlockState &state);
  static CodecResult<BlockState> decode(const nbt::Tag &tag);
};

} // namespace redstone::codec
