#include "tuff/network/player_list_store.hpp"
#include "tuff/network/server_properties.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/datapack_state.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/spawning/custom_spawners.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace tuff;
using namespace tuff::net;

namespace tuff::detail {
void setSafeModeWorldOpen(bool enabled) noexcept;
} // namespace tuff::detail

namespace {

void require(bool cond, const char *msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << std::endl;
    std::exit(1);
  }
}

void testServerPropertiesRoundTrip(const std::filesystem::path &dir) {
  const auto propPath = dir / "server.properties";

  // 1. loadOrCreate writes default properties file cleanly
  const ServerProperties defaults = ServerProperties::loadOrCreate(propPath);
  require(std::filesystem::exists(propPath), "server.properties created");
  require(defaults.serverPort == 25565, "default serverPort");
  require(defaults.maxPlayers == 20, "default maxPlayers");
  require(defaults.onlineMode == true, "default onlineMode");
  require(defaults.difficulty == Difficulty::Easy, "default difficulty");
  require(defaults.gamemode == 0, "default gamemode");

  // 2. Parse Java .properties quirks: comments (# and !), escapes, line continuation, \uXXXX
  const std::string raw =
      "# comment\n"
      "! another comment\n"
      "server-port=25577\n"
      "server-ip: 127.0.0.1\n"
      "max-players = 42\n"
      "motd = Hello\\u0020World\\nLine\\=2\\\n"
      "    Continued\n"
      "online-mode=false\n"
      "view-distance=12\n"
      "simulation-distance=8\n"
      "white-list=true\n"
      "enforce-whitelist=true\n"
      "difficulty=hard\n"
      "gamemode=creative\n"
      "pvp=false\n"
      "allow-flight=true\n"
      "spawn-protection=0\n"
      "level-seed=tuffmc26\n"
      "level-name=my_world\n"
      "enable-command-block=true\n"
      "network-compression-threshold=512\n"
      "function-permission-level=3\n"
      "op-permission-level=2\n"
      "enforce-secure-profile=false\n"
      "custom-unknown=keep_me\n";

  const ServerProperties parsed = ServerProperties::parse(raw);
  require(parsed.serverPort == 25577, "parsed server-port");
  require(parsed.serverIp == "127.0.0.1", "parsed server-ip");
  require(parsed.maxPlayers == 42, "parsed max-players");
  require(parsed.motd == "Hello World\nLine=2Continued", "parsed motd with escapes/continuation");
  require(!parsed.onlineMode, "parsed online-mode");
  require(parsed.viewDistance == 12, "parsed view-distance");
  require(parsed.simulationDistance == 8, "parsed simulation-distance");
  require(parsed.whiteList && parsed.enforceWhitelist, "parsed whitelist flags");
  require(parsed.difficulty == Difficulty::Hard, "parsed difficulty");
  require(parsed.gamemode == 1, "parsed gamemode creative");
  require(!parsed.pvp, "parsed pvp");
  require(parsed.allowFlight, "parsed allow-flight");
  require(parsed.spawnProtection == 0, "parsed spawn-protection");
  require(parsed.levelSeed == "tuffmc26", "parsed level-seed");
  require(parsed.parsedLevelSeed().has_value(), "parsedLevelSeed non-empty");
  require(parsed.levelName == "my_world", "parsed level-name");
  require(parsed.enableCommandBlock, "parsed enable-command-block");
  require(parsed.networkCompressionThreshold == 512, "parsed compression");
  require(parsed.functionPermissionLevel == 3, "parsed function-permission-level");
  require(parsed.opPermissionLevel == 2, "parsed op-permission-level");
  require(!parsed.enforceSecureProfile, "parsed enforce-secure-profile");
  require(parsed.extraProperties.at("custom-unknown") == "keep_me", "unknown prop kept");

  // 3. Save & reload round-trip
  parsed.save(propPath);
  const ServerProperties reloaded = ServerProperties::load(propPath);
  require(reloaded.serverPort == parsed.serverPort, "rt serverPort");
  require(reloaded.serverIp == parsed.serverIp, "rt serverIp");
  require(reloaded.maxPlayers == parsed.maxPlayers, "rt maxPlayers");
  require(reloaded.motd == parsed.motd, "rt motd");
  require(reloaded.onlineMode == parsed.onlineMode, "rt onlineMode");
  require(reloaded.viewDistance == parsed.viewDistance, "rt viewDistance");
  require(reloaded.simulationDistance == parsed.simulationDistance, "rt simulationDistance");
  require(reloaded.whiteList == parsed.whiteList, "rt whiteList");
  require(reloaded.enforceWhitelist == parsed.enforceWhitelist, "rt enforceWhitelist");
  require(reloaded.difficulty == parsed.difficulty, "rt difficulty");
  require(reloaded.gamemode == parsed.gamemode, "rt gamemode");
  require(reloaded.pvp == parsed.pvp, "rt pvp");
  require(reloaded.allowFlight == parsed.allowFlight, "rt allowFlight");
  require(reloaded.spawnProtection == parsed.spawnProtection, "rt spawnProtection");
  require(reloaded.levelSeed == parsed.levelSeed, "rt levelSeed");
  require(reloaded.levelName == parsed.levelName, "rt levelName");
  require(reloaded.enableCommandBlock == parsed.enableCommandBlock, "rt enableCommandBlock");
  require(reloaded.networkCompressionThreshold == parsed.networkCompressionThreshold, "rt compression");
  require(reloaded.functionPermissionLevel == parsed.functionPermissionLevel, "rt fnPerm");
  require(reloaded.opPermissionLevel == parsed.opPermissionLevel, "rt opPerm");
  require(reloaded.enforceSecureProfile == parsed.enforceSecureProfile, "rt secureProfile");
  require(reloaded.extraProperties.at("custom-unknown") == "keep_me", "rt unknown prop");
}

