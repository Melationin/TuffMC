# 生物生成 S-0 实施记录（元数据、配置与世界查询前置）

> **状态**：S-0 已实现。本文只描述 `当前已实现边界`，不把 S-1 及以后的目标写成已完成。
> **依据**：只读 26.1 Java 源码 `/home/zhddsj/cpp/net/minecraft` 与导出数据包 `assets/worldgen26_1`。
> **结论分级**（见 AGENTS.md 第 2 节最后一条）：
> - 「源码对照」= 逐字段/逐公式对照 26.1 Java 源码，但未与原版服务端做运行时差分；
> - 「C++ 回归」= 由 `mob_spawning_metadata` CTest 硬断言覆盖；
> - 「未做差分」= 没有跑过真实 26.1 服务端对照，**不能**声称原版等价。

---

## 1. S-0 交付边界一览

| 子项 | 交付 | 覆盖级别 |
|---|---|---|
| 1. `MobCategory` 8 分类表 | 新增 `include/redstone/mob_category.hpp` | 源码对照 + C++ 回归（M-01） |
| 2. `EntityType` 刷怪元数据 | `engine_types.hpp` 追加 4 字段 + `entity_type_registry.cpp` 并行元数据表 | 源码对照 + C++ 回归（M-02） |
| 3. 群系 `spawners` / `spawn_costs` / `creature_spawn_probability`、结构 `spawn_overrides` | `noise_router.hpp/.cpp` 解析 + 按 id/稠密 id 查询 | 源码对照 + C++ 回归（M-02） |
| 4. `spawn_mobs` / `spawn_monsters` 规则 | `WorldGameRules` + `game_rules.dat` 读写 + 旧 `level.dat` 回退 | 源码对照 + C++ 回归（M-03） |
| 5. `DimensionType.MonsterSettings` | `DimensionTypeSpec::monsterSettings` + 4 个内置维度取值 | 源码对照 + C++ 回归（M-03） |
| 6. `World` 前置查询 | `Difficulty` / `worldSpawn` / `skyDarken` / 独立 sky+block 亮度 / `getBiome(Pos)` / 玩家视图 / 候选刷怪区块 | 源码对照 + C++ 回归（M-04 及附加断言） |
| 7. 测试 | 新增 `tests/mob_spawning_metadata_tests.cpp`（M-01 ~ M-04） | C++ 回归 |
| 8. 文档 | 本文件 | — |

---

## 2. 逐项实现说明

### 2.1 `MobCategory`（子项 1）

- 文件：`include/redstone/mob_category.hpp`（header-only，`constexpr` 表；不引入运行时加载，与原版把数值硬编码在枚举构造器里一致）。
- 枚举顺序 = `MobCategory.java` 声明顺序，也是 `spawners` JSON 对象的 `Codec.simpleMap` 稳定遍历顺序。
- 取值（源码对照 `MobCategory.java:6-13`）：

| 类别 | max | isFriendly | isPersistent | despawnDistance | noDespawnDistance |
|---|---:|---|---|---:|---:|
| MONSTER | 70 | false | false | 128 | 32 |
| CREATURE | 10 | true | true | 128 | 32 |
| AMBIENT | 15 | true | false | 128 | 32 |
| AXOLOTLS | 5 | true | false | 128 | 32 |
| UNDERGROUND_WATER_CREATURE | 5 | true | false | 128 | 32 |
| WATER_CREATURE | 5 | true | false | 128 | 32 |
| WATER_AMBIENT | 20 | true | false | **64** | 32 |
| MISC | **-1** | true | true | 128 | 32 |

- 另带两个纯函数：
  - `kMobSpawnMagicNumber = 289`（`NaturalSpawner.java:64`，17×17）；
  - `mobCategoryWithinGlobalCap(category, mobCount, spawnableChunkCount)` 复刻
    `NaturalSpawner.java:536` 的 `mobCount + 1 <= max * spawnableChunkCount / 289`（整数除法）。

### 2.2 `EntityType` 刷怪元数据（子项 2）

**为什么不做逐行改写**：`src/entity/entity_type_registry.cpp` 的 157 行是 11 字段位置聚合初始化，
在其中插入新字段会造成 157 行逐一错位且难以 review。因此：

1. `include/redstone/engine_types.hpp` 的 `struct EntityType` **末尾**追加 4 个带默认值的字段：
   `category`、`canSpawnFarFromPlayer`、`allowedInPeaceful`、`immuneTo`，并加
   `bool isImmuneToBlock(std::string_view)` 查询。前 11 个字段与既有 157 行初始化保持逐字节兼容。
2. `src/entity/entity_type_registry.cpp` 新增 157 行并行的 `kEntitySpawnMetadata` 表（按注册顺序 =
   协议 id 索引），在 `entityRegistry()` 首次调用时由 `applyEntitySpawnMetadata` 填充；
   表长度与注册表长度不一致时抛 `std::logic_error`（不静默错位）。

**字段来源（源码对照 `EntityType.java:1129-1145, 1566-1640, 1706-1720`）**：

| 字段 | 原版来源 | 26.1 事实 |
|---|---|---|
| `category` | `Builder.of(..., MobCategory.X)` | 157 条逐条解析，分布 MONSTER 44 / CREATURE 31 / MISC 72 / WATER_AMBIENT 4 / WATER_CREATURE 3 / AMBIENT 1 / AXOLOTLS 1 / UNDERGROUND_WATER_CREATURE 1 |
| `canSpawnFarFromPlayer` | `Builder` 构造器默认 `category == CREATURE || category == MISC`，或被 `.canSpawnFarFromPlayer()` 显式置真 | 显式置真的只有 `pillager`、`shulker`（两者都是 MONSTER） |
| `allowedInPeaceful` | `Builder.allowedInPeaceful = true`，`.notInPeaceful()` 置假 | 37 个实体为 `false`（全部是敌对生物；`piglin` **不在**其中，只有 `piglin_brute` 是） |
| `immuneTo` | `ImmutableSet<Block>`，来源 `.immuneTo(Blocks.X)` | 只有 6 条：`fox`=`sweet_berry_bush`、`polar_bear`/`snow_golem`/`stray`=`powder_snow`、`wither`/`wither_skeleton`=`wither_rose` |

**存储形态**：`immuneTo` 存方块**资源 ID 字符串**而不是方块注册表指针，避免静态初始化顺序依赖。
原版 26.1 每个实体最多登记 1 个免疫方块，此事实已写进注释；若未来出现多值，表结构需扩展为列表。

**未实现**：`EntityType.isImmuneTo(BlockState)` 的完整语义还包含 `fireImmune` 与
`NodeEvaluator.isBurningBlock(state)` 两条分支（`EntityType.java:1408-1414`），属于 S-2 的
`SpawnPlacements` 谓词范围，本阶段只提供 `isImmuneToBlock` 的方块成员判定。

### 2.3 `WorldgenRegistries` 刷怪数据解析（子项 3）

新增类型（`include/redstone/worldgen/noise_router.hpp`）：

- `MobSpawnerData { entityType, minCount, maxCount, weight }` —— 对应 `MobSpawnSettings.SpawnerData`；
- `MobSpawnCost { energyBudget, charge }` —— 对应 `MobSpawnSettings.MobSpawnCost`；
- `BiomeSpawnSettings { spawners[8], spawnCosts, creatureSpawnProbability }` —— 对应 `MobSpawnSettings`；
- `StructureSpawnBoundingBox { Piece, Structure }` —— 对应 `StructureSpawnOverride.BoundingBoxType`（`piece` / `full`）；
- `StructureSpawnOverride { boundingBox, spawns }`；
- `StructureSpawnSettings { overrides[8] }`，元素为 `std::optional<StructureSpawnOverride>`。

**关键语义（源码对照）**：

- `spawners` 的 JSON 是 `Codec.simpleMap(MobCategory.CODEC, WeightedList.codec(SpawnerData.CODEC))`；
  `Weighted.codec(MapCodec)` 把 `data` 与 `weight` **摊平**到同一对象，所以条目形如
  `{"type":..., "minCount":..., "maxCount":..., "weight":...}`（这也是导出资产的实际形态）。
- `creature_spawn_probability` 缺省值 `0.1F`（`MobSpawnSettings.java:27`）。导出资产里只有 5 个群系
  （`snowy_plains`/`ice_spikes` 0.07、`badlands`/`eroded_badlands` 0.03、`wooded_badlands` 0.04）显式给出。
- `spawn_costs` 是「实体 id -> {energy_budget, charge}」的稀疏表；只有配置了势能预算的群系
  （如 `soul_sand_valley` 的 enderman/ghast/skeleton/strider，均 charge 0.7 / budget 0.15）非空。
- `spawn_overrides` 用 `std::optional` 区分两件事：
  - `nullopt`：该类别**无覆盖**，S-2 的 `mobsAt` 回退到目标坐标的生物群系表；
  - 存在但 `spawns` 为空：该类别被**显式禁止**刷怪（`ancient_city` / `trial_chambers` 全 8 类空表；
    `monument` 的 `axolotls` / `underground_water_creature` 也是显式空表）。
- 未知类别名与原版 `Codec.simpleMap` 一样**报错**，不静默丢弃。

**查询接口**（S-2/S-3/S-4 直接使用）：

```cpp
const worldgen::BiomeSpawnSettings *findBiomeSpawnSettings(std::string_view biomeId) const;
const worldgen::BiomeSpawnSettings *biomeSpawnSettingsById(std::uint16_t id) const noexcept;
const worldgen::StructureSpawnSettings *findStructureSpawnSettings(std::string_view structureId) const;
const std::map<std::string, worldgen::BiomeSpawnSettings, std::less<>> &biomeSpawnSettings() const;
const std::map<std::string, worldgen::StructureSpawnSettings, std::less<>> &structureSpawnSettings() const;
```

**已知偏差 / TODO**：

- `MobSpawnSettings.SpawnerData` 的构造器会把 `MobCategory.MISC` 的实体类型替换成 `PIG`
  （`MobSpawnSettings.java:141-143`）。当前导出资产里没有 MISC 刷怪条目，故 S-0 未做替换；
  在 S-4 接入 `getRandom()` 时必须补上该替换（代码位置已标注 TODO）。
- `WeightedList` 的「权重和为 0 视为空表」语义尚未建模，S-4 抽样时需按总权重判断。

### 2.4 游戏规则 `spawn_mobs` / `spawn_monsters`（子项 4）

- `include/redstone/storage.hpp`：`WorldGameRules` 追加 `spawnMobs`、`spawnMonsters`（默认 `true`，
  源码对照 `GameRules.java:77-78`）。
- 读取：`loadWorldGameRules(path)` 增加 `minecraft:spawn_mobs` / `minecraft:spawn_monsters` 的布尔读取
  （与既有规则一样，非 0/1 字节即报错）。
- 写入：新增 `saveWorldGameRules(worldDir, rules)`，写 `<worldDir>/data/minecraft/game_rules.dat`
  （`gameRulesPath()`）：
  - **保留未知字段**：文件已存在时先解析原文档，只覆盖已建模键，未知规则键与未知顶层字段原样回写；
  - 文件不存在时按 26.1 `SavedData` 封包新建（`DataVersion = 4786` + `data` 复合）；
  - 采用与 `saveWorldMetadata` 相同的「同目录独占临时文件 + 重命名」写入，失败不破坏原文件。
- 旧存档兼容：新增 `loadWorldGameRulesFromLevel(levelRoot)` 与两参重载
  `loadWorldGameRules(path, legacyLevelRoot)`。语义对照 `LevelDatToSavedDataFileFix.java:71,92`
  （把 `level.dat` 内联 `game_rules` 抽取成 SavedData 文件）与 `GameRuleRegistryFix.java:62-63`
  （`doMobSpawning` -> `minecraft:spawn_mobs`、`spawnMonsters` -> `minecraft:spawn_monsters`）。
  兼容键：`doDaylightCycle`/`doMobSpawning`/`spawnMonsters`/`randomTickSpeed`/`tntExplodes`/
  `waterSourceConversion`/`lavaSourceConversion`，旧值按 `Boolean.parseBoolean` 语义解析。
- `loadWorldMetadata` 改用两参重载，因此旧存档（无 `game_rules.dat`）也能读到内联规则。

**未实现**：`GameRuleRegistryFix` 的完整 DataFixer 迁移（把 `level.dat` 内联规则真正**写回**成
`game_rules.dat` 并删除内联 `GameRules` 键）。当前是只读回退 + 可按需调用 `saveWorldGameRules` 迁移。
也未建模其余规则（`spawn_patrols` / `spawn_phantoms` / `spawn_wandering_traders` 等），
它们会作为未知字段被原样保留（TODO：随 S-5 的 `CustomSpawner` 逐条补齐）。

### 2.5 `DimensionType.MonsterSettings`（子项 5）

- `include/redstone/dimension.hpp` 新增：
  - `MonsterSpawnLightTest`：`uniform` 标志 + `[minInclusive, maxInclusive]`，
    工厂 `uniformBetween()` / `constant()`，`sample(RandomT&)`
    复刻 `UniformInt.sample`（`nextInt(max-min+1)+min`）与 `ConstantInt.sample`（常量）。
    以模板参数接收随机源，避免 `dimension.hpp` 反向依赖 `engine_types.hpp` 的 `Random`。
  - `MonsterSettings { monsterSpawnLightTest, monsterSpawnBlockLightLimit }`，
    并追加为 `DimensionTypeSpec::monsterSettings`（默认值置于末尾，既有指定初始化不受影响）。
- 内置维度取值（源码对照 `data/worldgen/DimensionTypes.java:56,77,113,144`）：

| 维度 | monster_spawn_light_level | monster_spawn_block_light_limit |
|---|---|---|
| overworld | UniformInt(0, 7) | 0 |
| overworld_caves | UniformInt(0, 7) | 0 |
| the_nether | ConstantInt(7) | 15 |
| the_end | ConstantInt(15) | 0 |

**未实现**：`dimension_type` JSON 解析。本仓库目前**没有**维度类型 JSON 解析器——
`DimensionTypeSpec` 由代码内常量提供，`assets/worldgen26_1` 也不包含 `dimension_type` 目录
（只有 `world_preset`）。因此自定义维度的 `monster_spawn_light_level` /
`monster_spawn_block_light_limit` 需要调用方显式构造 `MonsterSettings`（TODO：在维度 JSON 加载落地时
接入 `IntProviders.codec(0, 15)` 的两种 provider 解码）。

### 2.6 `World` 前置查询（子项 6）

新增/扩展（`include/redstone/engine.hpp`，实现分居 `src/engine/random_tick_world.cpp` 与
`src/engine/chunk_storage.cpp`）：

| 接口 | 对应原版 | 说明 |
|---|---|---|
| `Difficulty difficulty` + `setDifficulty` | `Level.getDifficulty` / `Difficulty.java` | `Peaceful/Easy/Normal/Hard = 0..3`；`difficultyFromId` 按 `ByIdMap.WRAP` 取模回绕 |
| `Pos worldSpawn` + `setWorldSpawn` | `LevelData.getSpawnPos` | 默认 `(0, 64, 0)`；**TODO**：尚未从 `level.dat` 的 `SpawnX/Y/Z` 接线 |
| `int skyDarken` + `setSkyDarken` / `advanceSkyDarken` | `Level.getSkyDarken`（`Level.java:745,1030`） | 0..15，可设置/可推进；时间与天气驱动的自动更新是 TODO |
| `skyBrightness(Pos)` / `blockBrightness(Pos)` | `Level.getBrightness(LightLayer, Pos)` | **单层**读取，缺数据返回 `nullopt`，绝不用合成值冒充 |
| `maxLocalRawBrightness(Pos, skyDarkening)` | `LevelReader.getMaxLocalRawBrightness`（`LevelReader.java:170-175`） | `max(block, sky - skyDarkening)`；水平越界返回 15 |
| `getBiome(Pos)` | `Level.getBiome` -> `BiomeManager.getBiome` | 复用既有 `worldgen::BiomeManager` 的 8 角点抖动 3D 缩放，种子经 `obfuscateSeed` |
| `players()` / `nonSpectatorPlayers()` | `ServerLevel.players()` + 刷怪侧过滤 | 从 `World::entities` 派生，零额外注册成本 |
| `spawnableChunkCount()` | `DistanceManager.getNaturalSpawnChunkCount`（`DistanceManager.java:162-164`） | 所有玩家（**含旁观者**）Chebyshev `<= 8` 区块并集大小 |
| `collectSpawningChunks()` | `ChunkMap.collectSpawningChunks`（`ChunkMap.java:931-943, 1001-1008, 1019-1025`） | 先要求区块已驻留（对应 `holder.getTickingChunk() != null`，本层用 `World::isChunkLoaded` 表达），再要求存在非旁观者玩家、区块中心 `(cx*16+8, cz*16+8)` 到该玩家 XZ 欧氏 `< 128`；结果按 `(x,z)` 升序。`EntityTicking` 级别的门控（票据层）留给 S-4，不在这里伪造 |

**语义细节（源码对照，容易写错的地方）**：

- `spawnableChunkCount` 来自 `FixedPlayerDistanceChunkTracker`（`DistanceManager.java:200-252`）：
  源节点是「区块坐标上存在玩家（`havePlayer` 不区分旁观者）」的区块，等级按切比雪夫 +1 传播，
  只有 `level <= 8` 的节点保留 → 等价于 17×17 方块并集（多玩家取并集，不是求和）。
- 候选区块判定用的是**区块中心**到玩家的 XZ 欧氏距离平方 `< 16384.0`，不是区块到玩家的最近点；
  因此「127.9 格纳入 / 128.1 格排除」是可以精确断言的硬边界。
- `World::getBiome` 走 `BiomeManager`（3D 抖动）而不是 `getNoiseBiome`（Quart 直查），
  两者结果**可以不同**；S-2/S-4 的群系判定必须用前者。

**本次未改动**：既有 `rawBrightness` / `getBrightness` / 光照发布 / 随机刻 / 红石与流体更新顺序全部保持原状；
新增查询只是读取同一批数据源。

### 2.7 测试（子项 7）

文件：`tests/mob_spawning_metadata_tests.cpp`（CTest 目标 `mob_spawning_metadata`，参数
`assets/worldgen26_1`）。断言与 `docs/spawn/mob_spawning_testing_plan.md` 2.1 节逐条对应：

- **M-01**：8 类 `max/friendly/persistent/despawnDistance(含 WATER_AMBIENT=64)/noDespawnDistance=32`、
  名称往返、`kMobSpawnMagicNumber == 289`、全局上限公式边界（69/70、279/280、10 区块的 CREATURE=0、
  WATER_AMBIENT 20/21、MISC 恒不可刷）。
- **M-02**：
  - `EntityType`：157 条与协议 id 一致、分类计数（44/31/1/1/1/3/4/72）、
    `canSpawnFarFromPlayer` 默认值 + `pillager`/`shulker` 显式、`allowedInPeaceful`（含 `piglin` 反例）、
    `immuneTo` 6 条、`fireImmune` 回归守卫。
  - 群系：`plains`（sheep 12 / cow 8 / horse 5(min2,max6) / spider 100 / zombie 90 / bat 10 /
    glow_squid 10、6 个 creature、其余类别空、无 spawn_costs、概率 0.1）、
    `soul_sand_valley`（4 条 spawn_costs 且 charge 0.7 / budget 0.15、ghast 50 / skeleton 20 / strider 60(min1,max2)）、
    `mushroom_fields`（monster 空、mooshroom 8）、`snowy_plains` 0.07 / `badlands` 0.03、
    稠密 biome id 与名称查询一致。
  - 结构：`swamp_hut`（piece、witch/cat 各 1）、`fortress`（piece、5 条、blaze 10(min2,max3)/wither_skeleton 8）、
    `monument`（full、guardian 1(min2,max4)、axolotls 显式空表）、`ancient_city`（8 类全空、full）、
    `trial_chambers`（monster 空）、`mansion`（无覆盖 -> 全部 `nullopt`）。
- **M-03**：`game_rules.dat` 缺失 -> 默认 true；预置含未知规则键与未知顶层字段的文件 -> 保存后
  未知字段逐字保留、`spawn_mobs/spawn_monsters` 写入 0、`random_tick_speed` 写入 7、DataVersion 不变、
  重新读取往返一致；旧 `level.dat`（`doMobSpawning`/`spawnMonsters`/`doDaylightCycle`/`randomTickSpeed`
  字符串）迁移语义；filefix 后的内联命名空间键；`game_rules.dat` 缺失时回退 `level.dat`；
  非法旧规则值必须抛 `nbt::Error`；四个内置维度的 `MonsterSettings` 取值、`findBuiltinDimensionType`
  的 by-value 路径、`UniformInt(0,7)` 覆盖全部 8 个取值、`ConstantInt` 恒定。
