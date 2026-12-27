#pragma once
#include <tuff/mixin.hpp>
#include <tuff/world/entity/item/item_entity.hpp>

namespace example::conflict {
struct TUFF_MIXIN("tuff::ItemEntity") Exclusive {
  // Analysis only. Pair with example.merge to exercise MX301.
  TUFF_REDIRECT(id("replace"), method("mergeWithNeighbours(tuff::World&)"),
                at(invoke("tuff::EntitySectionManager::visitItemMergeCandidates")))
  static void replace() {}
};
} // namespace example::conflict
