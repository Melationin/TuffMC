#include "tuff/network/player_list_store.hpp"
#include "tuff/network/server_properties.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/item/item.hpp"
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

  std::filesystem::remove_all(scratch, ec);
  std::cout << "ALL batch4_server_persist_test CHECKS PASSED" << std::endl;
  return 0;
}
