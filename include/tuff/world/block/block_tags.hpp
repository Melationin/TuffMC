#pragma once
// 方块标签系统：提供原版 26.1 静态内建标签的快查接口，以及支持数据包重载的
// 每世界独立 `BlockTagRegistry` 标签快照（底层统一复用 `WorldTagBundle` / `TagLoader`）。
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"

namespace tuff {
inline constexpr std::uint16_t kInvalidBlockTagId = 0xFFFFu;

namespace detail {
extern std::atomic<const std::uint64_t *> gBlockTagBitsets;
extern std::size_t gBlockTagWords;
extern std::uint16_t gBlockTagCount;
extern std::uint32_t gBlockTagMaxBlockIndex;
bool blockHasTagIdSlow(const Block &block, std::uint16_t tagId) noexcept;
} // namespace detail

// 解析编译期固化的内置方块标签 ID（未找到返回 `kInvalidBlockTagId`）。
std::uint16_t findBlockTagId(std::string_view tag) noexcept;

// O(1) 内联位图查询：零字符串哈希与二分查找，适合世界生成等热路径。
inline bool blockHasTagId(const Block &block, std::uint16_t tagId) noexcept {
  const std::uint64_t *bits =
      detail::gBlockTagBitsets.load(std::memory_order_acquire);
  if (bits != nullptr && tagId < detail::gBlockTagCount) [[likely]] {
    const std::uint32_t idx = block.index();
    if (idx < detail::gBlockTagMaxBlockIndex) [[likely]] {
      return ((bits[static_cast<std::size_t>(tagId) * detail::gBlockTagWords +
                    (idx >> 6u)] >>
               (idx & 63u)) &
              1ULL) != 0ULL;
    }
  }
  return detail::blockHasTagIdSlow(block, tagId);
}

inline bool blockHasTagId(const BlockState &state, std::uint16_t tagId) noexcept {
  return blockHasTagId(state.block(), tagId);
}

// 由 Mojang `TagLoader` 解析出的原版 26.1 方块标签；未知标签名返回 `std::nullopt`
// （不对其做默认 false 猜测）。
// 这两个自由函数始终读取编译期固化的内置快照；若需要支持数据包重载的世界级标签，
// 请改用 `World::hasTag` / `World::hasBlockTag`。
std::optional<bool> blockHasTag(const Block &block, std::string_view tag);
std::optional<bool> blockHasTag(const BlockState &state, std::string_view tag);

// 向后兼容的方块标签快照包装：内部持有不可变 `WorldTagBundle` 引用，零重复实现。
class BlockTagRegistry {
public:
  // 标签重载结果：记录是否成功应用，以及解析/校验过程中产生的诊断信息。
  struct ReloadResult {
    bool applied = false;
    std::vector<std::string> diagnostics;
  };
  BlockTagRegistry();
  explicit BlockTagRegistry(std::shared_ptr<const WorldTagBundle> bundle);
  // 按从低到高顺序加载数据包中的标签，重建并替换当前标签表。
  ReloadResult reload(const std::vector<std::filesystem::path> &packs);
  // 查询指定标签是否包含某方块；标签不存在时返回 `std::nullopt`。
  std::optional<bool> contains(std::string_view tag, std::string_view block) const;
  const CompiledTagRegistry::EntriesMap &entries() const {
    return bundle_->blocks.entries();
  }
  const std::shared_ptr<const WorldTagBundle> &bundle() const noexcept {
    return bundle_;
  }

private:
  std::shared_ptr<const WorldTagBundle> bundle_;
};
} // namespace tuff
