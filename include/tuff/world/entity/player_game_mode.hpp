#pragma once

#include "tuff/core/pos.hpp"
#include "tuff/world/item/item_use.hpp"
#include <functional>
#include <memory>
#include <optional>

namespace tuff {
class ServerPlayer;
class AbstractVillager;
struct ContainerBlockEntity;
struct ResolvedContainerView;

bool withinSpawnProtection(const World &, std::string_view dimension, Pos, int radius);
bool inBlockRange(Vec3 eye, Pos, double range);
bool adventurePredicateAllows(const World &, Pos, const ItemStack &, std::string_view);

enum class DigAction { Start, Abort, Stop };
struct BlockBreakingState {
  std::optional<Pos> current, delayed;
  std::int64_t startTick = 0, delayedStart = 0;
  int stage = -1;
  bool active() const { return current || delayed; }
};

// Track the actual block entities, not just their coordinates. A replacement
// container must never inherit the open count of a previous menu.
struct PlayerContainer {
  Pos pos{};
  std::weak_ptr<ContainerBlockEntity> first, second;
  int size = 0;
  bool matches(const ResolvedContainerView &) const;
  bool valid(World &, const ServerPlayer &) const;
  void close(World &, ServerPlayer *);
};

struct AirUse {
  ItemUseResult result;
  std::optional<int> map;
  std::vector<std::string> recipes;
  bool openBook = false;
  bool charge = false;
  bool consumable = false;
};

// Borrowed for one synchronous interact() only. Menu callbacks can themselves
// enter the controller and must never be retained by a player.
struct EntityInteractionHooks {
  std::function<bool(Entity &)> openVehicle;
  std::function<void(AbstractVillager &)> openTrade;
  bool *syncingEquipment = nullptr;
};

// Owned by ServerPlayer. The connection supplies protocol callbacks while
// attached; a local player uses its own inventory directly.
class ServerPlayerGameMode {
public:
  ServerPlayerGameMode(World &, ServerPlayer *, int selected);
  ServerPlayerGameMode(const ServerPlayerGameMode &) = delete;
  ServerPlayerGameMode &operator=(const ServerPlayerGameMode &) = delete;
  World &world() const { return *level_; }
  void resetCallbacks();
  ServerPlayer *playerEntity() const { return player_; }
  int selected;
  int permission = 0;
  int breakerId = 0;
  float yaw = 0, pitch = 0;
  bool sneaking = false;
  bool gameMaster = false;
  Vec3 eye{};
  std::function<const ItemStack &(int)> slot;
  std::function<void(int, ItemStack)> setSlot;
  std::function<bool(Pos)> canVisit, canInteract, protectedBlock;
  std::function<void(Pos)> refresh, protectionMessage;
  std::function<void(const Block &)> mined;

  float blockDestroyProgress(const BlockState &, const ItemStack &) const;
  const BlockBreakingState &breaking() const { return breaking_; }
  void clearBlockBreaking();
  bool handleBlockBreak(DigAction, Pos, Direction);
  void tick();
  bool tryDestroyBlock(Pos);
  void blockUpdate(Pos pos, const BlockState &) { if (refresh) refresh(pos); }

  std::optional<ItemStack> findOrConsumeArrow(bool consume);
  ItemUseParams itemParams(int handSlot);
  AirUse useItem(int handSlot);
  void releaseItem(int handSlot, int ticks);
  bool interact(Entity &, Vec3 location, bool offhand,
                const EntityInteractionHooks &hooks = {});
  void vehicleMenuEvent(Entity &, bool opening);
  void swapHands();
  bool dropSlot(int slot, bool stack);
  ResolvedContainerView openContainer(Pos, PlayerContainer &, const std::function<void()> &closePrevious);

private:
  friend class ServerPlayer;
  void updatePlayerState();
  World *level_;
  ServerPlayer *player_;
  BlockBreakingState breaking_;
  std::int64_t gameTicks_ = 0;
  ItemStack mainHandItem() const;
  void crack(Pos, int stage);
};
} // namespace tuff
