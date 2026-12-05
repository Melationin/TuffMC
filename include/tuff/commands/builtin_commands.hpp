#pragma once
// Vanilla 26.1 built-in command registrations built on top of the Brigadier-style
// Dispatcher, CommandContext, and typed ArgumentKind framework.

#include <string_view>

namespace tuff {
class World;
}

namespace tuff::command {

class Dispatcher;
class LiteralBuilder;
struct Node;

// World, block, and audio-visual commands (src/commands/builtin/world_commands.cpp)
void registerSetBlockCommand(Dispatcher &);
void registerFillCommand(Dispatcher &);
void registerCloneCommand(Dispatcher &);
void registerForceLoadCommand(Dispatcher &);
void registerSeedCommand(Dispatcher &);
void registerParticleCommand(Dispatcher &);
void registerPlaySoundCommand(Dispatcher &);
void registerSetWorldSpawnCommand(Dispatcher &);
void registerDefaultGameModeCommand(Dispatcher &);
void registerHelpCommand(Dispatcher &);
void registerFillBiomeCommand(Dispatcher &);
void registerRandomCommand(Dispatcher &);
void registerReturnCommand(Dispatcher &);
void registerStopwatchCommand(Dispatcher &);
void registerSetIdleTimeoutCommand(Dispatcher &);
void registerRecipeCommand(Dispatcher &);

// Entity, inventory, messaging, and /execute commands
// (src/commands/builtin/entity_and_execute_commands.cpp)
void registerTeleportCommand(Dispatcher &);
void registerKillCommand(Dispatcher &);
void registerDamageCommand(Dispatcher &);
void registerGiveCommand(Dispatcher &);
void registerClearCommand(Dispatcher &);
void registerExperienceCommand(Dispatcher &);
void registerTagCommand(Dispatcher &);
void registerRideCommand(Dispatcher &);
void registerRotateCommand(Dispatcher &);
void registerSpectateCommand(Dispatcher &);
void registerSwingCommand(Dispatcher &);
void registerSayCommand(Dispatcher &);
void registerListCommand(Dispatcher &);
void registerExecuteCommand(Dispatcher &);

// World border, locate, place, datapack, reload, and trigger commands
// (src/commands/builtin/world_border_and_pack_commands.cpp)
void registerWorldBorderCommand(Dispatcher &);
void registerLocateCommand(Dispatcher &);
void registerPlaceCommand(Dispatcher &);
void registerReloadCommand(Dispatcher &);
void registerDataPackCommand(Dispatcher &);
void registerTriggerCommand(Dispatcher &);
void registerWorldBorderAndPackCommands(Dispatcher &);
// Item, scoreboard, team, data, function, schedule, title, tellraw,
// spreadplayers, and advancement commands
// (src/commands/builtin/scoreboard_and_data_commands.cpp)
void registerItemCommand(Dispatcher &);
void registerScoreboardCommand(Dispatcher &);
void registerTeamCommand(Dispatcher &);
void registerDataCommand(Dispatcher &);
void registerFunctionCommand(Dispatcher &);
void registerScheduleCommand(Dispatcher &);
void registerTitleCommand(Dispatcher &);
void registerTellRawCommand(Dispatcher &);
void registerSpreadPlayersCommand(Dispatcher &);
void registerAdvancementCommand(Dispatcher &);
void registerTransferCommand(Dispatcher &);
void registerFetchProfileCommand(Dispatcher &);
void registerWaypointCommand(Dispatcher &);
void registerDialogCommand(Dispatcher &);

LiteralBuilder addExecuteScoreAndDataConditionals(const Node &execRoot,
                                                  LiteralBuilder parent,
                                                  bool expected);
LiteralBuilder buildExecuteStoreBranch(const Node &execRoot, bool storeResult);

/// Runs a registered function (`isTag == false`) or function tag (`isTag == true`)
/// inside `world` when scheduled ticks fire without an external executor.
int executeWorldFunction(World &world, std::string_view id, bool isTag);

// Registers all supported vanilla commands (core + world + entity/execute).
void registerVanillaCommands(Dispatcher &);

} // namespace tuff::command
