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
