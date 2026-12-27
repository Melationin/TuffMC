#pragma once

#include <tuff/mixin.hpp>
#include <tuff/network/session.hpp>
#include <tuff/world/block/block.hpp>
#include <tuff/world/level/world.hpp>

namespace example::protect_diamond {
struct TUFF_MIXIN("tuff::net::Session") ProtectDiamond {
  // After the vanilla permission/tool checks, before loot and block mutation.
  TUFF_INJECT(id("protect"), method("tryDestroyBlock(tuff::Pos)"),
              at(before(local_decl("isBeehive", "const bool"))), cancellable())
  static void protect(tuff::net::Session &session, const tuff::Pos &pos,
                      mx::CallbackReturn<bool> &callback) {
    const auto state = session.world().getBlock(pos);
    if (state.is(tuff::Blocks::DIAMOND_BLOCK)) {
      session.blockUpdate(pos, state);
      callback.cancel_with(false);
    }
  }
};
} // namespace example::protect_diamond
