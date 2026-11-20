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

> **状态**：S-3 已实现（含一条**当前架构限制**：默认 asyncWorldGenLight=true 时
> 生成期拿不到本区块光照，亮度门槛规则 fail-closed 不刷怪，见第 4 节第 1 条）。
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
| skyBrightness / blockBrightness / maxLocalRawBrightness | Level.getBrightness / getMaxLocalRawBrightness | 先读中心区块区段的持久化光照层（磁盘恢复），再读 Light 阶段内联算出的 PrecomputedChunkLight；都没有时按原版「未照明 = 0」处理，hasLightData() 用于区分「真的 0」与「没有数据」。getSkyDarken() 在原版 WorldGenRegion 恒 0 |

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
  另加 **async 光照**的确定性断言：asyncWorldGenLight=true 下 8x8 区块 entities() 恒 0，
  且 chunkGenerationSpawnWithoutLightCount() == 64（缺光照路径可观察，不静默）。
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

1. **默认异步光照下生成期不刷怪（当前架构限制，最重要的未做项）**。
   asyncWorldGenLight=true（服务端默认）时 Light 阶段只投递 LightService 工作、不内联计算，
   SPAWN 阶段读不到本区块光照；区域亮度因此按「未照明 = 0」处理，
   getRawBrightness > 8 一类规则 fail-closed。
   影响：**默认配置下区块生成期不会产出 CREATURE**；G-01 用确定性断言固定这一行为，
   G-02/G-03/G-05 的「真实产出」使用 asyncWorldGenLight=false。
   位置：natural_spawner.hpp 的 noteChunkGenerationSpawnLightAvailability 注释、
   noise_chunk_generator.cpp 的 spawnOriginalMobs。
   TODO：把 SPAWN 推迟到主线程光照发布之后，或在生成期同步算光（两者都会改变光照/调度
   时序，属于光照阶段与 S-6 的协同工作，本阶段不擅自改）。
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
