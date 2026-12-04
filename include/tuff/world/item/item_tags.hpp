#pragma once
// 原版 26.1 物品标签（ItemTags）注册表与查询接口，供工具规则、配方及物品行为判定使用。
// 底层统一复用 `WorldTagBundle` / `CompiledTagRegistry`，热路径零堆分配。
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "tuff/core/tag_registry.hpp"

namespace tuff {
class Item;

// 从 assets/protocol775/configuration.bin 提取的原版 26.1 物品标签（共 207 个）；
// 未知标签返回 std::nullopt，以便调用方区分“标签不存在”与“物品不属于该标签”。
std::optional<bool> itemHasTag(const Item &item, std::string_view tag);
std::optional<bool> itemHasTag(std::string_view itemId, std::string_view tag);
std::vector<std::string_view> itemsInTag(std::string_view tag);

// 物品标签注册表：集中保存标签到物品 ID 列表的映射，支持 string_view 零分配透明查找。
class ItemTagRegistry {
public:
  ItemTagRegistry();
  explicit ItemTagRegistry(std::shared_ptr<const WorldTagBundle> bundle);
  std::optional<bool> contains(std::string_view tag, std::string_view item) const;
  const CompiledTagRegistry::EntriesMap &entries() const {
    return bundle_->items.entries();
  }

private:
  std::shared_ptr<const WorldTagBundle> bundle_;
};
} // namespace tuff
