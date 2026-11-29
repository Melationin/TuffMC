# Batch 4 — BlockEntityType 注册表扩容 13 → 49

对照源码：`/home/zhddsj/cpp/net/minecraft/world/level/block/entity/*.java`（26.1）、
`BlockEntityType.java`、`BlockEntity.java`、`BaseSpawner.java`、
`RandomizableContainer.java`、`trialspawner/*.java`、`vault/*.java`，以及导出的
`assets/protocol775/block_entity_types.tsv`（49 行）。
本文件只记录**本批次新增/修改**的边界与剩余 `TODO`；
`docs/block-functionality-plan.md` 仍是总体计划。

## D0 结论先行：`terrain_codec.cpp` 一个字节都没有改

任务书的红线要求 `src/world/chunk/terrain_codec.cpp` 与 `src/world/chunk/region.cpp`
不得修改，同时又要做 BE 扩容。这两条可以同时满足，理由来自读代码：

1. `terrain_codec.cpp` 的 `block_entities` 分支（`decodeChunkNbt`，约 1034-1097 行）
   **只对 `minecraft:piston` / `piston` 做类型相关的校验**
   （`parseMovingPistonEntity` + `movingPistonTerrainCells` 的双向配对）。
   其它一切 id 一律 `result.blockEntities.assign(list.begin(), list.end())` 原样收下。
   它从来没有“认识”过 BE 类型，也就没有“注册表”需要扩容。
   `hasUnsupportedBlockEntities` 只在 piston 校验失败时被置位。
2. `hasUnsupportedBlockEntities` 的消费者是 `WorldChunkManager::installLoaded`
   （`residency_persistence.cpp:83`），拒绝整块的唯一触发条件就是上面那条 piston 校验，
   因此**新增 36 种 BE id 不会让任何区块被拒绝**。
3. 真正需要“认识”类型的是 `loadBlockEntityFromNbt`
   （`src/world/block/entity/block_entity.cpp`），输入来自
   `installManagedChunk`（`chunk_storage.cpp:488-496`）逐条调用的结果。
   未注册的 id 在那里落成 `UnknownBlockEntity`（无损保留），**不会**抛异常、
   也不会让 `installManagedChunk` 失败。

所以本批次把全部 BE 编解码收敛在 `block_entity.cpp` 的 `kTypeDescs` 表 + 骨架
`saveAdditional`/`loadAdditional` 里，`terrain_codec.cpp` 与 `region.cpp`
**均未改一行**。
`tests/block_entity_registry_tests.cpp` 的 `testUnknownBlockEntityStillRejected`
断言未知 id 仍按既有逻辑保留、不会被静默升级成已知类型。

## D1 BlockEntityType 枚举 13 → 49

### 顺序不变式

`include/redstone/world/block/entity/block_entity.hpp`：

```cpp
enum class BlockEntityType : std::uint8_t {
  Unknown = 0,
  Furnace = 1,          // 协议 id 0
  Chest, TrappedChest, EnderChest, Jukebox, Dispenser, Dropper,
  Sign, HangingSign, MobSpawner, CreakingHeart, Piston, BrewingStand,
  EnchantingTable, EndPortal, Beacon, Skull, DaylightDetector, Hopper,
  Comparator, Banner, StructureBlock, EndGateway, CommandBlock,
  ShulkerBox, Bed, Conduit, Barrel, Smoker, BlastFurnace, Lectern, Bell,
  Jigsaw, Campfire, Beehive, SculkSensor, CalibratedSculkSensor,
  SculkCatalyst, SculkShrieker, ChiseledBookshelf, Shelf,
  BrushableBlock, DecoratedPot, Crafter, TrialSpawner, Vault,
  TestBlock, TestInstanceBlock, CopperGolemStatue,
  Count,                // == 50
};
```

- `static_assert(uint8_t(Count) == 50)`、`static_assert(uint8_t(Furnace) == 1)`。
- `blockEntityProtocolId(type) == int(type) - 1`（TSV 第 0 行是 `minecraft:furnace`）。
- **注意**：26.1 的 `BlockEntityType.java` 字段声明顺序与协议 id 顺序不同，
  本实现以导出的 TSV 为准。`tests/block_entity_registry_tests.cpp` 把 49 个 id
  内联成数组逐行比对，防止 TSV 与枚举各改各的。

