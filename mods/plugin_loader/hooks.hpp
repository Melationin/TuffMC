#pragma once
#include <tuff/mixin.hpp>
#include <tuff/commands/command.hpp>
#include "bridge/commands.hpp"

namespace tuff::plugin {
struct TUFF_FILE("src/commands/command.cpp") Commands {
  TUFF_INJECT(id("plugin_commands"), method("tuff::command::registerVanillaCommands(tuff::command::Dispatcher&)"), at(after(invoke("tuff::command::registerTickCommand"))))
  static void install(command::Dispatcher &dispatcher) {
    observeRegistration(dispatcher);
  }
};
} // namespace tuff::plugin
