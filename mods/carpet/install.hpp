#pragma once
#include <tuff/mixin.hpp>
#include <tuff/commands/command.hpp>

namespace tuff::carpet {
void installCommands(command::Dispatcher &);
struct TUFF_FILE("src/commands/command.cpp") Commands {
  TUFF_INJECT(id("commands"), method("tuff::command::registerVanillaCommands(tuff::command::Dispatcher&)"), at(after(invoke("tuff::command::registerTickCommand"))))
  static void install(command::Dispatcher &dispatcher) {
    installCommands(dispatcher);
  }
};
} // namespace tuff::carpet