### `kTypeDescs` 表

`src/world/block/entity/block_entity.cpp` 的 `kTypeDescs` 现在有 50 项
（Unknown + 49），**下标严格等于 `uint8_t(BlockEntityType)`**。
本批次落地过程中曾把新增条目追加在表尾，导致
`blockEntityTypeDesc(BlockEntityType::Piston)` 返回 Chest 的描述符（18 个 CTest 立刻炸）；
已改为按协议顺序重排，并加了编译期断言：

```cpp
constexpr bool kDescTableAligned =
    allDescTypesMatch(std::make_index_sequence<kTypeDescs.size()>{});
static_assert(kDescTableAligned,
              "kTypeDescs index must equal uint8_t(BlockEntityType)");
```
## D2 36 个骨架类型的最小 NBT 骨架

### 设计

新增 `SkeletonBlockEntity`（零虚表，`static_assert(!is_polymorphic_v<...>)`）：

| 成员 | 作用 |
|---|---|
| `std::vector<nbt::Tag> fields` | 按 `knownNbtFields` 顺序保存**原始 Tag** |
| `std::vector<bool> known` | 仅用于区分“读到缺省值”与“没读到”，不参与编码 |
| `isSkeletonType(BlockEntityType)` | 36 种的 constexpr 集合 |

`skeletonLoadAdditional` 把 `knownNbtFields` 里出现的键整棵 `nbt::Tag` 复制进
`fields[i]`（Tag 类型、`listElementType`、`compoundOrder` 全部保持）；
`skeletonSaveAdditional` 原样回写。不在这张表里的键照旧由既有的
`captureExtraFields` 放进 `BlockEntity::extraNbt`，同样原样回写。

这样既满足“未实现的字段保留原始 Tag 原样回写，不丢数据”，又不需要给 36 个类型
各写一个带真实成员的 C++ 结构体（那些属于 Batch 5/9/10）。

`skeletonBlockEntityField(be, key)` 是按 NBT 键名读取骨架字段的只读访问器，
供测试与调试使用；Batch 5/9/10 装上真实成员后它会退化为冗余入口，届时删除。

### 每个类型的 NBT 键（逐条对照 Java `saveAdditional`/`loadAdditional`）

下表的键全部取自对应 Java 方法的字面量，**没有一项是猜的**。
`BlockEntity.java` 的基类 `saveAdditional` 是空实现，所以“没有覆写”= 没有 BE 自有字段。

