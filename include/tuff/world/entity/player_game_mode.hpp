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

// A short-lived action context. A network connection supplies its own slot
// mirror and protocol callbacks. Local players use their inventory directly.
// Only BlockBreakingState and PlayerContainer survive across ticks.
class ServerPlayerGameMode {
public:
  ServerPlayerGameMode(World &, ServerPlayer *, int selected);
  World &world() const { return level_; }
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
  std::function<bool(Entity &)> openVehicle;
  std::function<void(AbstractVillager &)> openTrade;
  bool *syncingEquipment = nullptr;

  float blockDestroyProgress(const BlockState &, const ItemStack &) const;
  void clear(BlockBreakingState &);
  bool handleBlockBreak(BlockBreakingState &, DigAction, Pos, Direction);
  void tickBlockBreaking(BlockBreakingState &);
  bool tryDestroyBlock(Pos);
  void blockUpdate(Pos pos, const BlockState &) { if (refresh) refresh(pos); }

  std::optional<ItemStack> findOrConsumeArrow(bool consume);
  ItemUseParams itemParams(int handSlot);
  AirUse useItem(int handSlot);
  void releaseItem(int handSlot, int ticks);
  bool interact(Entity &, Vec3 location, bool offhand);
  void vehicleMenuEvent(Entity &, bool opening);
  void swapHands();
  bool dropSlot(int slot, bool stack);
  ResolvedContainerView openContainer(Pos, PlayerContainer &, const std::function<void()> &closePrevious);

private:
  World &level_;
  ServerPlayer *player_;
  ItemStack mainHandItem() const;
  void crack(Pos, int stage);
};
} // namespace tuff