- **M-04**：无玩家 -> 0；单玩家 -> 289；`127.9` 纳入 / `128.1` 排除；未加载区块（距玩家 15.9 格但未 `loadChunk`）必须被排除（对应原版 `getTickingChunk() != null` 的硬条件）；
  旁观者计入 `spawnableChunkCount`（+289）但不产生候选区块；纯旁观者世界计数 289 / 候选为空；
  `players()` 与 `nonSpectatorPlayers()` 的差异。
- 附加（子项 6 的"真实可用"要求）：独立亮度查询在无光照数据时三者皆 `nullopt`；
  构造"方块光 0 / 天空光 15"的持久化光照后，`blockBrightness=0` 而 `rawBrightness=15`（证明没有拿合成值冒充）、
  `maxLocalRawBrightness(pos, 11) = 4`、越界返回 15、`skyDarken` 的设置/推进/钳制、
  `Difficulty` 与 `worldSpawn`、`getBiome(Pos)` 与独立构造的 `BiomeManager` 逐点一致。

---

## 3. 明确没做的部分（含影响）

1. **`MobSpawnSettings.SpawnerData` 的 MISC -> PIG 替换**（`MobSpawnSettings.java:141-143`）。
   影响：仅当数据包在 `spawners` 里写了 MISC 类型实体时才有差异；26.1 原版资产没有这种条目。
   位置：`WorldgenRegistries` 解析处已标 TODO。
2. **`WeightedList` 总权重为 0 视为空表**。影响：S-4 抽样时若不判断会除以 0。
3. **`dimension_type` JSON 解析器**。影响：自定义维度无法从数据包读取 `monster_spawn_light_level` /
   `monster_spawn_block_light_limit`；内置维度不受影响。
4. **`level.dat` 的 `SpawnX/Y/Z` 尚未接线到 `World::worldSpawn`**。影响：S-4 的「出生点 24 格禁刷圈」
   在接入前会以 `(0, 64, 0)` 为准。
5. **`skyDarken` 的自动推进**（时间/天气/`EnvironmentAttributes.SKY_LIGHT_LEVEL`）。影响：需要 S-4
   之前由调用方显式设置；否则永远按当前值计算。
6. **`GameRuleRegistryFix` 的写回式迁移**。影响：旧存档可读，但不会自动删除 `level.dat` 内联 `GameRules`。
7. **`collectSpawningChunks` 的 `EntityTicking` 门控**（现在只检查 `isChunkLoaded`）与跨刻缓冲复用。
8. **`getBiome` 的 `obfuscateSeed` 缓存**（当前每次调用做一次 8 字节 SHA-256）。
9. **没有跑真实 26.1 服务端差分**：所有结论都是「源码对照 + C++ 回归」，不是原版等价证明。

---

## 4. 留给后续阶段的接口

- **S-1（`Mob` / 清除）**：`World::players()` / `nonSpectatorPlayers()`、`World::difficulty`、
  `MobCategorySettings::despawnDistance` / `noDespawnDistance`。
- **S-2（`SpawnPlacements` / `mobsAt`）**：
  `WorldgenRegistries::findBiomeSpawnSettings` / `biomeSpawnSettingsById` /
  `findStructureSpawnSettings`（`StructureSpawnSettings::overrideFor` 的 `nullopt` 语义 = 回退群系）、
  `World::getBiome(Pos)`、`World::skyBrightness` / `blockBrightness` / `maxLocalRawBrightness`、
  `DimensionTypeSpec::monsterSettings`、`EntityType::immuneTo` / `isImmuneToBlock`。
- **S-3（区块生成期 `SPAWN`）**：`BiomeSpawnSettings::creatureSpawnProbability`（含缺省 0.1）、
  `WorldGameRules::spawnMobs`。
- **S-4（运行期 `NaturalSpawner`）**：`World::spawnableChunkCount()`、`collectSpawningChunks()`、
  `mobCategoryWithinGlobalCap`、`BiomeSpawnSettings::spawnCosts`（`PotentialCalculator`）、
  `WorldGameRules::spawnMobs` / `spawnMonsters`、`World::skyDarken`、`kSpawnDistanceBlock` / `kMinSpawnDistance`。

---

## 5. 验证

```bash
cmake --build build -j24                                    # Release，零新增警告
./build/mob_spawning_metadata_tests assets/worldgen26_1      # < 0.1 s，全部硬断言通过
cd build && ctest --output-on-failure                       # 全量回归
```

结果见提交说明/任务报告；`mob_spawning_metadata` 已加入 `CMakeLists.txt` 的测试名列表并注入
`assets/worldgen26_1` 参数。


---

# 生物生成 S-1 实施记录（`Mob` 基类、生物持久化与协议同步）

> **状态**：S-1 已实现。本文只描述 **当前已实现边界**；S-2 及以后的目标不写成已完成。
> **依据**：只读 26.1 Java 源码 `/home/zhddsj/cpp/net/minecraft` 与导出数据包
> `assets/worldgen26_1`、`assets/protocol775`。
> **结论分级**（同 AGENTS.md 第 2 节最后一条）：
> - 「源码对照」= 逐方法/逐公式对照 26.1 Java 源码，但未与原版服务端做运行时差分；
> - 「C++ 回归」= 由 `mob_spawning` / `entity_codec` / `world_chunk_manager` CTest 硬断言覆盖；
> - 「未做差分」= 没有跑过真实 26.1 服务端对照，**不能**声称原版等价。

## 1. S-1 交付边界一览

| 子项 | 交付 | 覆盖级别 |
|---|---|---|
| 1. `Mob : LivingEntity` | 新增 `include/redstone/entity/mob.hpp`、`src/entity/mob.cpp` | 源码对照 + C++ 回归 |
| 2. `checkDespawn` | PEACEFUL / 128(WATER_AMBIENT 64) / 32 格 / 1/800 随机清除 | 源码对照 + C++ 回归（E-01） |
| 3. 持久化豁免 | `PersistenceRequired` / 骑乘 / 拴绳 | 源码对照 + C++ 回归（E-02） |
| 4. 通用工厂 | `createMob(World&, typeId)` + 55 条资产派生白名单 | C++ 回归（E-03、支持集合断言） |
| 5. 生物 NBT | `encodeEntityNbt` / `decodeEntityNbt` 生物分支 + `GeneralEntityData` | 源码对照 + C++ 回归（E-03） |
| 6. 区块存盘/重载 | `snapshotChunkItemEntities` / `managedChunkPersistenceState` / `installLoaded` | 源码对照 + C++ 回归（E-04） |
| 7. 协议 775 | 序列化器补齐、真实持久化 UUID、`rotate_head` | 源码对照 + C++ 回归（E-05） |
| 8. 测试 | 新增 `tests/mob_spawning_tests.cpp`（CTest `mob_spawning`）；扩展 `entity_codec` / `world_chunk_manager` | C++ 回归 |

## 2. 逐项实现说明

### 2.1 `Mob` 基类（子项 1~3）

文件：`include/redstone/entity/mob.hpp`、`src/entity/mob.cpp`（加入 `redstone_core` 源列表）。
统一用一个类承载全部品种：S-1 没有任何 AI，品种差异只剩「尺寸 / `MobCategory` /
和平模式可见性 / 免疫方块」，这些全部由 `EntityType` 元数据提供，为每个品种建子类只会
复制空实现。

- **字段**：`persistenceRequired`、`noActionTime`、`spawnReason`（`EntitySpawnReason`，
  19 个 26.1 取值全部列出）、`leftHanded`、`leashed`、`noAi`、`canPickUpLoot`。
- **`checkDespawn(World&)`**：严格对照 `Mob.java:667-690`：
  1. `difficulty == PEACEFUL && !type().allowedInPeaceful` -> `discard()`；
  2. 非持久化且非自定义持久化时，取 `World::getNearestPlayer(*this, -1.0)`（对应
     `EntityGetter.java:75-105` + `EntitySelector.NO_SPECTATORS`），
     `distSqr > despawnDistance^2 && removeWhenFarAway` -> 立即清除；
  3. `noActionTime > 600 && random.nextInt(800) == 0 && distSqr > noDespawnDistance^2`
     -> 随机清除；`distSqr < noDespawnDistance^2` -> `noActionTime = 0`；
  4. 持久化分支 `noActionTime = 0`。
  距离来自 `mobCategorySettings(type().category)`（S-0 的 8 类表，WATER_AMBIENT=64）。
- **`requiresCustomPersistence()`** = `isPassenger() || isLeashed()`；
  **`removeWhenFarAway(double)`** = true；**`getMaxSpawnClusterSize()`** = 4；
  **`isMaxGroupSizeReached(int)`** = false；**`checkSpawnRules`** 默认 true。
- **`checkSpawnObstruction(World&)`**：源码对照 `Mob.java` 为
  `!containsAnyLiquid(bbox) && level.isUnobstructed(this)`。注意 `isUnobstructed`
  （`EntityGetter.java:33-48`）检查的是**重叠的 `blocksBuilding` 实体**而不是方块碰撞，
  因此本实现新增 `World::containsAnyLiquid(Aabb)`（`LevelReader.java:143` 的逐格语义），
  并在包围盒内排除自身与同载具乘客后按 `blocksBuilding` + AABB 相交判定；
  没有伪造一个方块碰撞版本。
- **`finalizeSpawn`**：对照 `Mob.java:1071-1083`：记录 `spawnReason`、
  `follow_range` 的三角分布加成（用 `nextDouble()-nextDouble()` 复刻
  `random.triangle`，修饰符 ID `minecraft:random_spawn_bonus`，只添加一次）、
  5% 左手。
- **`tick` / `serverAiStep`**：`Mob::tick` 调 `LivingEntity::tick`；
  `LivingEntity::aiStep` 新增 `isEffectiveAi()` 门控后调用 `Mob::serverAiStep`，
  在其中递增 `noActionTime`。重力/碰撞/流体/伤害仍由 `LivingEntity` 推进。
- **`World::tickEntities`**：在实体 tick 之前调用 `entity->checkDespawn(*this)`，
  对应 `ServerLevel.java:420-421`；乘客同样先经过清除判定。既有阶段顺序（方块刻/流体刻 ->
  实体刻）未改变。

### 2.2 生物 NBT 持久化（子项 4~6）

- **编解码**（`src/entity/entity_codec_general.cpp`）：解除 `Stage E-5 Unsupported` 门控，
  新增 Mob 分支，写入/读取
  `id / UUID / Pos / Motion / Rotation / Health / PersistenceRequired / NoAI / LeftHanded /
  NoActionTime / CanPickUpLoot / Leashed / CustomName / CustomNameVisible`，
  以及所有实体共有的 `OnGround / Fire / fall_distance / Air / PortalCooldown / Invulnerable /
  Silent / NoGravity / Invisible / Passengers`。
  **未知字段显式拒绝**：生物记录有字段白名单，`ArmorItems` / `Attributes` / `Brain` 等
  S-1 未建模的字段会让 `decodeEntityNbt` 返回 `Unsupported`（detail 指出字段名），
  不会静默丢弃。非空主/副手装备在编码时同样显式失败。
- **`EntityPayload` 扩展**（`include/redstone/entity_codec.hpp`）：新增
  `GeneralEntityData { nbt::Tag tag; EntityUuid uuid; double pos[3]; }`，加入 variant 与
  `EntityRecord` 构造器。`decodeEntityChunk` 在 I/O 线程只做「id 属于白名单 / UUID
  为 IntArray[4] 且非零且不重复 / Pos 有限且落在本区块 / 记录顺序保持」这类与实体类无关的校验，
  然后原样保留 `nbt::Tag`；**不在后台构造 Entity**。`patchEntitySequence` 会校验
  tag 的 id 与 UUID 和记录字段一致后才写回。
- **快照**（`World::snapshotChunkItemEntities`，主线程）：新增已支持 Mob 分支，
  用 `encodeEntityNbt` 生成完整标签（含 `Passengers`），乘客本身在顶层被跳过以免
  同一 UUID 写两次；返回空 tag 时置 `hasUnsupported` 并带出错误。
  函数名沿用历史名称，实际已覆盖 4 类紧凑实体 + 生物。
- **驻留放行**（`World::managedChunkPersistenceState`）：允许 `Mob` 且类型在白名单内；
  其余实体类型仍然拒绝整块存盘。
- **安装**（`WorldChunkManager::installLoaded`）：**主线程**对 `GeneralEntityData` 调
  `decodeEntityNbt(world_, tag)` 物化，再把 root 与其乘客按 root-先-乘客后加入
  `storedEntities`，由 `World::installManagedChunk` 注册进世界（骑乘树保持）。
  零/重复 UUID、非法位置、未知类型都会写入 `errors_[position]` 并拒绝安装，
  不会静默丢弃实体。载入路径不消耗 `World::random`（测试断言）。

### 2.3 协议 775 同步（子项 7）

- **`Session::sendEntityDataValues`**：补齐 `assets/protocol775/entity_data_serializers.tsv`
  的缺失分支：`Component`、`VillagerData`、17 个变体/皮肤/状态类 varInt 序列化器
  （Cat/Cow/Wolf/Frog/Pig/Chicken/ZombieNautilus 及其 sound 变体、PaintingVariant、SnifferState、
  ArmadilloState、CopperGolemState、WeatheringCopperState）、`OptionalGlobalPos`、
  `Quaternion`、`ResolvableProfile`（Partial 形式 + 空 properties + 无皮肤补丁）、
  `HumanoidArm`。`Particle` / `Particles` 的载荷是 `ParticleOptions` 变体，
  `EntityDataValue` 无法无损承载，因此**显式抛** `ProtocolError`（不静默跳过，
  也不发半截包）。`default@@ 分支的错误信息带上序列化器 id。
- **真实 UUID**：`sendEntitySpawn` 对非玩家实体使用 `uuidFromWords(e.uuid)`
  （持久化 UUID 的 4 个 int32 按 msb/lsb 展开成 16 字节）；玩家仍用 `offlineUuid(username)`。
- **`rotate_head`**：对应 `ClientboundRotateHeadPacket`（packet id 来自
  `packet_ids.tsv`，`Session::send("rotate_head")` 查表，不硬编码）。
  跟踪节奏对照 `ServerEntity.java:210-214`：与位置/朝向更新处于同一
  `updateInterval` 门控块内，量化角变化 >= 1 才发送；`TrackedEntity` 新增
  `yHeadRot` 记录上次发送值。`LivingEntity` 新增 `yHeadRot` / `yHeadRotO`
  与 `getYHeadRot/setYHeadRot`，载入时对齐到 `yaw`。
- **顺序保持**：add_entity -> set_entity_data（bundle 分隔符）-> 后续 move/rotate -> remove_entities
  的既有顺序未改；断连仍只影响该会话。

### 2.4 测试（子项 8）

新增 CTest `mob_spawning`（`tests/mob_spawning_tests.cpp`，参数
`assets/worldgen26_1` + `assets/protocol775`），并在
`CMakeLists.txt` 中按 `command_tests` 的模式在
`TARGET redstone_protocol` 存在时链接并定义 `REDSTONE_HAVE_PROTOCOL=1`。
所有断言都是真实行为断言。

- **支持集合 vs 资产**：用 S-0 的 `WorldgenRegistries` 解析群系 `spawners` 与结构
  `spawn_overrides.*.spawns`，断言资产集合恰为 **55** 种、与
  `supportedMobTypeIds()` 数量相同且逐项包含（双向集合断言），且每个类型都已注册、
  分类不是 `MISC@@、`createMob` 能构造。该断言直接防止手工白名单漏项
  （评审发现的 blaze/cat/guardian/pillager/wither_skeleton 即由此覆盖）。
- **E-01**：
  - `PEACEFUL`：敌对 zombie 立即 `discard`，`allowedInPeaceful` 的 cow 保留；
  - >128 格（zombie 129 格）单次 `checkDespawn` 必清；WATER_AMBIENT 的 cod 在 65 格必清、
    63 格不清（同时断言 cod 的 `despawnDistance == 64`）；
  - <=32 格（31 格）跑 200 次不清除且 `noActionTime` 归零；
  - 200 只 64 格外且 `noActionTime=700` 跑 1000 刻，断言清除数 >= 30（实测 139），
    同批 50 只 30 格内的对照组 **0 清除**；不锁定随机序列；
  - `World::tickEntities` 集成：129 格外的 mob 在 tick 前被清除并在同刻从
    `World::entities` 移除；
  - `noActionTime` 由 `serverAiStep` 推进：普通 mob 每刻 +1，`NoAI` 后冻结。
- **E-02**：`PersistenceRequired` / 骑乘（chicken 骑 cow）/ 拴绳在 208 格跑 1000 刻
  全部保留且 `noActionTime` 恒 0；同距离无豁免的对照 zombie 必须被清除。
- **E-03**：cow（动物）/ zombie（怪物）/ glow_squid（水生）/ zombified_piglin（下界）四类
  往返：坐标、朝向、生命、`PersistenceRequired`、`NoAI`、`LeftHanded`、
  `NoActionTime`、`CustomName`、UUID、头部朝向全部一致；骑乘树（cow + chicken 乘客）
  往返；`GeneralEntityData` 与 item 记录混排时顺序保持；
  未支持类型的 `createMob` 返回 `nullptr`、`decodeEntityNbt` 与
  `decodeEntityChunk` 返回 `Unsupported`、生物未知字段（`ArmorItems`）
  显式被拒。`tests/entity_codec_tests.cpp` 里原有的「Stage E-5 zombie 必须 Unsupported」
  旧断言已改为「zombie 解码为 Mob + 未建模实体仍 Unsupported」。
- **E-04**（`tests/world_chunk_manager_tests.cpp` 的 `testMobEntityStoreLifecycle`）：
  含 cow（带 passenger、`PersistenceRequired`/`NoAI`/`LeftHanded`/
  `NoActionTime`/生命/自定义名）与 zombie 的区块，经
  `snapshotChunkItemEntities -> patchEntitySequence -> encodeEntityChunk -> FakeEntityStore`
  撤票卸载写回 -> 重载，断言数量、全部属性、骑乘树与 jitter 随机序列不变；
  同时断言 `ArmorStand` 这类未支持实体仍让快照 `hasUnsupported`。
  该用例通过即证明 `managedChunkPersistenceState` 不再拒绝 Mob。
- **E-05**：使用 `assets/protocol775` 的 packet id 与序列化器注册表：
  - 逐条核对 `entity_data_serializers.tsv` 与 `EntityDataSerializer` 的 43 个 id/名称；
  - add_entity 严格解帧：entity id、**真实持久化 UUID**（并断言不等于旧的
    `offlineUuid("entity_"+id)`）、协议 type id、坐标/朝向，包体必须被完整消费；
  - set_entity_data：zombie 的生命值（Float）与 15 号生物标志（Byte = NoAI|LeftHanded）；
  - 额外为 cow 定义 7 个序列化器字段（Component / VillagerData / CowVariant / Quaternion /
    OptionalGlobalPos / ResolvableProfile / HumanoidArm），逐个字段严格解帧 26.1 编码；
  - rotate_head：改变头部朝向后按跟踪节奏发送一次，值为 `pack_degrees(90)`；无变化时不重复发送；
  - remove_entities：`discard` 后移除列表包含该实体 id。
  全程零 `ProtocolError`。

运行结果：

```bash
cmake --build build -j24                                # Release，零新增警告
cd build && ctest -R mob_spawning --output-on-failure   # 2/2 通过（mob_spawning_metadata + mob_spawning）
cd build && ctest --output-on-failure                   # 66/66 通过（约 39 s）
```

`mob_spawning` 已加入 `CMakeLists.txt` 的 foreach 测试名单并注入两个资产目录，
总数由 65 增至 **66**。

## 3. 明确没做的部分（含影响与 `// TODO` 位置）

1. **AI 完全未实现**（`src/entity/mob.cpp` 的 `Mob::serverAiStep`、`Mob::tick`）：
   sensing / targetSelector / goalSelector / navigation / moveControl / lookControl /
   jumpControl / `customServerAiStep` 均为 `// TODO(S-5)`。
   影响：生物不会走动、不会攻击、不会游泳上浮；只受重力/碰撞/流体/伤害与清除规则影响。
