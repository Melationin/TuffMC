#pragma once
#ifdef TUFF_CARPET
namespace tuff {
class Villager;
class ServerPlayer;
class World;
namespace command { class Dispatcher; }
namespace carpet {
void installTrack(command::Dispatcher &);
void trackVillagerTick(World &, Villager &);
bool trackVillagerInteraction(World &, Villager &, ServerPlayer &);
void trackGolemAttempt(World &, Villager &);
} // namespace carpet
} // namespace tuff
#endif
