#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/item.hpp"

namespace tuff {

ItemTagRegistry::ItemTagRegistry() : bundle_(vanillaTagBundle()) {}

ItemTagRegistry::ItemTagRegistry(std::shared_ptr<const WorldTagBundle> bundle)
    : bundle_(bundle ? std::move(bundle) : vanillaTagBundle()) {}

std::optional<bool> ItemTagRegistry::contains(std::string_view tag,
                                              std::string_view item) const {
  return bundle_->items.containsByName(tag, item);
}

std::optional<bool> itemHasTag(const Item &item, std::string_view tag) {
  return vanillaTagBundle()->items.contains(
      tag, static_cast<std::uint32_t>(item.index()));
}

std::optional<bool> itemHasTag(std::string_view itemId, std::string_view tag) {
  return vanillaTagBundle()->items.containsByName(tag, itemId);
}

std::vector<std::string_view> itemsInTag(std::string_view tag) {
  return vanillaTagBundle()->items.members(tag);
}

} // namespace tuff
