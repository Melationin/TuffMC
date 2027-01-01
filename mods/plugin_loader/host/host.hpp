#pragma once
#include "bridge/commands.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace tuff { class World; }
namespace tuff::net { class Session; }
namespace tuff::plugin {
struct Online {
  std::weak_ptr<void> connection;
  net::Session *session;
};
using Sessions = std::function<std::vector<Online>()>;

class Host {
public:
  Host(const std::filesystem::path &serverDir, command::Dispatcher &commands,
       Manage &manage, Sessions sessions, std::vector<World *> worlds);
  void player(Online, bool joining);
  ~Host();
  Host(const Host &) = delete;
  Host &operator=(const Host &) = delete;
  void boundary();
  void step();
  void stop() noexcept;
private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
} // namespace tuff::plugin
