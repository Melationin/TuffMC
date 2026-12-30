#pragma once
#include <memory>
#include <string>
#include <tuff/network/wire.hpp>

namespace tuff {
class World;
class WorldChunkManager;
namespace servux {
struct Job;
struct TaskNotice {
  std::string text;
  bool finished = false;
  bool accepted = false;
};
using ActiveJob = std::shared_ptr<Job>;
TaskNotice upload(ActiveJob &, World &, const std::string &player, bool modern,
                  int type, net::Reader &, std::uint64_t now);
TaskNotice advance(ActiveJob &, World &, WorldChunkManager *, bool allowed,
                   bool modern, std::uint64_t now);
} // namespace servux
} // namespace tuff