2. **逐品种 `DefaultAttributes`**（`Mob::Mob` 构造器 `// TODO(S-5)`）：
   全部品种沿用 LivingEntity 的通用 20 HP；Cow=10、Ghast=10 等原版数值未移植。
   影响：生命值/攻击力数值与 26.1 不一致；存档往返与清除规则不受影响。
3. **`finalizeSpawn` 的 `SpawnGroupData` 部分**（幼体概率、群系变体、蜘蛛/鸡骑士、
   难度装备）未实现（同处 `// TODO(S-5)`）。
4. **拴绳物理**：只保存/恢复 `Leashed` 布尔并据此豁免清除，没有绳的实体连接与
   `LeashFenceKnotEntity`（`Mob::isLeashed` 注释 + `// TODO(S-5)`）。
5. **掉落表 / 装备 / 属性 / Brain / 存档行位置**未持久化：编码器遇到非空主/副手装备会显式失败，
   解码器遇到白名单外字段会显式 `Unsupported`。影响：带装备的生物存档不会被静默降级，
   但**载入会失败**而不是部分恢复（S-5 扩展白名单后即可）。
6. **`NoActionTime` 在原版 26.1 `Mob.addAdditionalSaveData` 中并不存在**，
   本实现按 S-1 任务要求额外持久化它（原版读取存档时会忽略未知字段）。这是**已知偏差**，
   若要与原版逐字节一致应删除该字段（`src/entity/entity_codec_general.cpp` 的编码/解码处已注明）。
7. **粒子的两个序列化器**（`Particle` / `Particles`）显式抛
   `ProtocolError`：没有粒子注册表就无法编码 `ParticleOptions` 的附加字段
   （`// TODO(S-5)`）。
8. **`ResolvableProfile`** 只产生 Partial 形式（name/id + 空 properties + 无皮肤补丁）；
   GameProfile 形式与皮肤补丁未建模。
9. **未做真实 26.1 服务端差分**：E-01~E-05 全部是「源码对照 + C++ 回归」，不是原版等价证明；
   没有跑官方服务端对比实体 NBT 字节或协议帧。

## 4. 留给 S-2 / S-4 的接口

- **S-2（`SpawnPlacements` / `mobsAt`）**：
  `Mob::checkSpawnRules(World&, EntitySpawnReason)`（虚函数，逐品种覆盖）、
  `Mob::checkSpawnObstruction(World&)`、`Mob::getMaxSpawnClusterSize()`、
  `Mob::isMaxGroupSizeReached(int)`、`World::containsAnyLiquid(Aabb)`、
  `World::noCollision(Aabb)`、`World::entitiesIn(Aabb)`、
  `entitySpawnReasonIsSpawner` / `entitySpawnReasonIgnoresLightRequirements`、
  `supportedMobTypeIds()`（类型白名单，S-2 的谓词表应与它保持一致）。
- **S-3（生成期 `SPAWN`）**：`createMob(World&, typeId)`、
  `Mob::finalizeSpawn(World&, EntitySpawnReason)`、`EntitySpawnReason::ChunkGeneration`、
  `encodeEntityNbt`（worker 侧写 `nbt::Tag` 的现成编码器）。
- **S-4（运行期 `NaturalSpawner`）**：`Mob::checkDespawn`（已接入
  `World::tickEntities`）、`World::getNearestPlayer(Entity, maxDistance)`、
  `World::nonSpectatorPlayers()`、`World::spawnableChunkCount()`、
  `World::collectSpawningChunks()`、`mobCategorySettings(category)`；
  上限统计（`LocalMobCapCalculator`）需要在本类的
  `requiresCustomPersistence()` / `isPersistenceRequired()` 之上跳过持久化/骑乘/拴绳生物
  （S-1 只交付了 despawn 豁免，未接入上限计数）。


---

# 生物生成 S-2 实施记录（SpawnPlacements 与 mobsAt 判定层）

> **状态**：S-2 已实现。本文只描述 **当前已实现边界**；S-3 及以后的目标不写成已完成。
> **依据**：只读 26.1 Java 源码 /home/zhddsj/cpp/net/minecraft、导出数据包 assets/worldgen26_1。
> **结论分级**（同 AGENTS.md 第 2 节最后一条）：
> - 「源码对照」= 逐方法/逐公式对照 26.1 Java 源码，但未与原版服务端做运行时差分；
> - 「C++ 回归」= 由 mob_spawning_placement CTest 硬断言覆盖；
> - 「未做差分」= 没有跑过真实 26.1 服务端对照，**不能**声称原版等价。

## 1. S-2 交付边界一览

| 子项 | 交付 | 覆盖级别 |
|---|---|---|
| 1. SpawnPlacementType 与位置判定 | include/redstone/worldgen/spawn_placement.hpp + src/worldgen/spawn_placement.cpp | 源码对照 + C++ 回归（P-01） |
| 2. isValidEmptySpawnBlock / isValidSpawn | 同上（默认规则 + Blocks.java 逐项覆盖 + isBlockDangerous + isBurningBlock） | 源码对照 + C++ 回归（P-01/P-02） |
| 3. 光照规则 | Monster.isDarkEnoughToSpawn / checkMonsterSpawnRules / checkAnyLightMonsterSpawnRules / checkSurfaceMonstersSpawnRules | 源码对照 + C++ 回归（P-03） |
| 4. 结构运行期查询 | worldgen/structure.hpp 的 ChunkStructureData + structureAt / structureWithPieceAt | 源码对照 + C++ 回归（P-07） |
| 5. mobsAt 三级回退 | include/redstone/worldgen/mobs_at.hpp + src/worldgen/mobs_at.cpp | 源码对照 + C++ 回归（P-07） |
| 6. WeightedList 抽样语义 | WeightedSpawnList（总权重 0 == 空表）+ MISC->PIG 构造器替换 | 源码对照 + C++ 回归（P-07） |
| 7. SpawnPlacements 注册表 | 55 条与 S-1 白名单一一对应的真实谓词（无 placeholder 条目） | 源码对照 + C++ 回归（注册表一致性断言） |
| 8. 测试 | tests/mob_spawning_placement_tests.cpp（CTest 目标 mob_spawning_placement） | C++ 回归 |

仿真语义零改动：本阶段没有改任何方块/流体/光照/红石/实体更新顺序，只新增只读查询与判定函数。
唯一的既有代码语义变化是 noise_router 解析阶段补上了 26.1 的 MISC->PIG 替换（S-0 遗留 TODO），
以及 World 新增三个可显式设置的状态位（见 2.2）。

## 2. 逐项实现说明

### 2.1 SpawnPlacementType 与 isValidSpawn / isValidEmptySpawnBlock（子项 1~2）

文件：include/redstone/worldgen/spawn_placement.hpp、src/worldgen/spawn_placement.cpp。

**SpawnPlacementType**（SpawnPlacementType.java / SpawnPlacementTypes.java）：

| 取值 | 26.1 判定 | C++ 实现要点 |
|---|---|---|
| NO_RESTRICTIONS | true | 恒真，连世界边界都不检查（与原版 lambda 一致） |
| IN_WATER | getFluidState(pos).is(WATER) && !above.isRedstoneConductor | 用 spawnFluidStateAt（含含水宿主）+ 既有 isRedstoneConductor |
| IN_LAVA | getFluidState(pos).is(LAVA) | 同上 |
| ON_GROUND | below.isValidSpawn && 空位(pos) && 空位(above) | 见下 |

- 世界边界：WorldBorder.isWithinBounds，默认中心 (0,0)、尺寸 59999968 -> 左闭右开 [-29999984, 29999984)。
  自定义世界边界未建模（World 没有 border 状态），函数注释已注明。
- spawnFluidStateAt：在既有 fluidStateOf 之上补 26.1 SimpleWaterloggedBlock 分支（waterlogged=true 返回水源），
  既有 fluidStateOf 的含水分支仍是 TODO(F-5)，本阶段不改它以免影响流体计划刻语义。
- adjustSpawnPosition：只有 ON_GROUND 有实现，BlockState.isPathfindable(PathComputationType.LAND)
  的默认实现是 !blocksMotion()，这里直接用既有 stateBlocksMotion(state)。
- isValidEmptySpawnBlock 严格按 NaturalSpawner.java:360-367 的四步顺序：
  满碰撞 -> isSignalSource -> 非空流体 -> PREVENT_MOB_SPAWNING_INSIDE 标签 -> !isBlockDangerous。
  - 满碰撞用 isCollisionShapeFullBlock：schema 状态走编译期 stateCollisionKindId（FullCube），
    MOVING_PISTON 走位置敏感动态形状（与 BlockStateBase.isCollisionShapeFullBlock 同语义）。
  - isSignalSource：26.1 的 BlockBehaviour.isSignalSource 有 17 处覆写（压力板、按钮、阳光探测器、
    探测铁轨、中继器/比较器、唱片机、讲台、拉杆、避雷针、观察者、红石块、红石火把、红石线、
    幽匿感测体、标靶、陷阱箱、绊线钩）。既有 isRedstoneSignalSource 覆盖 14 种，
    因此 spawn 侧补了一个 isSignalSourceForSpawning：额外认 JUKEBOX / LIGHTNING_ROD /
    SCULK_SENSOR，并让红石线无条件为真（既有函数受 wireShouldSignal 调试开关影响，
    而 26.1 的 RedStoneWireBlock.isSignalSource 恒为 true）。P-02 对这三点有硬断言。
  - 标签查询优先 World::hasBlockTag（数据包可重载），未命中回退 blockHasTag 编译期内置快照。
- stateIsValidSpawn（对应 BlockStateBase.isValidSpawn）：
  - 默认规则：faceSturdy(world,pos,state,UP) && lightPropertiesOf(state).emission < 14；
  - Blocks.never：BEDROCK、GLASS、MOVING_PISTON、BARRIER、CHORUS_FLOWER、SCAFFOLDING、
    TINTED_GLASS、16 色染色玻璃、8 种铜格栅、全部 21 种活板门（含 IRON_TRAPDOOR 与铜活板门）；
  - Blocks.always：SOUL_SAND、CARVED_PUMPKIN、JACK_O_LANTERN、REDSTONE_LAMP、MUD；
  - ICE / FROSTED_ICE 只允许 polar_bear；MAGMA_BLOCK 只允许 fireImmune；
  - 全部树叶（block.isLeaves()）只允许 ocelot / parrot（见 3.1 的修正说明）。
- isBurningBlock（NodeEvaluator.java:99-105）：FIRE 标签（fire/soul_fire）、LAVA、MAGMA_BLOCK、
  点燃的营火（CAMPFIRE/SOUL_CAMPFIRE 且 lit=true）、LAVA_CAULDRON。
- entityTypeIsBlockDangerous（EntityType.java:1409-1416）：immuneTo 命中返回 false
  （用 S-0 的 EntityType::isImmuneToBlock）；否则 !fireImmune && isBurningBlock 或
  wither_rose / sweet_berry_bush / cactus / powder_snow。

### 2.2 光照规则（子项 3）

- isDarkEnoughToSpawn 逐行对照 Monster.java:86-99：
  1. getBrightness(SKY,pos) > nextInt(32) -> 拒绝；
  2. monsterSpawnBlockLightLimit < 15 且 getBrightness(BLOCK,pos) > limit -> 拒绝；
  3. brightness = isThundering() ? getMaxLocalRawBrightness(pos, 10) : getMaxLocalRawBrightness(pos)，
     与 monsterSpawnLightTest().sample(random) 比较。
- 亮度读取：skyBrightness/blockBrightness 缺失光照数据时按 0 处理（原版未照明区块读到 0），
  绝不合成另一层；maxLocalRawBrightness 复用 S-0 实现。
- **天气**：26.1 天气系统（降雨/雷暴）尚未实现，World 新增 `thundering` 状态位（默认 false），
  雷暴分支读取它。没有任何「假装天气在跑」的代码：谓词行为与状态位严格一致，
  天气系统落地后只需驱动该状态位。
- **Sea level**：World 新增 `seaLevel`（默认 63），对应 LevelReader.getSeaLevel()。
  真实值来自 NoiseGeneratorSettings.seaLevel，TODO(S-3) 由 server_worlds 接线。
- **沼泽史莱姆概率**：World 新增 `surfaceSlimeSpawnChance`（默认 0.5 = 满月），对应
  EnvironmentAttributes.SURFACE_SLIME_SPAWN_CHANCE（26.1 由月相时间线调制为
  MOON_BRIGHTNESS_PER_PHASE * 0.5，即 0.0..0.5）。TODO(S-5) 月相/时间线未实现。
- checkMonsterSpawnRules / checkAnyLightMonsterSpawnRules / checkSurfaceMonstersSpawnRules
  与 Monster.java:101-119 一一对应（含 PEACEFUL 与 isSpawner/ignoresLightRequirements 分支）。
- canSeeSky = getBrightness(SKY,pos) >= 15；canSeeSkyFromBelowWater 按 LevelReader.java:90-107
  逐格向下扫描（光衰减 > 0 且非液体则失败）。

### 2.3 结构运行期查询与 mobsAt（子项 4~6）

- **ChunkStructureData 提升为公共类型**（worldgen/structure.hpp）：
  原先匿名在 src/worldgen/noise_chunk_generator.cpp 的 `struct ChunkStructureData { starts; references; }`
  现在是 worldgen::ChunkStructureData；BaseChunk::structureStartsRaw() 的 opaque 缓存不变，
  Proto -> World 晋升仍是一次 cloneChunkStructureDataRaw 深拷贝，没有第二份几何、没有镜像表。
  新增写入入口 chunkStructureData / findChunkStructureData / setStructureStart /
  addStructureReference（对应 ChunkAccess.getStartForStructure / setStartForStructure /
  addReferenceForStructure），供结构生成与测试夹具共用。
- **structureAt / structureWithPieceAt**（mobs_at.cpp）对应 StructureManager.getStructureAt /
  getStructureWithPieceAt：以 pos 所在区块的 references 为入口，在被引用区块的 starts 里匹配
  并集包围盒（StructureStart::calculateBoundingBox，含 terrainAdjustment 的 +12 inflate）
  或任一 piece 包围盒。返回 StructureStart 副本（区块可能随后卸载，裸指针不安全）。
- **structureSpawnOverrideAt** 对应 ChunkGenerator.getMobsAt 的结构部分：按 references 的
  结构 ID（std::map 有序，保证确定性）查 StructureSpawnSettings::overrideFor(category)，
  再按 override->boundingBox（piece / full）匹配。nullptr == 无覆盖 == 回退群系。
- **isInNetherFortressBounds** 对应 NaturalSpawner.java:337-345：MONSTER + 脚下方块为
  minecraft:nether_bricks + structureAt(pos, "minecraft:fortress") 有效。
- **fortressEnemies()** 是 NetherFortressStructure.FORTRESS_ENEMIES 的硬编码表
  （blaze 2..3 w10 / zombified_piglin 4..4 w5 / wither_skeleton 5..5 w8 / skeleton 5..5 w2 /
  magma_cube 4..4 w3）。
- **mobsAt** 三级顺序与 NaturalSpawner.mobsAt 完全一致：要塞特判 -> 结构覆盖 -> 群系表。
  biome 参数为空时用 World::getBiome(pos)（3D 抖动，S-0 已接）。返回 WeightedSpawnList；
  空表表示禁刷（ancient_city / trial_chambers 的显式空覆盖），回退已在函数内部完成。
  群系不在注册表中时返回空表（原版会 fail-fast 崩溃；这里取保守的禁刷结果，绝不伪造表）。
- **WeightedSpawnList** 对应 WeightedList：totalWeight = 所有条目权重之和；totalWeight == 0
  即 isEmpty（即使 entries 非空），getRandom 返回 nullopt（绝不除以 0）；否则
  selection = random.nextInt(totalWeight) 后按权重累减定位。contains 按 26.1 SpawnerData
  record 的 type/minCount/maxCount 三字段比较。
- **MISC -> PIG**：26.1 MobSpawnSettings.SpawnerData 构造器会把 MISC 类别实体替换成 PIG。
  该替换在 noise_router.cpp 的 parseMobSpawnerData 中完成（解析期，与 Java 构造器时机一致），
  S-0 文档里的 TODO 已关闭。

### 2.4 SpawnPlacements 注册表（子项 7）

- 55 条注册项与 S-1 的 supportedMobTypeIds() 一一对应（测试用双向集合断言 + 条目数断言）。
- 逐品种谓词全部真实移植，没有任何 placeholder 条目；未注册类型按原版返回
  NO_RESTRICTIONS / MOTION_BLOCKING_NO_LEAVES / 规则 true。
- 谓词清单（源码对照对象）：
  - Animal / MushroomCow / Armadillo / Camel / Frog / Goat / Wolf / Rabbit / Fox / Parrot /
    PolarBear / Turtle：脚下方块标签 + rawBrightness > 8（MushroomCow 用 mooshrooms_spawnable_on）；
    Turtle 额外要求 y < seaLevel + 4 且脚下 sand；PolarBear 在
    polar_bears_spawn_on_alternate_blocks 群系改用 alternate 标签。
  - WaterAnimal / AgeableWaterCreature（cod/salmon/pufferfish/dolphin/squid）：seaLevel-13..seaLevel
    + 脚下水 + 上方 water 方块；Nautilus 用 seaLevel-25..seaLevel-5。
  - Axolotl（axolotls_spawnable_on）、GlowSquid（y <= seaLevel-33 + rawBrightness 0 + 水）、
    Guardian（1/20 或看不到天空 + 非和平 + 水）、Drowned（水 + 怪物光照 + 15/40 概率分支）。
  - Bat（WORLD_SURFACE 以下 + 1/2 + nextInt(4) 光照 + bats_spawnable_on + Mob 基线）。
  - Slime（非和平；沼泽 50<y<70 的 surfaceSlimeSpawnChance 与 nextInt(8) 光照；史莱姆区块 y<40）。
  - Ghast（1/20）、MagmaCube（仅非和平）、Strider（岩浆面上方为空气）、
    Piglin/Hoglin/ZombifiedPiglin（禁下界疣块，后两者含非和平）。
  - Monster 系列：zombie/skeleton/spider/creeper/enderman/witch/wither_skeleton/zombie_villager/
    zombie_horse/bogged；blaze/zoglin 类走 checkAnyLight；husk/parched 走 checkSurfaceMonsters；
    pillager 走 PatrollingMonster（方块光 > 8 拒绝）；stray 走「粉雪柱之上可露天」。
  - Ocelot（nextInt(3) != 0）与 Parrot 的 heightmap 是 MOTION_BLOCKING，其余 NO_LEAVES。
- spawnClusterSize 对应 Mob.getMaxSpawnClusterSize：默认 4；Ghast/Pillager/HappyGhast = 1、
  马/驴/羊驼 = 6、鱼/狼 = 8（P-06 用它断言 Ghast 簇上限 1）。
- 调用边界：Mob::checkSpawnRules 仍是 S-1 的「恒 true」默认；S-2 的谓词通过
  SpawnPlacements::checkSpawnRules 调用，S-4 应在创建 Mob 前用它判定（与 NaturalSpawner
  调用顺序一致），不要塞进 Mob 虚函数以免同一判定跑两遍。

### 2.5 测试（子项 8）

文件：tests/mob_spawning_placement_tests.cpp（CTest 目标 mob_spawning_placement，参数
assets/worldgen26_1）。夹具全部是内存微型世界 + 可控持久化光照（LightMap 按 Anvil 半字节格式
写入 PersistedChunkLight，经 World::setChunkPersistedLight 生效），不伪造合成亮度。
断言与 docs/spawn/mob_spawning_testing_plan.md 2.3 节逐条对应，另外每条用例都同时包含正例与反例。

## 3. 与测试规划的差异（以源码为准的修正）

1. **树叶不是「一律拒绝」**。测试规划 P-01 写「树叶拒绝」，但 26.1 的 Blocks.leavesProperties
   与 CHERRY_LEAVES / PALE_OAK_LEAVES 的显式覆盖都是 Blocks::ocelotOrParrot：
   即**全部树叶**只允许 ocelot / parrot，其它生物拒绝。本实现按源码登记全部树叶，
   P-02 用 fox/ocelot 的免疫与危险判定交叉验证。
2. **FIREFLY_BUSH 没有显式 isValidSpawn 覆盖**。它在 26.1 靠 noCollision 让默认规则
   （isFaceSturdy(UP)）返回 false；本实现不额外特判，行为等价（isValidSpawn 返回 false）。