void testPlayerListStore(const std::filesystem::path &dir) {
  const auto listDir = dir / "lists";
  PlayerListStore store(listDir);
  store.setWhitelistEnabled(true);
  store.setMaxPlayers(2);
  store.setDefaultOpLevel(4);
  store.loadAll(/*createMissing=*/true);

  require(std::filesystem::exists(store.opsPath()), "ops.json created");
  require(std::filesystem::exists(store.whitelistPath()), "whitelist.json created");
  require(std::filesystem::exists(store.bannedPlayersPath()), "banned-players.json created");
  require(std::filesystem::exists(store.bannedIpsPath()), "banned-ips.json created");

  const std::string aliceUuid = PlayerListStore::offlineUuidString("Alice");
  const std::string bobUuid = PlayerListStore::offlineUuidString("Bob");
  const std::string charlieUuid = PlayerListStore::offlineUuidString("Charlie");
  const std::string daveUuid = PlayerListStore::offlineUuidString("Dave");

  require(store.addOp(aliceUuid, "Alice", 4, /*bypassesPlayerLimit=*/true), "addOp Alice");
  require(!store.addOp(aliceUuid, "Alice", 4, true), "duplicate addOp returns false");
  require(store.addWhitelist(bobUuid, "Bob"), "addWhitelist Bob");
  require(store.addWhitelist(daveUuid, "Dave"), "addWhitelist Dave");
  require(store.banPlayer(charlieUuid, "Charlie", "Griefing", "Console"), "banPlayer Charlie");
  require(store.banIp("10.0.0.99", "Abuse", "Console"), "banIp 10.0.0.99");

  // Reload into a fresh instance to verify JSON round-trip
  PlayerListStore reloaded(listDir);
  reloaded.setWhitelistEnabled(true);
  reloaded.setMaxPlayers(2);
  reloaded.loadAll(false);

  require(reloaded.opLevel(aliceUuid) == 4, "opLevel Alice == 4");
  require(reloaded.opLevel(bobUuid) == 0, "opLevel Bob == 0");
  require(reloaded.canBypassPlayerLimit(aliceUuid), "Alice bypassesPlayerLimit");
  require(reloaded.isWhitelisted(bobUuid), "Bob whitelisted");
  require(reloaded.isPlayerBanned(charlieUuid), "Charlie banned");
  require(reloaded.isIpBanned("/10.0.0.99:54321"), "IP ban matches socket addr");

  // Login checks
  require(!reloaded.canPlayerLogin(aliceUuid, "Alice", "127.0.0.1", 2).has_value(),
          "OP bypasses whitelist and max-players");
  require(!reloaded.canPlayerLogin(bobUuid, "Bob", "127.0.0.1", 1).has_value(),
          "Whitelisted Bob allowed below max-players");
  require(reloaded.canPlayerLogin(bobUuid, "Bob", "127.0.0.1", 2).has_value(),
          "Bob rejected when server full");
  require(reloaded.canPlayerLogin(charlieUuid, "Charlie", "127.0.0.1", 0).has_value(),
          "Banned Charlie rejected");
  require(reloaded.canPlayerLogin(daveUuid, "Dave", "10.0.0.99:1234", 0).has_value(),
          "Banned IP rejected");

  const std::string eveUuid = PlayerListStore::offlineUuidString("Eve");
  require(reloaded.canPlayerLogin(eveUuid, "Eve", "127.0.0.1", 0).has_value(),
          "Non-whitelisted Eve rejected when whitelist on");
  reloaded.setWhitelistEnabled(false);
  require(!reloaded.canPlayerLogin(eveUuid, "Eve", "127.0.0.1", 0).has_value(),
          "Eve allowed when whitelist off");

  // Expired ban auto-pruning
  const auto past = std::chrono::system_clock::now() - std::chrono::hours(1);
  require(reloaded.banPlayer(eveUuid, "Eve", "Temp", "Server", past), "temp ban Eve");
  require(!reloaded.canPlayerLogin(eveUuid, "Eve", "127.0.0.1", 0).has_value(),
          "Expired ban automatically pruned on login check");
  require(!reloaded.isPlayerBanned(eveUuid), "Eve no longer banned");

  // Removals
  require(reloaded.removeOp("Alice"), "removeOp Alice");
  require(reloaded.opLevel(aliceUuid) == 0, "Alice opLevel now 0");
  require(reloaded.removeWhitelist("Bob"), "removeWhitelist Bob");
  require(reloaded.pardonPlayer("Charlie"), "pardonPlayer Charlie");
  require(reloaded.pardonIp("10.0.0.99"), "pardonIp");
}

