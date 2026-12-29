#include "commands.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "building_commands.hpp"
#include "monitor_commands.hpp"
#include "tools_commands.hpp"

namespace tuff::carpet {
void installModules(Dispatcher &d) {
  install_building(d);
  tools::install(d);
  installMonitor(d);
  installDraw(d);
  installTrack(d);
  for (auto &child : d.root().children)
    if (child->name == "tick")
      child->requirement = [](const Source &s) { return enabled(commandTick, s); };
}

std::vector<ListedProfile> fakeProfiles(const Context &ctx) {
  std::vector<ListedProfile> profiles;
  forLevels(ctx, {}, [&](World &w) {
    for (auto *entity : w.players())
      if (auto *bot = dynamic_cast<FakePlayer *>(entity); bot && !bot->isRemoved())
        profiles.emplace_back(bot->username, PlayerDataStorage::formatUuid(bot->uuid));
  });
  return profiles;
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