| # | 类型 | Java 依据 | `knownNbtFields` |
|---|---|---|---|
| 4 | `ender_chest` | `EnderChestBlockEntity`（**无**覆写） | （空） |
| 5 | `jukebox` | `JukeboxBlockEntity.saveAdditional` | `RecordItem`, `ticks_since_song_started` |
| 8 | `sign` | `SignBlockEntity.saveAdditional` | `front_text`, `back_text`, `is_waxed` |
| 9 | `hanging_sign` | `HangingSignBlockEntity extends SignBlockEntity`（无自己的覆写） | 同 sign |
| 10 | `mob_spawner` | `BaseSpawner.save` / `load` | `Delay`, `MinSpawnDelay`, `MaxSpawnDelay`, `SpawnCount`, `MaxNearbyEntities`, `RequiredPlayerRange`, `SpawnRange`, `SpawnData`, `SpawnPotentials` |
| 11 | `creaking_heart` | `CreakingHeartBlockEntity.saveAdditional` | `creaking` |
| 14 | `enchanting_table` | `EnchantingTableBlockEntity.saveAdditional` | `CustomName` |
| 15 | `end_portal` | `TheEndPortalBlockEntity`（**无**覆写） | （空） |
| 16 | `beacon` | `BeaconBlockEntity.saveAdditional` | `primary_effect`, `secondary_effect`, `Levels`, `CustomName`, `lock` |
| 17 | `skull` | `SkullBlockEntity.saveAdditional` | `profile`, `note_block_sound`, `custom_name` |
| 18 | `daylight_detector` | `DaylightDetectorBlockEntity`（**无**覆写） | （空） |
| 21 | `banner` | `BannerBlockEntity.saveAdditional` | `patterns`, `CustomName` |
| 22 | `structure_block` | `StructureBlockEntity.saveAdditional` | `name`, `author`, `metadata`, `posX`, `posY`, `posZ`, `sizeX`, `sizeY`, `sizeZ`, `rotation`, `mirror`, `mode`, `ignoreEntities`, `strict`, `powered`, `showair`, `showboundingbox`, `integrity`, `seed`（19 个） |
| 23 | `end_gateway` | `TheEndGatewayBlockEntity.saveAdditional` | `Age`, `exit_portal`, `ExactTeleport` |
| 24 | `command_block` | `CommandBlockEntity.saveAdditional` + `BaseCommandBlock.save` | `Command`, `SuccessCount`, `CustomName`, `TrackOutput`, `LastOutput`, `UpdateLastExecution`, `LastExecution`, `powered`, `conditionMet`, `auto` |
| 26 | `bed` | `BedBlockEntity`：**没有** `saveAdditional`，颜色来自 `BedBlock.getColor()` | `color`（登记为已知键，见下） |
| 27 | `conduit` | `ConduitBlockEntity.saveAdditional` | `Target` |
| 31 | `lectern` | `LecternBlockEntity.saveAdditional`（空书时两者都不写） | `Book`, `Page` |
| 32 | `bell` | `BellBlockEntity`（**无**覆写，字段全是 transient） | （空） |
| 33 | `jigsaw` | `JigsawBlockEntity.saveAdditional` | `name`, `target`, `pool`, `final_state`, `joint`, `placement_priority`, `selection_priority` |
| 34 | `campfire` | `CampfireBlockEntity.saveAdditional` | `Items`, `CookingTimes`, `CookingTotalTimes` |
| 35 | `beehive` | `BeehiveBlockEntity.saveAdditional` | `bees`（**小写**）, `flower_pos` |
| 36 | `sculk_sensor` | `SculkSensorBlockEntity.saveAdditional` | `last_vibration_frequency`, `listener` |
| 37 | `calibrated_sculk_sensor` | 继承 `SculkSensorBlockEntity`（只覆写 `getListener`） | 同上 |
| 38 | `sculk_catalyst` | `SculkCatalystBlockEntity.saveAdditional` → `SculkSpreader.save` | `cursors`, `stats.total`, `stats.count`, `stats.max`, `stats.avg` |
| 39 | `sculk_shrieker` | `SculkShriekerBlockEntity.saveAdditional` | `warning_level`, `listener` |
| 40 | `chiseled_bookshelf` | `ChiseledBookShelfBlockEntity.saveAdditional` | `Items`, `last_interacted_slot` |
| 41 | `shelf` | `ShelfBlockEntity.saveAdditional` | `Items`, `align_items_to_bottom` |
| 42 | `brushable_block` | `BrushableBlockEntity.saveAdditional` | `item`, `hit_direction`, `LootTable`, `LootTableSeed`, `components` |
| 43 | `decorated_pot` | `DecoratedPotBlockEntity.saveAdditional` | `sherds`, `item`, `LootTable`, `LootTableSeed`, `components` |
| 44 | `crafter` | `CrafterBlockEntity.saveAdditional` + `addDisabledSlots` + `addTriggered` | `crafting_ticks_remaining`, `Items`, `LootTable`, `LootTableSeed`, `disabled_slots`, `triggered` |
| 45 | `trial_spawner` | `TrialSpawner.store` → `TrialSpawnerStateData.Packed` + `TrialSpawner.FullConfig` | `registered_players`, `current_mobs`, `cooldown_ends_at`, `next_mob_spawns_at`, `total_mobs_spawned`, `spawn_data`, `ejecting_loot_table`, `normal_config`, `ominous_config`, `target_cooldown_length`, `required_player_range` |
| 46 | `vault` | `VaultBlockEntity.saveAdditional` | `config`, `shared_data`, `server_data` |
| 47 | `test_block` | `TestBlockEntity.saveAdditional`（**无** `super`） | `mode`, `message`, `powered` |
| 48 | `test_instance_block` | `TestInstanceBlockEntity.saveAdditional`（**无** `super`） | `data`, `errors` |
| 49 | `copper_golem_statue` | `CopperGolemStatueBlockEntity`（**无**覆写；姿态在 `POSE` 方块属性里） | （空） |

