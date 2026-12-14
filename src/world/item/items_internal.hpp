#pragma once
// 物品实现内部共享辅助：`items.cpp`（纯元数据/注册表/组件）与 `items_gameplay.cpp`
//（依赖 Tag/Enchantment/Loot/Entity 的玩法评估）共用同一套工具组件解包逻辑。
#include "tuff/world/item/item.hpp"

#include <algorithm>
#include <limits>
#include <string>
#include <string_view>

namespace tuff::item_internal {

inline const std::string kToolComponent = "minecraft:tool";

inline std::string canonicalId(std::string_view name) {
  if (name.empty())
    return {};
  if (name.find(':') != std::string_view::npos)
    return std::string(name);
  return std::string("minecraft:") + std::string(name);
}

inline const nbt::Tag *extraComponentCompound(const ItemStack &stack,
                                              const std::string &key) {
  if (!stack.components)
    return nullptr;
  const auto it = stack.components->extraComponents.find(key);
  return it != stack.components->extraComponents.end() && it->second.isCompound()
             ? &it->second
             : nullptr;
}

inline float toolDefaultSpeed(const nbt::Tag &tool) {
  return static_cast<float>(
      nbt_util::getReal(tool, "default_mining_speed").value_or(1.0));
}

struct EffectiveTool {
  const Item *item = nullptr;
  const nbt::Tag *override = nullptr;
};

inline EffectiveTool resolveTool(const ItemStack &stack) {
  if (stack.empty() || itemIsComponentRemoved(stack, kToolComponent))
    return {};
  return {stack.item(), extraComponentCompound(stack, kToolComponent)};
}

} // namespace tuff::item_internal
