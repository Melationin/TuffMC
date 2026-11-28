#pragma once
// 协议 775 物品栈与组件补丁（DataComponentPatch）线格式编解码器：
// 属于可选 `redstone_protocol` 目标（不进入 `redstone_core`）。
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

} // namespace redstone::net
