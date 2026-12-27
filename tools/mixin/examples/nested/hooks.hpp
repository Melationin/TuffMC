#pragma once
#include <tuff/mixin.hpp>
#include <tuff/world/entity/item/primed_tnt.hpp>

namespace example::nested {
struct TUFF_MIXIN("tuff::PrimedTnt") Negative {
  // The call belongs to a local class, not to tick. Must fail with MX102.
  TUFF_INJECT(id("explode"), method("tick(tuff::World&)"),
              at(before(invoke("tuff::World::explode"))))
  static void observe(tuff::PrimedTnt &, tuff::World &) {}
};
} // namespace example::nested