**留了 TODO / 需要记录差异的点**：

- `bed` 的 `color`：原版**不写**这个键。本实现把它登记成“已知键”而不是丢给
  `extraNbt`，因为一旦外部 NBT 里出现 `color`，让它进 `extraNbt` 会与
  `BedBlock.getColor()` 的方块状态语义形成两个真值来源。骨架**不会**在保存时
  凭空补写 `color`（`saveAdditional` 只写读到的字段），因此往返仍然恒等。
- `hanging_sign` 与 `sign` 共用同一张键表：`HangingSignBlockEntity` 没有自己的
  `saveAdditional`，直接继承 `SignBlockEntity` 的实现。
- `calibrated_sculk_sensor` 与 `sculk_sensor` 共用同一张键表：前者只覆写了
  `getListener`，持久化完全继承。
- `TrialSpawnerConfig` / `VaultConfig` 的**内部**结构（`spawn_range`、`loot_table` 等）
  本轮不解析：`normal_config`/`ominous_config`/`config` 这些子复合标签整棵原样往返，
  解析留给 Batch 10。
### 关键设计决定：骨架**不做** `buildUpdateTag`（协议同步）

任务书 D1.5 要求不给还没实现的 BE 绑协议同步。实现上：

```cpp
.buildUpdateTag = nullptr,
.analogOutput = nullptr,
```

`encodeBlockEntityUpdatePacket`（`wire.cpp:565-573`）、
`World::snapshotChunk` 的协议段（`chunk_storage.cpp:1196-1204`）与
`server_main.cpp:1396-1403` 都对 `buildUpdateTag == nullptr` 直接跳过，
因此新增类型**不会**向客户端发送任何 `block_entity_data` 包。
既有 13 种保留 Batch 4 之前的 `noUpdateTag` 桩（恒返回 false，同样不产包），
行为零变化。`testProtocolOrderMatchesEnum` 对“除 Piston 外没有类型能产出包”做了断言。

### 关键设计决定：骨架**不**开 `AutoEnsureOnPlace`

`ensureBlockEntity`（`block_updates.cpp:163-188`）由 `desc.autoEnsureOnPlace()` 门控，
调用点在 `setBlock` 的 `flags & 512` 分支（`block_updates.cpp:669`）。
骨架类型本轮没有业务逻辑，打开它会在每次放置告示牌/床/旗帜时多分配一个空对象、
并额外触发一次 `blockEntityMutationObserver`（会把区块标脏）。
批 5/9/10 实现业务逻辑时再逐个打开：

```cpp
// TODO(Batch 5)：sign / hanging_sign / banner / skull / bed / campfire / beehive /
//                lectern / jukebox / decorated_pot / copper_golem_statue 实现业务
//                逻辑后，打开 AutoEnsureOnPlace 与对应的 buildUpdateTag。
// TODO(Batch 9)：chiseled_bookshelf / crafter / shelf / brushable_block
// TODO(Batch 10)：command_block / structure_block / jigsaw / beacon / conduit /
//                 trial_spawner / vault / sculk_* / end_gateway / mob_spawner /
//                 creaking_heart / test_block / test_instance_block
```

## D2 附带：`bindBlockEntityType` 覆盖 201 个方块

`bindBlockEntityType` 重新组织为两段：

1. **既有 13 种**：保留原来的指针 / `BlockClassFlag` 判定，顺序与 Batch 4 之前
   **相同**，只插入了 `ENDER_CHEST` 这一条（它带 `BlockClassFlag::Chest`，
   必须排在 `block.isChest()` 之前，否则会被错标成 `Chest`）。
2. **新增 36 种**：`blockEntityTypeByName` 按名称族（`*_sign` / `*_hanging_sign` /
   `*_banner` / `*_skull` / `*_head` / `*_shelf` / `*_copper_golem_statue` /
   `*_command_block`）与单例名逐条判定；`Bed` 走既有的 `BlockClassFlag::Bed`。