3. **雷暴分支**：26.1 的 isThundering 来自天气系统，本仓库尚未实现。World 新增可显式设置的
   thundering 状态位（默认 false），谓词直接读取它；P-03 用「开启后大样本必有一次通过」断言分支
   真实存在，没有把雷暴写成恒 true/false 的两套代码。
4. **沼泽史莱姆概率**：26.1 走 EnvironmentAttributes.SURFACE_SLIME_SPAWN_CHANCE（月相时间线，
   0.0..0.5）。本仓库没有环境属性/时间线，World 保存可配置的 surfaceSlimeSpawnChance
   （默认 0.5 = 满月）；P-05 分别验证 1.0 恒过、0.0 恒拒、y=50/70 边界，没有硬编码常量。
5. **Ghast 簇上限**：Mob.getMaxSpawnClusterSize 在 S-1 是统一 4；S-2 新增 spawnClusterSize
   映射 26.1 的覆写值（Ghast/Pillager = 1、马 6、鱼/狼 8），P-06 硬断言 1。
6. **要塞数据包表与 FORTRESS_ENEMIES 权重恰好一致**：26.1 fortress spawn_overrides 的
   5 条条目与 FORTRESS_ENEMIES 的 min/max/weight 完全相同，因此「要塞特判是否生效」不能靠
   表内容区分。P-07 用「两段 piece 的并集包围盒」构造只命中 full 包围盒、不命中任何 piece 的坐标：
   有下界砖时返回 FORTRESS_ENEMIES（含 blaze），无下界砖时回退 nether_wastes（含 ghast、无 blaze），
   从而真正区分两条路径。
7. **海平面与世界边界**：seaLevel 与默认世界边界（±29999984）由 World 状态提供；
   自定义世界边界与 dimension_type JSON 仍未建模（见 4）。
8. 测试规划把 P-01~P-07 归入 mob_spawning 目标；本实现按任务要求拆成独立目标
   mob_spawning_placement，便于单点定位。mob_spawning（S-1 的 E-01..E-05）保持不变。

## 4. 明确没做的部分（含影响与 TODO 位置）

1. **天气系统**（降雨/雷暴强度、skyDarken 随时间推进）：World::thundering 只能由调用方设置。
   影响：雷暴刷怪分支默认走 false；P-03 只能验证状态位接通。位置：include/redstone/engine.hpp
   的 thundering 注释与 src/worldgen/spawn_placement.cpp 的 isDarkEnoughToSpawn。
2. **月相/时间线**（Timelines.MOON 调制 SURFACE_SLIME_SPAWN_CHANCE）：World 只保存当前概率。
   影响：沼泽地表史莱姆的「按月相变化」不会自动发生。位置：engine.hpp 的
   surfaceSlimeSpawnChance 注释。
3. **NoiseGeneratorSettings.seaLevel -> World::seaLevel 的接线**：TODO(S-3)，
   默认 63 只对内置主世界维度成立（下界/末地的 sea level 语义需随维度设置）。
   位置：engine.hpp 的 seaLevel 注释。
4. **dimension_type JSON 解析**（monster_spawn_light_level / monster_spawn_block_light_limit）：
   仍是 S-0 的缺口，自定义维度必须显式构造 MonsterSettings。
5. **自定义世界边界**：isWithinWorldBorder 使用内置默认边界常量，World 没有 border 状态。
   影响：数据包/命令设置的世界边界不会生效。位置：spawn_placement.cpp 的 isWithinWorldBorder。
6. **结构管理器未建模的部分**：
   - startsForStructure 只按「本区块 references 指向的区块」查找，没有实现
     fillStartsForStructure 的 SectionPos 变体与 structureCheck 的磁盘校验；
   - 未实现 StructureCheck / ChunkStatus.STRUCTURE_STARTS 的按需生成（结构缺失时直接按
     「无结构」处理，不会现生成结构再判定）；
   - hasAnyStructureAt / checkStructurePresence 等其它 StructureManager 接口未移植。
   影响：S-4 只能看到已经生成并保存下来的结构；S-3 必须在结构生成之后调用 mobsAt。
7. **PotentialCalculator / LocalMobCapCalculator / SpawnState**：属于 S-4，未在本阶段实现；
   mobsAt 只负责返回权重表。
8. **Mob.checkSpawnRules 虚函数未与 SpawnPlacements 合并**：S-1 的默认 true 保持不变，
   由 S-4 在创建 Mob 之前调用 SpawnPlacements（与 NaturalSpawner 一致）。
   影响：直接 createMob 然后调用 checkSpawnRules 不会应用逐品种谓词。
9. **生物群系标签的 registries 为空分支**：SpawnRule 的 registries 参数可为 nullptr
   （例如只拿到 World 的调用点）；此时 Slime 的沼泽分支、PolarBear 的 alternate 分支、
   TropicalFish 的任意高度分支按「不属于该标签」处理，各分支处已注明。S-4 必须传入
   WorldgenRegistries 才能得到完整语义。
10. **未做真实 26.1 服务端差分**：S-2 的所有结论都是「源码对照 + C++ 回归」，不是原版等价证明；
    没有跑官方服务端对比刷怪结果。

## 5. 留给 S-3 / S-4 的接口

- **S-3（区块生成期 SPAWN）**：
  - SpawnPlacements::instance().placementType(type) / heightmapType(type)（
    getTopNonCollidingPos 需要 heightmap 类型）；
  - adjustSpawnPosition(world, pos, type)；
  - isSpawnPositionOk(world, pos, type)、spawnCheckSpawnRules(type, world, registries,
    EntitySpawnReason::ChunkGeneration, pos, random)；
  - spawnHeightmapType(type)；
  - isSlimeChunk(worldSeed, chunkX, chunkZ)；
  - World::height(HeightmapType, x, z)（对应 getHeight）、World::seaLevel；
  - worldgen::chunkStructureData(chunk) / setStructureStart / addStructureReference（结构生成写入）。
- **S-4（运行期 NaturalSpawner）**：
  - mobsAt(world, registries, category, pos, biome)、WeightedSpawnList::getRandom；
  - structureAt / structureWithPieceAt / isInNetherFortressBounds / fortressEnemies；
  - isDarkEnoughToSpawn、checkMonsterSpawnRules 等谓词（SpawnState 的额外测试之外还可用）；
  - spawnClusterSize(type)（单点位簇上限）、SpawnPlacements::checkSpawnRules、
    isSpawnPositionOk；
  - World::thundering / seaLevel / surfaceSlimeSpawnChance / skyDarken；
  - 结构查询只读已生成区块：S-4 应在 EntityTicking 区块上调用，且不要缓存 StructureStart 指针。
- **S-5（未来）**：谓词表已经 100% 覆盖 55 种白名单，没有 placeholder 需要补齐；
  仍需补的是天气/月相/世界边界/结构按需生成这些「上游状态系统」。

## 6. 验证

```bash
cmake --build build -j8                                   # Release，零新增警告
./build/mob_spawning_placement_tests assets/worldgen26_1  # P-01..P-07，< 0.3 s
cd build && ctest --output-on-failure                     # 67/67 通过（约 40 s）
```

结果：mob_spawning_placement 已加入 CMakeLists.txt 的测试名列表并注入 assets/worldgen26_1；
测试总数由 66 增至 67。本阶段没有改 PLAN.md 与 task/TASKS.md。


---

# 生物生成 S-3 实施记录（区块生成期 SPAWN 阶段）

> **状态**：S-3 已实现。**默认配置在 S-3b 更新后已恢复异步光照**
> （`asyncWorldGenLight = true`），`SPAWN` 阶段通过 `WorldGenRegion::lightAt` 的零开销垂直
> 天空柱亮度估算获取天空光（露天/短草=15、薄树叶>8、石顶洞穴=0、`!skyLightEnabled`=0），
> 不阻塞等待 `LightService` 即可正常产出 CREATURE；`--sync-worldgen-light` / `--sync-light`
> （`asyncWorldGenLight = false`）仍保留生成期同步内联算光。
> 本文只描述 **当前已实现边界**；S-4 及以后的目标不写成已完成。
> **依据**：只读 26.1 Java 源码 /home/zhddsj/cpp/net/minecraft、导出数据包
> assets/worldgen26_1。
> **结论分级**（同 AGENTS.md 第 2 节最后一条）：
> - 「源码对照」= 逐方法/逐公式对照 26.1 Java 源码，但未与原版服务端做运行时差分；
> - 「C++ 回归」= 由 worldgen_spawn_stage / chunk_generation / worldgen_scheduler /
>   world_chunk_manager CTest 断言覆盖；
> - 「未做差分」= 没有跑过真实 26.1 服务端对照，**不能**声称原版等价。

## 1. S-3 交付边界一览

| 子项 | 交付 | 覆盖级别 |
|---|---|---|
| 1. SpawnContext 主线程开关 | ChunkGenerator::setSpawnContext/spawnContext（原子打包），server_worlds 用 gameRules.spawnMobs + DimensionTypeSpec::hasCeiling 注入 | 源码对照 + C++ 回归（G-01） |
| 2. WorldGenRegion 生成期能力 | addFreshEntity / getBiome（BiomeManager 3D 抖动）/ getTopNonCollidingPos / noCollision / containsAnyLiquid / 区域光照读取 | 源码对照 + C++ 回归（G-01/G-03） |
| 3. NoiseBasedChunkGenerator::spawnOriginalMobs | disableMobGeneration / spawnMobs 门控、(minBlockX, maxY, minBlockZ) 群系取点、setDecorationSeed | 源码对照 + C++ 回归（G-01/G-02） |
| 4. NaturalSpawner::spawnMobsForChunkGeneration | 权重抽样、count、4 次尝试与漂移（含 Java continue 语义）、坐标夹紧、CHUNK_GENERATION 规则、finalizeSpawn、UUID、NBT 编码 | 源码对照 + C++ 回归（G-02/G-04） |
| 5. 生成期谓词层 | SpawnPlacements 注册表新增 regionRule/spawnableTag；checkSpawnRulesInRegion / isSpawnPositionOkInRegion / adjustSpawnPositionInRegion | 源码对照 + C++ 回归（G-02/G-03） |
| 6. 主线程物化 | World::installGeneratedProtoChunk 读取 outEntities 并 decodeEntityNbt；WorldChunkManager::installLoaded 合并 loaded.entities 与 entityRecords | 源码对照 + C++ 回归（G-05） |
| 7. 测试 | tests/worldgen_spawn_stage_tests.cpp（CTest worldgen_spawn_stage） | C++ 回归（G-01~G-05） |
| 8. 文档 | 本节 | — |

## 2. 逐项实现说明

### 2.1 SpawnContext：生成期开关由主线程显式提供（子项 1）

include/redstone/worldgen/chunk_generator.hpp：

```cpp
struct SpawnContext {
  bool spawnMobs = true;    // GameRules.SPAWN_MOBS（minecraft:spawn_mobs）
  bool hasCeiling = false;  // DimensionType.hasCeiling()
  int seaLevel = 63;        // LevelReader.getSeaLevel()（NoiseGeneratorSettings.seaLevel）
};
```

- ChunkGenerator::setSpawnContext 把两个 bool 打包进一个 std::atomic<std::uint32_t>，
  spawnContext() 读取快照并把 seaLevel()（虚函数，NoiseBasedChunkGenerator 覆盖为
  settings.seaLevel）填进快照。worker 只在 Spawn 阶段读取一次，绝无全局变量。
- executeChunkGenerationStep 在 case Spawn 里先 region.setSpawnContext(generator.spawnContext())
  再调用生成器；WorldGenRegion::seaLevel() 供 Turtle 等海平面谓词使用。
- 主线程注入点：src/server_worlds.cpp 创建生成器后立即
  generator->setSpawnContext({gameRules.spawnMobs, stem.type.hasCeiling, ...})。
  **未注入时**默认 spawnMobs=true / hasCeiling=false（S-2 之前没有生成器实现
  spawnOriginalMobs，行为不变）。
- disableMobGeneration 来自 NoiseGeneratorSettings（26.1 NoiseBasedChunkGenerator.java:491），
  不进入 SpawnContext。

### 2.2 WorldGenRegion 生成期能力（子项 2）

include/redstone/worldgen/chunk_generator.hpp + src/worldgen/chunk_generator.cpp：

| 接口 | 26.1 对照 | 要点 |
|---|---|---|
| addFreshEntity(nbt::Tag, std::string*) | WorldGenRegion.addFreshEntity | 只接受 TAG_Compound、已注册 id、有限 Pos[3]、UUID IntArray[4] 非零；(x,z) 必须落在**中心区块**，y 必须在建造高度内；只 push_back 到中心 ProtoChunk::entities()，**不触碰 World**。拒绝时返回 false 并带出原因 |
| getBiome(Pos) | LevelReader.getBiome -> BiomeManager.getBiome | 每次调用构造 BiomeManager(obfuscateSeed(seed))，reader 走区域 quart 群系（getNoiseBiome，要求 Biomes 状态）。**不是** Quart 直查：与 getNoiseBiome(QuartPos.fromBlock(pos)) 结果可以不同 |
| getTopNonCollidingPos(type,x,z) | NaturalSpawner.getTopNonCollidingPos | getHeight(SpawnPlacements.getHeightmapType(type), x, z) + 1（本仓库 getHeight 返回 highestTaken，原版此处要 firstAvailable）；hasCeiling 时先向下扫到第一个空气、再向下穿过空气到第一个实心；最后 adjustSpawnPositionInRegion |
| noCollision(Aabb) | CollisionGetter.noBlockCollision + BlockCollisions | 与 World::noCollision 相同的 ±1 格外壳与静态 collisionShape；生成期不存在 MOVING_PISTON，因此没有动态形状分支；**不查实体**（原版 WorldGenRegion.getEntities() 恒空） |
| containsAnyLiquid(Aabb) | LevelReader.containsAnyLiquid | floor(min)..ceil(max) 逐格取流体，等价 Mob.checkSpawnObstruction 的一半 |
| skyBrightness / blockBrightness / maxLocalRawBrightness | Level.getBrightness / getMaxLocalRawBrightness | 优先读中心区块 `isLightCorrect()` 区段持久化光照层或 `PrecomputedChunkLight`；均未就绪时（默认 `asyncWorldGenLight=true`）方块光返回 0，天空光在 `!skyLightEnabled` 返回 0，否则用 `WorldSurface` 高度图与垂直方块光学衰减（`LightOpticalTable`/`lightPropertiesOf`）零开销估算天空柱亮度。`hasLightData()` 仍表示是否持有完整生成期光照 |

### 2.3 NoiseBasedChunkGenerator::spawnOriginalMobs（子项 3）

src/worldgen/noise_chunk_generator.cpp，逐行对照 NoiseBasedChunkGenerator.java:490-498：

1. settings_.disableMobGeneration 为真 -> 返回；
2. spawnContext().spawnMobs 为假 -> 返回（26.1 在 spawnMobsForChunkGeneration 内检查同一规则）；
3. 群系取点 region.getBiome(Pos{minBlockX, region.maxY(), minBlockZ})，
   经 WorldgenRegistries::findBiomeSpawnSettings 取表；未知群系显式记录并禁刷（fail-closed）；
4. WorldgenRandom::legacy(0) + worldgen_random::setDecorationSeed(random, worldSeed, minBlockX, minBlockZ)。
   setDecorationSeed 内部先 setSeed(worldSeed) 再按 (minBlockX, minBlockZ) 派生，
   因此初始种子不影响结果：同一 (worldSeed, chunkX, chunkZ) **完全可复现**（G-02 稳定性断言）。
5. 调用 spawnMobsForChunkGeneration(region, &registries_, *settings, center, random, spawnMobs)。

### 2.4 NaturalSpawner::spawnMobsForChunkGeneration（子项 4）

新文件 include/redstone/worldgen/natural_spawner.hpp、src/worldgen/natural_spawner.cpp
（S-4 会在同一模块上扩展运行期实现）。严格对照 NaturalSpawner.java:369-449：

- while (random.nextFloat() < settings.creatureSpawnProbability)；
- 从 settings.spawns(MobCategory::Creature) 经 WeightedSpawnList 加权抽样
  （总权重 0 == 空表，S-2 语义）；
- count = minCount + random.nextInt(1 + maxCount - minCount)；
- 初始 x/z 在区块内；每只最多 4 次尝试：
  - getTopNonCollidingPos -> canSummon + isSpawnPositionOkInRegion；
  - fx = clamp(x, xo + width, xo + 16 - width)、fz 同理；
  - noCollision(spawnAabb(fx, y, fz))、checkSpawnRulesInRegion(CHUNK_GENERATION)；
    任一失败 -> **continue 跳过尾部漂移**（Java continue 语义，逐字保留）；
  - 创建本地 Mob（createMob(typeId)，不依赖 World）、snapTo(fx, y, fz, random*360, 0)；
  - PathfinderMob.checkSpawnRules 的区域等价（Animal.getWalkTargetValue）+
    checkSpawnObstruction 的区域等价（!containsAnyLiquid(boundingBox)）；
  - finalizeSpawn(ruleRandom, ChunkGeneration)、分配 UUID、encodeEntityNbt -> addFreshEntity；
  - 循环体末尾按源码漂移：x += nextInt(5)-nextInt(5)，随后 z 漂移 +
    「越界就从 startX/startZ 重抖」的 for 循环（update 表达式重抖 z）。
- **两条随机流**：几何循环用 worldgen::RandomSource（WorldgenRandom），谓词/终结用
  redstone::Random（种子来自 random.nextLong()）。原版谓词读 level.getRandom()
  （区块级 RandomState fork），本仓库没有该 fork；这是**允许的随机序列差异**，
  几何与概率规则不变。
- 未注册/未支持的刷怪类型：显式 stderr 记录（每进程最多 8 行）并跳过，绝不生成占位实体。

### 2.5 生成期谓词层（子项 5）

SpawnPlacements 的 55 条注册项新增两个字段：SpawnRegionRule regionRule +
std::string_view spawnableTag。26.1 CREATURE 表可达的谓词全部登记为真实形态：

| 形态 | 26.1 对照 | 生成期实现 |
|---|---|---|
| TagAndBrightness | Animal.checkAnimalSpawnRules 及 Armadillo/Camel/Fox/Frog/Goat/Parrot/Rabbit/Wolf 的逐品种版本 | 脚下标签（编译期 26.1 BlockTags 快照）&& maxLocalRawBrightness(pos, 0) > 8 |
| PolarBear | PolarBear | 先查 #minecraft:polar_bears_spawn_on_alternate_blocks 群系标签（registries），否则回退 Animal |
| Turtle | Turtle | y < seaLevel + 4 && 脚下 minecraft:sand && 亮度 |
| Strider | Strider | 向上穿过岩浆后必须为空气 |
| Ocelot | Ocelot | random.nextInt(3) != 0 |
| Unavailable | 依赖 World 运行期状态（难度/光照引擎/结构管理器/数据包标签）的谓词 | **显式拒绝**（fail-closed），26.1 自带资产不会走到这里 |

isSpawnPositionOkInRegion / adjustSpawnPositionInRegion 与 World 版本逐分支同构，
只把数据源换成区域读取；stateIsValidSpawn 的逐方块表被抽成共用的
explicitIsValidSpawn(state, type)，两条路径共用同一份 26.1 列表（不复制第二份）。

### 2.6 主线程物化（子项 6）

**World::installGeneratedProtoChunk**（src/engine/chunk_storage.cpp）：

1. 晋升前读取 holder->protoShared()->entities()，由 decodeGeneratedEntityTags 做结构校验
   （compound / UUID 非零 / 区内不重复 / 不与 World::hasEntityUuid 冲突）并
   decodeEntityNbt 物化；失败 -> stderr 明确报错并返回 false（不安装半成品区块）；
2. promoteProtoToWorld 安装区块；
3. 安装完成后 entity_codec::addEntityTreeToWorld 注册整棵骑乘树，对应 26.1
   ChunkStatusTasks.postLoadProtoChunk -> ServerLevel.addWorldGenChunkEntities。

**WorldChunkManager::installLoaded**（src/world_chunk_manager/residency_persistence.cpp）：
删除旧的「!loaded.entities.empty() 一律拒绝」，改为把生成期标签**合并**进
loaded.entityRecords（结构校验后），随后与磁盘实体走同一条主线程 decodeEntityNbt 路径；
重复 UUID 由既有检查显式拒绝（不丢任何一侧）。entityRecords 路径本身未改动。