void testPlayerDataStorage(const std::filesystem::path &dir) {
  const auto worldDir = dir / "player_world";
  World world(overworldDimensionType());
  ServerPlayer srcPlayer(world, Vec3{123.5, 72.25, -45.75}, "Alex");
  srcPlayer.uuid = {0x11223344, 0x55667788, static_cast<std::int32_t>(0x99aabbcc),
                    static_cast<std::int32_t>(0xddeeff00)};
  srcPlayer.setDeltaMovement(0.25, -0.5, 0.75);
  srcPlayer.yaw = 135.5f;
  srcPlayer.pitch = -22.5f;
  srcPlayer.creative = false;
  srcPlayer.adventure = true;
  srcPlayer.setSpectator(false);
  srcPlayer.flying = false;
  srcPlayer.mayBuild = false;
  srcPlayer.setHealth(14.5f);
  srcPlayer.foodData.foodLevel = 13;
  srcPlayer.foodData.saturationLevel = 2.5f;
  srcPlayer.foodData.exhaustionLevel = 1.25f;
  srcPlayer.foodData.tickTimer = 17;
  srcPlayer.experienceLevel = 9;
  srcPlayer.experienceProgress = 0.625f;
  srcPlayer.totalExperience = 180;
  srcPlayer.enchantmentSeed = 424242;
  srcPlayer.selectedSlot = 4;
  srcPlayer.setInventoryItem(0, itemStack(Items::DIAMOND_SWORD, 1));
  srcPlayer.setInventoryItem(4, itemStack(Items::TORCH, 16));
  srcPlayer.setInventoryItem(39, itemStack(Items::IRON_HELMET, 1));
  srcPlayer.setInventoryItem(40, itemStack(Items::SHIELD, 1));
  srcPlayer.setEnderChestItem(12, itemStack(Items::ENDER_PEARL, 8));
  srcPlayer.addEffect(MobEffectInstance{MobEffectId::Speed, 300, 1, false, true, true});
  srcPlayer.respawnPos = Pos{10, 64, -20};
  srcPlayer.respawnDimensionId = "minecraft:the_nether";
  srcPlayer.respawnYaw = 90.0f;
  srcPlayer.respawnPitch = -37.5f;
  srcPlayer.timeSinceRest = 54321;
  srcPlayer.seenCredits = true;

  PlayerDataStorage storage(worldDir);
  storage.save(srcPlayer, "minecraft:the_nether", /*respawnForced=*/true);

  const std::string uuidStr = PlayerDataStorage::formatUuid(srcPlayer.uuid);
  const auto primaryPath = storage.playerFilePath(uuidStr);
  require(primaryPath == worldDir / "players" / "data" / (uuidStr + ".dat"),
          "playerFilePath uses 26.1 players/data/<uuid>.dat");
  require(std::filesystem::exists(primaryPath),
          "players/data/<uuid>.dat created");

  // Save a second time to verify .dat_old backup creation
  srcPlayer.experienceLevel = 11;
  storage.save(srcPlayer, "minecraft:the_nether", /*respawnForced=*/true);
  require(std::filesystem::exists(storage.playerOldFilePath(uuidStr)),
          "players/data/<uuid>.dat_old backup created");

  const auto raw = storage.readRaw(uuidStr);
  require(raw.has_value(), "readRaw succeeds");
  const nbt::Tag *dv = raw->value.get("DataVersion");
  require(dv && dv->isInt() && dv->asNumber() == 4786, "DataVersion == 4786");
  const nbt::Tag *rawRespawn = raw->value.get("respawn");
  require(rawRespawn && rawRespawn->isCompound() &&
              rawRespawn->get("pitch") &&
              std::abs(rawRespawn->get("pitch")->asReal() - (-37.5)) < 1e-4,
          "S4C-P0-5: raw player NBT preserves respawn pitch");

  ServerPlayer dstPlayer(world, Vec3{0.0, 64.0, 0.0}, "Alex");
  const auto loaded = storage.load(uuidStr, dstPlayer);
  require(loaded.has_value(), "load returns LoadedPlayerData");
  require(loaded->dimension == "minecraft:the_nether", "dimension restored");
  require(loaded->gameMode == 2 && dstPlayer.effectiveGameMode() == 2,
          "gamemode adventure restored");
  require(loaded->respawnForced == true, "respawn forced restored");
  require(std::abs(dstPlayer.position.x - 123.5) < 1e-6 &&
              std::abs(dstPlayer.position.y - 72.25) < 1e-6 &&
              std::abs(dstPlayer.position.z - (-45.75)) < 1e-6,
          "Pos restored");
  require(std::abs(dstPlayer.deltaMovement.x - 0.25) < 1e-6 &&
              std::abs(dstPlayer.deltaMovement.y - (-0.5)) < 1e-6 &&
              std::abs(dstPlayer.deltaMovement.z - 0.75) < 1e-6,
          "Motion restored");
  require(std::abs(dstPlayer.yaw - 135.5f) < 1e-4 &&
              std::abs(dstPlayer.pitch - (-22.5f)) < 1e-4,
          "Rotation restored");
  require(std::abs(dstPlayer.health() - 14.5f) < 1e-4, "Health restored");
  require(dstPlayer.foodData.foodLevel == 13 &&
              std::abs(dstPlayer.foodData.saturationLevel - 2.5f) < 1e-4 &&
              std::abs(dstPlayer.foodData.exhaustionLevel - 1.25f) < 1e-4,
          "FoodData restored");
  require(dstPlayer.experienceLevel == 11 &&
              std::abs(dstPlayer.experienceProgress - 0.625f) < 1e-4 &&
              dstPlayer.totalExperience == 180 &&
              dstPlayer.enchantmentSeed == 424242,
          "XP restored");
  require(dstPlayer.selectedSlot == 4, "SelectedItemSlot restored");
  require(dstPlayer.inventory[0].is(Items::DIAMOND_SWORD), "Inventory[0] restored");
  require(dstPlayer.inventory[4].is(Items::TORCH) && dstPlayer.inventory[4].count == 16,
          "Inventory[4] restored");
  require(dstPlayer.inventory[39].is(Items::IRON_HELMET), "Armor head restored");
  require(dstPlayer.inventory[40].is(Items::SHIELD), "Offhand restored");
  require(dstPlayer.enderChest[12].is(Items::ENDER_PEARL) &&
              dstPlayer.enderChest[12].count == 8,
          "EnderItems restored");
  require(dstPlayer.hasEffect(MobEffectId::Speed) &&
              dstPlayer.getEffect(MobEffectId::Speed)->amplifier == 1,
          "active_effects restored");
  require(dstPlayer.respawnPos.has_value() &&
              *dstPlayer.respawnPos == Pos{10, 64, -20} &&
              dstPlayer.respawnDimensionId == "minecraft:the_nether" &&
              std::abs(dstPlayer.respawnYaw - 90.0f) < 1e-4 &&
              std::abs(dstPlayer.respawnPitch - (-37.5f)) < 1e-4,
          "respawn pos/dimension/yaw/pitch restored");
  require(dstPlayer.timeSinceRest == 54321, "TimeSinceRest restored");
  require(dstPlayer.seenCredits == true, "seenCredits restored");

  // Verify fallback to .dat_old if primary .dat is corrupted
  {
    std::ofstream corrupt(primaryPath, std::ios::binary | std::ios::trunc);
    corrupt << "corrupted-bytes";
  }
  ServerPlayer fallbackPlayer(world, Vec3{0.0, 0.0, 0.0}, "Alex");
  const auto fallbackLoaded = storage.load(uuidStr, fallbackPlayer);
  require(fallbackLoaded.has_value(), "fallback to .dat_old succeeds");
  require(fallbackPlayer.experienceLevel == 9,
          "fallback .dat_old carries previous snapshot (XpLevel 9)");
}

