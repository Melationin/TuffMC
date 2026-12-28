#pragma once
#include <tuff/mixin.hpp>
#include <tuff/world/entity/player_game_mode.hpp>

namespace example::observe {
struct TUFF_MIXIN("tuff::ServerPlayerGameMode") Break {
  TUFF_INJECT(id("guard"), method("tryDestroyBlock(tuff::Pos)"),
              at(before(local_decl("isBeehive", "const bool"))))
  static void guard(tuff::ServerPlayerGameMode &, const tuff::Pos &) {}

  TUFF_MODIFY_RETURN_VALUE(id("returns"), method("tryDestroyBlock(tuff::Pos)"),
                           at(return_value()), count(exactly(6)))
  static bool result(tuff::ServerPlayerGameMode &, const tuff::Pos &, bool value) {
    return value;
  }
};
} // namespace example::observe