实体注册后即可走 S-1 的 World::snapshotChunkItemEntities -> 卸载写 entities/*.mca ->
重载恢复（G-05）。

### 2.7 测试（子项 7）

tests/worldgen_spawn_stage_tests.cpp（CTest worldgen_spawn_stage，参数
assets/worldgen26_1 + scratch 目录）：

- **G-01**：disableMobGeneration=true 与 spawnMobs=false 各生成 4 个区块 -> entities() 恒空；
  默认 **async 光照**（`asyncWorldGenLight=true`）下 8x8 区块不计算完整光照（`precomputedLight()==null`、
  `chunkGenerationSpawnWithoutLightCount()==64`），但通过天空柱亮度估算正常产出 CREATURE（`entities > 0`）；
  显式 `--sync-worldgen-light`（`asyncWorldGenLight=false`）同样产出 CREATURE 且 `chunkGenerationSpawnWithoutLightCount()==0`；
  另新增 `testSkyColumnLightFallback()` 覆盖露天草地/短草/蒲公英（15）、3 层薄树叶（12）、石顶洞穴（0 且地下 0 动物）、
  `skyLightEnabled=false`（0）及真实预计算光照优先路径。
- **G-02**：真实 overworld 生成器生成 8x8=64 个区块（内联光照），断言
  - 至少 32 个区块的群系有非空 CREATURE 表、总产出 > 0
    （实测：55 个区块有表、5 个区块有产出、共 7 只）；
  - 每个实体的类型都在**该区块生成期群系**（BiomeManager，与生成器取点一致）的 CREATURE 表内；
  - 同 seed 用全新 pipeline 重生成一个有产出的区块，类型/坐标/朝向逐项一致（不锁 UUID）。
- **G-03**：对 G-02 的每个实体断言
  - (x, z) 夹紧在 [xo + w, xo + 16 - w] 且方块坐标属于中心区块（0 越界写邻居）；
  - 用生成后的区块**独立复核** spawnAabb 与地形无碰撞（不复用 region.noCollision），
    且脚下是可支撑方块；
  - hasCeiling=true 的合成列（天花板/空腔/薄平台/地面）返回值 y=20，严格低于天花板底面 51；
    关闭 hasCeiling 的对照返回 128（heightmap 首可用 Y）。
- **G-04**：WorldGenScheduler 8 线程、10 轮、每轮 16 个目标 + 4 个「取消后立即重提」，
  断言 0 失败、观察到取消、所有已完成 proto 的实体都在**自己区块**内且类型受支持
  （实测 19 只通过校验）。
- **G-05**：
  - World::installGeneratedProtoChunk：生成一个带初始生物的区块 -> 安装 ->
    World::entities 中的 Mob 数量/类型与标签一致 -> snapshotChunkItemEntities 可序列化；
  - WorldChunkManager（真实 region 目录 + RegionEntityStore + 真实生成器，
    asyncWorldGenLight=false）：installLoaded 物化 -> 撤票卸载写盘 -> 重新加载，
    断言 Mob 数量与类型完全恢复（实测区块 (3,2) 往返恢复 2 只）。
  - 说明：forced 票会让 ring 1/2 的区块也达到 FULL 并被安装，因此计数严格按
    「方块坐标属于目标区块」过滤，避免把邻居区块的生成期生物算进来。

## 3. 并行安全边界（证据）

- **worker 写域**：NaturalSpawner::spawnMobsForChunkGeneration 只经
  WorldGenRegion::addFreshEntity 写中心 ProtoChunk::entities()；addFreshEntity 对
  (x,z) 所属区块与中心区块做硬校验，跨块直接拒绝。G-03/G-04 对所有产出逐条断言
  「方块坐标属于该实体所在区块」，即 0 越界写邻居。
- **不触碰主线程容器**：生成路径不构造/注册 World 实体，函数签名里没有 World；
  createMob(typeId) / finalizeSpawn(Random&, reason) 是不依赖 World 的新重载，
  World 版本改为委托它们。实体在 worker 上只是本地 shared_ptr<Mob>，编码成
  nbt::Tag 后即丢弃。
- **开关快照**：SpawnContext 两个 bool 打包进单个原子字，worker 读不到撕裂组合；
  WorldGenRegion 内是 worker 本地副本。
- **调度契约不变**：ChunkPyramid 的 Spawn（waitRadius=1 / waitStatus=Biomes / writeRadius=0）
  与 Light -> Spawn -> Full 内联链未改；没有为 SPAWN 新增锁或跨 3x3 写锁。
- **UUID**：worker 用 generateEntityUuid()（线程本地 PRNG）写入标签；主线程注册前重新做
  「区内去重 + World::hasEntityUuid」校验，冲突显式失败（与 addEntityWithId 判据一致）。
- **诊断**：缺光照路径有原子计数 + 一次 stderr；实体编码/添加失败有速率限制的显式日志。

## 4. 明确没做的部分（含影响与 TODO 位置）

1. **异步光照下的生成期天空光为垂直天空柱近似（S-3b 已恢复默认 `asyncWorldGenLight=true`）**。
   默认 `asyncWorldGenLight=true` 时 `Light` 阶段只把工作投递给主线程 `LightService`，
   `SPAWN` 不等待完整 3D 光照传播，而是由 `WorldGenRegion::lightAt` 对 `LightLayer::Sky`
   执行基于 `WorldSurface` 高度图与垂直方块光学衰减的天空柱估算（`LightLayer::Block` 返回 0，
   `!skyLightEnabled` 返回 0）。
   影响：**默认异步模式下主世界 SPAWN 可正常产出 CREATURE**（露天/短草=15、薄树叶>8、石顶洞穴=0），
   但**忽略横向透光与方块光源**（例如侧面洞口漏进的火把/岩浆光或横向天空光在异步生成期不可见）；
   若需完整 3D 初始光照，可使用 `--sync-worldgen-light`（`asyncWorldGenLight=false`）。
   位置：`WorldGenRegion::lightAt`（`src/worldgen/chunk_generator.cpp`）、
   `natural_spawner.hpp`、`noise_chunk_generator.cpp`。
2. **worker 看不到数据包级方块标签**：regionBlockTagged 只用编译期 26.1 BlockTags
   快照；World::hasBlockTag 的数据包覆盖在生成期不可见。
   影响：自定义数据包改 animals_spawnable_on 等标签不会影响生成期刷怪。
   位置：src/worldgen/spawn_placement.cpp 的 regionBlockTagged。
3. **PathfinderMob.checkSpawnRules 只在生成期实现**：S-1 的 Mob::checkSpawnRules 仍是
   基类默认 true；生成期另实现了 Animal.getWalkTargetValue >= 0 的等价判定。
   S-4 需要把同一判定搬到 Mob 层，否则运行期刷怪与生成期会分叉。
   位置：src/worldgen/natural_spawner.cpp 的 pathfinderCheckSpawnRulesInRegion。
4. **EntityType.spawnDimensionsScale 未进入 S-0 元数据表**：spawnDimensionsScale(type)
   目前硬编码 slime / magma_cube = 4.0F，其余 1.0F（源码只有这两条覆写）。
   TODO(S-4) 把它并入 EntityType 元数据表。位置：src/worldgen/natural_spawner.cpp。
5. **生成期只覆盖 26.1 CREATURE 表可达的谓词形态**：数据包若把怪物等 Unavailable
   类型的实体放进群系 creature 列表，生成期会保守拒绝并记录，不会越权刷怪
   （运行期 S-4 不受影响）。位置：spawn_placement.hpp 的 SpawnRegionRule::Unavailable 注释。
6. **随机流差异**：原版谓词读 WorldGenRegion 的区块级 RandomState fork
   （worldgen_region_random），本仓库用 random.nextLong() 派生独立流。
   影响：刷怪逐次序列与原版不同；几何、概率、夹紧、规则完全一致（规划允许）。
7. **结构 spawn_overrides 不参与 SPAWN**：26.1 spawnMobsForChunkGeneration 本身也不查
   结构覆盖（只用群系表），因此不构成偏差。
8. **未做真实 26.1 服务端差分**：所有结论都是「源码对照 + C++ 回归」，不是原版等价证明。

## 5. 留给 S-4 / S-6 的接口

- **S-4（运行期 NaturalSpawner）**：
  - NaturalSpawner 模块（worldgen/natural_spawner.{hpp,cpp}）可直接扩展
    createState / spawnForChunk；本阶段的 spawnMobsForChunkGeneration 与
    getTopNonCollidingPos / spawnAabb 已可复用；
  - WeightedSpawnList::getRandom(worldgen::RandomSource&) 与 redstone::Random 两个重载；
  - SpawnPlacements 的 regionRule/spawnableTag 表：运行期仍走 World 版本，
    regionRule 只在没有 World 的生成期使用；
  - SpawnContext：WorldChunkManager 在游戏规则变化时应重新
    generator->setSpawnContext(...)（当前只在 server_worlds 启动时注入一次）。
- **S-6（验收/性能）**：
  - 生成期实体的世界生成吞吐影响（本阶段未测；扫描/碰撞/编码都在 worker 上）；
  - 若 S-6 决定修复第 4 节第 1 条，需要重测 worldgen_spawn_stage 的 async 断言
    （计数应从 64 变为 0）。

## 6. 验证

```bash
cmake --build build -j8                                  # Release，零新增警告
./build/worldgen_spawn_stage_tests assets/worldgen26_1 /tmp/spawn-stage-scratch
cd build && ctest --output-on-failure                    # 68/68 通过
```

- `worldgen_spawn_stage`：G-01~G-05 全部通过（8 线程并发，约 13 s）。
- 既有 worldgen / chunk_generation / worldgen_scheduler / mob_spawning*   / entity_codec / world_chunk_manager 无回归（全量 68/68）。
- 唯一修改的既有测试是 `tests/world_chunk_manager_tests.cpp` 的
  `testDynamicChunksAreRejected`：旧断言要求「带 `entities` 的区块一律拒绝」，
  与 S-3 的物化要求冲突；现在仍拒绝**结构非法**的实体标签（缺少 UUID/Pos），
  只把期望的诊断字符串改成了新的结构校验原因。


---

# 生物生成 S-4 实施记录（运行期自然刷怪与清除）

> **状态**：S-4 已实现。本文只描述 **当前已实现边界**；S-5 的目标不写成已完成。
> **依据**：只读 26.1 Java 源码 /home/zhddsj/cpp/net/minecraft 与导出数据包
> assets/worldgen26_1。
> **结论分级**（同 AGENTS.md 第 2 节最后一条）：
> - 「源码对照」= 逐方法/逐公式对照 26.1 Java 源码，但未与原版服务端做运行时差分；
> - 「C++ 回归」= 由 natural_spawner CTest 硬断言/统计收敛覆盖；
> - 「未做差分」= 没有跑过真实 26.1 服务端对照，**不能**声称原版等价。

## 1. S-4 交付边界一览

| 子项 | 交付 | 覆盖级别 |
|---|---|---|
| 1. PotentialCalculator | addCharge / getPotentialEnergyChange（同点 +INF、乘新 charge） | 源码对照 + C++ 回归（N-03） |
| 2. LocalMobCapCalculator | 每非旁观者玩家 128 格 XZ 内同类计数、任一未满即可刷、无玩家不刷 | 源码对照 + C++ 回归（N-02） |
| 3. SpawnState | 全局/局域上限、rough biome spawn cost、afterSpawn 电荷/计数 | 源码对照 + C++ 回归（N-01/N-03/N-04） |
| 4. createState | 单遍 World::entities、跳过持久化/骑乘/拴绳与 MISC、Quart 直查 rough biome | 源码对照 + C++ 回归（N-01/N-03） |
| 5. getFilteredSpawningCategories | friendlies/enemies/persistent(%400)/MISC 过滤 + 全局上限 | 源码对照 + C++ 回归（N-04） |
| 6. spawnForChunk / spawnCategoryFor{Chunk,Position} | 3 组漂移、24 格圈、最近玩家、mobsAt、SpawnPlacements、簇上限 | 源码对照 + C++ 回归（N-01/N-05） |
| 7. World::tick 接入 | tickChunks 最前面（随机刻之前）、无玩家零分配提前返回、候选洗牌 | 源码对照 + C++ 回归（N-06） |
| 8. 运行期光照门控 | LightService 未发布光照的区块跳过并计数；离线缺失按 0 | 源码对照 + C++ 回归（N-07） |
| 9. 可观察统计 | World::naturalSpawnStats（ticks/stateBuilds/candidates/spawned/skipped*/分类计数） | C++ 回归 |
| 10. 规则接线 | World::spawnMobs / spawnMonsters / spawnRegistries，由 server_worlds 注入 | 源码对照 |
| 11. 测试 | tests/natural_spawner_tests.cpp（CTest natural_spawner，N-01~N-07） | C++ 回归 |
| 12. 文档 | 本节 | — |

性能实测（本机 WSL2，Release）：
- 无玩家：每刻自然刷怪段 **13~17 ns**（1000 刻平均），0 次 SpawnState、0 次候选收集；
- 1 玩家、暗室平板达到全局上限后的稳态：每刻刷怪段 **约 81~99 µs**（60 刻平均），
  仍远低于 S-6 的 0.3 ms 目标，但这是 C++ 夹具数据，不是与原版的性能对跑。

## 2. 逐项实现说明

### 2.1 PotentialCalculator（子项 1）

文件：include/redstone/worldgen/natural_spawner.hpp、src/worldgen/natural_spawner.cpp。
逐行对照 world/level/PotentialCalculator.java：

- addCharge(pos, charge) 仅在 charge != 0.0 时记录 PointCharge；
- getPotentialEnergyChange(pos, charge) 在 charge == 0.0 时直接返回 0.0；
- 否则对全部点电荷累加 charge_i / sqrt(distSqr)，distSqr 为 BlockPos 整数坐标差平方和；
  同一点（distSqr == 0）的单项为 +INF（Double.POSITIVE_INFINITY），最后整体乘以
  新的 charge。因此同点永远超出任何有限 energyBudget，而 0 电荷查询恒为 0。
- 容器为 std::vector<PointCharge>，clear() 保留容量，供跨刻复用。

### 2.2 LocalMobCapCalculator（子项 2）

逐行对照 world/level/LocalMobCapCalculator.java：

- reset(world) 快照当前全部非旁观者玩家（ServerPlayer::isSpectator），并清空/保留
  每玩家 8 类计数 vector；玩家快照与计数容量跨刻复用。
- addMob(chunkX, chunkZ, category)：对每个「区块中心 (cx*16+8, cz*16+8) 到玩家
  XZ 欧氏距离平方 < 16384.0」的非旁观者玩家计数 +1，与
  ChunkMap.playerIsCloseEnoughForSpawning 同一判据（127.9 纳入、128.1 排除），
  并排除旁观者。
- canSpawn(category, chunk)：附近任一非旁观者玩家该类别计数 <
  MobCategory.max 即 true；附近没有非旁观者玩家返回 false。

**与原版的差异（已在头文件注释）**：原版用 playersNearChunk 缓存每个区块的
附近玩家列表；本实现每次按玩家快照 O(P) 现算，不维护区块到玩家的缓存。
这样稳态 tick 不新增容器状态；在线玩家数为个位数时开销可忽略，S-6 会实测。

### 2.3 SpawnState 与 createState（子项 3~4）

SpawnState 字段与 NaturalSpawner.SpawnState 对齐：spawnableChunkCount、8 类计数、
PotentialCalculator、LocalMobCapCalculator、lastCheckedPos/lastCheckedType/lastCharge。

- **createState / createStateInto**：单遍遍历 World::entities。
  1. Mob 且（isPersistenceRequired() || requiresCustomPersistence()）→ 跳过；
  2. category == MISC → 跳过；
  3. 实体位置所属区块未加载 → 跳过（对应 getFullChunk 未命中时回调不执行，
     此时既不计电荷、也不计局域/全局计数）；
  4. rough biome = **World::getNoiseBiome** 的 Quart 直查，而不是 getBiome(Pos)
     （后者是 BiomeManager 3D 抖动，两者可以不同）。取点按 ChunkAccess.getNoiseBiome
     的语义复现：Y 取 pos.y >> 2，X/Z 用 (pos >> 2) & 3 再加回目标区块 quart 原点，
     因此与「区块对象内的局部坐标」一致；
  5. 该群系为该实体类型配置了 spawn_costs → addCharge；
  6. 实体是 Mob → LocalMobCapCalculator.addMob（原版只对 Mob 计局域上限）；
  7. 8 类计数 +1。
- SpawnState 以引用持有 LocalMobCapCalculator（原版按值持有），用于跨刻复用；
  调用方必须保证 calculator 生命周期覆盖 state（World 的 scratch 与测试均满足）。

**canSpawn(type, pos, chunkX, chunkZ)**：用目标区块的 rough biome 查 spawnCost；
没有配置则 charge=0、直接允许；否则校验潜在能量变化 <= energyBudget，并缓存
lastCheckedPos/lastCheckedType/lastCharge 供 afterSpawn 复用（对应源码的三个字段）。

**afterSpawn(mob, chunkX, chunkZ)**：
- 位置/类型与上次 canSpawn 相同则复用 charge，否则重新按目标区块 rough biome 计算；
- addCharge(mob.blockPosition(), charge)；
- 8 类计数 +1；
- LocalMobCapCalculator.addMob(**mob 自身所在区块**的 ChunkPos.containing(pos), category)。

**canSpawnForCategoryGlobal**：count < max * spawnableChunkCount / 289（严格小于，
与 S-0 的 mobCategoryWithinGlobalCap 等价但按源码写法）。MISC 的 max=-1 自然恒 false。

**canSpawnForCategoryLocal**：委托 LocalMobCapCalculator.canSpawn。

### 2.4 类别过滤（子项 5）

getFilteredSpawningCategories 逐字复刻 NaturalSpawner.getFilteredSpawningCategories：

- 遍历 MobCategory.values() 但排除 MISC；
- (spawnFriendlies || !isFriendly) && (spawnEnemies || isFriendly) &&
  (spawnPersistent || !isPersistent) && canSpawnForCategoryGlobal；
- World::tickNaturalSpawning 传参：spawnFriendlies = true；
  spawnEnemies = difficulty != Peaceful && spawnMobs && spawnMonsters
  （对应 ServerLevel.isSpawningMonsters + ServerChunkCache.spawnEnemies）；
  spawnPersistent = gameTime % 400 == 0。
- 输出型重载复用调用方 vector。

### 2.5 刷怪调用链（子项 6）

严格对照 NaturalSpawner.java:64-367：

- **spawnForChunk**：对每个类别先 canSpawnForCategoryLocal(category, chunkPos)，
  再 spawnCategoryForChunk。
- **spawnCategoryForChunk**：getRandomPosWithin（x/z 区块内 nextInt(16)，top =
  WORLD_SURFACE 高度图 firstAvailable + 1，y = randomBetweenInclusive(minY, top)）；
  y >= minY + 1 才继续。
- **spawnCategoryForPosition**：
  - 目标区块的起始方块为红石导体（这里用位置敏感的 isCollisionShapeFullBlock 表达，
    MOVING_PISTON 走动态形状）时整段跳过；
  - 3 组；每组 x/z 从 start 开始，max = ceil(nextFloat() * 4)；
  - 每次 nextInt(6) - nextInt(6) 漂移，pos=(x, yStart, z)；
  - 最近非旁观者玩家（距离基准 (x+0.5, yStart, z+0.5)，不设上限）；
  - isRightDistanceToPlayerAndSpawnPoint：distSqr <= 576 拒绝；世界出生点方块中心
    (x+0.5, y+0.5, z+0.5) 到 (x+0.5, yStart, z+0.5) 的距离 < 24 拒绝；目标区块
    就是本区块，或 canSpawnEntitiesInChunk（entityTickPositionReady + 默认世界边界）；
  - 首次需要时 getRandomSpawnMobAt：WATER_AMBIENT 在
    #minecraft:reduced_water_ambient_spawns 群系下 nextFloat() < 0.98 拒刷；否则
    mobsAt(...).getRandom(world.random)（结构覆盖优先级沿用 S-2）；
  - isValidSpawnPostitionForType：MISC 拒绝；非 canSpawnFarFromPlayer 且
    distSqr > despawnDistance^2 拒绝；canSummon 与 mobsAt(...).contains 拒绝；
    SpawnPlacements.isSpawnPositionOk / checkSpawnRules(NATURAL) /
    World::noCollision(spawnAabb(x+0.5, y, z+0.5)) 拒绝；
  - SpawnState.canSpawn（对应 extraTest）；
  - createMob（失败即整段 return，与原版 getMobForSpawn 返回 null 一致）；
  - snapTo(x+0.5, yStart, z+0.5, nextFloat()*360, 0)；
  - isValidPositionForMob：远距离 + removeWhenFarAway，或
    mob.checkSpawnRules + mob.checkSpawnObstruction；
  - finalizeSpawn(world, NATURAL)、world.addEntity、state.afterSpawn；
  - clusterSize >= spawnClusterSize(type) 时 return；isMaxGroupSizeReached(groupSize)
    时 break。
