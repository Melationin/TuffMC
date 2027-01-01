#pragma once
#include <tuff_plugin/inventory.h>

namespace tuff { struct ItemStack; }
namespace tuff::net { class Registry; }
namespace tuff::plugin {
// Bind alongside the server's ProtocolData, including when no Session exists.
class InventoryRegistryBinding {
public:
  explicit InventoryRegistryBinding(const net::Registry &);
  ~InventoryRegistryBinding();
  InventoryRegistryBinding(const InventoryRegistryBinding &) = delete;
  InventoryRegistryBinding &operator=(const InventoryRegistryBinding &) = delete;
private:
  const net::Registry *previous_;
};

// Same validation and caller-owned output convention for virtual inventories.
TpStatus decodeInventoryItem(const TpItemStack *, ItemStack &);
TpStatus outputInventoryItem(const ItemStack &, TpItemStack *, char *, uint32_t *);
class Game;
void installInventory(TpInventoryApi &, Game &);
} // namespace tuff::plugin
