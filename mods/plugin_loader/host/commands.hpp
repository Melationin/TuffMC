#pragma once

#include <tuff_plugin/abi.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace tuff::command {
class Dispatcher;
struct Source;
}

namespace tuff::plugin {

// One generation. Publish and clear at a quiescent main-thread boundary.
// The dispatcher must outlive this object.
class CommandRoots {
public:
  explicit CommandRoots(command::Dispatcher &);
  ~CommandRoots();
  CommandRoots(const CommandRoots &) = delete;
  CommandRoots &operator=(const CommandRoots &) = delete;

  void add(const std::string &id, const TpCommand &spec,
           std::function<bool(const command::Source &)> allowed,
           std::function<int(command::Source &, std::string_view)> run);
  void publish(CommandRoots *previous = nullptr);
  void clear() noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace tuff::plugin
