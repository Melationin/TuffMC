#pragma once
// 封装当前模拟核心依赖的原版 26.1 游戏规则子集，避免业务层直接耦合 game_rules.dat 的 NBT 结构。
namespace tuff {

struct WorldGameRules {
  bool advanceTime = true;
  bool advanceWeather = true;
  int maxSnowAccumulationHeight = 1;
  bool tntExplodes = true;
  bool mobGriefing = true;
  // 26.1 `GameRules.WATER_SOURCE_CONVERSION` / `LAVA_SOURCE_CONVERSION`。
  // 原版 26.1 默认水开启、熔岩关闭；由 `FlowingFluid.canConvertToSource` 读取。
  bool waterSourceConversion = true;
  bool lavaSourceConversion = false;
  bool spreadVines = true;
  int fireSpreadRadiusAroundPlayer = 128;
  int randomTickSpeed = 3;
  int maxEntityCramming = 24;
  // 26.1 `GameRules.SPAWN_MOBS` / `GameRules.SPAWN_MONSTERS`（键名
  // `minecraft:spawn_mobs` / `minecraft:spawn_monsters`，默认均为 true）。
  // 二者是 S-3/S-4 的刷怪总开关：
  //   * `spawnMobs` 关闭时 `ServerChunkCache.tickChunks` 得到空的刷怪类别表（全类别停刷），
  //     同时区块生成期 `spawnMobsForChunkGeneration` 直接返回；
  //   * `spawnMonsters` 关闭时只门控敌对类别（`ServerChunkCache.spawnEnemies`），
  //     动物/环境/水生类别不受影响。
  bool spawnMobs = true;
  bool spawnMonsters = true;
  // 26.1 `GameRules.SPAWNER_BLOCKS_WORK`（键名 `minecraft:spawner_blocks_work`，
  // 默认 true，见 `GameRules.registerBoolean("spawner_blocks_work", MISC, true)`）。
  // 对应 `ServerLevel.isSpawnerBlockEnabled()`：刷怪笼刻与刷怪蛋改写刷怪笼的开关。
  bool spawnerBlocksWork = true;
  // 26.1 GameRules.SPAWN_PATROLS / SPAWN_PHANTOMS / SPAWN_WANDERING_TRADERS，默认均为 true。
  // 三者只门控 S-5 的 CustomSpawner；spawnMobs 仍是最高层开关（ServerChunkCache 只在
  // doMobSpawning 为真时调用 tickCustomSpawners）。
  bool spawnPatrols = true;
  bool spawnPhantoms = true;
  bool spawnWanderingTraders = true;
  // 26.1 GameRules.PLAYERS_NETHER_PORTAL_DEFAULT_DELAY (default 80, min 0) and
  // GameRules.PLAYERS_NETHER_PORTAL_CREATIVE_DELAY (default 0, min 0).
  int playersNetherPortalDefaultDelay = 80;
  int playersNetherPortalCreativeDelay = 0;
  // 26.1 GameRules.BLOCK_DROPS / MOB_DROPS / BLOCK_EXPLOSION_DROP_DECAY / KEEP_INVENTORY
  // (legacy doTileDrops / doMobLoot / blockExplosionDropDecay / keepInventory).
  bool blockDrops = true;
  bool mobDrops = true;
  bool blockExplosionDropDecay = true;
  bool keepInventory = false;
  // 26.1 GameRules.GLOBAL_SOUND_EVENTS (`minecraft:global_sound_events`，默认 true)。
  bool globalSoundEvents = true;
  // 26.1 GameRules.RAIDS (`minecraft:raids`，默认 true)。
  bool raids = true;
  // 26.1 GameRules.ENTITY_DROPS (`minecraft:entity_drops`，默认 true)。
  bool entityDrops = true;
  // 26.1 GameRules.PVP (`minecraft:pvp`，默认 true)。
  bool pvp = true;
  // 26.1 GameRules.NATURAL_HEALTH_REGENERATION (`minecraft:natural_health_regeneration`，默认 true)。
  bool naturalHealthRegeneration = true;
  // 26.1 GameRules.MOB_EXPLOSION_DROP_DECAY / TNT_EXPLOSION_DROP_DECAY。
  bool mobExplosionDropDecay = true;
  bool tntExplosionDropDecay = false;
  // 26.1 玩家伤害类型开关（`GameRules.FALL_DAMAGE` / `FIRE_DAMAGE` / `DROWNING_DAMAGE` / `FREEZE_DAMAGE`）。
  bool fallDamage = true;
  bool fireDamage = true;
  bool drowningDamage = true;
  bool freezeDamage = true;
  // 26.1 GameRules.SPAWN_WARDENS (`minecraft:spawn_wardens`，默认 true)。
  bool spawnWardens = true;
  // 26.1 GameRules.REDUCED_DEBUG_INFO (`minecraft:reduced_debug_info`，默认 false)。
  bool reducedDebugInfo = false;
  // 26.1 GameRules.UNIVERSAL_ANGER / FORGIVE_DEAD_PLAYERS（中立生物仇恨扩散与死亡宽恕）。
  bool universalAnger = false;
  bool forgiveDeadPlayers = true;
  // 26.1 `GameRules.COMMAND_BLOCKS_WORK` / `COMMAND_BLOCK_OUTPUT` /
  // `SEND_COMMAND_FEEDBACK` / `MAX_COMMAND_CHAIN_LENGTH`。
  // 对应 `ServerLevel.isCommandBlockEnabled()` 与 `CommandBlock.executeChain`。
  bool commandBlocksWork = true;
  bool commandBlockOutput = true;
  bool sendCommandFeedback = true;
  int maxCommandChainLength = 65536;
  // 26.1 GameRules.PLAYERS_SLEEPING_PERCENTAGE (`minecraft:players_sleeping_percentage`，默认 100)。
  int playersSleepingPercentage = 100;
  // 26.1 non-experimental remaining rules:
  bool allowEnteringNetherUsingPortals = true;
  bool elytraMovementCheck = true;
  bool enderPearlsVanishOnDeath = true;
  bool immediateRespawn = false;
  bool limitedCrafting = false;
  bool locatorBar = true;
  bool logAdminCommands = true;
  int maxBlockModifications = 32768;
  int maxCommandForks = 65536;
  bool playerMovementCheck = true;
  bool projectilesCanBreakBlocks = true;
  int respawnRadius = 10;
  bool showAdvancementMessages = true;
  bool showDeathMessages = true;
  bool spectatorsGenerateChunks = true;
  // 26.1 GameRules.MAX_MINECART_SPEED (`minecraft:max_minecart_speed`, default 8, [1, 1000]).
  int maxMinecartSpeed = 8;
};

} // namespace tuff
