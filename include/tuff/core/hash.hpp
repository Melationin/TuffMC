#pragma once
// 统一单线程扁平哈希表（`phmap::flat_hash_map`/`flat_hash_set`）与 `ankerl` 字符串哈希入口。

#include "ankerl/unordered_dense.h"
#include "parallel_hashmap/phmap.h"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace tuff {

// 基于 `ankerl::unordered_dense::hash<std::string_view>`（wyhash）的透明字符串哈希，
// 同时支持 `std::string`、`std::string_view` 与 `const char *` 零分配异构查找。
struct AnkerlStringHash {
  using is_transparent = void;
  using is_avalanching = void;

  std::size_t operator()(std::string_view sv) const noexcept {
    return static_cast<std::size_t>(
        ankerl::unordered_dense::hash<std::string_view>{}(sv));
  }
};

using TransparentStringHash = AnkerlStringHash;

// 针对 64 位区块打包键 `(chunkX << 32) | uint32(chunkZ)` 的 SplitMix64 混合哈希，
// 避免连续或网格对齐区块坐标在开放寻址表中产生聚集冲突。
struct ChunkKeyHash {
  std::uint64_t operator()(std::uint64_t key) const noexcept {
    key += 0x9E3779B97F4A7C15ULL;
    key = (key ^ (key >> 30)) * 0xBF58476D1CE4E5B9ULL;
    key = (key ^ (key >> 27)) * 0x94D049BB133111EBULL;
    return key ^ (key >> 31);
  }
};

} // namespace tuff
