#pragma once

#include <tuff/commands/command.hpp>
#include <tuff/world/level/block_entity_tickers.hpp>
#include <tuff/world/level/server_worlds.hpp>

namespace tuff::carpet {
using namespace tuff::command;
using Args = CommandContext;
using Kind = command::Node::ArgumentKind;

inline int fail(Source &src, std::string reason) {
  src.failure(std::move(reason));
  return 0;
}

template <class Fn>
void forLevels(const Context &ctx, const Source &src, Fn visit) {
  World *local = src.world ? src.world : ctx.world;
  if (local)
    visit(*local);
  if (ctx.worlds)
    for (auto &dim : ctx.worlds->levels())
      if (dim && dim->world && dim->world.get() != local)
        visit(*dim->world);
}

} // namespace tuff::carpet