void testServerWorldSavedData(const std::filesystem::path &dir) {
  const auto worldDir = dir / "saved_data_world";
  ensureWorldDirectory(worldDir, 123456789LL);

  {
    ServerWorldSet worlds = ServerWorldSet::open(worldDir);
    DimensionLevel *ow = worlds.overworld();
    require(ow != nullptr && ow->world != nullptr, "overworld opened");

    // 1. Scoreboard
    Scoreboard &sb = ow->world->scoreboard();
    Objective *kills = sb.addObjective("kills", "dummy", "Player Kills",
                                       ScoreRenderType::Hearts, true);
    require(kills != nullptr, "addObjective");
    Score *aliceScore = sb.getOrCreatePlayerScore("Alice", "kills");
    require(aliceScore != nullptr, "getOrCreatePlayerScore");
    aliceScore->value = 42;
    aliceScore->locked = false;
    aliceScore->display = "Forty-Two";
    sb.setDisplayObjective(DisplaySlot::Sidebar, "kills");
    PlayerTeam *team = sb.addPlayerTeam("red");
    require(team != nullptr, "addPlayerTeam");
    team->color = "red";
    team->prefix = "[R] ";
    team->allowFriendlyFire = false;
    require(sb.addPlayerToTeam("Alice", "red"), "addPlayerToTeam");

    // 2. MapData
    MapItemSavedData map = MapItemSavedData::createFresh(
        100.0, -200.0, 2, true, true, "minecraft:overworld");
    map.colors[0] = 45;
    map.colors[16383] = 77;
    map.locked = true;
    map.decorations.push_back(MapItemSavedData::MapDecoration{
        1, 12, -8, 4, std::string("Camp")});
    const int mapId = ow->world->allocateMapId(map);
    require(mapId == 0, "first allocated mapId == 0");

    // 3. CommandStorage
    nbt::Tag storeCompound = nbt::Tag::makeCompound();
    storeCompound.put("counter", nbt::Tag::makeInt(99));
    storeCompound.put("label", nbt::Tag::makeString("hello"));
    ow->world->commandStorage["custom:state"] = std::move(storeCompound);

    // 4. WanderingTraderSpawner
    ow->world->customSpawners().wanderingTrader.setSpawnDelayForTesting(7200);
    ow->world->customSpawners().wanderingTrader.setSpawnChanceForTesting(50);

    worlds.flushAndSaveOnShutdown();
  }

  require(std::filesystem::exists(Scoreboard::savedDataPath(worldDir)),
          "scoreboard.dat persisted");
  require(std::filesystem::exists(mapIndexPath(worldDir)),
          "maps/last_id.dat persisted");
  require(std::filesystem::exists(mapDataPath(worldDir, 0)),
          "maps/map_0.dat persisted");
  require(std::filesystem::exists(commandStoragePath(worldDir, "custom")),
          "data/custom/command_storage.dat persisted");
  require(std::filesystem::exists(
              worldgen::WanderingTraderSpawner::savedDataPath(worldDir)),
          "wandering_trader.dat persisted");

  // Reopen & verify full round-trip
  {
    ServerWorldSet reopened = ServerWorldSet::open(worldDir);
    DimensionLevel *ow = reopened.overworld();
    require(ow != nullptr && ow->world != nullptr, "overworld reopened");

    const Scoreboard &sb = ow->world->scoreboard();
    const Objective *kills = sb.getObjective("kills");
    require(kills != nullptr && kills->displayName == "Player Kills" &&
                kills->renderType == ScoreRenderType::Hearts &&
                kills->displayAutoUpdate,
            "Scoreboard objective restored");
    const Score *aliceScore = sb.getPlayerScoreInfo("Alice", "kills");
    require(aliceScore != nullptr && aliceScore->value == 42 &&
                !aliceScore->locked && aliceScore->display == "Forty-Two",
            "Scoreboard score restored");
    require(sb.getDisplayObjectiveName(DisplaySlot::Sidebar) == "kills",
            "Scoreboard display slot restored");
    const PlayerTeam *red = sb.getPlayerTeam("red");
    require(red != nullptr && red->color == "red" && red->prefix == "[R] " &&
                !red->allowFriendlyFire && red->players.contains("Alice"),
            "Scoreboard team restored");

    const MapItemSavedData *map = ow->world->getMapData(0);
    require(map != nullptr && map->scale == 2 && map->locked &&
                map->unlimitedTracking && map->colors[0] == 45 &&
                map->colors[16383] == 77 && map->decorations.size() == 1 &&
                map->decorations[0].name == "Camp",
            "MapData restored");
    const int nextId = ow->world->allocateMapId(
        MapItemSavedData::createFresh(0.0, 0.0, 0, true, false));
    require(nextId == 1, "next allocated mapId == 1 after MapIndex load");

    const auto csIt = ow->world->commandStorage.find("custom:state");
    require(csIt != ow->world->commandStorage.end() &&
                csIt->second.isCompound() &&
                csIt->second.get("counter")->asNumber() == 99 &&
                csIt->second.get("label")->asStringView() == "hello",
            "CommandStorage restored");

    require(ow->world->customSpawners().wanderingTrader.spawnDelay() == 7200 &&
                ow->world->customSpawners().wanderingTrader.spawnChance() == 50,
            "WanderingTraderSpawner restored");
  }
}

