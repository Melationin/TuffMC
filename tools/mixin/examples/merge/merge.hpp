#pragma once
#include <tuff/mixin.hpp>
#include <tuff/world/entity/item/item_entity.hpp>

namespace example::merge {
struct TUFF_MIXIN("tuff::ItemEntity") Merge {
  TUFF_INJECT(id("enter"), method("mergeWithNeighbours(tuff::World&)"), at(head()))
  static void enter(tuff::ItemEntity &, tuff::World &) {}

  TUFF_INJECT(id("box"), method("mergeWithNeighbours(tuff::World&)"),
              at(after(local_decl("box", "tuff::Aabb"))))
  static void box(tuff::ItemEntity &, tuff::World &) {}

  TUFF_WRAP_OPERATION(id("query"), method("mergeWithNeighbours(tuff::World&)"),
                      at(invoke("tuff::EntitySectionManager::visitItemMergeCandidates")),
                      count(exactly(1)))
  static void query(tuff::ItemEntity &, tuff::World &, auto &&next) {
    next();
  }

  TUFF_MODIFY_RETURN_VALUE(id("filter"), method("isMergable() const"), at(return_value()))
  static bool filter(const tuff::ItemEntity &, bool value) { return value; }
};
} // namespace example::merge
