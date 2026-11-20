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

