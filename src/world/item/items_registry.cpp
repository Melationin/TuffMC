#include "tuff/world/item/item.hpp"

#include <cstddef>
#include <iterator>
#include <span>
#include <string_view>

namespace tuff {

// Auto-generated static item singletons (1,506 vanilla 26.1 items), tool-rule
// table, and block->item lookup table. Kept in a dedicated translation unit so
// CMake can compile the giant static initializer at -O1 without affecting the
// -O3 hot paths in items.cpp.
#include "generated/items_registry.inc"

namespace detail {

std::span<const ToolRuleDef> allItemToolRules() noexcept { return kToolRules; }

std::size_t blockToItemEntryCount() noexcept {
  return std::size(kBlockToItemEntries);
}

void forEachBlockToItemEntry(
    void (*fn)(std::string_view blockName, const Item *item, void *ctx),
    void *ctx) {
  for (const auto &entry : kBlockToItemEntries) {
    fn(entry.block, entry.item, ctx);
  }
}

} // namespace detail

} // namespace tuff
