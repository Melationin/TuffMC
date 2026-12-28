#pragma once

#include <tuff/mixin.hpp>
#include <tuff/world/entity/player_game_mode.hpp>
#include <tuff/world/block/block.hpp>
#include <tuff/world/level/world.hpp>

namespace example::protect_diamond {
struct TUFF_MIXIN("tuff::ServerPlayerGameMode") ProtectDiamond {
  // After the vanilla permission/tool checks, before loot and block mutation.
  TUFF_INJECT(id("protect"), method("tryDestroyBlock(tuff::Pos)"),
              at(before(local_decl("isBeehive", "const bool"))), cancellable())
  static void protect(tuff::ServerPlayerGameMode &action, const tuff::Pos &pos,
                      mx::CallbackReturn<bool> &callback) {
    const auto state = action.world().getBlock(pos);
    if (state.is(tuff::Blocks::DIAMOND_BLOCK)) {
      action.blockUpdate(pos, state);
      callback.cancel_with(false);
    }
  }
};
} // namespace example::protect_diamond
