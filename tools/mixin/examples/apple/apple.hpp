#pragma once

#include <tuff/mixin.hpp>
#include <tuff/world/entity/player_game_mode.hpp>
#include <tuff/world/entity/item/item_entity.hpp>
#include <tuff/world/entity/player.hpp>
#include <tuff/world/item/item.hpp>
#include <tuff/world/level/world.hpp>

namespace example::apple {
struct TUFF_MIXIN("tuff::ServerPlayerGameMode") MiningReward {
  TUFF_MODIFY_RETURN_VALUE(id("give_apple"), method("tryDestroyBlock(tuff::Pos)"),
                           at(return_value()), count(exactly(6)))
  static bool reward(tuff::ServerPlayerGameMode &action, const tuff::Pos &, bool removed) {
    if (!removed)
      return false;
    const auto player = action.playerEntity();
    if (!player)
      return true;

    // Use the same inventory and overflow paths as /give. No command privileges.
    tuff::ItemStack apple(tuff::Items::APPLE, 1);
    if (!player->onItemPickup || player->onItemPickup(apple) == 0) {
      auto &world = action.world();
      auto drop = std::make_shared<tuff::ItemEntity>(world, player->position,
                                                     std::move(apple), tuff::Vec3{});
      drop->pickupDelay = 0;
      drop->setTarget(player->uuid);
      world.addEntity(std::move(drop));
    }
    return true;
  }
};
} // namespace example::apple