- 复用 S-3 的 spawnAabb / spawnDimensionsScale / getTopNonCollidingPos 语义；
  运行期新增 World 版 getTopNonCollidingPos（高度图 +1、hasCeiling 两段下扫、
  adjustSpawnPosition），没有伪造 WorldGenRegion。

### 2.6 World::tick 接入与阶段序（子项 7）

- World::tickChunks() 的**最前面**调用 tickNaturalSpawning()，位置对应
  ServerChunkCache.tickChunks 的 tickSpawningChunks 先于 forEachBlockTickingChunk。
  因此它也在「randomTickSpeed <= 0 或无随机刻区块」的提前返回之前，阶段序保持：
  方块刻 → 流体刻 → tickChunks（先刷怪、后随机刻）→ 区块广播 → 方块事件 → tickEntities。
- tickEntities 中的 Mob::checkDespawn 未改动、未重复接入。
- 无玩家 / spawnMobs=false / spawnRegistries==nullptr 时直接计数并返回，
  不创建 scratch、不建 SpawnState、不收集候选区块（N-06 断言 0 次）。
- 有玩家时：spawnableChunkCountInto（复用 key vector + sort/unique，含旁观者）→
  createStateInto（复用 SpawnState / LocalMobCapCalculator）→ 类别过滤（复用 vector）
  → collectSpawningChunksInto（复用 vector）→ Util.shuffle 等价洗牌
  （i 从 size 递减，swapTo = random.nextInt(i)）→ 逐块 canSpawnEntitiesInChunk /
  光照门控 / spawnForChunk。
- World::naturalSpawnStats 记录 ticks、skippedNoPlayers、skippedDisabled、
  skippedNoRegistries、stateBuilds、spawnableChunkCount、candidates、categories、
  chunksVisited、chunksSpawned、skippedNoLight、skippedNotEntityTicking、spawned、
  每类别 spawn 计数与 lastTickNs。
- 规则注入：World::spawnMobs / spawnMonsters / spawnRegistries 由
  ServerWorldSet::open 从 WorldGameRules 与 worldgenRegistries_ 注入一次；
  运行期绝不重读 game_rules.dat。

### 2.7 运行期光照（子项 8）

- 谓词层（S-2）在 skyBrightness/blockBrightness 无数据时返回 nullopt，并按 0 处理
  （fail-closed：暗环境允许怪物规则，绝不伪造亮度）。
- spawnChunkLightPublished：
  - 未启用 LightService（离线/同步夹具）：返回 true，缺失亮度按「未照明 = 0」继续；
  - 启用 LightService：只有 chunkStatus.loaded && complete 才允许刷怪；
    尚未发布光照的区块被跳过并计入 skippedNoLight（N-07 的 paused 阶段可观察）。
- 刷怪路径绝不同步等待光照、不扫描区段；N-07 的等待只发生在测试夹具显式
  flushAndWait 时。

### 2.8 测试（子项 11）

文件：tests/natural_spawner_tests.cpp（CTest natural_spawner，参数 assets/worldgen26_1）。
全部为真实行为断言；随机部分用同夹具多刻统计收敛，不锁随机序列。

- **N-01 全局上限**：7 个暗室平板区块 + 1 名玩家（spawnableChunkCount=289，上限 70）。
  跑 200 刻后 MONSTER 达到 70（允许原版单批余量 +4：类别上限每刻只在过滤时检查一次，
  单区块一次 spawnCategoryForPosition 还能再出一簇），随后 60 刻 0 新增；
  预置 70 只后 100 刻 0 新增；70 只持久化怪不占上限，普通怪仍能刷出。
- **N-02 多人局域上限**：A(8.5)/B(208.5)/旁观者(408.5)。A 旁 70 只后 A 专属区域
  （距 B >=128 的 x<80）0 新增，B 旁 61 只，旁观者区域 0。并直接断言
  SpawnState.canSpawnForCategoryLocal 对 A 满/B 空/旁观者-only 的三种结果。
- **N-03 势能电荷**：纯计算同点 +INF、距离 1 能量 0.49、距离 4 能量 0.1225、0 电荷
  短路；soul_sand_valley 下 createState 记录现存 enderman 的 0.7 charge，同点/距离 2
  拒绝、距离 4 恢复；afterSpawn 追加电荷后同点再次拒绝；plains（无 spawn_costs）
  同点允许。
- **N-04 门控**：类别表断言 CREATURE 只在 spawnPersistent=true 出现、spawnEnemies=false
  时无 MONSTER；PEACEFUL 与 spawnMonsters=false 各跑 100 刻 MONSTER 0 刷出；
  spawnMobs=false 跑 20 刻 0 刷出且 stateBuilds=0；草地 + 持久化天空光夹具下
  逐刻断言只有 gameTime%400==0 的那一 tick 允许 CREATURE，并取得 12 只产出。
- **N-05 禁刷圈**：仅 24 格内区块跑 300 刻 0 刷出；加载 28 格外区块后恢复；
  世界出生点 24 格内跑 300 刻 0 刷出，移走出生点后恢复；
  entityTickPositionReady 排除区块 (2,0) 时 skippedNotEntityTicking>0 且该区块 0 只。
- **N-06 阶段序与零开销**：randomTickSpeed=0（随机刻提前返回路径）下仍能刷怪，
  新增 Mob 在同一 tick 的 tickEntities 中 tickCount==1、noActionTime>=1
  （证明刷怪先于实体刻）；无玩家 1000 刻 stateBuilds=0、candidates=0、spawned=0，
  刷怪段平均 13~17 ns/刻。
- **N-07 异步光照**：startPausedForTesting 的 LightService + 14x14 石制暗室。
  光照未发布时 5 刻 skippedNoLight>0 且 0 刷出；resume + flush 后暗室 sky/block
  light 均为 0，跑 200 刻产出 79 只（含暗室内部）；四角火把 + 重算光照后，
  暗室体积内 40 刻 0 新增。屋顶露天表面的史莱姆属于原版 slime chunk + y<40
  规则（该谓词不做光照检查），不作为「火把停刷」判据。

运行结果：

    cmake --build build -j8
    ./build/natural_spawner_tests assets/worldgen26_1     # 0.56 s，N-01..N-07 全部通过
    cd build && ctest --output-on-failure                 # 69/69 通过（约 56 s）

natural_spawner 已加入 CMakeLists.txt 的测试名单并注入 assets/worldgen26_1，
仓库测试总数由 68 增至 69。

## 3. 明确没做的部分（含影响与 TODO 位置）

1. **inhabitedTime / tickThunder**：26.1 tickSpawningChunk 在刷怪前做
   chunk.incrementInhabitedTime(timeDiff) 与 tickThunder(chunk)；本仓库没有
   inhabitedTime 与天气系统，因此跳过这两步（src/worldgen/natural_spawner.cpp 的
   tick 循环处 TODO(S-6)）。影响：刷怪与雷暴/居住时间的耦合尚未建模。
2. **spawnMobs=false 时不构建 SpawnState**：原版仍会 createState 再得到空类别表；
   这里直接提前返回（无任何可观察刷怪差异）。影响：若 S-6 需要 lastSpawnState
   诊断，需要把这条捷径改回原版顺序。
3. **createState 的 FULL 状态门控**：当前用 isChunkLoaded 代表「FULL 已安装」，
   未区分生成中/仅数据驻留的区块（TODO(S-6)）。
4. **LocalMobCapCalculator 未缓存区块->玩家列表**：O(P) 现算（见 2.2）。
5. **spawnChunkLightPublished 的离线语义**：未启用 LightService 时返回 true，
   由 S-2 的「未照明 = 0」兜底；只有启用 LightService 时才把未发布区块视为不可刷。
6. **EntityTicking 门控是近似**：用 World::entityTickPositionReady 钩子表达
   DistanceManager.inEntityTickingRange + entityManager.canPositionTick，
   WorldBorder 用内置默认边界（两块角点检查），没有自定义世界边界。
7. **getMaxSpawnClusterSize 走 S-2 的 spawnClusterSize 表**：S-1 的 Mob 虚函数仍
   统一返回 4；TODO(S-5) 把逐品种覆写并回 Mob，避免两张表分叉。
8. **finalizeSpawn 缺少 DifficultyInstance**：原版传
   level.getCurrentDifficultyAt(mob.blockPosition())，本仓库 finalizeSpawn 只用
   world.random（TODO(S-5)）。影响：难度驱动的装备/属性等尚未生效。
9. **loadLevel 的 worldSpawn 未接线**：S-0 遗留；出生点 24 格圈以 (0,64,0) 为准。
10. **天气/月相/skyDarken 自动推进**：S-2 遗留；thundering 只是可设置状态位。
11. **结构按需生成**：mobsAt 只看已生成并保存的结构（S-2 遗留），不触发结构生成。
12. **Mob AI**：S-1 遗留；刷出的生物只受重力/碰撞/流体/伤害与 checkDespawn 影响，
    不会漫步/攻击/繁殖。本阶段的测试只统计生成与清除，不依赖 AI。
13. **没有跑真实 26.1 服务端差分**：N-01~N-07 全部是「源码对照 + C++ 回归」，
    不是原版等价证明；随机序列、屋頂史莱姆等细节没有与原版逐格对拍。

## 4. 留给 S-5 / S-6 的接口

- **S-5（CustomSpawner / finalizeSpawn 细化）**：
  - World::spawnMobs / spawnMonsters / spawnRegistries 已是运行期唯一开关来源；
  - SpawnState::mobCategoryCounts() / canSpawnForCategory{Global,Local} 可用于
    CustomSpawner 的额外配额判断；
  - spawnClusterSize(type) 与 Mob::getMaxSpawnClusterSize() 需要合并；
  - Mob::finalizeSpawn(World&, EntitySpawnReason) 是 DifficultyInstance 的接入点。
- **S-6（验收/性能）**：
  - World::naturalSpawnStats 提供 ticks/stateBuilds/candidates/chunksSpawned/
    skippedNoLight/skippedNotEntityTicking/spawned/分类计数/lastTickNs；
  - World::tickNaturalSpawning() 可单独调用（测试/基准），无玩家时零分配；
  - 待实测：1 玩家稳态单刻 < 0.3 ms、无玩家 0 回归、10x 并发压测；
  - 若修复第 3 节的 FULL 门控/inhabitedTime/天气，需要同步更新 N-06/N-07 夹具。

## 5. 验证

    cmake --build build -j24
    ./build/natural_spawner_tests assets/worldgen26_1
    cd build && ctest --output-on-failure

本阶段只修改了运行期刷怪相关新增路径与 server_worlds 的开关注入；既有红石、流体、
随机刻、光照、实体刻顺序未改变（全量 CTest 69/69 通过作为回归证据）。


---

# 生物生成 S-6 综合验收（性能复核与全量回归）

> **状态**：S-6 的**可测部分已完成**；受限于本机外部负载与既有缺口，本文把「实测达标」「实测未覆盖」「未做」三类结论分开写。
> 本文只记录实测值，不把 C++ 回归 / 源码对照写成原版等价。
> **依据**：[mob_spawning_testing_plan.md](mob_spawning_testing_plan.md) 第 1 节口径与第 3 节门槛。

## 0. 环境与前提（所有性能数字共用）

| 项 | 值 |
|---|---|
| 机器 | WSL2，`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64` |
| CPU | Intel i9-13980HX，24 逻辑 CPU（8 性能核 + 16 能效核，异构，故 24 线程基准的 run-to-run 抖动偏大） |
| 内存 | 15 GiB |
| 工具链 | gcc 13.3.0（Ubuntu 24.04）、CMake 3.28.3、`CMAKE_BUILD_TYPE=Release`（-O3 -DNDEBUG） |
| 构建 | `REDSTONE_BUILD_BENCHMARKS=ON`、jemalloc 分配器 |
| 数据包 | `assets/worldgen26_1` |
| 种子 / 尺寸 / 线程 | `--seed` 默认 `849201745213`、`--size 30`（900 个目标区块）、`--threads 24`、strongholds 默认开启 |

**负载前提（重要）**：本次验收期间，用户自己启动的 Fabric 服务端
（`horizon-test/fabric-server`，`-Xms4G -Xmx6G`）在 18:00–18:10 占用约 1–4 个核；
该进程不属于本项目、**未被 kill / renice / cgroup 限制**。因此：

- **功能回归**（完整 CTest、10× 压测）在该外部负载仍在时完成，只计通过/失败，不看耗时；
- **性能数字**只在客户端于 18:10:12 断开、服务端退出、系统空闲后采集：
  `/proc/loadavg` 1 分钟值 **0.55**，`pgrep java` 为空；
- A/B 期间 loadavg 会升到 8–18，那是**本基准自己的 24 个线程**造成的，不是外部负载。

## 1. 本次改动（只动基准与 CMake，不动模拟语义）

| 文件 | 改动 |
|---|---|
| `benchmarks/worldgen_throughput_benchmark.cpp` | 新增 `--spawn-mobs` / `--no-spawn-mobs` / `--sync-light`；每组结束在**计时窗口之外**额外打印 `spawn spawn_mobs=.. sync_light=.. entities=.. entity_chunks=.. no_light_chunks=..` |
| `benchmarks/natural_spawn_benchmark.cpp` | **新增**运行期刷怪开销基准（暗室平板夹具，见第 3 节） |
| `CMakeLists.txt` | 在 `REDSTONE_BUILD_BENCHMARKS` 内注册 `natural_spawn_benchmark` |

开关语义：

- **默认（三个开关都不传）**：行为与改动前**完全一致**，`SpawnContext` 原样不动
  （S-3 的 `ChunkGenerator` 默认就是 `spawnMobs=true`，所以**历史基准一直隐含 SPAWN**）；
- `--spawn-mobs`：主线程 `generator->setSpawnContext({true, hasCeiling, seaLevel})`；
- `--no-spawn-mobs`：显式注入 `spawnMobs=false`，作为「关闭 SPAWN」的 A 组基线。
  之所以要多一个开关：**「关闭 SPAWN」无法用「不传 `--spawn-mobs`」表达**，因为生成器默认
  `spawnMobs=true`（`server_worlds` 也按 `game_rules.spawn_mobs` 注入 true）；
- `--sync-light`：`WorldGenSchedulerConfig::asyncWorldGenLight = false`，`Light` 阶段在
  生成 worker 内用 `defaultLightOpticalTable()` 内联算光并写进 `ProtoChunk::precomputedLight`，
  因此紧随其后的 `SPAWN` 阶段**真的读得到亮度**。该模式不创建 `LightService`、不投递
  光照队列、不起泵线程（`lightQueue == nullptr`），所以 A/B 都不含异步光照的额外噪声。

## 2. 世界生成吞吐 A/B（含 SPAWN）

### 2.1 命令与输入

```bash
cd /home/zhddsj/cpp/redstone-cpp
BIN=./build/worldgen_throughput_benchmark
ASSETS=assets/worldgen26_1

# A：同步光照、显式关闭 SPAWN
$BIN $ASSETS --size 30 --threads 24 --sync-light --no-spawn-mobs

# B：同步光照、开启 SPAWN（唯一变量）
$BIN $ASSETS --size 30 --threads 24 --sync-light --spawn-mobs

# 交错驱动（A/B 交替，12 组；前 6 组 A 先，后 6 组按组奇偶反转顺序以抵消顺序偏差）
for i in 1 2 3 4 5 6 7 8 9 10 11 12; do
  if [ $((i % 2)) -eq 1 ]; then
    taskset -c 0-23 $BIN $ASSETS --size 30 --threads 24 --sync-light --no-spawn-mobs | grep -E '^(run=|spawn )'
    taskset -c 0-23 $BIN $ASSETS --size 30 --threads 24 --sync-light --spawn-mobs     | grep -E '^(run=|spawn )'
  else
    taskset -c 0-23 $BIN $ASSETS --size 30 --threads 24 --sync-light --spawn-mobs     | grep -E '^(run=|spawn )'
    taskset -c 0-23 $BIN $ASSETS --size 30 --threads 24 --sync-light --no-spawn-mobs | grep -E '^(run=|spawn )'
  fi
done
```

每次运行的固定输入完全相同：900 个目标区块、`created=1296`、`steps=12104`、
`inline=7728`、`parallel=3352`、`resident=900`、`spatial_conflicts=752..926`
（A/B 的管线与步数逐项相同，唯一差异是 `SpawnContext.spawnMobs`）。

### 2.2 实测（12 组交错，单位：ms / chunks/s）

| 组 | A wall | A cpu | A cps | B wall | B cpu | B cps | B 实体数 |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 4356.8 | 100763.6 | 206.58 | 3894.7 | 91533.0 | 231.08 | 96 |
| 2 | 4166.3 | 99041.2 | 216.02 | 3930.5 | 91754.7 | 228.98 | 96 |
| 3 | 4857.2 | 111284.2 | 185.29 | 4234.2 | 100356.0 | 212.55 | 95 |
| 4 | 4067.5 | 93545.7 | 221.27 | 3921.7 | 92900.0 | 229.49 | 95 |
| 5 | 4250.3 | 98990.3 | 211.75 | 4042.9 | 93855.3 | 222.61 | 98 |
| 6 | 3792.3 | 90565.2 | 237.32 | 3324.1 | 77890.6 | 270.75 | 97 |
| 7 | 3988.8 | 94932.9 | 225.63 | 4091.3 | 96534.4 | 219.98 | 95 |
| 8 | 4268.1 | 98853.2 | 210.87 | 3619.3 | 83544.0 | 248.67 | 95 |
| 9 | 4069.7 | 95984.1 | 221.15 | 3967.0 | 94513.2 | 226.87 | 106 |
| 10 | 3586.1 | 85542.8 | 250.97 | 3810.8 | 91024.0 | 236.17 | 95 |
| 11 | 4079.0 | 97130.9 | 220.64 | 4014.2 | 95423.9 | 224.20 | 94 |
| 12 | 4217.3 | 96630.7 | 213.41 | 3707.6 | 87628.1 | 242.74 | 95 |

统计（n=12/组）：

| 指标 | A（`--no-spawn-mobs`） | B（`--spawn-mobs`） | B 相对 A 的中位差 |
|---|---:|---:|---:|
| wall 中位 | **4122.7 ms** | **3926.1 ms** | **−4.77%**（B 更快） |
| wall 均值 / p5 / p95 | 4141.6 / 3699.5 / 4582.0 | 3879.9 / 3486.5 / 4155.6 | — |
| cpu 中位 | **96880.8 ms** | **92327.4 ms** | −4.70% |
| 吞吐 cps 中位 | **218.33** | **229.24** | **+4.99%** |
| cps 均值 / p5 / p95 | 218.41 / 197.00 / 243.46 | 232.84 / 216.64 / 258.61 | — |
| 配对（同组）wall 差中位 | — | — | −5.27%（B 更慢的组：2/12） |
| 生成期实体 | 0 | **94–106 只 / 900 区块**（27±1 个区块有产出） | — |

### 2.3 与门槛的对比结论

**门槛**：B 相对 A 的世界生成吞吐降幅 < 5%（测试规划第 3 节）。

**实测结论：按中位口径达标（未观测到系统性降幅），但有 1/12 组单项超过 5%，照实记录。**

- B 的中位吞吐**比 A 高 4.99%**、中位 wall **比 A 低 4.77%**、中位 CPU 低 4.70%；
- 逐组看：**10/12 组 B 更快**（+1.6% ~ +17.9%），**2/12 组 B 更慢**：
  g7 **−2.50%**、g10 **−5.90%**（cps）；配对 wall 差中位 −5.27%、配对 cps 差中位 +5.56%；