void testWhitelistPersistenceToProperties(const std::filesystem::path &dir) {
  const auto srvDir = dir / "whitelist_persist";
  std::filesystem::create_directories(srvDir);
  const auto propPath = srvDir / "server.properties";
  {
    std::ofstream out(propPath, std::ios::binary | std::ios::trunc);
    out << "# Keep this header comment\n"
        << "server-port=25577\n"
        << "white-list=false\n"
        << "custom-unknown=keep_me\n";
  }

  PlayerListStore store(srvDir);
  store.setPropertiesPath(propPath, PropertiesWriteMode::Preserve);
  store.setWhitelistEnabled(false);

  std::string err;
  require(store.setWhitelistEnabledPersistent(true, &err) && err.empty(),
          "S5B-P0-17: setWhitelistEnabledPersistent(true) succeeds");
  require(store.whitelistEnabled(), "in-memory whitelist enabled");
  {
    const ServerProperties reloaded = ServerProperties::load(propPath);
    require(reloaded.whiteList == true,
            "S5B-P0-17: white-list=true persisted to server.properties");
    require(reloaded.serverPort == 25577, "existing server-port preserved");
    require(reloaded.extraProperties.at("custom-unknown") == "keep_me",
            "unknown key preserved");
    std::ifstream in(propPath, std::ios::binary);
    std::string raw((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
    require(raw.find("# Keep this header comment") != std::string::npos,
            "comments preserved when persisting white-list");
  }

  require(store.setWhitelistEnabledPersistent(false, &err) && err.empty(),
          "S5B-P0-17: setWhitelistEnabledPersistent(false) succeeds");
  require(!store.whitelistEnabled(), "in-memory whitelist disabled");
  {
    const ServerProperties reloaded = ServerProperties::load(propPath);
    require(reloaded.whiteList == false,
            "S5B-P0-17: white-list=false persisted to server.properties");
  }
}

void testOnlineProfileResolutionAndUserCache(const std::filesystem::path &dir) {
  const auto srvDir = dir / "profile_resolve";
  std::filesystem::create_directories(srvDir);

  const std::string onlineAliceUuid = "069a79f4-44e9-4726-a5be-fca90e38aaf5";
  const std::string cachedBobUuid = "853c80ef-3c37-49fd-aa49-938b674adae6";
  const std::string opCarolUuid = "61699b2e-d327-4a01-9f1e-0ea8c3f06bc6";

  PlayerListStore store(srvDir);
  store.loadAll(/*createMissing=*/true);
  store.cacheUserProfile(cachedBobUuid, "Bob");
  require(std::filesystem::exists(store.userCachePath()),
          "S5B-P0-19: usercache.json persisted");
  require(store.addOp(opCarolUuid, "Carol"), "addOp Carol");

  // Reload from disk to verify usercache.json round-trip.
  PlayerListStore reloaded(srvDir);
  reloaded.loadAll(/*createMissing=*/false);

  const std::vector<ResolvedProfile> onlinePlayers = {
      ResolvedProfile{onlineAliceUuid, "Alice"},
  };

  // 1) Online player resolved in online mode (case-insensitive)
  const auto resAlice =
      reloaded.resolveProfile("alice", /*onlineMode=*/true, onlinePlayers);
  require(resAlice.has_value() && resAlice->uuid == onlineAliceUuid &&
              resAlice->name == "Alice",
          "S5B-P0-19: online player resolved with online UUID");

  // 2) Cached usercache.json profile resolved in online mode
  const auto resBob =
      reloaded.resolveProfile("BOB", /*onlineMode=*/true, onlinePlayers);
  require(resBob.has_value() && resBob->uuid == cachedBobUuid &&
              resBob->name == "Bob",
          "S5B-P0-19: usercache.json profile resolved in online mode");

  // 3) Existing ops.json profile resolved in online mode
  const auto resCarol =
      reloaded.resolveProfile("Carol", /*onlineMode=*/true, onlinePlayers);
  require(resCarol.has_value() && resCarol->uuid == opCarolUuid &&
              resCarol->name == "Carol",
          "S5B-P0-19: ops.json entry resolved in online mode");

  // 4) Unknown player in online mode MUST NOT fabricate an Offline UUID
  const auto resUnknownOnline =
      reloaded.resolveProfile("GhostPlayer", /*onlineMode=*/true, onlinePlayers);
  require(!resUnknownOnline.has_value(),
          "S5B-P0-19: unknown player fails resolution in online mode");

  // 5) Unknown player in offline mode falls back to deterministic Offline UUID
  const auto resUnknownOffline =
      reloaded.resolveProfile("GhostPlayer", /*onlineMode=*/false, onlinePlayers);
  require(resUnknownOffline.has_value() &&
              resUnknownOffline->uuid ==
                  PlayerListStore::offlineUuidString("GhostPlayer") &&
              resUnknownOffline->name == "GhostPlayer",
          "S5B-P0-19: unknown player resolves offline UUID in offline mode");
}

void testMalformedPlayerListsResilientLoad(const std::filesystem::path &dir) {
  const auto srvDir = dir / "malformed_lists";
  std::filesystem::create_directories(srvDir);

  const std::string validUuid = "11111111-2222-3333-4444-555555555555";
  // Corrupt ops.json (invalid JSON syntax) and banned-ips.json (wrong root type)
  {
    std::ofstream out(srvDir / "ops.json", std::ios::binary | std::ios::trunc);
    out << "{ not valid json [";
  }
  {
    std::ofstream out(srvDir / "banned-ips.json",
                      std::ios::binary | std::ios::trunc);
    out << R"({"ip": "1.2.3.4"})";
  }
  // Valid whitelist.json and banned-players.json
  {
    std::ofstream out(srvDir / "whitelist.json",
                      std::ios::binary | std::ios::trunc);
    out << R"([{"uuid": ")" << validUuid << R"(", "name": "ValidUser"}])";
  }
  {
    std::ofstream out(srvDir / "banned-players.json",
                      std::ios::binary | std::ios::trunc);
    out << R"([{"uuid": ")" << validUuid
        << R"(", "name": "BannedUser", "created": "2026-01-01 00:00:00 +0000", "source": "Server", "expires": "forever", "reason": "Test"}])";
  }

  std::vector<std::string> warnings;
  PlayerListStore store(srvDir);
  store.setWarningCallback([&](std::string_view msg) {
    warnings.emplace_back(msg);
  });

  // Must NOT throw on malformed files!
  store.loadAll(/*createMissing=*/false);

  require(store.ops().empty(), "S5B-P0-21: malformed ops.json leaves ops empty");
  require(store.bannedIps().empty(),
          "S5B-P0-21: non-array banned-ips.json leaves bannedIps empty");
  require(store.whitelist().size() == 1 &&
              store.whitelist()[0].name == "ValidUser",
          "S5B-P0-21: valid whitelist.json still loaded independently");
  require(store.bannedPlayers().size() == 1 &&
              store.bannedPlayers()[0].name == "BannedUser",
          "S5B-P0-21: valid banned-players.json still loaded independently");
  require(warnings.size() == 2 && store.lastLoadWarnings().size() == 2,
          "S5B-P0-21: warnings logged for both malformed files");
}

