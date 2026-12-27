#pragma once
#include <tuff/mixin.hpp>
#include <tuff/network/session.hpp>

namespace example::observe {
struct TUFF_MIXIN("tuff::net::Session") Break {
  TUFF_INJECT(id("guard"), method("tryDestroyBlock(tuff::Pos)"),
              at(before(local_decl("isBeehive", "const bool"))))
  static void guard(tuff::net::Session &, const tuff::Pos &) {}

  TUFF_MODIFY_RETURN_VALUE(id("returns"), method("tryDestroyBlock(tuff::Pos)"),
                           at(return_value()), count(exactly(6)))
  static bool result(tuff::net::Session &, const tuff::Pos &, bool value) {
    return value;
  }
};
} // namespace example::observe