- 因此 **g10 单组确实超过 5% 门槛**。该组的 A 是全部 24 次运行里最快的一次
  （3586.1 ms / 250.97 cps），而同一配置的 12 次运行 wall 极差达 3586.1–4857.2 ms
  （±15%），所以这是一次「极快 A 配普通 B」的极端配对，**不构成 SPAWN 系统性变慢的证据**，
  但也不能被忽略或剔除——它作为未达标观测保留在表里。

但必须把「达标」的口径说清楚，不能读成「SPAWN 零成本」：

1. **差异方向与「SPAWN 增加工作」相反**。代码上 `SpawnContext` 只在 `SPAWN` 阶段被读取
   （`src/worldgen/chunk_generator.cpp` 的 `region.setSpawnContext` /
   `noise_chunk_generator.cpp` 的 `spawnOriginalMobs`），不存在任何能让开启 SPAWN 后
   更快完成的路径。因此这 4.8% **不能解释为 SPAWN 的收益**；它是一个与参数无关的
   系统偏差（24 线程异构 CPU 的调度/频率抖动，或 SPAWN 的小分配改变了 jemalloc
   的堆布局——后者只是推测，未做实验证明）。
2. **噪声地板远大于被测效应**。同一配置 12 次运行的 wall 极差是
   3586.1–4857.2 ms（A）与 3324.1–4234.2 ms（B），相对极差约 ±15%；
   p5–p95 区间 A 为 3699.5–4582.0、B 为 3486.5–4155.6，两侧大幅重叠。
   这个分辨率只能在中位/配对层面判定「没有系统性降幅」，单组仍可能落到 −5.9%（g10），
   也给不出 SPAWN 的精确成本。
3. **瓶颈证据**：单次运行的 CPU 时间约 92–97 s，wall 约 3.9–4.1 s，即 ~23 个核满载；
   时间分布在噪声地形、特征、同步光照与调度波前（`lat_max` 2.5–3.5 s 的区块决定
   墙钟）。SPAWN 在 900 个区块上只产出 ~95 只实体（0.11 只/区块），
   4 次尝试 + `noCollision` + NBT 编码的总量远小于 CPU 总时间的 1%，
   **低于本基准的分辨率**。
4. **A 组并不是「没跑 SPAWN 阶段」**：两组的管线步数完全相同（`steps=12104`），
   A 组的 `spawnOriginalMobs` 在读到 `spawnMobs=false` 后立即返回；
   所以 A/B 的差值是「SPAWN 实际干活」相对「SPAWN 早退」的增量。

**未达标项**：g10 单组吞吐降幅 −5.90% 超过 5% 门槛（已记录，未剔除、未重跑掩盖）；
按 12 组中位与配对口径，没有观测到系统性降幅。

### 2.4 显式 async 光照对照（S-3b 的直接证据）

```bash
# 显式 async 模式：--async-light（默认已改为同步生成光照）
$BIN $ASSETS --size 30 --threads 24 --no-spawn-mobs | grep -E '^(run=|spawn )'
$BIN $ASSETS --size 30 --threads 24 --spawn-mobs     | grep -E '^(run=|spawn )'
```

| 组 | A wall / cpu / cps | B wall / cpu / cps | B 实体数 | B 缺光照区块 |
|---:|---|---|---:|---:|
| 1 | 4093.7 / 95445.0 / 219.85 | 4139.6 / 95731.2 / 217.41 | 0 | 900/900 |
| 2 | 4326.1 / 98474.2 / 208.04 | 4235.2 / 98922.8 / 212.50 | 0 | 900/900 |
| 3 | 4188.6 / 97810.8 / 214.87 | 3978.3 / 93333.5 / 226.23 | 0 | 900/900 |
| 4 | 4257.1 / 99157.0 / 211.41 | 4552.7 / 107440.0 / 197.68 | 0 | 900/900 |
| 5 | 3884.4 / 89576.2 / 231.69 | 3947.1 / 88699.4 / 228.02 | 0 | 900/900 |
| 6 | 4255.5 / 98964.9 / 211.49 | 4142.9 / 95342.8 / 217.24 | 0 | 900/900 |
| 中位 | 4222.1 / 98142.5 / 213.18 | 4141.3 / 95537.0 / 217.32 | 0 | — |

**结论**：显式 async 光照下 `--spawn-mobs` **产出实体为 0**，且每个走到 SPAWN 的区块都被
计为「缺光照」（`no_light_chunks=900/900`，每进程一行
`chunk-generation spawn skipped: light unavailable ...` 的 stderr 诊断）。
这组 B 相对 A 的中位 wall 只差 −1.91%、配对中位 −0.49%，**不能把它的 0 产出、
0 成本当作 SPAWN 的开销**——它只是证明了 S-3b 缺口存在且可观察。
真正代表 SPAWN 成本的只有 2.2 节的同步光照 A/B。

## 3. 运行期刷怪开销（`natural_spawn_benchmark`）

### 3.1 夹具与命令

```bash
./build/natural_spawn_benchmark assets/worldgen26_1 --ticks 1000 --repeat 3
```

夹具与 `tests/natural_spawner_tests.cpp` 的 N-01 完全一致：7 个区块的石头平板
（`y=-63`，上方为空气）+ `minecraft:plains` 全柱面群系 + 1 名非旁观者玩家
`(8.5, -62, 8.5)`，`spawnableChunkCount=289` → MONSTER 全局上限
`70 * 289 / 289 = 70`。夹具不启用 `LightService`，亮度按 S-2 的「未照明 = 0」
处理（暗室因此可刷怪）。预热：逐刻 tick 到 MONSTER ≥ 70（实测 **39 刻** 到 71，
其中 +1 是单批簇余量），再跑 20 刻收敛，然后才是测量窗口。

采样的是 `World::naturalSpawnStats.lastTickNs`：只覆盖
`World::tickNaturalSpawning` 本身（`createState` + 候选区块 + `spawnForChunk`），
不含方块刻/随机刻/实体刻，也不含网络与存档。

### 3.2 有玩家（稳态 1000 刻）

| run | mean | median | p95 | max | state_builds | candidates | chunks_visited | spawned | monsters start→end |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | **69.81 µs** | **65.29 µs** | **103.57 µs** | 750.16 µs | 1000 | 7 | 7000 | 24 | 71 → 71 |
| 2 | **73.02 µs** | **68.56 µs** | **108.47 µs** | 522.13 µs | 1000 | 7 | 7000 | 24 | 71 → 71 |
| 3 | **69.27 µs** | **65.73 µs** | **101.76 µs** | 519.39 µs | 1000 | 7 | 7000 | 24 | 71 → 71 |
| 汇总（3 次 run 的均值） | 70.70 µs | 69.81 µs | — | 73.02 µs | — | — | — | — | — |

解读（照实写）：

- **达标**：单刻均值 69.3–73.0 µs、中位 65.3–68.6 µs、P95 101.8–108.5 µs，
  都远低于 **0.3 ms** 门槛（均值约为门槛的 23–24%）。
- **未达标的部分要单独点出**：`max` 为 519–750 µs，**超过 0.3 ms**。
  这些尖峰出现在真正刷出生物的刻（1000 刻里累计 `spawned=24`；`gameTime % 400 == 0`
  的 CREATURE 批量判定 + 一次成簇生成），不是稳态的常态。
  门槛原文是「稳态单刻开销」，因此按均值/中位/P95 判达标，但**尖峰 > 0.3 ms 是实测事实**，
  不做平滑或剔除。
- `spawned=24/1000 刻` 同时说明这个「稳态」不是完全静止：达到上限后仍有随机清除
  （`noActionTime > 600` 且距玩家 > 32 格的 1/800 清除）与随后的补充刷新，
  `monsters_start/end` 恒为 71。候选区块只有 7 个（平板只加载了 7 个区块）。
- 本数值是 **C++ 夹具**，不是原版服务端的 tick 时间，也不能外推为真实存档/网络场景。

### 3.3 无玩家（1000 刻，零开销回归）

| run | mean | median | p95 | max | state_builds | candidates | spawned | chunks_visited | skipped_no_players |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | **0.0138 µs** | 0.0140 µs | 0.0150 µs | 0.0320 µs | 0 | 0 | 0 | 0 | 1000 |
| 2 | **0.0158 µs** | 0.0160 µs | 0.0170 µs | 0.0360 µs | 0 | 0 | 0 | 0 | 1000 |
| 3 | **0.0135 µs** | 0.0130 µs | 0.0140 µs | 0.0370 µs | 0 | 0 | 0 | 0 | 1000 |
| 汇总（3 次 run 的均值） | 0.0144 µs | 0.0138 µs | — | 0.0158 µs | — | — | — | — | — |

**达标**（13.5–15.8 ns/刻）。`tickNaturalSpawning` 在「无非旁观者玩家」分支里
`++skippedNoPlayers` 后**立即返回**：不创建 `NaturalSpawnScratch`、不建 `SpawnState`、
不收集候选区块、不刷怪，也就是这条路径没有任何堆分配。
基准内是**硬断言**（`state_builds/candidates/spawned/chunks_visited` 全 0、
`skipped_no_players == ticks`），不是打印后目测。

## 4. 全量回归与 10× 并发压测

### 4.1 完整 CTest（Release）

```bash
cd /home/zhddsj/cpp/redstone-cpp
cmake --build build -j24
cd build && ctest --output-on-failure
```

- 构建：Release 增量构建通过；两个基准文件在 `-Wall -Wextra -Wpedantic` 下零警告。
- **完整 CTest：69/69 通过，0 失败，总时长 45.43 s**（ctest 进程总耗时 50.30 s）。
- 与刷怪相关的目标耗时：`worldgen_spawn_stage` 10.17 s、`worldgen_scheduler` 6.05 s、
  `natural_spawner` 0.52 s、`mob_spawning` 0.16 s、`mob_spawning_placement` 0.12 s、
  `mob_spawning_metadata` 0.06 s。
- 说明：这一次全量回归是在**用户 Fabric 服务端仍在运行**时跑的，所以耗时偏大；
  通过/失败结论不受影响。

### 4.2 10× 压测（7 个刷怪/世界生成目标，连续 10 轮）

```bash
cd /home/zhddsj/cpp/redstone-cpp/build
REGEX='^(worldgen_spawn_stage|worldgen_scheduler|chunk_generation|natural_spawner|mob_spawning|mob_spawning_metadata|mob_spawning_placement)$'
for i in $(seq 1 10); do
  start=$(date +%s%N)
  ctest -R "$REGEX" --output-on-failure > "/tmp/s6_stress_round_$i.log" 2>&1
  rc=$?
  end=$(date +%s%N)
  echo "round=$i rc=$rc elapsed_ms=$(( (end - start) / 1000000 )) $(grep -E 'tests passed|tests failed' "/tmp/s6_stress_round_$i.log" | tail -1)"
done
```

| 轮 | rc | 耗时 | 结果 |
|---:|---:|---:|---|
| 1 | 0 | 17922 ms | 7/7 通过 |
| 2 | 0 | 20339 ms | 7/7 通过 |
| 3 | 0 | 17575 ms | 7/7 通过 |
| 4 | 0 | 21092 ms | 7/7 通过 |
| 5 | 0 | 20235 ms | 7/7 通过 |
| 6 | 0 | 18077 ms | 7/7 通过 |
| 7 | 0 | 20550 ms | 7/7 通过 |
| 8 | 0 | 17516 ms | 7/7 通过 |
| 9 | 0 | 20365 ms | 7/7 通过 |
| 10 | 0 | 17770 ms | 7/7 通过 |

**10/10 轮全部首次通过，0 失败，未做任何重跑**。耗时 17.5–21.1 s/轮（同样受上述
外部负载影响）；轮次日志在 `/tmp/s6_stress_round_*.log`（本机临时文件，不随仓库提交）。

### 4.3 未做的可选校验

- **静态表校验（测试规划第 3 节的可选项）没有做**：没有从 `server-26.1.jar` 导出
  `EntityType` 分类 / `SpawnPlacements` 静态表做对拍，也没有启动官方服务端。
  因此「157 条元数据与 55 条谓词是否与原版逐条一致」仍然只有
  「源码对照 + `mob_spawning_metadata` / `mob_spawning_placement` 的 C++ 回归」支持。

## 5. 已知缺口（S-6 验收不改变这些事实）

1. **S-3b 后续已落地（`asyncWorldGenLight=true` 恢复为默认 + 垂直天空柱估算）**：
   默认配置已恢复 `asyncWorldGenLight=true`，`WorldGenRegion::lightAt` 在无真实光照时
   使用垂直天空柱亮度估算使 `SPAWN` 正常产出 CREATURE（横向漏光与方块光忽略，可用
   `--sync-worldgen-light` / `--sync-light` 切换回生成期同步算光）。上文 2.4 与结论表
   保留的是 S-6 当时的历史采集数据（改造前显式 async 曾产出 0 实体）。
2. **S-5 未做**：`CustomSpawner`（`PhantomSpawner` / `PatrolSpawner` / `CatSpawner` /
   `VillageSiege` / `WanderingTraderSpawner`）、幼体概率、群系变体、装备、
   `DifficultyInstance` 驱动、`Mob` 逐品种簇上限合并、`DefaultAttributes`、AI 全部仍未实现。
3. **真实 26.1 服务端差分未做**：本次验收全部是「源码对照 + C++ 回归 + 本机基准」，
   **没有**与原版服务端做逐格/逐实体/逐 tick 的运行时对拍。因此
   **不能声称与原版等价**，也不能用「69/69 通过」「10/10 轮通过」代替差分证据。
4. **S-4 已知近似仍在**（本次未改）：
   - `createState` 用 `World::isChunkLoaded` 近似「FULL 已安装」，区分不了生成中/仅数据驻留；
   - `EntityTicking` 用 `World::entityTickPositionReady` 钩子近似
     `DistanceManager.inEntityTickingRange` + `entityManager.canPositionTick`；
   - `WorldBorder` 用内置默认边界常量，自定义世界边界不生效；
   - 没有 `inhabitedTime` / `tickThunder` / 天气 / 月相 / `skyDarken` 自动推进；
   - `LocalMobCapCalculator` 每次 O(P) 现算，不缓存「区块 → 附近玩家」；
   - `finalizeSpawn` 没有 `DifficultyInstance`，`Mob::getMaxSpawnClusterSize` 与
     `spawnClusterSize` 仍是两张表；
   - 结构 `spawn_overrides` 只读已生成并保存的结构，不触发按需结构生成。
5. **运行期开销的边界**：3.2/3.3 是 C++ 夹具（单维度、7 个区块、无网络、无存档、
   无光照服务），不能代表真实在线场景；「无玩家 0 分配」是由提前返回的代码路径
   与硬断言计数得出的，没有用分配器计数器（`REDSTONE_BENCHMARK_COUNT_ALLOCATIONS`）
   做全局 `new` 计数复核。
6. **吞吐基准的边界**：`--sync-light` 是**为验收引入的显式模式**，不是服务端默认；
   本节数据采集时服务端默认仍是 async；之后 S-3b 已把服务端默认改为同步
   （`asyncWorldGenLight=false`）。因此 2.2 的 A/B 度量的是「同步光照管线下 SPAWN 的
   增量」，而当前默认配置走的就是这条同步路径；显式 `--async-light` 仍不产出实体。

## 6. 结论分级

| 结论 | 级别 |
|---|---|
| SPAWN 阶段的代码路径、门控、几何/谓词行为 | 源码对照（S-3） |
| A/B 吞吐未出现 >5% 降幅；运行期单刻均值 < 0.3 ms；无玩家 0 state/0 候选 | **本机 C++ 基准实测**（非原版对拍） |
| 69/69 全量回归、10/10 轮 7 目标压测 | **C++ 回归** |
| 与原版 26.1 等价 | **未验证**（未做真实服务端差分） |
| 默认配置下区块生成期刷怪可用 | **不可用**（S-3b，见 2.4） |


---

# 生物生成 S-5 实施记录（CustomSpawner 与 finalizeSpawn 细化）

> **状态**：S-5 已实现（VillageSiege 为显式未实现）。本文只描述 **当前已实现边界**；
> 未实现项逐条列出，不写成已完成。
> **依据**：只读 26.1 Java 源码 /home/zhddsj/cpp/net/minecraft 与导出数据包
> assets/worldgen26_1。
> **结论分级**（同 AGENTS.md 第 2 节最后一条）：
> - 「源码对照」= 逐方法/逐公式对照 26.1 Java 源码，但未与原版服务端做运行时差分；
> - 「C++ 回归」= 由 custom_spawner / natural_spawner CTest 硬断言或统计收敛覆盖；
> - 「未做差分」= 没有跑过真实 26.1 服务端对照，**不能**声称原版等价。

## 1. S-5 交付边界一览

| 子项 | 交付 | 覆盖级别 |
|---|---|---|
| 1. 三个 GameRule | WorldGameRules::spawnPatrols/spawnPhantoms/spawnWanderingTraders + game_rules.dat 读写 + 旧 level.dat 映射 | 源码对照 + C++ 回归 |
| 2. World 运行期字段与注入 | spawnPatrols/spawnPhantoms/spawnWanderingTraders，由 ServerWorldSet::open 注入 | 源码对照 |
| 3. World::tickCustomSpawners | 位于 tickChunks 随机刻之后；randomTickSpeed==0 的提前返回路径也执行；spawnMobs 总门控 | 源码对照 + C++ 回归 |
| 4. 可观察统计 | CustomSpawnerStats（计时/尝试/成功/逐原因拒绝/最后耗时） | C++ 回归 |
| 5. WanderingTraderSpawner | 1200/24000/25 计时、1/10 gate、meeting POI、48 格位置搜索、1 商人 + 2 羊驼、despawn 48000 | 源码对照 + C++ 回归 |
| 6. PatrolSpawner | 12000+rand(1200) 周期、白天、1/5 概率、24..47 格、2..5 格掠夺者、难度组大小 | 源码对照 + C++ 回归 |
| 7. PhantomSpawner | (60+rand60)*20 周期、skyDarken/天空暴露/难度/TIME_SINCE_REST 72000 阈值、1..4 只、夜间上方 20..34 格 | 源码对照 + C++ 回归 |
| 8. CatSpawner | 1200 周期、8..31 格、村庄（已占用床 POI）与 swamp_hut 两条真实判定 | 源码对照 + C++ 回归（村庄路径） |
| 9. VillageSiege | 显式未实现：计数 + 每进程一次日志，绝不生成僵尸 | C++ 回归（负断言） |
| 10. SpawnGroupData | 值类型 + provided 位；AgeableMob 5%、Zombie 5% 幼体、组大小自增 | 源码对照 + C++ 回归 |
| 11. Slime/MagmaCube 尺寸 | 1 << nextInt(3)（+0.5*special 加成）、尺寸/生命/速度/攻击/护甲/碰撞箱同步 | 源码对照 + C++ 回归 |
| 12. Spider 1% 骷髅骑士 | 蜘蛛 finalizeSpawn 生成并骑乘 skeleton，真实进入 World | 源码对照 + C++ 回归 |
| 13. Zombie 0.25% 鸡骑士 | 5% 幼体 * 5% 骑乘（先找附近未被骑乘的鸡，再新建鸡） | 源码对照 + C++ 回归 |
| 14. 幼体尺寸与存档 | 逐品种幼体碰撞箱；Age/IsBaby/Size/DespawnDelay NBT 往返 | 源码对照 + C++ 回归 |
| 15. 测试 | 新增 tests/custom_spawner_tests.cpp（CTest custom_spawner） | C++ 回归 |
| 16. 文档 | 本节 | — |

改动文件：

- include/redstone/storage.hpp、src/storage.cpp：三个规则键与旧存档映射。
- include/redstone/engine_types.hpp：DifficultyInstance（受限实现）。
- include/redstone/engine.hpp：World 规则字段、customSpawners()、tickCustomSpawners、currentDifficultyAt。
- include/redstone/worldgen/custom_spawners.hpp、src/worldgen/custom_spawners.cpp：五个 CustomSpawner 与统计。
- src/engine/random_tick_world.cpp：tickChunks 在随机刻之后（含提前返回路径）调用。
- include/redstone/entity/mob.hpp、src/entity/mob.cpp：SpawnGroupData、finalizeSpawn 分派、幼体/尺寸/骑士/despawn 计时。
- src/entity/entity_codec_general.cpp：Age/IsBaby/Size/DespawnDelay 持久化。
- include/redstone/entity/player.hpp、src/entity/player.cpp：timeSinceRest（stats 的受限替代）。
- src/worldgen/spawn_placement.cpp：phantom/trader_llama/wandering_trader 的 26.1 注册项。
- src/server_worlds.cpp：三个规则注入。
- CMakeLists.txt：新增源文件与 custom_spawner CTest。
- tests/custom_spawner_tests.cpp（新增）；tests/natural_spawner_tests.cpp、tests/mob_spawning_tests.cpp（S-5 适配）。

