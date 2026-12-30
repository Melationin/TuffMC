#include "settings.hpp"
#include <tuff/commands/command.hpp>

namespace tuff::servux {
using namespace command;

static int status(const Context &, Source &src, const CommandContext &) {
  auto link = playerLink(src.name);
  src.success("Servux | protocol = " + std::string(name(settings.mode)) +
              " | NBT = " + (settings.publicNbt ? "public" : "ops") +
              (link ? link->status() : ""));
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
  auto handshake = literal("handshake");
  for (Mode mode : {Mode::Modern, Mode::Legacy}) {
    handshake.then(
        literal(std::string(name(mode)))
            .executes(
                [mode](const Context &, Source &src, const CommandContext &) {
                  auto link = playerLink(src.name);
                  if (!link || link->cooldown || link->retry != Mode::Auto ||
                      (settings.mode != Mode::Auto && settings.mode != mode) ||
                      (link->codec != Mode::Auto && link->codec != mode) ||
                      link->stage == LitematicaLink::Unsupported) {
                    src.failure(
                        "Servux | handshake unavailable or protocol mismatch");
                    return 0;
                  }
                  link->retry = mode;
                  src.success("Servux | Litematica metadata retry queued");
                  return 1;
                }));
  }
  root.then(std::move(handshake));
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