覆盖核对：`assets/block26_1` 的 `has_block_entity` 标记共 **201 个方块**，
与 `BlockEntityType.java` 里 49 个 `register(...)` 的 `Blocks.*` 实参并集
**完全一致**（两个集合差集为空，用脚本对比过）。
`testBlockEntityTypeBindings` 对每个族抽样断言，并对无标记方块做反向断言。

三个踩过的坑（都已修复并写进代码注释）：

| 现象 | 原因 |
|---|---|
| `ender_chest` 被标成 `Chest` | 它带 `BlockClassFlag::Chest`，必须排在 `isChest()` 之前 |
| `command_block` 绑不上 | 后缀 `_command_block` 匹配不到 `minecraft:command_block`（无前导下划线） |
| `copper_golem_statue` 绑不上 | 同上，未氧化的名字没有前导下划线 |

## D3 回归保护

### 现有 13 种 BE 的行为零变化

1. **枚举值**：`Furnace=1, Chest=2, TrappedChest=3, Dispenser=6, Dropper=7,
   Piston=12, BrewingStand=13, Hopper=19, Comparator=20, ShulkerBox=25,
   Barrel=28, Smoker=29, BlastFurnace=30`。13 种全部保留了原来的描述符条目
   （`create` / `saveAdditional` / `loadAdditional` / `preRemoveSideEffects` /
   `registerTicker` / `unregisterTicker` / `onLoaded` / `onBlockStateUpdated` /
   `onOpenCountChanged` / `analogOutput` / `knownNbtFields` 逐字段未改），
   只是搬到了新下标上。
2. `testLegacyTypesByteIdentical` 对 comparator / piston / chest / hopper /
   blast_furnace / brewing_stand 六族做**逐字节** NBT 往返比较
   （`nbtEqual` 比较 Tag 类型、数值、文本、`listElementType`、`compoundOrder`、
   list 顺序与 compound 键集合），并断言输出键序与 Batch 4 之前完全一致。
3. 既有 98 个 CTest 一个都没有放宽：`testDescriptorsAndCast` /
   `testBlockEntityTypeDescHooksAndMetadata` 的断言原样保留。

### 既有测试的改动清单（必须显式说明）

Batch 4 之后，`sign` / `mob_spawner` / `lectern` / `banner` / `decorated_pot` /
`shulker_box` 等 id 不再落到 `UnknownBlockEntity`，因此 5 个既有测试里
“把 sign/spawner 当作未知 BE”的断言必然要改。
**改的都是「类型身份」，不是「数据内容」**：

| 文件 | 改动 | 数据断言是否变化 |
|---|---|---|
| `tests/block_entity_tests.cpp` | `UnknownBlockEntity` 无损保留用例改用真正未注册的 `minecraft:not_a_real_block_entity` | 否（仍断言 CustomName / patterns 逐字节保留） |
| `tests/containers_tests.cpp` | 两处 sign 用例改断言 `BlockEntityType::Sign` + `skeletonBlockEntityField(...)`；`lectern` 由 `Unknown` 改为 `Lectern`，并新增一条真正未知 id 仍为 `Unknown` 的反向断言 | 否（仍断言 `is_waxed` 往返） |
| `tests/terrain_codec_tests.cpp` | spawner / sign 改为骨架类型 + `skeletonBlockEntityField` | 否（`Delay=120`、`SpawnData.entity.id=zombie`、`is_waxed=1`、`front_text.messages.size()=2` 全部保留） |
| `tests/chunk_map_tests.cpp` | spawner 改为骨架类型 | 否（`Delay=42` 保留） |
| `tests/world_chunk_manager_tests.cpp` | sign 的构造改为走 `loadBlockEntityFromNbt`，读取改 `skeletonBlockEntityField` | 否（`is_waxed=1`、`front_text.messages[0]="Keep Me"` 保留） |

`containers_tests` 里 `lectern == Unknown` 那条断言原本是在**验证「未实现」**；
Batch 4 之后它已经不成立，改成“注册为 `Lectern`”并补一条真正未知 id 的反向断言，
保证 `Unknown` 回退路径仍被覆盖。
### 新增测试