void testBanListCleanupSaveFailurePreservesActiveBans(
    const std::filesystem::path &dir) {
  const auto srvDir = dir / "banlist_cleanup_save_fail";
  std::filesystem::create_directories(srvDir);

  const std::string activeUuid = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
  const std::string expiredUuid = "11111111-2222-4333-8444-555555555555";
  {
    std::ofstream out(srvDir / "banned-players.json",
                      std::ios::binary | std::ios::trunc);
    out << R"([
      {"uuid": ")" << expiredUuid
        << R"(", "name": "ExpiredUser", "created": "2000-01-01 00:00:00 +0000", "source": "Server", "expires": "2000-01-02 00:00:00 +0000", "reason": "Old"},
      {"uuid": ")" << activeUuid
        << R"(", "name": "ActiveUser", "created": "2026-01-01 00:00:00 +0000", "source": "Server", "expires": "forever", "reason": "Perm"}
    ])";
  }
  {
    std::ofstream out(srvDir / "banned-ips.json",
                      std::ios::binary | std::ios::trunc);
    out << R"([
      {"ip": "198.51.100.8", "created": "2000-01-01 00:00:00 +0000", "source": "Server", "expires": "2000-01-02 00:00:00 +0000", "reason": "OldIp"},
      {"ip": "198.51.100.7", "created": "2026-01-01 00:00:00 +0000", "source": "Server", "expires": "forever", "reason": "PermIp"}
    ])";
  }
  // Block atomic temp-file creation so cleanup saves throw deterministically
  // regardless of OS permissions or root user.
  std::filesystem::create_directories(srvDir / "banned-players.json.tmp");
  std::filesystem::create_directories(srvDir / "banned-ips.json.tmp");

  std::vector<std::string> warnings;
  PlayerListStore store(srvDir);
  store.setWarningCallback([&](std::string_view msg) {
    warnings.emplace_back(msg);
  });
  store.loadAll(/*createMissing=*/false);

  require(store.bannedPlayers().size() == 1 &&
              store.isPlayerBanned(activeUuid) &&
              !store.isPlayerBanned(expiredUuid),
          "B1-R2: failed cleanup save must preserve active player bans in memory");
  require(store.canPlayerLogin(activeUuid, "ActiveUser", "127.0.0.1", 0)
              .has_value(),
          "B1-R2: active player ban must still reject login after save failure");
  require(store.bannedIps().size() == 1 && store.isIpBanned("198.51.100.7") &&
              !store.isIpBanned("198.51.100.8"),
          "B1-R2: failed cleanup save must preserve active IP bans in memory");
  require(warnings.size() == 2,
          "B1-R2: warnings logged for both failed ban-list cleanup saves");
}

