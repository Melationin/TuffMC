#pragma once
// 协议 775 物品栈与组件补丁（DataComponentPatch）线格式编解码器：
// 属于可选 `redstone_protocol` 目标（不进入 `redstone_core`）。
#include "redstone/network/stream_codec.hpp"
#include "redstone/network/wire.hpp"
#include "redstone/world/item/item.hpp"
#include <utility>
#include <vector>

namespace redstone::net {

void encodeItemComponents(const Registry &registry,
                          const ItemComponentData &c,
                          std::vector<std::pair<int, Writer>> &encoded);
void writeExactComponents(Writer &out, const Registry &registry,
                          const ItemStack &item);
void writeComponentPatch(Writer &out, const Registry &registry,
                         const ItemComponentData &c);
void writeItemStack(Writer &out, const Registry &registry,
                    const ItemStack &item);

bool decodeComponentPatch(Reader &in, const Registry &registry, bool delimited,
                          ItemComponentData &compData);
bool decodeComponentPatch(Reader &in, const Registry &registry, bool delimited,
                          ItemComponentData &compData,
                          bool &hasUnsupportedComponent);
void skipHashedStack(Reader &in);

/// 读取协议 775 `ItemStack.OPTIONAL_STREAM_CODEC`：先读 `count`，`count <= 0` 即空栈；
/// 否则读物品数字 ID 并解析组件补丁。载荷损坏或不支持时抛出 `ProtocolError`。
ItemStack readItemStack(Reader &in, const Registry &registry);

/// `StreamCodec<ItemStack>`：写侧直接转发 `writeItemStack`，读侧把协议异常
/// 归一为 `codec::CodecResult` 的 `CodecErrorCode::Corrupt` 失败。
template <>
struct StreamCodec<ItemStack> {
  static void write(Writer &out, const Registry &registry,
                    const ItemStack &item) {
    writeItemStack(out, registry, item);
  }
  static codec::CodecResult<ItemStack> read(Reader &in,
                                            const Registry &registry);
};

} // namespace redstone::net