## 2. 逐项实现说明

### 2.1 三个 GameRule（子项 1~2）

源码对照 GameRules.java 与 GameRuleRegistryFix.java:62-63：

- 键名 minecraft:spawn_patrols / minecraft:spawn_phantoms /
  minecraft:spawn_wandering_traders，默认 true。
- game_rules.dat 读取：与既有规则相同的严格布尔校验（非 0/1 报错）。
- 写回：只覆盖三个已建模键；未知规则键与顶层未知字段原样保留。
- 旧 level.dat 兼容：doPatrolSpawning -> spawn_patrols、
  doInsomnia -> spawn_phantoms、doTraderSpawning -> spawn_wandering_traders
  （GameRuleRegistryFix 的 renameAndFixField 映射）。
- ServerWorldSet::open 把三值注入 World；运行期绝不重读 game_rules.dat。

### 2.2 World::tickCustomSpawners（子项 3~4）

- 对应 ServerLevel.tickCustomSpawners（ServerLevel.java:475-485）与
  ServerChunkCache.tickChunks（ServerChunkCache.java:372-411）：
  customSpawners 段在 forEachBlockTickingChunk（随机刻）之后。
- 因此 randomTickSpeed <= 0 或 randomTickingChunks_ 为空的提前返回分支里也先调用
  tickCustomSpawners，再 return；正常路径在随机刻循环结束后调用。
- spawnMobs=false 时整段跳过（并计数 skippedSpawnMobsDisabled），与
  ServerChunkCache 只在 doMobSpawning 为真时调用一致。
- spawnEnemies 由调用方按 difficulty != Peaceful && spawnMobs && spawnMonsters
  计算（ServerLevel.isSpawningMonsters）。
- 统计字段：ticks/skippedSpawnMobsDisabled/lastTickNs，以及每个 spawner 的
  计时、尝试、成功与逐原因拒绝计数。模拟逻辑从不读取统计。

### 2.3 WanderingTraderSpawner（子项 5）

逐行对照 WanderingTraderSpawner.java：

- tickDelay 初始 1200；归零后重置 1200，spawnDelay -= 1200；
  spawnDelay 归零后重置 24000，spawnChance = clamp(chance + 25, 25, 75)，
  以 nextInt(100) <= chance 判定；成功后 spawnChance 回落 25。
- spawn()：任意存活玩家（原版 getRandomPlayer 不过滤旁观者）；无玩家返回 true
  （计时照常推进，但不生成实体）；nextInt(10) != 0 返回 false。
- referencePos = 玩家 48 格内最近的 Meeting POI（PoiStorage::findFirst），否则玩家位置。
- findSpawnPositionNear：10 次在 reference ±48 内取 MOTION_BLOCKING_NO_LEAVES
  高度 + isSpawnPositionOk。
- hasEnoughSpace：spawnPos..spawnPos.offset(1,2,1) 的碰撞形状必须全为空
  （用 shapes.hpp 的位置敏感 collisionShape）。
- 群系标签 without_wandering_trader_spawns 拒绝。若 World::spawnRegistries 为空
  （离线夹具），该标签无法判定，按不拒绝处理；生产路径由 server_worlds 始终注入
  注册表，因此不会静默跳过真实数据包判定。
- 生成 1 名 wandering_trader + 两次 tryToSpawnLlamaFor（半径 4），
  羊驼 setLeashed(true)（只持久化布尔标记）；商人 setDespawnDelay(48000)。
- despawn 计时在 Mob::tick 中逐刻递减，归零 discard。

### 2.4 PatrolSpawner（子项 6）

逐行对照 PatrolSpawner.java：

- nextTick 归零后 += 12000 + nextInt(1200)；只在 spawnEnemies &&
  spawn_patrols 时运行。
- isBrightOutside = !dimension.hasFixedTime && skyDarken < 4。
- nextInt(5) != 0 拒绝；随机选玩家后再判旁观者。
- isCloseToVillage 用受限替代（见 2.10）；x/z = (24+nextInt(24)) * ±1。
- hasChunksAt(spawnPos ±10) 用 chunksLoadedAround（逐区块 isChunkLoaded）。
- groupSize = ceil(effectiveDifficulty) + 1（受限 DifficultyInstance）。
- 每个成员：isValidEmptySpawnBlock + blockLight <= 8 +
  checkAnyLightMonsterSpawnRules，createMob(pillager)、finalizeSpawn(PATROL)、
  addEntity；队长只保留 TODO（旗帜/巡逻目标）。
- 位置漂移：每生成一个成员后 x/z += nextInt(5)-nextInt(5)。

### 2.5 PhantomSpawner（子项 7）

逐行对照 PhantomSpawner.java：

- nextTick 归零后 += (60 + nextInt(60)) * 20。
- spawnEnemies && spawn_phantoms && (skyDarken >= 5 || !hasSkyLight)。
- 每个存活玩家：非旁观者；有天空光时要求 y >= seaLevel && canSeeSky；
  currentDifficultyAt(pos).isHarderThan(nextFloat()*3)；
  value = clamp(timeSinceRest, 1, INT_MAX)，nextInt(value) >= 72000 才继续。
- spawnPos = 玩家上方 20+nextInt(15)、水平 ±10；
  isValidEmptySpawnBlock(phantom)；groupSize = 1 + nextInt(difficulty.id + 1)；
  逐只 createMob(phantom)、snapTo、finalizeSpawn(共享 groupData)、addEntity。

### 2.6 CatSpawner（子项 8）

逐行对照 CatSpawner.java：

- 每 1200 tick 尝试一次，不读取 spawnEnemies/规则（原版行为）。
- random player；spawnPos = 玩家 ±(8..31)；hasChunksAt ±10。
- SpawnPlacements.isSpawnPositionOk(CAT)。
- 村庄分支：isCloseToVillage(spawnPos, 2) -> 已占用 HOME POI 48 格计数 > 4
  且附近猫 < 5 -> spawnCat(makePersistent=false)。
- 小屋分支：structureWithPieceAt(spawnPos, minecraft:swamp_hut)（26.1
  StructureTags.CATS_SPAWN_IN 中本仓库会真实生成的结构）且 16 格内无猫
  -> spawnCat(makePersistent=true)。
- 两者都不满足时只计数，不生成。

### 2.7 VillageSiege（子项 9，显式未实现）

原版依赖：isBrightOutside、clockManager 的 ROLL_VILLAGE_SIEGE 时间标记、
村庄 DistanceTracker、20 只僵尸状态机。本仓库没有 clock 时间线与村庄
DistanceTracker，因此：

- VillageSiege::tick 只在 spawnEnemies 时递增 villageSiegeTicks /
  villageSiegeUnimplemented，并每进程输出一次 stderr。
- **绝不生成任何僵尸**；custom_spawner 测试对此做负断言。

### 2.8 SpawnGroupData 与 finalizeSpawn（子项 10）

- SpawnGroupData 为值类型：provided（对应原版 null）、isBaby、shouldSpawnBaby、
  babySpawnChance（默认 0.05）、groupSize、canSpawnJockey、isZombieGroup。
- Mob::finalizeSpawn 新增两个重载：
  - SpawnGroupData finalizeSpawn(World&, SpawnGroupData, EntitySpawnReason)
    —— 运行期，使用 World::currentDifficultyAt 并允许生成骑士乘客；
  - SpawnGroupData finalizeSpawn(Random&, float specialMultiplier,
    SpawnGroupData, EntitySpawnReason) —— 世界生成 worker / 无 World 夹具。
- 原 void finalizeSpawn(World&, reason) 与 void finalizeSpawn(Random&, reason)
  保留，转发到新重载（空组数据、special=0）。
- 分派（源码对照）：
  - AgeableMob（26 种）：groupData 为 null 时新建 5% 组数据；仅
    groupSize > 0 时按 babySpawnChance 判定幼体；groupSize++；然后 Mob 基类。
  - Zombie 家族（zombie/drowned/husk/zombie_villager）：先 Mob 基类，再
    canPickUpLoot（55%*special，非 CONVERSION），再新建 ZombieGroupData
    （5% 幼体），幼体时执行鸡骑士逻辑。
  - Slime/MagmaCube：sizeScale = nextInt(3)，<2 且 nextFloat < 0.5*special 时 +1；
    size = 1 << sizeScale；setSize(size, true)；然后 Mob 基类。
  - Spider：Mob 基类；World 重载里 nextInt(100)==0 时生成 skeleton 并
    startRiding，addEntity 后真实进入 World。
  - 其余类型：仅 Mob 基类（追随范围三角分布 + 5% 左手）。

### 2.9 Slime/MagmaCube 尺寸与幼体尺寸（子项 11、14）

- Mob::setSize：clamp 1..127；refreshDimensions；MAX_HEALTH = size*size；
  MOVEMENT_SPEED = 0.2+0.1*size；ATTACK_DAMAGE = size；magma_cube 额外
  ARMOR = size*3；updateHealth 时 setHealth(maxHealth())。
- Mob::getDimensions：slime/magma 先按 size 缩放；幼体按品种表缩放；
  最后乘 Scale 属性（LivingEntity.getScale）。
- 幼体表：axolotl/chicken/cow/mooshroom/fox/horse/donkey/zombie_horse/
  llama/trader_llama/panda/rabbit/turtle/zombie 家族使用源码固定值；
  其余 Animal 使用 LivingEntity.getAgeScale 的 0.5（已注明 TODO 逐品种复核）。

### 2.10 timeSinceRest（stats 的受限替代）

- 26.1 PhantomSpawner 读取 ServerStatsCounter 的 Stats.TIME_SINCE_REST，
  本仓库没有 stats 系统。因此：
  - ServerPlayer::timeSinceRest 在非睡眠状态每 tick +1（对应
    ServerPlayer.tick 的 awardStat(TIME_SINCE_REST)）；
  - ServerPlayer::sleepInBedAt 成功时归零（对应 startSleeping 的 resetStat）。
- 这是 **stats 的受限替代**，不是完整统计系统；文档与代码注释都显式标注。

### 2.11 测试（子项 15）

新增 tests/custom_spawner_tests.cpp（CTest custom_spawner，参数
assets/worldgen26_1）。全部为真实行为断言：

- 规则持久化：saveWorldGameRules/loadWorldGameRules 对三个新键往返；
  旧 level.dat 的 doPatrolSpawning/doInsomnia/doTraderSpawning 映射为 26.1 键。
- 规则门控：spawnMobs=false 时整段跳过（ticks=1、skippedSpawnMobsDisabled=1、
  所有计时器不推进、0 产出）；三个规则分别关闭时对应 attempts=0 且 0 产出；
  randomTickSpeed=0 且无可随机刻区块时幻翼仍通过 tickChunks 提前返回路径生成。
- WanderingTrader：计时初值 1200/24000/25；meeting POI 作为 reference（±48 轴距）；
  1 商人 + 2 羊驼；羊驼 isLeashed；despawnDelay=48000 且归零后 discard；
  无玩家计数；无合法位置计数。
- Patrol：首次尝试后 nextTick 落在 [12000,13200)，其后 50 tick 不再尝试；
  Easy/Normal/Hard 各 400 次强制尝试，成功率 0.1925/0.2325/0.21（1/5 收敛），
  组大小分别 2/3/4（ceil(effective)+1），均在 2..5 且位置在玩家附近；
  spawnEnemies=false 与 PEACEFUL 0 产出。
- Phantom：TIME_SINCE_REST=72000 时 0 产出且 rejection>0；=1000000 时
  组大小 1..4、上浮 20..34 格、水平 ±10；白天 skyDarken=0 拒绝；
  玩家 y < seaLevel 拒绝；入睡归零、醒来每 tick +1。
- Cat/VillageSiege：无村庄不生成并计数；5x5 已占用床 POI 网格下生成猫且
  位置在 8..31 格环内；VillageSiege 计数 >0 且僵尸恒为 0。
- finalizeSpawn：AgeableMob 5%（2000 次 -> 60..140）；groupSize==0 不生成幼体；
  babySpawnChance 1.0/0.0 强制；Slime 尺寸仅 1/2/4 且生命/最大生命/宽度同步；
  Zombie 6000 次幼体 5%（200..400）与鸡骑士 0.25%（1..80）；
  Spider 3000 次骷髅骑士 1%（5..80）；幼体鸡/牛碰撞箱；
  Age/IsBaby/Size 的 NBT 编解码往返。

运行结果：

    cmake --build build -j8
    ./build/custom_spawner_tests assets/worldgen26_1   # 0.1 s
    cd build && ctest --output-on-failure              # 70/70 通过（约 46 s）

CTest 总数由 69 增至 70。

### 2.12 既有测试的 S-5 适配

- tests/mob_spawning_tests.cpp：supportedMobTypeIds 由资产集 55 条变为
  58 条（新增 phantom / trader_llama / wandering_trader），断言改为
  assetTypes.size() + 3 并逐个检查三个新类型。
- tests/natural_spawner_tests.cpp：
  - 所有 NaturalSpawner 夹具显式关闭 spawnPatrols/spawnPhantoms/
    spawnWanderingTraders，避免 S-5 的 CustomSpawner 污染 N-01..N-07 的计数；
  - N-02 的 A 侧统计范围由 x < 80 改为 x < 64。原因：区块 5 起进入 A/B
    128 格交集（B 未满即可刷怪），而 spawnCategoryForPosition 的组内漂移
    最多把 x=80 的起点降到 65；原测试的 x<80 假设会被 overlap 区块漂移污染。
    这是测试夹具鲁棒性修正，不改变 NaturalSpawner 语义。

## 3. 明确没做的部分（含影响与 TODO 位置）

1. **VillageSiege**：显式未实现。影响：夜间村庄不会发生僵尸围攻。
   位置：src/worldgen/custom_spawners.cpp 的 VillageSiege::tick。
2. **流浪商人 SavedData**：wandering_trader.dat 的 spawn_delay/spawn_chance
   未持久化，重启后回到 24000/25。位置：custom_spawners.hpp 类注释。
3. **巡逻队长旗帜与 AI 巡逻**：Raid.getOminousBannerInstance、findPatrolTarget、
   PatrollingMonster 的 patrol_target/patrolling 字段未建模；装备持久化会拒绝
   非空主/副手，因此不能伪造旗帜。位置：PatrolSpawner::spawnPatrolMember。
4. **CAN_PILLAGER_PATROL_SPAWN 环境属性**：本仓库没有环境属性系统，按 26.1
   主世界默认值 true 继续。影响：自定义维度/数据包无法关闭巡逻。
5. **DifficultyInstance 是受限实现**：effectiveDifficulty = 基础难度 * 0.75，
   没有 inhabitedTime、全局时间与月相项。影响：Slime special 倍率、巡逻组大小、
   幻翼难度门槛只取源码下界；Hard 实际可到 4.5（组大小 5）的情况未覆盖。
6. **CatSpawner 村庄判定**：用「32 格内存在已占用村庄 POI」替代 PoiManager 的
   sectionsToVillage（village DistanceTracker）；仅 swamp_hut 参与 CATS_SPAWN_IN。
   影响：远离村庄中心的猫生成距离与原版可能不同；其他 CATS_SPAWN_IN 结构
   （若数据包自定义）不会生成猫。位置：isCloseToVillage 与 CatSpawner::tick。
7. **finalizeSpawn 的群系变体**：羊颜色、马/驴/骆驼变体、兔/狼/青蛙/牛/猪/鸡
   变体、猫/豹猫变体、僵尸村民职业等需要 EntityDataSerializer / 注册表 / 群系
   标签；本阶段不生成任何变体数据，也不默认写入错误变体。位置：
   mob.cpp 的 finalizeSpawn 分派（仅 TODO 注释，没有伪造字段）。
8. **难度驱动装备**：Zombie.populateDefaultEquipmentSlots/Enchantments、
   Drowned 的 nautilus shell/trident、Husk 的 camel_husk 均未实现；
   装备持久化当前直接拒绝非空手，避免存盘丢失。位置：mob.cpp。
9. **Spider 随机药水效果**：HARD + 10%*special 的 SpiderEffectsGroupData 未实现
   （不消耗随机数，与源码 RNG 序列有差异）。位置：mob.cpp spider 分支。
10. **Zombie canBreakDoors 字段**：没有寻路，字段未建模；为保持随机消耗与源码
    一致，仍执行一次 nextFloat。位置：mob.cpp zombie 分支。
11. **幼体尺寸逐品种核对**：仅对源码显式覆写 BABY_DIMENSIONS 的品种填了固定值，
    其余默认 0.5；TODO(S-5) 在 babyDimensionsFor 中。
12. **getMaxSpawnClusterSize 双表**：S-1 的 Mob 虚函数仍返回 4，运行期使用 S-2 的
    spawnClusterSize 表；S-5 未合并（沿用 S-4 的 TODO）。
13. **customSpawner 状态未存档**：nextTick/spawnDelay/spawnChance 均在内存中。
14. **没有跑真实 26.1 服务端差分**：以上全部是「源码对照 + C++ 回归」，
    不是原版等价证明。随机序列、巡逻队长、村庄距离图等细节未与原版逐项对拍。

## 4. 留给 S-6 / 后续阶段的接口

- **运行期调用**：
  - World::tickCustomSpawners(bool spawnEnemies)（已在 tickChunks 接入）；
  - World::customSpawners() 暴露五个 spawner 与 CustomSpawnerStats；
  - 各 spawner 的 set*ForTesting 钩子只改计时/概率状态，不绕过真实判定。
- **finalizeSpawn**：
  - Mob::finalizeSpawn(World&, SpawnGroupData, EntitySpawnReason)；
  - Mob::finalizeSpawn(Random&, float specialMultiplier, SpawnGroupData, reason)
    供世界生成 worker 使用；
  - World::currentDifficultyAt(Pos) 是 DifficultyInstance 的唯一接入点；
  - Mob::setAge/setBaby/setSize/getDespawnDelay/setDespawnDelay。
- **规则**：WorldGameRules 三个新键由 ServerWorldSet::open 注入
  World::spawnPatrols/spawnPhantoms/spawnWanderingTraders。
- **后续若实现村庄 DistanceTracker / clock 时间标记**：
  - 把 isCloseToVillage 换成真正的 sectionsToVillage；
  - 在 VillageSiege::tick 里接入 ROLL_VILLAGE_SIEGE 与 20 僵尸状态机；
  - 把 CAN_PILLAGER_PATROL_SPAWN 接到环境属性系统。
- **后续若实现装备/变体注册表**：
  - 先扩展 entity_codec 的 equipment 持久化（当前显式拒绝）；
  - 再在 finalizeSpawn 中填 populateDefaultEquipmentSlots / 变体数据，
    并同步更新 custom_spawner 测试的巡逻队长/装备断言。

## 5. 验证

    cmake --build build -j8
    ./build/custom_spawner_tests assets/worldgen26_1
    cd build && ctest --output-on-failure

结果：Release 构建通过；custom_spawner 0.09 s 通过；完整 CTest 70/70 通过
（约 46 s）。既有红石/流体/光照/随机刻/实体刻顺序未改变；本次只新增
customSpawners 段（位于随机刻之后）与 finalizeSpawn 的品种细化。

### 追加（评审后的组数据接线与验证口径）

- `NaturalSpawner::spawnCategoryForPosition` 与生成期
  `spawnMobsForChunkGeneration` 现在跨组成员传递 `SpawnGroupData`：
  `AgeableMob` 的 5% 幼体（要求 `groupSize > 0`）在自然刷怪与区块生成期都会生效。
  生成期没有 `World` 难度，`specialMultiplier` 固定取 `1.0F`（Normal），与运行期
  `World::currentDifficultyAt` 的差异仍属未实现项，不声称与原版逐值一致。
- 全量 CTest 以 `ctest -j8` 或串行运行验证为 70/70；`ctest -j24` 在本机 24 逻辑核上会把
  世界生成与网络测试过订阅，偶发 I/O / backpressure 等待超时（standalone 与 `-j8` 稳定），
  属于测试调度的资源竞争，不是模拟语义失败。测试代码本身的正确性断言语义未放宽。
