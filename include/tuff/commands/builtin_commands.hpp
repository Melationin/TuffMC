#pragma once
// Vanilla 26.1 built-in command registrations built on top of the Brigadier-style
// Dispatcher, CommandContext, and typed ArgumentKind framework.

namespace tuff::command {

class Dispatcher;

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

// Registers all supported vanilla commands (core + world + entity/execute).
void registerVanillaCommands(Dispatcher &);

} // namespace tuff::command