`tests/block_entity_registry_tests.cpp`（新文件，6 组断言）：

1. `testProtocolOrderMatchesEnum` — 49 个 id 与枚举/描述表逐行对齐；
   除 Piston 外没有任何类型能产出协议同步包；骨架类型 `buildUpdateTag == nullptr`。
2. `testEveryTypeRoundTripsEmptyState` — 49 种类型各 create → save → load → save，
   两次 save **逐字节相同**；骨架类型空状态不产生任何已知字段，
   且 `flags == 0` / 无 ticker / 无 tick / 无 analogOutput / 不自动挂 BE。
3. `testKnownFieldsRoundTripLosslessly` — `front_text` 的嵌套
   `compoundOrder` / `listElementType` / `messages` 逐字节保持；
   `patterns` 空列表仍保留 `listElementType=10`；`bed` 断言“原版 NBT 里没有 color”；
   未建模字段走 `extraNbt` 后仍原样回写（含空 `TAG_List` 的 `listElementType=0`）。
4. `testBlockEntityTypeBindings` — 66 条族抽样 + 5 条无标记方块的反向断言。
5. `testLegacyTypesByteIdentical` — 见上。
6. `testUnknownBlockEntityStillRejected` — 未注册 id 仍走 `UnknownBlockEntity`，
   `Unknown` 描述符仍是空壳（无 `create` / `saveAdditional` / `loadAdditional` / `id`）。

## 与计划的偏差

1. **新增了 `SkeletonBlockEntity` 这一层**。计划里没有它，但 36 个类型共用
   “存已知键 + 保留其余”的语义，逐类型写 36 个只有 `std::vector<nbt::Tag>` 的
   结构体是没有收益的重复。它保持零虚表，`matchesType` 是 36 项的 switch。
2. **`bed` 的 `color` 登记为已知键**，而原版 NBT 里没有这个键（详见上表）。
   这是“不丢数据”与“不制造第二个真值来源”之间的取舍。
3. `command_block` 的 `auto` 是 `BaseCommandBlock`/`CommandBlockEntity` 里
   唯一不与其他键同段的键（`setAutomatic` 还会改方块状态），仍登记进
   `knownNbtFields`，因为它确实出现在磁盘上。
4. **没有**给任何新增类型生成 `ChunkBlockEntitySnapshot`（协议快照）。
5. **没有打开 `AutoEnsureOnPlace`**（同上文）。

## 明确没做的事（留给 Batch 5/9/10）

1. **36 个骨架类型没有任何业务逻辑**：没有 tick、没有 menu、没有比较器信号、
   没有掉落处理、没有客户端同步。所有字段都还是“原始 NBT”形态，
   没有 `SignText` / `BannerPatternLayers` / `ResolvableProfile` 这类强类型成员。
2. **放置告示牌/床/旗帜不会自动挂 BE**（`AutoEnsureOnPlace` 未开）。
3. **客户端收不到这些 BE 的 `block_entity_data`**（`buildUpdateTag` 为 nullptr）。
4. **`TrialSpawnerConfig` / `VaultConfig` 内部结构未解析**（整棵子复合标签原样往返）。
5. **`mob_spawner` 的生成逻辑**（`BaseSpawner.serverTick`）未实现——
   本轮只保证 `Delay` / `SpawnData` / `SpawnPotentials` 不丢。
6. **没有实现任何新的 `preRemoveSideEffects`**：拆掉告示牌/箱子等不会掉落
   内部物品。`decorated_pot` / `jukebox` / `lectern` / `campfire` 的
   “拆掉时掉落内部物品”要等 Batch 5。
7. **没有实现 `end_gateway` 的传送、`beacon` 的光束、`conduit` 的潮涌效果、
   `sculk_*` 的振动系统**（Batch 6/10）。
8. **没有运行真实 26.1 服务端差分测试**：本批次结论属于「源码对照 + C++ CTest 回归」。

## 验证

- `ninja -C build`：0 error。既有 warning 与 Batch 4 之前逐条相同，无新增。
- `ctest --test-dir build --output-on-failure -j8`：**99/99 通过**
  （原 98 + 新增 `block_entity_registry`）。
