#pragma once
// 协议 775 物品栈与组件补丁（DataComponentPatch）线格式编解码器：
// 属于可选 `tuff_protocol` 目标（不进入 `tuff_core`）。
#include "tuff/network/stream_codec.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/item/item.hpp"
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::net {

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

/// 计算字节流的 CRC-32C（Castagnoli）校验和（与 Guava `Hashing.crc32c()` 一致）。
std::uint32_t crc32c(std::span<const std::uint8_t> data) noexcept;

/// 协议 775 `HashedPatchMap`：客户端在 `container_click` 中提交的组件补丁 CRC32C 摘要集合。
struct HashedPatchMap {
  std::map<int, std::int32_t> addedComponents;
  std::vector<int> removedComponents;

  bool operator==(const HashedPatchMap &) const = default;
};

/// 协议 775 `HashedStack`（对齐 `net.minecraft.network.HashedStack`）。
struct HashedStack {
  bool present = false;
  int itemId = 0;
  int count = 0;
  HashedPatchMap components;

  bool operator==(const HashedStack &) const = default;
};

namespace hash_ops {
std::int32_t empty();
std::int32_t boolean(bool value);
std::int32_t byteVal(std::int8_t value);
std::int32_t shortVal(std::int16_t value);
std::int32_t intVal(std::int32_t value);
std::int32_t longVal(std::int64_t value);
std::int32_t floatVal(float value);
std::int32_t doubleVal(double value);
std::int32_t stringVal(std::string_view utf8);
std::int32_t list(std::span<const std::int32_t> elementHashes);
std::int32_t map(std::vector<std::pair<std::int32_t, std::int32_t>> entries);
std::int32_t byteArray(std::span<const std::int8_t> values);
std::int32_t intArray(std::span<const std::int32_t> values);
std::int32_t longArray(std::span<const std::int64_t> values);
} // namespace hash_ops

/// 26.1 `DataComponentType` 注册表 ID 与名称互查（0..109）。
std::optional<int> dataComponentIdByName(std::string_view name);
std::string_view dataComponentNameById(int id);

/// 查询协议 775 已注册线格式编解码器支持的所有 `DataComponent` 数字 ID（按升序排列）。
std::span<const int> registeredComponentWireIds() noexcept;
/// 判断给定 `DataComponent` 协议数字 ID 是否已在 `kComponentWireTable` 注册。
bool isComponentWireSupported(int protocolId) noexcept;

void writeHashedStack(Writer &out, const HashedStack &stack);
HashedStack readHashedStack(Reader &in);
/// Hash a patch using persistent component codec values. The stack overload
/// also applies item prototype defaults to the patch.
HashedPatchMap hashItemComponents(const Registry &registry,
                                  const ItemComponentData &components);
HashedStack hashItemStack(const Registry &registry, const ItemStack &item);
bool hashedStackMatches(const Registry &registry, const HashedStack &hashed,
                        const ItemStack &authoritative);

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

} // namespace tuff::net
