#pragma once

#include "tuff/world/entity/player_game_mode.hpp"

namespace tuff {
class WorldClocks;

// Coordinates are relative to the clicked block, including hits just outside
// the unit cube. Keep the packet's fractions intact at large world coordinates.
struct PlayerBlockHit {
  Pos pos;
  Direction face;
  double x, y, z;
  bool inside;
};

struct PlayerBlockResult {
  bool consumed;
  Pos target;
  Pos notifyTarget;
  bool refreshTarget = true;
};

// One synchronous interaction. Sessions can have a separate inventory mirror
// and, during setup, no attached player. Unbound hooks have no UI effects.
struct PlayerBlockInteraction {
  explicit PlayerBlockInteraction(ServerPlayerGameMode actions)
      : mode(std::move(actions)) {}
  PlayerBlockInteraction(World &world, ServerPlayer &player);

  ServerPlayerGameMode mode;
  Vec3 fallbackPosition{};
  int fallbackGameMode = 0;
  bool fallbackTextFiltering = false;

  bool requireLoadedAdjacent = false;
  std::function<void()> syncEquipment;
  std::function<void(Pos, const BlockState &)> openMenu;
  const WorldClocks *clocks = nullptr;
  std::string_view dimensionId;
  std::function<void(std::string_view)> bedMessage;
  std::function<void()> onSleep;
  bool trySleepInBed(Pos);
  std::function<void(Pos, const BlockState &)> editExistingSign;
  std::function<void(Pos)> editNewSign;
  std::function<void(const ItemUseResult &, const ItemStack &, int)> onItemUsed;
  std::function<std::vector<Aabb>()> extraPlayerBoxes;
  // Optional placement-state transform. The result still goes through
  // survival, entity collision and world placement checks.
  std::function<std::optional<BlockState>(World &, const BlockPlaceContext &,
                                          BlockState)> adjustPlacement;
  std::function<void(const BlockState &)> onPlaced;
  std::function<void(std::string_view)> message;
  std::function<void(std::string_view)> diagnostic;

  PlayerBlockResult useOn(PlayerBlockHit hit, int handSlot);
};

} // namespace tuff
