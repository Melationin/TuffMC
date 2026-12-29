#pragma once

#include <tuff/world/item/item_stack.hpp>
#include <filesystem>
#include <memory>
#include <vector>

namespace tuff {
class World;
namespace command { struct Context; }

namespace carpet {
class FakePlayer;

// Install on the world thread after the world path/read-only mode are known.
// No callbacks retain a World or player past the end of the server session.
class FakePlayerPersistence {
public:
  FakePlayerPersistence(const std::filesystem::path &worldDir, bool readOnly);
  ~FakePlayerPersistence();
  FakePlayerPersistence(const FakePlayerPersistence &) = delete;
  FakePlayerPersistence &operator=(const FakePlayerPersistence &) = delete;

  bool saveAll(const command::Context &context);

private:
  struct Backend;
  std::unique_ptr<Backend> backend_;
  static thread_local Backend *active_;
  friend bool loadFakePlayer(FakePlayer &, std::vector<ItemStack> &);
  friend void saveRemovedFakePlayer(FakePlayer &, World &);
};

// Load after choosing the spawn pose/mode, before World::addEntity. A false
// result must abort spawning, so a damaged inventory cannot become an empty one.
// Pass the returned stacks to restoreMenuItems only AFTER successful addition
// to the world, so any overflow drops at the new position.
bool loadFakePlayer(FakePlayer &player, std::vector<ItemStack> &menuItems);
void saveRemovedFakePlayer(FakePlayer &player, World &level);
} // namespace carpet
} // namespace tuff