void testOpLevelZeroAndMissingLevelDefaults(const std::filesystem::path &dir) {
  const auto srvDir = dir / "ops_level_zero";
  std::filesystem::create_directories(srvDir);
  const std::string missingLvlUuid = "11111111-2222-4333-8444-555555555551";
  const std::string zeroLvlUuid = "11111111-2222-4333-8444-555555555552";
  const std::string normalUuid = "11111111-2222-4333-8444-555555555553";
  {
    std::ofstream out(srvDir / "ops.json", std::ios::binary | std::ios::trunc);
    out << R"([
      {"uuid": ")" << missingLvlUuid << R"(", "name": "MissingLevelOp"},
      {"uuid": ")" << zeroLvlUuid << R"(", "name": "ZeroLevelOp", "level": 0, "bypassesPlayerLimit": false}
    ])";
  }

  PlayerListStore store(srvDir);
  store.setWhitelistEnabled(true);
  store.setEnforceWhitelist(true);
  store.loadAll(/*createMissing=*/false);

  require(store.opLevel(missingLvlUuid) == 0,
          "S5B-P0-20: missing level in ops.json defaults to 0");
  require(store.opLevel(zeroLvlUuid) == 0,
          "S5B-P0-20: explicit level=0 preserved");
  require(store.isOp(missingLvlUuid),
          "S5B-P0-20: ops.json entry with missing level (0) isOp == true");
  require(store.isOp(zeroLvlUuid),
          "S5B-P0-20: ops.json entry with level=0 isOp == true");
  require(!store.isOp(normalUuid),
          "S5B-P0-20: non-member isOp == false");
  require(!store.isWhitelisted(zeroLvlUuid),
          "S5B-P0-18: unlisted OP is NOT in whitelist.json");
  require(!store.canPlayerLogin(missingLvlUuid, "MissingLevelOp", "127.0.0.1", 0)
               .has_value(),
          "S5B-P0-20: level=0 OP gets login whitelist exemption");
  require(!store.canPlayerLogin(zeroLvlUuid, "ZeroLevelOp", "127.0.0.1", 0)
               .has_value(),
          "S5B-P0-20: explicit level=0 OP gets login whitelist exemption");
  require(store.canPlayerLogin(normalUuid, "NonOp", "127.0.0.1", 0).has_value(),
          "S5B-P0-20: non-OP unlisted player rejected on login");
}

