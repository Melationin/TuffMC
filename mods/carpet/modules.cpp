#include "commands.hpp"
#include "building_commands.hpp"
#include "monitor_commands.hpp"
#include "tools_commands.hpp"

namespace tuff::carpet {
void installModules(Dispatcher &d) {
  install_building(d);
  tools::install(d);
  installMonitor(d);
  for (auto &child : d.root().children)
    if (child->name == "tick")
      child->requirement = [](const Source &s) { return enabled(commandTick, s); };
}

int fakeCount(const Context &ctx) {
  int count = 0;
  forLevels(ctx, {}, [&](World &w) {
    for (auto *e : w.players())
      if (dynamic_cast<FakePlayer *>(e) && !e->isRemoved())
        ++count;
  });
  return count;
}

void releaseName(const Context &ctx, const std::string &name) {
  if (auto *bot = dynamic_cast<FakePlayer *>(findPlayer(ctx, {}, name)))
    bot->discard();
}
} // namespace tuff::carpet
