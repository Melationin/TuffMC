#pragma once
#include <tuff/mixin.hpp>
#include <tuff/world/entity/item/item_entity.hpp>

namespace example::timing {
struct TUFF_MIXIN("tuff::ItemEntity") Timer {
  TUFF_WRAP_OPERATION(id("measure"), method("mergeWithNeighbours(tuff::World&)"),
                      at(invoke("tuff::EntitySectionManager::visitItemMergeCandidates")))
  static void measure(tuff::ItemEntity &, tuff::World &, auto &&next) {
    next();
  }
};
} // namespace example::timing