void testDataPackSelectionSafeModeAndPersistence(
    const std::filesystem::path &dir) {
  const auto worldDir = dir / "datapack_persist_world";
  require(ensureWorldDirectory(worldDir, 777), "created datapack test world");

  // Create two valid directory datapacks and one non-pack directory.
  std::filesystem::create_directories(worldDir / "datapacks" / "auto_pack");
  {
    std::ofstream out(worldDir / "datapacks" / "auto_pack" / "pack.mcmeta");
    out << R"({"pack":{"pack_format":61,"description":"auto"}})";
  }
  std::filesystem::create_directories(worldDir / "datapacks" / "disabled_pack");
  {
    std::ofstream out(worldDir / "datapacks" / "disabled_pack" / "pack.mcmeta");
    out << R"({"pack":{"pack_format":61,"description":"disabled"}})";
  }
  std::filesystem::create_directories(worldDir / "datapacks" / "not_a_pack");
  {
    std::ofstream out(worldDir / "datapacks" / "not_a_pack" / "README.txt");
    out << "ignored";
  }

  // Mark disabled_pack as disabled in level.dat before opening.
  {
    WorldMetadata meta = loadWorldMetadata(worldDir);
    nbt::Tag *dataTag = meta.levelRoot.value.get("Data");
    require(dataTag && dataTag->isCompound(), "Data compound present");
    nbt::Tag dp = nbt::Tag::makeCompound();
    dp.put("Enabled", nbt::Tag::makeList(8, {nbt::Tag::makeString("vanilla")}));
    dp.put("Disabled",
           nbt::Tag::makeList(8, {nbt::Tag::makeString("file/disabled_pack")}));
    dataTag->put("DataPacks", std::move(dp));
    saveWorldMetadata(worldDir, meta);

    const WorldDataPackSelection sel =
        selectWorldDataPacks(worldDir, meta.levelRoot);
    require(sel.paths.size() == 1 &&
                sel.paths[0] == worldDir / "datapacks" / "auto_pack",
            "S5B-P1-6: newly discovered non-disabled pack auto-enabled; disabled & non-pack skipped");
  }

  // Open world normally, mutate DataPackState, save, and verify level.dat persistence.
  {
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet set = ServerWorldSet::open(worldDir, opts);
    World &ow = *set.overworld()->world;
    require(ow.dataPacks().isEnabled("vanilla") &&
                ow.dataPacks().isEnabled("file/auto_pack") &&
                ow.dataPacks().isDisabled("file/disabled_pack"),
            "S5B-P1-6: ServerWorldSet::open initializes DataPackState from level.dat + discovery");

    ow.dataPacks().enabledPacks = {"file/disabled_pack", "vanilla"};
    ow.dataPacks().disabledPacks = {"file/auto_pack"};
    set.saveMetadataAndTickets();
  }
  {
    const WorldMetadata reloaded = loadWorldMetadata(worldDir);
    const nbt::Tag *dataTag = reloaded.levelRoot.value.get("Data");
    const nbt::Tag *dpTag = dataTag ? dataTag->get("DataPacks") : nullptr;
    const nbt::Tag *enTag = dpTag ? dpTag->get("Enabled") : nullptr;
    const nbt::Tag *disTag = dpTag ? dpTag->get("Disabled") : nullptr;
    require(enTag && enTag->isList() && enTag->asList().size() == 2 &&
                enTag->asList()[0].asStringView() == "file/disabled_pack" &&
                enTag->asList()[1].asStringView() == "vanilla",
            "S5B-P1-8: level.dat DataPacks.Enabled order persisted");
    require(disTag && disTag->isList() && disTag->asList().size() == 1 &&
                disTag->asList()[0].asStringView() == "file/auto_pack",
            "S5B-P1-8: level.dat DataPacks.Disabled persisted");
  }

  // Verify safeMode open forces vanilla-only without loading world datapacks.
  {
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    tuff::detail::setSafeModeWorldOpen(true);
    ServerWorldSet safeSet = ServerWorldSet::open(worldDir, opts);
    tuff::detail::setSafeModeWorldOpen(false);
    require(safeSet.blockTagPacks().empty(),
            "S5B-P1-7: safeMode loads no non-vanilla datapacks");
    const auto &dp = safeSet.overworld()->world->dataPacks();
    require(dp.enabledPacks == std::vector<std::string>{"vanilla"} &&
                dp.isDisabled("file/disabled_pack") &&
                dp.isDisabled("file/auto_pack"),
            "S5B-P1-7: safeMode forces enabled={vanilla} and disables other packs");

    // F1-R3: Server-level --safeMode configures enabled={"vanilla"} with an
    // EMPTY disabled list (keeping on-disk packs in discoveredPacks only), so
    // saving level.dat during a safe-mode run does NOT leave previously enabled
    // packs disabled on the next normal boot (MinecraftServer.java:1606-1607,1697).
    DataPackState serverSafePacks;
    serverSafePacks.configureSafeMode(
        std::vector<std::string>{"file/auto_pack", "file/disabled_pack"});
    require(serverSafePacks.enabledPacks == std::vector<std::string>{"vanilla"} &&
                serverSafePacks.disabledPacks.empty() &&
                serverSafePacks.availableUnselectedPacks() ==
                    std::vector<std::string>({"file/auto_pack",
                                              "file/disabled_pack"}),
            "F1-R3: configureSafeMode selects vanilla only with empty disabledPacks");
    safeSet.overworld()->world->dataPacks() = serverSafePacks;
    safeSet.saveMetadataAndTickets();
  }
  {
    const WorldMetadata afterSafeSave = loadWorldMetadata(worldDir);
    const nbt::Tag *dataTag = afterSafeSave.levelRoot.value.get("Data");
    const nbt::Tag *dpTag = dataTag ? dataTag->get("DataPacks") : nullptr;
    const nbt::Tag *enTag = dpTag ? dpTag->get("Enabled") : nullptr;
    const nbt::Tag *disTag = dpTag ? dpTag->get("Disabled") : nullptr;
    require(enTag && enTag->isList() && enTag->asList().size() == 1 &&
                enTag->asList()[0].asStringView() == "vanilla" &&
                disTag && disTag->isList() && disTag->asList().empty(),
            "F1-R3: safeMode save persists Enabled=[vanilla], Disabled=[]");

    const WorldDataPackSelection nextNormalSel =
        selectWorldDataPacks(worldDir, afterSafeSave.levelRoot);
    require(nextNormalSel.paths.size() == 2,
            "F1-R3: next normal start after safeMode save re-enables on-disk packs");
  }
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path scratch =
      argc > 1 ? std::filesystem::path(argv[1])
               : (std::filesystem::temp_directory_path() /
                  "tuff_batch4_server_persist_test");
  std::error_code ec;
  std::filesystem::remove_all(scratch, ec);
  std::filesystem::create_directories(scratch, ec);

  testServerPropertiesRoundTrip(scratch);
  testPlayerListStore(scratch);
  testPlayerDataStorage(scratch);
  testServerWorldSavedData(scratch);
  testWhitelistPersistenceToProperties(scratch);
  testOnlineProfileResolutionAndUserCache(scratch);
  testMalformedPlayerListsResilientLoad(scratch);
  testBanListCleanupSaveFailurePreservesActiveBans(scratch);
  testOpLevelZeroAndMissingLevelDefaults(scratch);
  testDataPackSelectionSafeModeAndPersistence(scratch);

  std::filesystem::remove_all(scratch, ec);
  std::cout << "ALL batch4_server_persist_test CHECKS PASSED" << std::endl;
  return 0;
}
