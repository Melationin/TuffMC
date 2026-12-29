#pragma once
#include "tuff/world/item/item_stack.hpp"
#include "tuff/core/pos.hpp"
#include <memory>
#include <string>
#include <vector>

namespace tuff {
class World;
class ServerPlayer;
class AbstractVillager;
class Entity;

// A host may provide local access to its native player screens. The player
// owns this controller. No network connection is required.
class LocalPlayerMenu {
public:
  virtual ~LocalPlayerMenu() = default;
  virtual void tick() = 0;
  virtual void close() = 0;
  virtual void openBlock(Pos) = 0;
  virtual void openTrade(AbstractVillager &) = 0;
  virtual bool openVehicle(Entity &) = 0;
  virtual std::vector<ItemStack> pending() const = 0;
  virtual std::string describe() = 0;
  virtual bool click(int slot, int button, int type) = 0;
  virtual bool button(int id) = 0;
  virtual bool select(int offer) = 0;
  virtual bool rename(const std::string &) = 0;
  virtual bool crafter(int slot, bool enabled) = 0;
  virtual bool beacon(int primary, int secondary) = 0;
};
} // namespace tuff
