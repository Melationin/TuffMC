#include "settings.hpp"
#include <tuff/commands/command.hpp>

namespace tuff::servux {
using namespace command;

static int status(const Context &, Source &src, const CommandContext &) {
  src.success("Servux | protocol = " + std::string(name(settings.mode)) +
              " | NBT = " + (settings.publicNbt ? "public" : "ops"));
  return 1;
}

void installCommands(Dispatcher &dispatcher) {
  auto admin = [](const Source &src) { return src.permissionLevel >= 2; };
  auto root = literal("servux");
  root.executes(status).then(literal("status").executes(status));
  auto protocol = literal("protocol");
  protocol.executes(status);
  for (Mode mode : {Mode::Auto, Mode::Modern, Mode::Legacy}) {
    protocol.then(literal(std::string(name(mode)))
                      .require(admin)
                      .executes([mode](const Context &ctx, Source &src,
                                       const CommandContext &args) {
                        if (settings.mode != mode) {
                          settings.mode = mode;
                          ++settings.revision;
                        }
                        return status(ctx, src, args);
                      }));
  }
  root.then(literal("cancel").require(admin).executes(
      [](const Context &, Source &src, const CommandContext &) {
        for (auto &weak : cancellations)
          if (auto handle = weak.lock(); handle && handle->owner == src.name) {
            handle->requested = true;
            src.success("Servux | cancellation requested");
            return 1;
          }
        src.failure("Servux | no active task");
        return 0;
      }));
  auto access = literal("access");
  access.require(admin);
  for (bool allow : {false, true}) {
    access.then(literal(allow ? "public" : "ops")
                    .executes([allow](const Context &ctx, Source &src,
                                      const CommandContext &args) {
                      settings.publicNbt = allow;
                      return status(ctx, src, args);
                    }));
  }
  root.then(std::move(protocol)).then(std::move(access));
  dispatcher.registerCommand(std::move(root));
}
} // namespace tuff::servux
