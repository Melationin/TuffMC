# 工作日志

追加式任务记录：每个任务一次主提交，记录范围、源码依据、改动文件、测试与构建结果、明确没做的部分与 commit hash。历史条目保持原样。

# Phase 4: SavedData base class and unified atomic gzip persistence

- 范围：Codec 统一重构计划 Phase 4（仅 Phase 4）。
- 源码依据：`net/minecraft/world/level/saveddata/SavedData.java`、`net/minecraft/world/level/storage/SavedDataStorage.java`、`ServerClockManager`/26.1 `world_clocks.dat` 与 `RandomSequences.java` 既有对照结论不变。
- 改动文件：
  - 新增 `include/redstone/world/level/saved_data.hpp`（SavedData 抽象基类 + `saved_data::readGzipNbt` / `writeGzipNbtAtomic`）。
  - 新增 `src/world/level/saved_data.cpp`（读盘、DataVersion 校验、独占临时文件 + rename 原子写盘、`keepOldBackup`）。
  - `CMakeLists.txt`：`redstone_core` 增加 `src/world/level/saved_data.cpp`。
  - `include/redstone/world/chunk/storage.hpp` / `src/world/chunk/storage.cpp`：`WorldClocks : public SavedData`，删除重复的 `document_` / `dirty_` 与自带 `saveIfDirty`；`load()` 走 `loadFile`；`replaceWithGzip` / `createExclusiveTemp` / `TemporaryPath` 删除，`level.dat`（`keepOldBackup=true`）、`chunk_tickets.dat`、`game_rules.dat`、`world_gen_settings.dat` 全部改走 `writeGzipNbtAtomic`。
  - `include/redstone/world/loot/random_sequences.hpp` / `src/world/loot/random_sequences.cpp`：`RandomSequences : public SavedData`，删除重复成员与私有 `writeGzipAtomic`（原为固定 `.tmp` 名，安全性弱于新实现）。
  - `tests/codec_tests.cpp`：新增 `TestSavedData` 契约测试 7 组。
  - `docs/storage.md`：新增 “SavedData persistence” 一节。
- 公开 API：`WorldClocks::load/saveIfDirty/dirty`、`RandomSequences::load/saveIfDirty/toNbt/fromNbt/dirty/setDirty` 签名不变；错误语义不变（文件缺失返回默认值，`DataVersion != 4786` 抛 `nbt::Error`）。
- 测试：`ninja -C build` 0 error；`ctest --test-dir build --output-on-failure -j8` **93/93 通过**（含 world_clock、loot、tickets、storage、safesave_order_parity、codec）。
- 明确没做：Phase 5（次级值对象 Codec 收口、剩余 NBT 样板清理）、`game_rules`/`world_gen_settings` 收编为 SavedData 子类、通用 DataFixer。
- commit: 2ddcd06

# Phase 5: 收口次级值对象 Codec 与重复 NBT 辅助函数

- 范围：Codec 统一重构计划 Phase 5（仅 Phase 5，计划第 667~689 行）。
- 源码依据：
  - 26.1 `net/minecraft/world/level/block/state/BlockState.CODEC`（NbtOps 表示）：`Name`（String，含
    `minecraft:` 前缀）+ 可选 `Properties`（Compound<String,String>）。空属性表不写 `Properties`；
    空气规范化为 `minecraft:air`。
  - 26.1 `net/minecraft/world/item/trading/MerchantOffer` 与 `MerchantOffers`：键名/类型/写出顺序沿用
    既有的 `MerchantOffer::save` / `load` 实现（本阶段不改变任何 26.1 NBT 键名、Tag 类型或 DataVersion 4786）。
  - `Entity.addAdditionalSaveData` 系列：旧 `entity_nbt::*` 辅助函数与 `nbt_util::*` 语义等价（逐项核实见下）。
- 改动文件：
  - 新增 `include/redstone/world/block/block_nbt_codec.hpp`（32 行）：公开 `codec::NbtCodec<BlockState>`
    特化声明。刻意**不**反向 include 进 `block.hpp`，从而与 `src/world/entity/entity_nbt_helpers.hpp`
    之间不构成循环依赖。
  - `src/world/block/state.cpp`（+78 行）：实现 `NbtCodec<BlockState>::encode` / `decode`。
  - `include/redstone/world/entity/npc/merchant_offers.hpp`（+22 行）：新增 `#include "redstone/core/codec.hpp"`
    与 `codec::NbtCodec<MerchantOffer>` 特化（`encode` -> `offer.save()`；`decode` -> `MerchantOffer::load(tag)`，
    `nullopt` 时返回 `CodecErrorCode::InvalidValue`）。`MerchantOffer::save` / `load` 签名与实现原样保留。
  - `src/world/entity/entity_nbt_helpers.hpp`（+31/-64 行）：`addTag` / `intTag` / `realTag` / `strTag` /
    `field` / `integerField` / `realField` 薄转发到
    `nbt_util::putTag/intTag/realTag/strTag/getField/getInt/getReal`；
    `encodeBlockStateTag` / `decodeBlockStateTag` 转发到 `codec::NbtCodec<BlockState>`。
    旧 `entity_nbt::` 名称全部保留，实体子类源码零改动。
  - `tests/codec_tests.cpp`（+281 行）：新增 `testMerchantOfferNbtCodec` 与 `testBlockStateNbtCodec`
    （`static_assert(codec::NbtCodable<...>)`、26.1 键名/Tag 类型/写出顺序断言、往返、非法输入、
    二进制 NBT 写盘再解析）。
- `entity_nbt::addTag` 改为 `putTag` 的等价性核实：
  - 逐项对照：`entity_nbt::intTag/realTag/strTag` 与 `nbt_util` 同名函数**字面等价**；`field` 与
    `getField` 等价（都是「非 Compound 返回 nullptr，否则按键查 map」）；`integerField` 与 `getInt`
    等价（type 1..4 才取 number）；`realField` 与 `getReal` 等价（5/6 取 real，1..4 提升为 double）。
  - `addTag`：对**不重复键**逐字节等价（顺序表追加一项 + map 插入一项）；对**已存在键**旧实现会重复
    `compoundOrder.push_back` 且 `emplace` 静默失败保留旧值，新实现原地覆盖且不追加顺序项。
    已用脚本对 `src/world/entity/**/*.cpp` 全部 `addAdditionalSaveData` 定义（57 个类）做
    「自身函数体内重复键 + 沿继承链跨类重复键」双向扫描，**唯一命中**是
    `src/world/entity/projectile/shulker_bullet.cpp:348` 与 `:352` 处的
    `ShulkerBullet::addAdditionalSaveData`：该处是 `if / else if` 互斥分支，运行时同一份 compound
    只会写入一次 `Target`，不构成依赖；该文件也不在本次改动范围。
    结论：**没有**任何地方依赖「重复 addTag 产生重复 compoundOrder 项」这一病态行为。
  - 另核实：`src/core/nbt.cpp` 写出器的快路径判据是 `compoundOrder.size() == compound.size()`，
    重复顺序项只会退化为去重慢路径且仍只写一次——即便真有重复也不会产生非法 NBT，只是更保守。
- 测试与构建：
  - `ninja -C build`：0 error、0 warning（强制 touch 重编 `state.cpp` / `entity_nbt_helpers.hpp` /
    `codec_tests.cpp` 后 grep `warning:|error:` 无命中）。
  - `ctest --test-dir build --output-on-failure -j8`：**93/93 通过**（含 `codec`）。
  - 跨边界依赖：`grep -rn "redstone/network" include/redstone/core include/redstone/world src/core src/world`
    仅命中 `item_wire_codec.hpp`（唯一允许的例外）。
  - `git fsck --full`：无 error。
- 明确没做：
  - 未改动 26.1 NBT 键名 / Tag 类型 / DataVersion 4786。
  - 未收编 `src/world/chunk/terrain_codec.cpp` / `region.cpp` / `litematic.cpp` / `entity_codec.cpp` /
    `entity_codec_general.cpp` / `wire.cpp` / `recipe.cpp` / `loot_table_registry.cpp` 中的同名样板
    （红线明确禁止）。
  - 未合并 `src/world/block/entity/block_entity.cpp` 内部匿名命名空间的
    `encodeBlockStateTag/decodeBlockStateTag` 副本（同语义但返回 `std::optional<BlockState>`，
    不在本阶段范围内；后续如需可单列任务收编到新 codec）。
  - 未收编 `merchant_offers.cpp` / `gossip_container.cpp` 各自私有的 `addNbtTag/addTag` 副本
    （不在计划 5.1 列表内）。
  - 未运行真实 26.1 JVM 差分测试；本阶段结论属于「源码对照 + C++ CTest 回归」，不声称原版等价。
- commit: 0f24c5d

## Batch 1 — 零依赖低风险基建（block-functionality 分支）

- 范围：A1 `getDrops` 覆写槽 + `spawnAfterBreak`（方块经验）、A2 `rotate`/`mirror` 公共接口、
  A3 `getAnalogOutputSignal` 补齐、A4 `tickPrecipitation` Y 坐标 bug、A5 活塞 `Ignore` 语义 +
  成对方块。详细源码对照、边界与 TODO 见 [docs/batch1-infrastructure.md](docs/batch1-infrastructure.md)。
- 源码依据（只读 26.1）：`BlockBehaviour.java` / `DropExperienceBlock.java` / `SpawnerBlock.java` /
  `RedStoneOreBlock.java` / `Sculk*Block.java` / `ExperienceOrb.java` / `Enchantments.java`、
  `StairBlock.java` / `DoorBlock.java` / `BaseRailBlock.java` / `VineBlock.java` / `CrossCollisionBlock.java` /
  `StandingSignBlock.java` / `SkullBlock.java` / `BannerBlock.java` / `FrontAndTop.java`、
  `AbstractFurnaceBlock.java` / `CopperGolemStatueBlock.java` / `CandleCakeBlock.java`、
  `ServerLevel.tickChunk` + `Level.getBlockRandomPos`、`PistonBaseBlock.java` +
  `PistonStructureResolver.java` + `PushReaction.java`。
- 改动文件：
  - 新增：`include/redstone/world/block/block_transform.hpp`、`include/redstone/world/block/block_drops.hpp`、
    `src/world/block/block_transform.cpp`、`src/world/block/block_transform_overrides.{hpp,cpp}`、
    `src/world/block/block_drops.cpp`、`tests/block_transform_tests.cpp`、`tests/block_drops_tests.cpp`、
    `docs/batch1-infrastructure.md`。
  - 修改：`include/redstone/world/block/block.hpp`、`include/redstone/world/block/property.hpp`、
    `include/redstone/world/levelgen/structure.hpp`、`include/redstone/world/level/world.hpp`、
    `src/world/block/block_behaviours.cpp`、`src/world/block/entity/piston.cpp`、
    `src/world/block/redstone/signal.cpp`、`src/world/level/world_tick.cpp`、
    `src/world/levelgen/jigsaw.cpp`、`src/world/loot/loot_table.cpp`、`CMakeLists.txt`、
    `tests/block_behaviours_tests.cpp`、`tests/piston_tests.cpp`、`tests/weather_tests.cpp`。
- 构建与测试：
  - `ninja -C build`：0 error、0 新增 warning。
  - `ctest --test-dir build --output-on-failure -j8`：**95/95 通过**（原 93 + 新增
    `block_transform`、`block_drops`）。
- A4 bug 修复要点：`tickPrecipitation` 的取样坐标由 `(blockIdx >> 8) & 15`（被当作绝对 Y）
  改为 `minY + sectionBaseY + ((blockIdx >> 8) & 15)`，对齐 `ServerLevel.tickChunk` 里
  `getBlockRandomPos(minX, 0, minZ, 15)` 的 `yo == 0` + 相对偏移语义。既有测试断言未做任何
  迁就性修改；新增 `testTickChunksPrecipitationSamplesHighSections` 在 y=200 断言降水刻可达。
- A5 结论：26.1 的 `PushReaction.IGNORE` **只用于实体**（`ArmorStand.isMarker` / `Display` /
  `Interaction` / `Marker` / `OminousItemSpawner`），方块侧 0 个；`moving_piston` 与 `piston_head`
  都是 `PushReaction.BLOCK`。成对方块（床/门/高植物）在原版没有专门的活塞分支，它们都是
  `DESTROY`，另一半靠各自 `updateShape` 坍塌；本引擎这几族 `updateShape` 尚未建模，因此把配对
  的另一半一并加入 `toDestroy`。活塞更新顺序未改动。
- 明确没做：
  - `InfestedBlock.spawnInfestation`（需蠹虫实体与 `PREVENTS_INFESTED_SPAWNS` 判定）。
  - `ExperienceOrb.tryMergeToExisting`（经验总量正确，实体条数可能多于原版）。
  - `EnchantmentHelper.processBlockExperience` 的通用数据驱动效果分量；当前精确覆盖 26.1 里唯一
    真实存在的 `silk_touch -> SetValue(0)`。
  - `lectern` / `jukebox` / `chiseled_bookshelf` / `decorated_pot` / `crafter` 的模拟输出
    （对应 BE 未建模，保持无槽位而非伪造返回值）。
  - `tickChunks` 降水刻仍未逐 section 取样（`nextRandomBlockIndex()` 只产生 12 位索引，
    `>> 16 == 0`）；真正修复需要拆分与随机刻共用的 `randValue_` 序列，会改变
    `docs/update-order-audit.md` 记录的更新顺序，超出本批次约束。
  - 未运行真实 26.1 服务端差分测试；结论属于「源码对照 + C++ CTest 回归」。
- commit: 19459ec

## Batch 3 — tick 随机源与 25 个缺失 tick 绑定

- 范围（block-functionality 分支 Batch 3）：
  - C1 `ScheduledTickFn` 从 `void(World&, Pos, const BlockState&)` 改为
    `void(World&, Pos, const BlockState&, Random&)`，同步 `Block::tick` 与
    `World::tickBlockAt` 派发点，传入 `World::random`（= `ServerLevel.random` 等价物）。
  - C2 补齐 14 组（21 个方块单例）的 `tick` 绑定；对阻塞于未建机制的 13 项明确留 `TODO`
    且**不绑定空槽位**。
  - C3 复核 Batch 1 遗留的降水刻问题。
- 源码依据：`net/minecraft/world/level/block/{BlockBehaviour,FrostedIceBlock,BubbleColumnBlock,
  GrowingPlantBlock,KelpBlock,ScaffoldingBlock,BigDripleafBlock,BigDripleafStemBlock,
  FrogspawnBlock,CactusBlock,SugarCaneBlock,FarmlandBlock,CoralBlock,CoralPlantBlock,
  CoralFanBlock,CoralWallFanBlock,DirtPathBlock,HangingMossBlock,LightningRodBlock,
  TripWireHookBlock,TurtleEggBlock,MultifaceBlock}.java`、`ServerLevel.java`、`Level.java`。
- 改动文件：
  - 新增：`tests/block_tick_tests.cpp`、`docs/batch3-tick-random-and-bindings.md`。
  - 修改：`include/redstone/world/block/block.hpp`、`include/redstone/world/block/redstone.hpp`、
    `include/redstone/world/block/entity/containers.hpp`、`include/redstone/world/block/rail.hpp`、
    `src/world/block/block_behaviours.cpp`、`src/world/block/redstone/torch.cpp`、
    `src/world/block/redstone/diode.cpp`、`src/world/block/redstone/controls.cpp`、
    `src/world/block/entity/containers.cpp`、`src/world/block/rail.cpp`、
    `src/world/level/level_ticks.cpp`、`src/world/level/world_tick.cpp`、
    `tests/weather_tests.cpp`、`CMakeLists.txt`。
- C1 影响面：**21** 条既有 tick 绑定改签名（`block_behaviours.cpp` 内 6 个静态成员 +
  15 个跨 TU 自由函数，后者 13 个名称 × 声明/定义两处）；**测试夹具 0 个**
  （全仓库测试从不给 `behaviours().tick` 赋值，只判空与经 `Block::tick`/`World::tick` 间接调用）。
- C1 随机序列：**未改变消耗顺序**。既有 21 条绑定本来就直接读 `world.random`，
  传参只是把同一对象显式化；`frostedIceTick` 内 2 处 `world.random.nextInt` 改为 `random.nextInt`，
  同一对象同一顺序。验证方式：`tests/block_tick_tests.cpp` 的 `testFrostedIceTickUsesWorldRandom`
  对 8 个种子做双世界对照（A 调 tick / B 手工按原版顺序消费 `world.random`），断言计划刻
  `trigger` 完全相同；另用 16 个种子断言 tick 确实推进了 `World::random`。
  改动前后全量回归均为 97/97 → 98/98，无测试需迁就性修改。
- C2 真实实现：`bubble_column`、`kelp`/`kelp_plant`、`scaffolding`、`big_dripleaf`、
  `big_dripleaf_stem`、`frogspawn`（孵化部分）、`cactus`、`sugar_cane`、`farmland`、
  `coral_block`/`coral`/`coral_fan`/`coral_wall_fan`（各 5~10 个活变体）、`dirt_path`、
  `pale_hanging_moss`、`lightning_rod`（4 个氧化等级）、`tripwire_hook`。
- C2 保留 `TODO`（槽位保持 `nullptr`，测试有反向断言）：
  - `lectern` -> `LecternBlockEntity`（Batch 5/9）。
  - `chest`/`ender_chest` -> `ChestBlockEntity.recheckOpen`（开合动画，服务端不可观测；
    可观测的 `open` 属性与容器信号已由既有绑定覆盖）——说明后跳过，不绑空槽位。
  - `crafter` -> `CrafterBlockEntity`（Batch 9）。
  - `creaking_heart` -> `Creaking` 实体。
  - `command_block` / `test_block` -> 各自 BlockEntity（Batch 10）。
  - `open_eyeblossom`/`closed_eyeblossom` -> M9 `EnvironmentAttributes.EYEBLOSSOM_OPEN`。
  - `sculk_sensor`/`sculk_shrieker`/`sculk_catalyst` -> Batch 6 的 `GameEvent` + `VibrationSystem`。
  - `frogspawn` 的 `spawnTadpoles` -> `minecraft:tadpole` 在 `src/world/entity/mob.cpp:126`
    缺 `MobSpecFlag::Supported`，`createMob` 会拒绝并返回 `nullptr`；不消耗随机数。
  - `GameEvent`（BLOCK_CHANGE/DESTROY/ACTIVATE 系列）与 `playSound` 全部留 TODO（Batch 6/11）。
- C2 与任务书的偏差（均有源码依据）：
  - `turtle_egg` **没有 `tick` 覆写**（26.1 只有 `randomTick`），不需要绑定。
  - `sculk_vein` 是 `MultifaceBlock`，**没有 `tick` 覆写**。
  - `chest`/`ender_chest` 选「说明后跳过」而非留空 `TODO` 槽位（空实现才是冒充）。
- C3 结论：**未改随机流**。`World::tickPrecipitation` 只读 `pos.x`/`pos.z`，取样高度来自
  `getHeight(MotionBlocking, x, z)`，入参 Y 被完全忽略（对照 `ServerLevel.tickPrecipitation`
  的 `getHeightmapPos(Types.MOTION_BLOCKING, pos)`）。新增
  `tests/weather_tests.cpp::testTickPrecipitationIgnoresPassedY` 用 y=-60 与 y=300 各调一次、
  断言两次都命中同一个高度图取样点，**证明** Batch 1 担心的「Y 集中最低区段」没有可观测后果。
  因此不拆分 `randValue_` 序列（那只会破坏 `docs/update-order-audit.md` 的审计基准而换不到行为差异）；
  只把 `tickChunks` 里 `blockIdx >> 16` 恒 0 的死分支收紧为与 `Level.getBlockRandomPos(minX, 0, minZ, 15)`
  逐位等价的表达式，取数次数/顺序/消耗的随机数一个都没变。
- 构建与测试：
  - `ninja -C build`：0 error、0 新增 warning。
  - `ctest --test-dir build --output-on-failure -j8`：**98/98 通过**（原 97 + 新增 `block_tick`）。
  - 既有 97 个测试的断言**一个都没有修改**。
- 明确没做：见 `docs/batch3-tick-random-and-bindings.md` 的「明确没做的事」；
  未运行真实 26.1 服务端差分测试，结论属于「源码对照 + C++ CTest 回归」。

## Batch 5 — 纯存储型 BlockEntity 的业务逻辑（block-functionality 分支）

- 范围：Batch 4 的 36 个骨架子集中，13 种「纯存储型」BE 从 `SkeletonBlockEntity`
  改成真实结构体并补业务逻辑：`sign`/`hanging_sign`、`banner`、`skull`、`bed`、
  `campfire`、`beehive`、`lectern`、`jukebox`、`decorated_pot`、
  `chiseled_bookshelf`、`shelf`、`brushable_block`、`copper_golem_statue`。
- 源码依据（逐行对照 26.1）：`world/level/block/entity/{SignBlockEntity,SignText,
  BannerBlockEntity,BannerPatternLayers,SkullBlockEntity,BedBlockEntity,
  CampfireBlockEntity,BeehiveBlockEntity,LecternBlockEntity,JukeboxBlockEntity,
  JukeboxSongPlayer,DecoratedPotBlockEntity,PotDecorations,
  ChiseledBookShelfBlockEntity,ShelfBlockEntity,BrushableBlockEntity,
  CopperGolemStatueBlockEntity}.java`、`world/item/{SignApplicator,DyeItem,
  GlowInkSacItem,InkSacItem,JukeboxSongs}.java`、`world/ContainerHelper.java`、
  `world/RandomizableContainer.java`、`world/inventory/AbstractContainerMenu.java`、
  `world/level/block/SelectableSlotContainer.java`、
  `world/ticks/ContainerSingleItem.java`、以及对应 `block/*.java`。
- 新增文件：
  - `include/redstone/world/block/entity/storage_entities.hpp`（476）
  - `src/world/block/entity/storage_entities.cpp`（1976）
  - `src/world/block/entity/storage_entities_detail.hpp`（109，描述表函数指针声明）
  - `tests/storage_block_entities_tests.cpp`（1627）
  - `docs/batch5-storage-block-entities.md`（446）
- 修改文件：`block_entity.cpp`（13 条描述符 + `bed` 键表改正 + `isSkeletonType` 36→22）、
  `block_updates.cpp`（BE 创建改为无条件）、`block.hpp`（2 个 friend）、
  `interaction_behaviours.cpp`、`redstone/signal.cpp`、
  `scripts/generate_blocks_data.py`（补 `SUPPORTED_BLOCKS` 23 个漏项）、`CMakeLists.txt`。
- 关键结论：
  - **`bed` 的 `color` 键：原版不写**。`BedBlockEntity.java` 全文 28 行没有任何
    `saveAdditional`/`loadAdditional`，颜色是 `final` 成员由方块类型推导。
    Batch 4 登记为已知键会让外部写入的 `color` 被静默吞掉，本批次改正为空表。
  - **`AutoEnsureOnPlace` 打开**，同时修正了原版对照发现的问题：26.1 的
    `LevelChunk.setBlockState` 在 `state.hasBlockEntity()` 时**无条件**建 BE，
    与 `flags & 512` 无关（512 只管 `onPlace`）。Batch 4 把它放在 `else` 分支是错的。
    修正后对 `safesave_order_parity` 与 `storage` 零影响（实测 3/3 通过）：
    probe 只用无 BE 的方块；容器族走「已存在 → 跳过」路径，不动更新顺序。
  - **`supported` 零变更**（633 → 633）。generator 的 23 个漏项（furnace 族 3 +
    brewing_stand + enchanting_table + frosted_ice + 17 个 shulker_box）已补进
    `SUPPORTED_BLOCKS`，重跑后 `blocks_registry.inc` **逐字节未变**，超集校验
    `LOST = 0`。没有把任何新方块翻成 `supported = true`——它们的方块级行为
    （`canSurvive`/`updateShape`/音效/协议同步）并不完整，翻转即等于"用简化实现冒充完成"。
  - **`buildUpdateTag` 一律不做**（13 种全部 `nullptr`），并在测试里加显式断言防止后人悄悄打开。
  - 新增 4 个 `getAnalogOutputSignal`（讲台/唱片机/雕纹书架/饰纹陶罐），
    没有重复 Batch 1 已做的 furnace 族/铜傀儡雕像/蜡烛蛋糕。
  - `jukebox` 的 song player 状态被正确建模为独立于唱片槽位的 `songActive`：
    `ticks_since_song_started` 只在 `song != null` 时写盘，载入时已播完则
    `setSongWithoutPlaying` 不生效（`isPlaying()` 为 false）。
- 留 TODO 的部分（均有明确阻塞点，见 docs D5）：`campfire` 的 `cookTick`/`placeFood`
  （`CampfireCookingRecipe` 未建模且 `recipe.cpp` 是红线）、`beehive` 取蜜/剪蜜脾
  （需 Bee 实体）、`shelf` 通电整排交换（`BlockUseContext` 无背包句柄）、
  `brushable_block` 刷子交互（`BrushItem.useOn` 未就绪）、告示牌编辑界面/讲台菜单
  （网络层界面包）、`ResolvableProfile` 强类型化、CopperGolem 实体。
- 构建与测试：
  - `ninja -C build`：0 error、0 新增 warning。
  - `ctest --test-dir build --output-on-failure -j8`：**100/100 通过**
    （原 99 + 新增 `storage_block_entities`）。
- 明确没做：见 `docs/batch5-storage-block-entities.md` 的 D13；未运行真实 26.1
  服务端差分测试，结论属于「源码逐行对照 + C++ CTest 回归」。

---

### 2026-11-30 — 通用 LevelEvent、音效与粒子广播管线（核心 API + 协议 775 + 全量发射点）

- 范围：实现对齐 Minecraft 26.1 的通用 `LevelEvent`、位置音效、实体音效与粒子广播体系，贯通官方协议 775 导出、`tuff_core` 无网络耦合观察者接口、`tuff_protocol`/`tuff_server` 广播编码与全部预留发射点。
- 源码依据（只读 26.1 Java 源码）：
  - `world/level/block/LevelEvent.java`、`sounds/{SoundEvent,SoundSource}.java`
  - `core/particles/{ParticleTypes,BlockParticleOption,ItemParticleOption,ColorParticleOption,DustParticleOptions,DustColorTransitionOptions,PowerParticleOption,SpellParticleOption,SculkChargeParticleOptions,ShriekParticleOption,VibrationParticleOption,TrailParticleOption}.java`
  - `world/level/gameevent/{PositionSource,PositionSourceType,BlockPositionSource,EntityPositionSource}.java`
  - `network/protocol/game/{ClientboundLevelEventPacket,ClientboundSoundPacket,ClientboundSoundEntityPacket,ClientboundLevelParticlesPacket}.java`
  - `server/level/ServerLevel.java`（`levelEvent` 64 格、`globalLevelEvent` 32 格夹紧与跨维广播、`playSeededSound`、`sendParticles` 32/512 格门槛）及各对应方块/流体/生物/幽匿 Java 源码。
- 关键改动：
  - 协议 775 官方导出：`validation/protocol775/ExportProtocol.java` 新增导出 `sound_events.tsv`（1,902 项）、`particle_types.tsv`（117 项）、`position_source_types.tsv`（2 项）。
  - `tuff_core`（零 `tuff/network/*` 依赖）：新增 `include/tuff/world/level/level_effects.hpp` 与 `src/world/level/level_effects.cpp`（全量 82 个 `LevelEvents` 常量、`SoundSource`、零虚表 `LevelEventBroadcast` / `SoundBroadcast` / `EntitySoundBroadcast` / `ParticleBroadcast` 及全部 12 类 `ParticlePayload`）；扩展 `WorldObservers`（4 个观测钩子）、`World`（7 个发射 API 与独立 `soundSeedGenerator_` 不扰动 `World::random`）与 `global_sound_events` 游戏规则。
  - `tuff_protocol` / `tuff_server`：`wire.hpp`/`wire.cpp` 加载新 TSV 并实现 4 个精确 26.1 协议包编码器；`session_tracking.cpp` 实现距离/排除/全局 32 格夹紧与方块状态解析；`server_main.cpp` 完成绑定与清理（含 `globalEvent` 跨维扇出）。
  - 发射点接通：`fluid_flow.cpp`、`torch.cpp`、`controls.cpp`、`piston.cpp`、`level_ticks.cpp`、`mechanism_and_misc_blocks.cpp`、`building_blocks.cpp`、`aquatic_blocks.cpp`、`block_eyeblossom.cpp`、`block_families_internal.hpp`、`storage_entities.cpp`、`item_use.cpp`、`vibration_system.cpp`、`sculk_blocks.cpp`、`sculk_entities.cpp`、`nether_mobs.cpp`、`aquatic_mobs.cpp`、`animal_goals.cpp`。
  - 进度树与文档：同步更新 `docs/progress-tree.json`（已完成叶节点 80 → 82 / 110）、`README.md`、`docs/compatibility.md`。
- 构建与验证：
  - `cmake --build build --parallel` 零错误通过。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**（新增 `level_effects` 回归与 `wire`/`protocol` 协议测试）。
  - 官方 26.1 编解码回读（`VerifyPackets.java` + 原版 26.1 `server.jar`）：**22/22** 个 `level_event` / `sound` / `sound_entity` / 全部 12 类 `level_particles` 数据包零尾字节校验通过。
- 明确没做：
  - `RandomTickAccess` 离线宿主中眼球花 `playSound` 暂留 TODO；`doorNeighborChanged`/`trapdoorNeighborChanged` 红石触发侧门音效与未建模长尾方块音效后续按需补齐；未运行真实 26.1 客户端联机逐刻差分，结论属于「26.1 源码对照 + C++ 103 项 CTest 回归 + 官方 26.1 编解码器回读校验」。

---

### 2026-11-30 — 补全全部 12 种缺失世界生成结构（16/16 `StructureType` 全覆盖）

- 范围：建立通用程序化 `StructurePiece` 基础层（`Kind::ProceduralPiece`、53 种 `ProceduralPieceType`、坐标/旋转/箱子/发射器/刷怪笼/地形对齐/NBT 持久化）并完整移植剩余 12 种 26.1 `StructureType`，实现原版全部 16/16 种结构生成与区块放置。
- 源码依据（只读 26.1 Java 源码）：
  - `world/level/levelgen/structure/{Structure,StructurePiece,ScatteredFeaturePiece}.java`、`pieces/StructurePiecesBuilder.java`
  - `world/level/levelgen/structure/structures/{DesertPyramid*,JungleTemple*,SwampHut*,Shipwreck*,OceanRuin*,RuinedPortal*,Mineshaft*,NetherFortress*,Stronghold*,OceanMonument*,EndCity*,WoodlandMansion*}.java`
- 关键改动：
  - 基础层与分发：`include/tuff/world/levelgen/structure.hpp`、`src/world/levelgen/structure.cpp`（解析 `mineshaft_type` 与 `ProceduralPiece` NBT 往返）、`include/tuff/world/levelgen/structure_pieces_common.hpp`、`src/world/levelgen/structure_pieces_common.cpp`、`include/tuff/world/levelgen/jigsaw.hpp`、`src/world/levelgen/jigsaw.cpp`、`src/world/levelgen/noise_chunk_generator.cpp`、`CMakeLists.txt`。
  - 4 个模块化结构实现（约 9,800 行 C++20）：
    - `src/world/levelgen/structures/surface_structures.cpp`：`DesertPyramid`、`JungleTemple`、`SwampHut`、`Shipwreck`、`OceanRuin`、`RuinedPortal`
    - `src/world/levelgen/structures/dungeon_structures.cpp`：`Mineshaft`（普通 + 恶地）、`NetherFortress`（15 种组件）、`Stronghold`（13 种组件 + 必含传送门室与 12 末地传送门框架）
    - `src/world/levelgen/structures/monument_structure.cpp`：`OceanMonument`（5×5×3 房间连通图 + 12 种神殿壳体/核心金块房/湿海绵房组件）
    - `src/world/levelgen/structures/mansion_endcity_structures.cpp`：`EndCity`（4 组递归生成器 + 末地船）与 `WoodlandMansion`（3 层 `MansionGrid` + 73 模板拼接 + 圆石地基填充）
  - 测试与文档：扩展 `tests/worldgen_g3_structures_tests.cpp` 端到端覆盖全部 16/16 种结构并校验特征方块；更新 `tests/worldgen_spawn_stage_tests.cpp` 区分 `FEATURES` 阶段废弃矿井产生的 `minecraft:chest_minecart` 与 `SPAWN` 阶段 `CREATURE` 生物；更新 `docs/progress-tree.json`（已完成 82 → 83 / 110）、`README.md` 与 `docs/compatibility.md`。
- 构建与验证：
  - `cmake --build build --parallel` 零错误、新增结构文件零警告通过。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**。
- 明确没做：
  - 部分未支持实体生成点（如 `OceanMonument` 远古守卫者、`WoodlandMansion` 卫道士/唤魔者/悦灵、`EndCity` 潜影贝/展示框鞘翅）保留明确 `// TODO`；未运行真实 26.1 JVM 服务端同种子整图逐格差分，结论属于「26.1 源码对照 + C++ 103 项 CTest 回归」。

---

### 2026-11-30 — `poi/*.mca` 异步加载、对账与写回挂载

- 范围：通过 `ChunkLifecycleController` 与 `WorldChunkManager` 挂载 `poi/r.x.z.mca` 异步读取、地形一致性对账与脏写回（解决 `residency_persistence.cpp` 遗留 TODO），支持多维度路径与纯票据变更写回。
- 源码依据（只读 26.1 Java 源码）：`world/entity/ai/village/poi/PoiManager.java`、`world/level/chunk/storage/SectionStorage.java`、`server/level/ChunkMap.java`。
- 关键改动：
  - `include/tuff/world/level/poi.hpp`、`src/world/level/poi.cpp`：新增单调递增 `PoiChunkColumn::revision` 与 `PoiStorage::setDirtyObserver`，覆盖区段 `Valid=false -> true` 切换与 `acquireTicket`/`releaseTicket` 脏标。
  - `include/tuff/world/level/chunk_lifecycle.hpp`、`src/world/level/chunk_lifecycle.cpp`：自动挂载 `<regionDir>/../poi`（或外部注入 `poiStore`），I/O 线程异步加载并 `decodePoiChunk`（缺失/损坏安全回退对账），`ChunkSavePayload` 增加 `poiBytes` 与 `writeTerrain` 标志避免纯 POI 写回重压地形区块。
  - `include/tuff/world/level/world.hpp`、`src/world/level/chunk_storage.cpp`：`installManagedChunk` 接收可选 `decodedPoi`，优先恢复持久化 `freeTickets`，仅对缺失或 `Valid=false` 区段执行 `reconcilePoiFromChunk`。
  - `include/tuff/world/level/world_chunk_manager.hpp`、`src/world/level/chunk_manager/{lifecycle,residency_persistence}.cpp`：分离地形与 POI 脏/在途版本追踪（写回期间并发修改不丢脏标），移除 TODO。
  - `tests/poi_tests.cpp`：新增 4 项异步持久化/票据保留/`Valid=false` 对账/多维路径集成测试；同步更新 `docs/progress-tree.json`（已完成 83 → 84 / 110）、`README.md` 与 `docs/compatibility.md`。
- 构建与验证：
  - `cmake --build build --parallel`：0 错误、0 新增警告。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**（22.93s）。
- 明确没做：村庄 `DistanceTracker`（0..6 区段追踪）保留原 `poi.hpp` TODO；未运行真实 26.1 JVM 服务端差分，结论属于「26.1 源码对照 + C++ 103 项 CTest 回归」。

---

### 2026-12-01 — 生成期方块实体写入（可刷方块/刷怪笼/蜂巢）+ 全量 21 类 26.1 配方引擎

- 范围：
  1. 补齐世界生成期 `BrushableBlockEntity`（沙漠水井）、`SpawnerBlockEntity`（地牢刷怪笼）与 `BeehiveBlockEntity`（树木蜂巢）的 `ProtoChunk` 待物化 NBT 写入与 `World` 晋升校验，清零全部 3 处 `TODO(G-3 Feature)`。
  2. 补全 `RecipeRegistry` 剩余 13 类原版 26.1 配方（`campfire_cooking`、`stonecutting`、`smithing_transform`、`smithing_trim`、`crafting_dye`、`crafting_decorated_pot`、`bannerduplicate`、`bookcloning`、`firework_rocket`、`firework_star`、`firework_star_fade`、`mapextending`、`shielddecoration`），使全部 **21 类 / 1,515 份**原版配方零跳过加载与匹配。
- 源码依据（只读 26.1 Java 源码）：
  - `world/level/levelgen/feature/{DesertWellFeature,MonsterRoomFeature}.java`、`treedecorators/BeehiveDecorator.java`、`world/level/block/entity/BeehiveBlockEntity.java`
  - `world/item/crafting/{CampfireCookingRecipe,StonecutterRecipe,SmithingTransformRecipe,SmithingTrimRecipe,DyeRecipe,DecoratedPotRecipe,BannerDuplicateRecipe,BookCloningRecipe,FireworkRocketRecipe,FireworkStarRecipe,FireworkStarFadeRecipe,MapExtendingRecipe,ShieldDecorationRecipe}.java`
- 关键改动：
  - `src/world/levelgen/feature_extra.cpp`、`src/world/levelgen/tree_feature.cpp`、`tests/worldgen_g3_features_tests.cpp`
  - `include/tuff/world/item/recipe.hpp`、`src/world/item/recipe.cpp`、`tests/recipe_tests.cpp`
  - `docs/progress-tree.json`（已完成 84 → 86 / 110，`mechanics.worldgen` 整支 5/5 全绿）、`README.md`、`docs/compatibility.md`
- 构建与验证：
  - `cmake --build build --parallel` 零错误。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**（`recipe` 全量 1,515 配方 `parseErrors==0` / `deferredCounts.empty()`，`worldgen_g3_features` 覆盖可刷方块/刷怪笼/蜂巢物化断言）。
- 明确没做：未运行真实 26.1 JVM 服务端逐刻差分，结论属于「26.1 源码对照 + C++ 103 项 CTest 回归」。

---

### 2026-12-01 — 原版 Brigadier 模式命令系统重构与核心内置指令补全

- 范围：
  1. 重构指令骨架对齐 Minecraft 26.1 Mojang Brigadier 模式：`StringReader`、类型化 `CommandContext`、不可变 `Source`（`CommandSourceStack`）执行栈、`redirect`/`fork` 多源分叉与流式 `literal()`/`argument()` 节点构造器，并导出官方 26.1 57 项参数解析器注册表（`assets/protocol775/command_argument_types.tsv`）更新 `encodeCommandTree`（支持全部 41 类参数属性与 `kFlagRedirect=8`）。
  2. 实现 41 类原版参数类型与完整实体选择器（`@p`/`@r`/`@a`/`@e`/`@s`/`@n`、玩家名/UUID、全部方括号过滤谓词、`~`/`^` 坐标及原版 `Mth.sin/cos` LUT、BlockState/BlockPredicate、Item/ItemPredicate、Particle、完整 SNBT 与匹配、NumberRange、Rotation、Swizzle、EntityAnchor、GameMode 等）；为 `Entity` 新增 `commandTags` 并接入 Anvil `"Tags"` 持久化。
  3. 迁移全部 10 条既有命令并消除 `/gamemode` 等硬编码特判；新增 21 条模块化内置指令（含重定向别名共 **33** 个顶层命令入口）：`/setblock`、`/fill`、`/clone`、`/forceload`、`/seed`、`/particle`、`/playsound`、`/setworldspawn`、`/defaultgamemode`、`/help`、`/teleport`+`/tp`、`/kill`、`/damage`、`/give`、`/clear`、`/experience`+`/xp`、`/tag`、`/ride`、`/say`、`/list`、`/execute`（真正基于 `redirect`/`fork` 的 `as`/`at`/`positioned`/`rotated`/`in`/`anchored`/`facing`/`align`/`if|unless` [`block`/`blocks`/`entity`/`dimension`/`loaded`]/`run`），并接线至 `tuff_server` / `Session`。
- 源码依据（只读 26.1 Java 源码）：
  - `commands/{Commands,CommandSourceStack,arguments/EntityArgument,arguments/selector/EntitySelectorParser,arguments/coordinates/*,arguments/blocks/*,arguments/item/*,arguments/ParticleArgument,arguments/NbtTagArgument}.java`
  - `server/commands/{SetBlockCommand,FillCommand,CloneCommand,ForceLoadCommand,SeedCommand,ParticleCommand,PlaySoundCommand,SetSpawnCommand,DefaultGameModeCommand,HelpCommand,TeleportCommand,KillCommand,DamageCommand,GiveCommand,ClearInventoryCommands,ExperienceCommand,TagCommand,RideCommand,SayCommand,ListPlayersCommand,ExecuteCommand,GameModeCommand,SummonCommand,EffectCommands,EnchantCommand}.java`
  - `network/protocol/game/ClientboundCommandsPacket.java`
- 关键改动：
  - 资产导出：`validation/protocol775/ExportProtocol.java`、`assets/protocol775/command_argument_types.tsv`
  - 核心框架：`include/tuff/commands/{string_reader,command_arguments,command,builtin_commands}.hpp`、`src/commands/{string_reader,command_arguments,command_dispatcher,command}.cpp`
  - 内置命令：`src/commands/builtin/{world_commands,entity_and_execute_commands}.cpp`
  - 实体与协议接线：`include/tuff/world/entity/{entity,player}.hpp`、`src/world/entity/entity_codec_general.cpp`、`src/network/{wire,session,server_main}.cpp`、`include/tuff/network/session.hpp`、`CMakeLists.txt`
  - 测试与文档：`tests/command_tests.cpp`、`tests/wire_tests.cpp`、`docs/progress-tree.json`（已完成 86 → 89 / 110，`commands.dispatcher` 3/3 全绿）、`README.md`、`docs/compatibility.md`
- 构建与验证：
  - `cmake --build build --parallel`：0 错误。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**（含全 33 命令行为单测与全 33 命令协议树 `ClientboundCommandsPacket` 端到端字节流解码校验）。
  - 确认 `include/tuff/commands/` 与 `src/commands/` 零 `#include "tuff/network/` 引用。
- 明确没做：
  - 依赖尚未实现子系统的命令（`/scoreboard`、`/team`、`/data`、`/function`、`/schedule`、`/advancement`、`/datapack`、`/worldborder`、`/locate`、`/place`、`/item`、`/title`、`/tellraw`、`/spreadplayers`）按约定暂不实现；`/clear` 对 `Session` 41 格全背包清理保留明确 `// TODO`；未运行真实 26.1 JVM 服务端逐刻差分，结论属于「26.1 源码对照 + C++ 103 项 CTest 回归」。

---

### 2026-12-01 — 高级持续使用与特殊物品（盾/钓竿/鞘翅/收纳袋/成书/激流/望远镜/刷子/山羊角/地图/磁石指南针）

- 范围：
  1. 补齐 8 项 26.1 `DataComponents` 的类型化存储、NBT 与协议 775 线编解码：`map_id`（46）、`bundle_contents`（50，清零 `item_wire_codec.cpp:492` TODO）、`writable_book_content`（54）、`written_book_content`（55）、`instrument`（61）、`lodestone_tracker`（67）、`firework_explosion`（68）、`fireworks`（69），并在 `LivingEntity` 上接入持续使用状态机、`isBlocking()`（5 tick 延迟）与 `autoSpinAttack`。
  2. 实现战斗/弹射物/滑翔高级物品：盾牌格挡与 `#minecraft:axes` 100 tick 破盾冷却；三叉戟激流（水/雨检查、旋转冲刺与碰撞伤害）、忠诚（无物理回飞与拾取/掉落）、引雷（雷暴天气与避雷针召唤 `LightningBolt`）；`FishingHook` 浮漂状态机（上钩拉拽实体、`nibble` 咬钩滚动 `minecraft:gameplay/fishing` 战利品表与经验球）；`FireworkRocketEntity` 自由飞行与附着鞘翅滑翔推进/爆炸伤害，及 `ServerPlayer` 滑翔耐久与 `GameEventId::ElytraGlide`。
  3. 实现特殊工具、容器与协议交互：`SpyglassItem` 持续使用、`GoatHorn` 全 8 种山羊角（`GameEventId::InstrumentPlay` 与 140 tick 冷却）、`BrushItem` + `BrushableBlockEntity::brush` / `checkReset` 考古刷扫（清零 `storage_entities.cpp:2052` TODO）、`BundleItem` 1/64 有理权重与 `bundle_item_selected` + 容器槽位点击交互、`WritableBookItem`/`WrittenBookItem` + `open_book`/`edit_book` 协议包、`MapItemSavedData` 地表色彩采样 + `map_item_data` 同步、以及 `CompassItem` 磁石锁定与失效清理。
- 源码依据（只读 26.1 Java 源码）：
  - `core/component/DataComponents.java`、`world/item/component/{BundleContents,WritableBookContent,WrittenBookContent,InstrumentComponent,LodestoneTracker,FireworkExplosion,Fireworks,BlocksAttacks}.java`
  - `world/item/{ShieldItem,TridentItem,FishingRodItem,FireworkRocketItem,SpyglassItem,InstrumentItem,Instruments,BrushItem,BundleItem,WritableBookItem,WrittenBookItem,EmptyMapItem,MapItem,CompassItem}.java`
  - `world/entity/{LivingEntity,LightningBolt,projectile/ThrownTrident,projectile/FishingHook,projectile/FireworkRocketEntity}.java`
  - `world/level/block/entity/BrushableBlockEntity.java`、`world/level/saveddata/maps/MapItemSavedData.java`
  - `network/protocol/game/{ServerboundSelectBundleItemPacket,ServerboundEditBookPacket,ClientboundOpenBookPacket,ClientboundMapItemDataPacket}.java`
- 关键改动：
  - `include/tuff/world/item/{item,item_use,bundle,item_combat_use,item_special_use}.hpp`、`src/world/item/{items,item_nbt_codec,item_wire_codec,item_use,bundle,item_combat_use,item_special_use}.cpp`
  - `include/tuff/world/level/{map_data,world}.hpp`、`src/world/level/{map_data,chunk_storage}.cpp`
  - `include/tuff/world/entity/{living_entity,player,projectile/projectile}.hpp`、`src/world/entity/{living_entity,player,entity_codec_general,projectile/projectile}.cpp`
  - `include/tuff/world/block/entity/storage_entities.hpp`、`src/world/block/entity/storage_entities.cpp`
  - `include/tuff/network/{wire,session}.hpp`、`src/network/{wire,session,session_world_interaction,container_menu/container_menu}.cpp`、`CMakeLists.txt`
  - 测试与文档：`tests/{item_behaviors_tests,player_protocol_tests,wire_tests,item_tests,living_entity_tests}.cpp`、`docs/progress-tree.json`（已完成 89 → 90 / 110，`mechanics.items_and_progression` 6/6 全绿）、`ITEM_TODO.md`、`README.md`、`docs/compatibility.md`
- 构建与验证：
  - `cmake --build build --parallel`：0 错误。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**（`item_behaviors` 456 项断言、`player_protocol`、`wire`、`item`、`living_entity` 全绿）。
- 明确没做：`DebugStickItem`、`KnowledgeBookItem`、`PlayerHead` 在线档案解析、`OminousBottle`/`TippedArrow` 及地图磁盘 `data/map_<id>.dat` 持久化仍保留后续空间；未运行真实 26.1 JVM 服务端逐刻差分，结论属于「26.1 源码对照 + C++ 103 项 CTest 回归」。

---

### 2026-12-01 — 营火烹饪、蜜蜂与蜂巢全周期、置物架通电整排交换与存储方块实体客户端同步

- 范围：补齐 `blocks.entities.partial_storage` 全部剩余玩法与客户端同步：
  1. **营火烹饪**：实现 `CampfireBlockEntity::placeFood` 与 `cookTick`（对接 `RecipeKind::CampfireCooking` 配方），接入 `campfireUseItemOn` 与 `campfireTickServer`，清零全部营火 `TODO`。
  2. **蜜蜂实体（`Bee`）与蜂巢全周期**：新建 `minecraft:bee` 实体（飞行寻路与全部 16 个原版目标、授粉/采蜜/入巢/蜇刺中毒/刺后死亡与 Anvil NBT），补齐 `BeehiveBlockEntity` 入巢/昼夜降雨门控出巢/着火紧急释放/篝火镇静（`isSedated`）/剪刀与玻璃瓶采蜜/比较器输出（0..5）及 `beehiveTickServer`。
  3. **置物架通电联动与整排热键栏交换**：实现 26.1 `SideChainPart` 最多 3 联同向通电置物架状态机，以及 `BlockUseContext` 热键栏回调（`Session::useItemOn` 同步接线），支持 3/6/9 格热键栏整排互换与 `minecraft:block.shelf.multi_swap` 音效。
  4. **存储方块实体客户端同步**：为 `Sign`/`HangingSign`/`Banner`/`Skull`/`Campfire`/`Shelf`/`BrushableBlock`/`DecoratedPot` 全部 8 类客户端可见存储 BE 实现 `buildUpdateTag`（`ClientSynced`），并在 `storageSetChanged` 中触发 `world.notifyBlockEntityUpdate(pos)`。
- 源码依据（只读 26.1 Java 源码）：
  - `world/entity/animal/bee/Bee.java`、`world/level/block/entity/{CampfireBlockEntity,BeehiveBlockEntity,ShelfBlockEntity}.java`、`world/level/block/{CampfireBlock,BeehiveBlock,ShelfBlock,SideChainPart}.java`
- 关键改动：
  - `include/tuff/world/entity/mob/bee.hpp`、`src/world/entity/mob/bee.cpp`、`src/world/entity/entity_codec_general.cpp`、`CMakeLists.txt`
  - `include/tuff/world/level/engine_types.hpp`、`include/tuff/world/block/entity/storage_entities.hpp`、`src/world/block/entity/{storage_entities,block_entity}.cpp`、`src/network/session_world_interaction.cpp`
  - `tests/{storage_block_entities_tests,block_entity_registry_tests}.cpp`、`docs/progress-tree.json`（已完成 90 → 91 / 110，`blocks.entities.partial_storage` 标绿）、`README.md`、`docs/compatibility.md`
- 构建与验证：
  - `cmake --build build --parallel` 零错误。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**。
- 明确没做：未运行真实 26.1 JVM 服务端逐刻差分，结论属于「26.1 源码对照 + C++ 103 项 CTest 回归」。

---

### 2026-12-01 — 网络热路径、数据同步与核心容器性能重构（清零 95 处热路径 `std::map`/`std::set`）

- 范围：
  1. **协议注册表与帧编解码零开销化**（`wire.hpp`/`wire.cpp`）：
     - 5 项稠密整型表（`states_`/`flags_`/`itemNames_`/`enchantmentNames_`/`instrumentNames_`）由 `std::map<int, ...>` 改为 O(1) 扁平 `std::vector`；11 项字符串注册表 + `encodeCommandTree` 换为支持零分配 `std::string_view` 查找的 `phmap::flat_hash_map`。
     - 新增零临时分配原地帧化 `frameInto(Bytes &, int, span)` 与零 `memmove` 游标拆帧 `popFrameView(span, size_t &)`。
  2. **网络会话热路径、`PacketIdCache`、批提交与 `TCP_NODELAY`**（`session.hpp`/`session.cpp`/`session_tracking.cpp`/`server_main.cpp`）：
     - `ProtocolData` 启动期预缓存全部 52 项高频 Play clientbound `PacketIdCache`（热路径发包零字符串拼接、零树查找）；`Session` 全部 10 项红黑树表改用 `phmap::flat_hash_map`/`flat_hash_set`（`uint64_t` 打包区块键），`pendingChunks_` 由 `std::vector` 改为 `std::deque`（O(1) `pop_front`）。
     - `Session::receive` 改用 `popFrameView` 游标循环 + 单次收尾压缩；`NetworkWriter` 对非延迟包走 `frameInto` 直接原地写入 `connection.pending`；接入 `TCP_NODELAY = 1`。
     - `server_main.cpp` 各类逐事件 observer 改为 `flushIfBurst`（>= 64 包或关闭时流式刷新）+ 在广播边界/读包后/刻尾统一 `flushConnection` 批提交，消除 `OutboundQueue<4096>` 槽位碎片与 `futex` 风暴。
     - `syncEntities` 零分配快路径：复用 `entityScanScratch_` / `removedEntityIdsScratch_`、`forEachSectionInChunkRange` 直扫、`sendPassengers` 无乘客 `O(1)` 跳过、`sendEntityChanges`/`syncSelfEntityData` 先比 `revision()`、`sendEntityEquipment` 改用栈 `std::array`。
  3. **加载票、区块生命周期与世界/实体核心容器扁平化**（`tickets.hpp/.cpp`、`world_chunk_manager.hpp`、`chunk_manager/*.cpp`、`chunk_lifecycle.cpp`、`terrain_codec.cpp`、`world.hpp`、`player.hpp/.cpp`、`entity.hpp`）：
     - 60 处无序 `ChunkTicketPos`/`EntityUuid`/`string` 红黑树容器替换为 `phmap::flat_hash_map`/`flat_hash_set`（保留时间有序的冷却集合与有序合并编辑补丁），全仓 `std::map`/`std::set` 由 278 降至 183（`network/` 31 → 3，`tickets/wcm/lifecycle/terrain_codec` 67 → 7）。
- 构建与验证：
  - `cmake --build build --parallel`：0 错误。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**（`wire`、`protocol`、`player_protocol`、`protocol_socket`、`protocol_backpressure`、`tickets`、`world_chunk_manager`、`chunk_lifecycle`、`safesave_order_parity`、`terrain_codec` 全绿）。
- 明确没做：协议 zlib 压缩（`set_compression`）与多人共享广播编码（同区块/同实体跨连接共享 `shared_ptr<const Bytes>`）留待后续独立里程碑；未运行真实 26.1 JVM 服务端差分。

---

### 2026-12-02 — 32 字节紧凑 `nbt::Tag`（`u8 + union`）、Anvil 26.1 LZ4 压缩与纯内存存储基准

- 范围：
  1. **纯内存存储编解码基准（零磁盘 I/O）**（`benchmarks/storage_codec_benchmark.cpp`、`CMakeLists.txt`）：
     - 新增 `tuff_storage_codec_benchmark`（`TUFF_BUILD_BENCHMARKS`），预生成含真实结构（方块/生物群系/光照/BE/计划刻/实体/POI）的 64 区块内存语料（同时支持 `--worldgen` 真实 26.1 生成区块），分阶段统计 `nbt_parse/write`、`zlib_compress/decompress`、`lz4_compress/decompress`、`terrain_decode/patch_save`、`entity/poi` 及 `e2e_chunk_load/save`（zlib 与 LZ4 并排对比）的 median/p95/p99/mean、Chunks/s 与 MiB/s。
  2. **32 字节 `tuff::nbt::Tag` 重构（方案 B：`uint8_t type_ + union Payload`）**（`include/tuff/core/nbt.hpp`、`src/core/nbt.cpp`、`include/tuff/core/codec.hpp` 及全仓调用方与测试迁移）：
     - `sizeof(tuff::nbt::Tag)` 从 **232 B** 降至 **32 B**（7.25× 缩减），Terrain DOM 节点内存从 397.6 KiB（4.51×）降至 54.8 KiB（0.62×）。
     - 引入 24 B `CompactString`（22 B 内联 SSO + 堆回退）；`Compound` 统一为有序 `std::vector<std::pair<std::string, Tag>>`（≤16 键线性扫描，>16 键惰性 `phmap::flat_hash_map` 索引），移除独立 `std::map` + `compoundOrder`。
     - `src/core/nbt.cpp` 数组读写改用批量 `memcpy` / `bswap32` / `bswap64`，`TAG_String` 零临时 `std::string` 解析，并修复 `terrain::patchChunkLight` 中插入 `isLightOn` 后 `entries_` 扩容引起的引用失效。
  3. **Anvil 26.1 LZ4 压缩（`RegionFileVersion.VERSION_LZ4 = 4`）**（`include/tuff/world/chunk/region.hpp`、`src/world/chunk/region.cpp`、`src/network/server_main.cpp`、`tests/region_tests.cpp`）：
     - 对照 26.1 `RegionFileVersion.java` 新增 `Compression`（`Gzip=1`/`Deflate=2`/`None=3`/`Lz4=4`）、`defaultCompression()`/`setDefaultCompression()`/`configureCompression("deflate"|"lz4"|"none")`（默认保持原版 `Deflate`）与 `--region-compression` CLI 开关。
     - 实现完整 `net.jpountz.lz4.LZ4BlockOutputStream` 线格式编码 `compressLz4BlockStream`（64 KiB 块、21 B `"LZ4Block"` 帧头、不可压缩块 `0x10` 原样回退、`XXH32(seed=0x9747b28c) & 0x0fffffff` 校验及 EOF 终止块），支持同一 `.mca` 内 `Gzip`/`Deflate`/`None`/`Lz4` 混合共存与 `.mcc` 外部文件。
- 源码依据（只读 26.1 Java 源码）：
  - `net/minecraft/world/level/chunk/storage/RegionFileVersion.java`、`net/minecraft/nbt/*`
- 构建、测试与基准验证（`--chunks 64 --rounds 10`，Release + jemalloc）：
  - `cmake --build build --parallel 8`：0 错误、无新增告警。
  - `ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**（含 `codec` 新增 32B `Tag`/`CompactString`/`Compound`/Rule-of-Five 断言、`region` 新增 LZ4 多块/回退/损坏校验与混合 `.mca` 测试、`world_chunk_manager`、`terrain_codec`）。
  - 基准对比（中位数 µs，640 样本）：
    - `nbt_parse_terrain`：171.65 → **89.62 µs**（1.92×）；`nbt_write_terrain`：96.28 → **25.96 µs**（3.71×，3.2 GiB/s）
    - `e2e_chunk_load`：840.43（232B+zlib）→ 708.93（32B+zlib）→ **482.09 µs**（32B+LZ4，**1.74×**，1,971 chunks/s）
    - `e2e_chunk_save`：2,589.46（232B+zlib）→ 2,469.44（32B+zlib）→ **495.71 µs**（32B+LZ4，**5.22×**，1,952 chunks/s；总载荷 33.9 KiB → 45.9 KiB）
- 明确没做：未运行真实 26.1 JVM 服务端对 TuffMC 写出的 LZ4 `.mca` 文件互读差分验证（当前结论属于「26.1 源码对照 + C++ 103 项 CTest 回归」）；剩余热点 `terrain_decode_overhead`（50.6%）与 `terrain_patch+encode`（57.1%）留待后续优化。

---

### 2026-12-02 — 文档级 `NbtArena`（方案 C）、消除数组 `memset(0)` 与单遍 `FastByteWriter`

- 范围：
  1. **消除解析与写出数组冗余 `memset(0)` + 单遍 `FastByteWriter`**（`src/core/nbt.cpp`）：
     - `Reader` 改用特化 `readU8`/`readBe16`/`readBe32`/`readBe64`；`TAG_Byte_Array` 改用指针范围构造、`TAG_Int_Array`/`TAG_Long_Array` 改用零 UB `BigEndianArrayIter` 随机访问迭代器直接原地大端解码，彻底消除 `parseRoot` 内部 178k 次 `memset` D1mw。
     - `writeRoot`/`writeNetwork` 改用 4 KiB L1 热栈缓冲的单遍 `FastByteWriter` + 智适应预留（192 KiB 地形 / 4 KiB 通用），彻底消除 `resize()` 零初始化与 2 次扩容搬迁（`writeRoot` Callgrind `Ir` 降 51.8%、`D refs` 降 79.8%、分配 2.88 → 1.00 次）。
  2. **文档级线性池 `NbtArena`（方案 C）**（`include/tuff/core/nbt.hpp`、`src/core/nbt.cpp`、`tests/codec_tests.cpp`）：
     - 保持 `sizeof(Tag) == 32` 与 `sizeof(Compound) == 32` 不变；`parseRoot` 内所有 `Compound` 及精确大小的 `entries_` 数组从单块 slab（最大 96 KiB，超限链式扩容）顺序 bump 分配，配合 `thread_local` 栈帧暂存 + 原地解析 `payloadInto`，将真实 130 KiB 区块 `parseRoot` 堆分配从 **1,024.4 次降至 162.9 次（-84.1%）**、临时重分配清零（242.4 → 0）。
     - 采用构建期免原子计数 + 析构期 `destroyPayloadBatched` 批量归还机制：整棵 `RootTag` 析构仅需 1 次原子减与 1 次 slab 释放；若子 `Compound` 或 `List<Compound>` 被移出 `RootTag`，`NbtArena` 自动保活至所有逃逸子树析构完成，写时追加自动平滑升级为堆数组。
     - 在 `tests/codec_tests.cpp` 新增 `testNbtArenaLifecycleAndEscapeSafety`，覆盖根逃逸、子 `Compound`/`List<Compound>` 逃逸与写时升级、直接 `Compound&&` 搬迁、跨 Arena 混装及异常安全。
- 构建、验证与基准（Release + jemalloc）：
  - ASan + UBSan 独立多 slab / 逃逸 / 异常压力测试：`ASAN_UBSAN_ARENA_OK`（0 泄漏、0 UAF、0 UB）。
  - `cmake --build build --parallel 8`：0 错误、改动文件 0 告警；`ctest --test-dir build --output-on-failure -j8`：**103/103 全部通过**。
  - `tuff_storage_codec_benchmark --chunks 64 --rounds 10`（中位数，校验和 `0x00000000c9380373` 一致）：
    - `nbt_parse_terrain`：171.65（232B 基线）→ 89.62（32B）→ **53.52 µs**（1,506 MiB/s，再提速 **1.67×**，累计 **3.21×**）
    - `nbt_write_terrain`：96.28（232B 基线）→ 25.96（32B）→ **19.93 µs**（3,748 MiB/s，累计 **4.83×**）
    - 真实 130 KiB Overworld 区块：`parseRoot` 纯解析 **47.59 → 32.94 µs（3.85 GiB/s）**，Callgrind 总指令 `Ir` **68.95M → 37.12M（-46.2%）**；`writeRoot + ~vector` **15.60 → 13.34 µs（9.52 GiB/s）**。
- 明确没做：未修改 `TAG_Byte_Array`/`TAG_Int_Array`/`TAG_Long_Array`/`TAG_List` 为 Arena 存储（以保持 `std::vector<T>&` 公共 API 零破坏，剩余 162 次分配主要为这 73 个数组 + 52 个列表 + 33 个长字符串）；未运行真实 26.1 JVM 服务端差分。

---

### 2026-12-02 — 全仓源码审查（`9cbb376`）全部 6 项发现修复（3×P1 + 3×P2）

- 范围（对照审查报告 `TuffMC-全仓源码审查-9cbb376.md` 逐项闭环）：
  1. **P1-1 · 写线程析构 `Session` 触发世界实体清理**（`include/tuff/network/{outbox,session}.hpp`、`src/network/{session,session_tracking,server_main}.cpp`、`tests/player_protocol_tests.cpp`）：
     - 拆分 `ConnectionTransport`（仅传输与出队状态供 `NetworkWriter` 共享）与 `Connection`（主线程独占 `std::unique_ptr<Session>`），从结构上杜绝 `~Session()` 在写线程运行。
     - 新增幂等可重入 `Session::detachFromWorld()`，覆盖所有断连/背压/超时/关服/异常展开路径，并在实体移除、世界观察者与 SPSC 队列入口加入线程归属断言及回归测试。
  2. **P1-2 · `FEATURES` 与 `INITIALIZE_LIGHT` 高度图并发竞争**（`include/tuff/world/levelgen/proto_chunk.hpp`、`src/world/levelgen/{proto_chunk,worldgen_scheduler,chunk_generator}.cpp`、`tests/worldgen_scheduler_tests.cpp`）：
     - 为 `InitializeLight` 接入 1×1 自区空间锁（复用 `Features` 3×3 同一空间锁表，无死锁风险），并在 `ProtoChunk` 内部新增 `HeightmapMutex` 保护 `heightmaps_`/脏列掩码；在 `Light`/`Spawn`/`Full` 前刷清邻区后置写入产生的脏高度图列。
     - 新增单线程固定顺序与 4-worker 并发高度图一致性回归，断言全部 4 张持久化高度图与终态方块逐列一致且零残留脏列。
  3. **P1-3 · 生成中间区块异步写失败静默吞掉**（`include/tuff/world/level/{chunk_lifecycle,world_chunk_manager}.hpp`、`src/world/level/chunk_lifecycle.cpp`、`src/world/level/chunk_manager/lifecycle.cpp`、`tests/{chunk_lifecycle,world_chunk_manager}_tests.cpp`）：
     - `GeneratedChunkStorage` 新增按坐标单调 `uint64_t` 版本号（防旧版本完成/失败覆写新版本状态）、`AsyncChunkWriteFailure` 台账、未落盘载荷保留与有限自动重试、`hasFailedWrites()`/`failedWrites()`/`retryFailed()` 及 `bool flushPending()`。
     - `WorldChunkManager::close()` 自动重推一次非托管异步失败，并将持续失败汇总至 `ChunkShutdownResult::unsavedChunks`（`complete = false`）；补充 fake-store 瞬时恢复/永久失败/陈旧版本/关服可见性回归。
  4. **P2-1 · 默认测试构建（`TUFF_BUILD_VANILLA_SERVER=OFF`）编译错误**（`tests/{weather,livestock_ai,block_entity}_tests.cpp`）：
     - 将 `tuff/world/level/world_observers.hpp` 移出 `#ifdef TUFF_HAVE_PROTOCOL`，并实测全新关闭服务端构建与 CTest（95/95 全过）。
  5. **P2-2 · `protocol_backpressure` 计数校准与 `worldgen_spawn_stage` G-05 并行稳定性**（`include/tuff/network/session.hpp`、`src/network/{session,server_main}.cpp`、`tests/worldgen_spawn_stage_tests.cpp`、`src/world/level/chunk_manager/lifecycle.cpp`、`CMakeLists.txt`）：
     - 新增 `Session::closedByBackpressure()`、`ConnectionTransport::backpressureCounted` 与原子 `NetworkWriter::recordBackpressureDisconnect(...)`，统一覆盖 `Session::enqueue`、`NetworkWriter::submit`、`NetworkWriter::run` 与 `flush/detach` 全部路径且保证每连接精确计一次。
     - 为 G-05 增加失败时逐区块驻留/票据/生命周期/异步失败诊断输出并采用合理排空窗口；修复 `WorldChunkManager::processAutosaveBudget()` 在高并发抢占下 `candidateChecks == 0` 即超时跳过的边界问题。
  6. **P2-3 · `tuff_create_test_world` 目录覆盖安全保护**（`tools/create_test_world.cpp`、`validation/create_test_world_safety_test.py`、`CMakeLists.txt`）：
     - 生成目录写入 `.tuff_test_world` 归属标记，拒绝含 `..` 路径；允许新建或空目录，**无条件拒绝无标记非空目录**（即使带 `--force`/`--overwrite`），有标记非空目录必须显式传 `--force`/`--overwrite`；新增 CTest `create_test_world_safety`。
- 构建与验证：
  - `cmake --build build --parallel 8`（`TUFF_BUILD_VANILLA_SERVER=ON`）：0 错误、0 新增告警；`tuff_core` 网络隔离防火墙无新增违例。
  - 独立 `TUFF_BUILD_VANILLA_SERVER=OFF` 全量构建与 CTest：**95/95 通过**。
  - 全量 CTest（`build/`）：`-j8` **104/104 通过**，`-j4` **104/104 通过**；`protocol_backpressure`、`worldgen_spawn_stage` 及全部新增回归均连续 3 轮全过。
- 明确没做：跨 region 断电崩溃事务原子性、离线登录与服务器权威移动校验属于报告明确列出的已知边界（未在本轮范围）；未运行 TSan 或真实 26.1 JVM 服务端差分。

---

### 2026-12-02 — 阶段 1：补齐除末影龙与灾厄村民外的 17 种生物（已支持 65 → 82 / 88）

- 范围（按 26.1 Java 源码逐项实现 AI、实体数据、NBT 序列化、刷怪规则与行为测试）：
  1. **波次 1A（强敌与 Boss，3 种）**：
     - `minecraft:elder_guardian`（80 HP、60t 激光、反伤、1200t 50 格挖掘疲劳 III、湿海绵掉落）。
     - `minecraft:wither` + `minecraft:wither_skull` + `WitherSkullBlock` T 形召唤（300 HP、220t `Invul` 蓄力与 7.0 半径爆炸、半血护甲免疫箭矢/风弹、三头追踪与蓝/黑凋灵之首、受击破 3×4×3 方块、下界之星掉落）。
     - `minecraft:warden` + `SculkShrieker`/`WardenSpawnTracker` 真实生成接线（500 HP、`AngerManagement` 0..150 愤怒与衰减、`VibrationSystem` 监听、`Emerge`/`Dig`/`Roar`/`Fight`/`Investigate`/`Sniff` Brain、`SonicBoom` 穿甲穿盾音爆、黑暗脉冲）。
  2. **波次 1B（试炼/苍白花园/下界/经典怪物，5 种）**：
     - `minecraft:breeze` + `minecraft:breeze_wind_charge` + `ProjectileDeflection::Reverse`（30 HP、弹射物反弹、跳跃/滑步/风弹 AI、风弹红石交互不破方块）。
     - `minecraft:creaking`（1 HP、注视冻结与雕刻南瓜豁免、心脏绑定无敌与 45t 崩解、`home_pos` NBT）。
     - `minecraft:silverfish`（8 HP、唤醒虫蚀方块与钻入石头、全 7 种 `INFESTED_*` 方块掉落接线）。
     - `minecraft:zoglin` + `Hoglin` 主世界僵尸化（40 HP、敌视除 Zoglin/Creeper 外一切生物、猛击击飞、`IsBaby`）。
     - `minecraft:giant`（100 HP、50 攻击、亡灵属性与巨型尺寸）。
  3. **波次 1C（被动/坐骑/伙伴/26.1 新生物，9 种）**：
     - `minecraft:bee`（补齐 `kAge` 与 `mobClassFactoryIndex()` 注册）。
     - `minecraft:allay`（20 HP、手持与 1 格背包拾取投递、音符盒监听、唱片机跳舞与紫水晶复制冷却）。
     - `minecraft:sniffer`（14 HP、嗅探/搜寻/挖掘 120t 状态机、20 格 `explored_positions`、繁殖产嗅探兽蛋）。
     - `minecraft:tadpole`（6 HP、游泳、史莱姆球加速、24000t 成长为 `minecraft:frog`、装桶与 `AgeLocked`）。
     - `minecraft:mule` & `minecraft:skeleton_horse`（马科基类、`ChestedHorse` 15 格背包、不可繁殖、水下骑乘与骷髅陷阱 4 骑手触发）。
     - `minecraft:happy_ghast`、`minecraft:camel_husk`、`minecraft:zombie_nautilus`（对照 26.1 源码实现幼体成长/挽具 4 乘客飞行平台、亡灵骆驼坐卧冲刺、亡灵鹦鹉螺水下冲刺与骑士效果）。
- 构建与验证：
  - `cmake --build build --parallel 8`：0 错误、改动文件 0 新增告警；`tuff_core` 防火墙干净。
  - `ctest --test-dir build --output-on-failure -j8`：**107/107 全部通过**（含新增 `boss_and_warden`、`wave1b_mobs`、`wave1c_mobs`）。
- 明确没做：剩余 6 种生物（5 种灾厄村民 + `ender_dragon`）与劫掠/龙战系统将在阶段 2、阶段 3 完成；`CreakingHeartBlockEntity` 仍为骨架并保留 `// TODO`；未运行真实 26.1 JVM 服务端差分。

---

### 2026-12-02 — 阶段 2：补齐灾厄村民家族（5 种 + 掠夺者升级）与 26.1 劫掠系统（已支持 82 → 87 / 88）

- 范围（对照 26.1 Java 源码 `monster/illager/`、`raid/Raid.java`、`raid/Raids.java`）：
  1. **灾厄村民与袭击者谱系（`include/tuff/world/entity/mob/illagers.hpp`、`src/world/entity/mob/illagers.cpp`）**：
     - `PatrollingMonster`、`Raider`、`AbstractIllager`、`SpellcasterIllager` 基类链，以及 `EvokerFangs`（`minecraft:evoker_fangs` 延迟咬击 + `entity_codec_general.cpp` 注册）。
     - 升级 `Pillager`（弩/快速装填附魔/5 格背包/劫掠增益）与 `Witch`（继承 `Raider`、`NearestHealableRaiderGoal` 治疗友方袭击者）。
     - 新增 `Vindicator`（铁斧、活跃劫掠破门、`Johnny` 彩蛋）、`Evoker`（尖牙/召唤恼鬼/Wololo 染羊法术、不死图腾掉落）、`Vex`（穿墙飞行冲锋、`bound_pos`/`life_ticks`/`owner`）、`Illusioner`（弓箭、困难模式失明法术、隐身分身法术）、`Ravager`（100 HP、撞碎树叶、盾牌反震眩晕与咆哮击飞 AoE、可骑乘与鞍掉落）。
     - 配套基类钩子：`Entity::isAlliedTo`/`considersEntityAsAlly`/`setCustomName`、`LivingEntity::blockedByItem`、`Mob::dropChance`、`#minecraft:illager_friends` 友军判定、`Items::OMINOUS_BOTTLE` 饮用赋予 `BadOmen`、`minecraft:raider` 战利品谓词。
  2. **26.1 劫掠系统（`include/tuff/world/level/raid.hpp`、`src/world/level/raid.cpp`、`world_tick.cpp`、`chunk_storage.cpp`）**：
     - 完整 26.1 触发链：`BadOmen` → 进入村庄 POI 转为 `RaidOmen`（记录 `ServerPlayer::raid_omen_position`）→ `RaidOmen` 到期触发 `Raids::createOrExtendRaid`。
     - 难度波次人数与劫掠兽骑手、村庄中心漂移与失守判定、胜利赋予 `HeroOfTheVillage` 与庆祝状态、禁用劫掠 gamerule、`raids.dat` NBT 持久化。
- 构建与验证：
  - `cmake --build build --parallel 8`：0 错误、0 新增告警；`tuff_core` 防火墙干净。
  - `ctest --test-dir build --output-on-failure -j8`：**108/108 全部通过**（含新增 `illagers_and_raid` 及同步更新的 `mob_spawning`/`item_behaviors`/`wave1c_mobs`）。
- 明确没做：仅剩 `minecraft:ender_dragon` 与 `EndDragonFight` 将在阶段 3 完成；未运行真实 26.1 JVM 服务端差分。

---

### 2026-12-02 — 阶段 3：实现末影龙（`EnderDragon`）、`DragonFireball` 与 `EndDragonFight` 龙战/复活（全量 88/88 生物完成）

- 范围（对照 26.1 Java 源码 `boss/enderdragon/`、`DragonFireball.java`、`EndDragonFight.java`、`DragonRespawnAnimation.java`）：
  1. **`DragonFireball`（`minecraft:dragon_fireball`）**：
     - `fireballs.hpp/.cpp` 与 `entity_codec_general.cpp` 注册：`shouldBurn() == false`、免疫受击、命中后生成龙息 `AreaEffectCloud`（半径 3.0 → 7.0 / 600t、`InstantDamage` II、`durationScale = 0.25`），并补齐 `ParticleOptionValue::power` 与协议 `dragon_breath` 粒子（ID 15）线编码（`entity_data.hpp`、`session_tracking.cpp`）。
  2. **`EnderDragon`、`EnderDragonPart` 与 11 阶段状态机（`ender_dragon.hpp/.cpp`）**：
     - 200 HP、`kSup | kNoDesp`、`mobClassFactoryIndex()` 注册（`supportedMobTypeIds().size() == 88`，全量 88/88 生物支持，0 未支持）。
     - 8 个子部件（`head`/`neck`/`body`/`tail1..3`/`wing1..2`）经 `World::registerSubEntity`/`unregisterSubEntity` 注册与 64 槽延迟环形缓冲驱动；头部全伤 vs 非头部 `damage/4 + min(damage, 1)`；坐姿累计 >50 伤害起飞与弹射物弹飞着火；免疫药水效果与火焰/窒息；`checkCrystals`（32 格内每 10t +1 HP）与水晶摧毁 10 点头部反伤；`checkWalls`（`#minecraft:dragon_immune` 豁免与 `mobGriefing` 门控）；翅膀击飞/头部咬击；24 节点 A* 飞行寻路；完整 11 阶段（`HoldingPattern=0` .. `Hovering=10`）；`Dying` 200t 升空 + 首杀 12000 XP / 复杀 500 XP；`kDataPhaseId = 16` 与 `DragonPhase`/`DragonDeathTime` NBT 往返。
  3. **`EndDragonFight` 与 4 水晶复活（`end_dragon_fight.hpp/.cpp`、`end_crystal.hpp/.cpp`、`world.hpp`、`world_tick.cpp`、`storage.hpp/.cpp`、`server_worlds.cpp`、`item_use.cpp`）**：
     - 在 `hasEnderDragonFight == true` 的末地维度自动挂载与随刻推进；20 个洗牌折跃门、返回传送门与黑曜石柱生成；首杀生成龙蛋 + 激活 `end_portal` + 开启新折跃门，复杀不生龙蛋；放置 4 颗 `EndCrystal` 触发 `tryRespawn()` 完整 5 阶段重塑黑曜石柱与复活新龙；`level.dat` `DragonFight` 与 `ender_dragon_fight.dat` NBT 持久化。
  4. **进度树与文档同步**：更新 `docs/progress-tree.json`（`entities.mobs.unsupported_and_bosses` → `done`，全仓完成节点 91 → 92 / 110）、`docs/compatibility.md`、`docs/entities.md` 与 `README.md`。
- 构建与验证：
  - `cmake --build build --parallel 8`：0 错误、改动文件 0 新增告警；`tuff_core` 防火墙干净。
  - `ctest --test-dir build --output-on-failure -j8`：**109/109 全部通过**（含新增 `ender_dragon` 测试套件）。
- 明确没做：未运行真实 26.1 JVM 服务端差分验证；末地传送门跨维传送主循环与剩余 16 种骨架方块实体（如 `CreakingHeartBlockEntity`）保持既有边界与 `// TODO`。

---

### 2026-12-02 — 海绵吸水、海龟蛋孵化与杂项特殊方块（`blocks.sculk_and_drops.sponge_turtle_misc`）

- 范围（对照 26.1 Java 源码 `SpongeBlock`、`WetSpongeBlock`、`TurtleEggBlock`、`MossyCarpetBlock`、`GlowLichenBlock`/`MultifaceBlock`/`MultifaceSpreader`、`FrogspawnBlock`、`SnifferEggBlock`、`DriedGhastBlock`、`NetherPortalBlock`）：
  1. **海绵与湿海绵（`aquatic_blocks.cpp`）**：`SpongeBlock` 放置与邻居更新触发最大深度 6、最多 64 格 BFS 吸水（排水、含水宿主清空、`kelp`/`kelp_plant`/`seagrass`/`tall_seagrass`/`bubble_column` 清理并转为 `wet_sponge` 与音效）；`WetSpongeBlock` 在蒸发维度（`world.waterEvaporates`）转为 `sponge` + `LevelEvents::PARTICLES_WATER_EVAPORATING`（2009）与音效。
  2. **海龟蛋（`aquatic_blocks.cpp`、`random_tick.{hpp,cpp}`、`random_tick_world.cpp`、`entity_behaviours.cpp`、`session_world_interaction.cpp`）**：实现 26.1 `turtleEggHatchChanceIn`（`[21062, 21905)` 为 `1.0f`，其余 `0.002f`）、沙上随机刻 `0→1→2` 孵化 1..4 只带 `homePosition` 幼年 `minecraft:turtle`、放置叠蛋 1..4、`stepOn`（1/100 非潜行）与 `fallOn`（1/3，豁免僵尸/海龟/蝙蝠、遵循 `mobGriefing`）踩碎、`playerDestroy` 逐颗减蛋。
  3. **苍白苔藓毯与发光地衣（`plant_and_flora_blocks.cpp`、`interaction_behaviours.cpp`）**：`pale_moss_carpet` 完整 `bottom` + 四向 `WallSide` 状态机与骨粉 topper；`glow_lichen` 完整 `MultifaceBlock` + `MultifaceSpreader`（`SamePosition`/`SamePlane`/`WrapAround`）与含水剪枝，移除两处 `TODO(Batch 7)`。
  4. **孵化类杂项方块与注册表**：`frogspawn` 接线生成 2..5 只持久 `minecraft:tadpole`（移除原 TODO）；`sniffer_egg` 实现苔藓块加速（12000t / 24000t）并孵化幼年 `minecraft:sniffer`；`dried_ghast` 实现含水补水 `0..3` 孵化幼年 `minecraft:happy_ghast` 及离水干燥；核验 `NetherPortalBlock` 26.1 放置与既有 `rotate`/`updateShape`/`randomTick`；将上述 8 个方块纳入 `SUPPORTED_BLOCKS`（`633 → 641`）并同步 `docs/progress-tree.json`（全仓完成节点 92 → **93 / 110**）、`BLOCK_TODO.md`、`docs/compatibility.md`、`README.md`。
- 构建与验证：
  - `cmake --build build --parallel 8`：0 错误、0 新增告警；`tuff_core` 防火墙干净。
  - `ctest --test-dir build --output-on-failure -j8`：**110/110 全部通过**（含新增 `sponge_turtle_misc` 套件）。
- 明确没做：未运行真实 26.1 JVM 服务端差分验证；`NetherPortalBlock` 表现层客户端粒子按既有边界保留。

---

### 2026-12-02 — 原版 26.1 行为差异审查全部 26 项确认缺陷修复（5×P1 + 13×P2 + 8×P3，分 4 阶段）

- 范围（依据 `TuffMC-原版行为差异审查.md` 与上一级只读 26.1 Java 源码分 4 阶段落地并逐阶段回归）：
  1. **阶段 A（战斗、死亡与实体 NBT，7 项，提交 `7807a7b`）**：
     - 3.1【P1】：`DamageScaling` + `DamageSource::scalesWithDifficulty()` 与 `ServerPlayer::hurtServer` 难度伤害缩放（和平归零、简单 `min(d/2+1, d)`、普通不变、困难 `1.5x`）。
     - 3.2【P1】：`LivingEntity::dropExperience` + `ExperienceOrb::award` 拆球与全谱系 `getBaseExperienceReward()`，以及 `Mob::dropCustomDeathLoot` 8 装备槽掉落（抢夺、耐久与消失诅咒、`mobDrops` 门控）。
     - 3.3【P1】& 3.25【P3】：扩展 `LivingEntity`/`Mob` 标准原版 NBT 读写与 `extraNbt` 无损保留，消除正常原版 Mob 存档的受管区块 `InstallRejected`；停止写出/恢复 `NoActionTime`（兼容忽略旧标签）。
     - 3.13【P2】：玩家死亡掉落改为 `eyeY - 0.3` 散布、`pickupDelay = 40`、`ExperienceOrb::award` 拆球。
     - 3.14【P2】：`LivingEntity::die` 补齐 `stopUsingItem()`、`broadcastEntityEvent(*this, 3)` 与 `setPose(Pose::Dying)`。
     - 3.20【P3】：实现 `ServerPlayer::hurtHelmet` + `LivingEntity::doHurtEquipment`（`DAMAGES_HELMET` 来源消耗头盔耐久 `max(1, int(damage/4))`）。
  2. **阶段 B（红石、天气、局部难度与世界生成随机流，7 项，提交 `eee4f0d`）**：
     - 3.22【P1】：打通 `TripWireHookBlock` / `TripWireBlock` 完整放置/移除/形状更新生命周期接线至 `tripWireHookCalculateState`。
     - 3.23【P2】：通用 `World::setBlock`（`flags & 1`）按 `hasAnalogOutputSignal()` 调用 `updateNeighbourForOutputSignal`，并补齐唱片机/雕纹书架/饰纹陶罐/铜傀儡雕像移除通知。
     - 3.10【P2】：积雪层加厚调用 `pushEntitiesUp` 顶升相交实体。
     - 3.11【P2】：实现区块 `inhabitedTime` 持久化与刷怪循环累计，以及自然雷暴 `findLightningTargetAround` + `tickThunderAtChunk`（避雷针 POI 导向、骷髅马陷阱与闪电生成）。
     - 3.12【P2】：实现 26.1 `DifficultyInstance::calculateDifficulty`、`getSpecialMultiplier`、`moonPhase`/`moonBrightness` 与 `World::currentDifficultyAt(pos)`。
     - 3.21【P2】：受管世界降水抽样门控对齐至 `entityTickPositionReady`（level 31）。
     - 3.26【P3】：`spawnMobsForChunkGeneration` 移除循环前额外 `random.nextLong()` 消费。
  3. **阶段 C（游戏规则、爆炸、`/seed` 与冻结范围，7 项，提交 `db88eb6`）**：
     - 3.7【P2】& 3.17【P3】：`/gamerule` 与 `game_rules.dat` 扩展至 34 条规则（含 `mob_griefing`、`max_entity_cramming`、`spread_vines`、`fire_spread_radius_around_player`、`raids`、`entity_drops`、`pvp`、`natural_health_regeneration`、`mob_explosion_drop_decay`、`tnt_explosion_drop_decay`、`fall_damage`、`fire_damage`、`drowning_damage`、`freeze_damage`、`spawn_wardens`），并接入下落方块/船/矿车/悬挂实体掉落、PvP、自然回血、爆炸破坏与掉落衰减、监守者生成等。
     - 3.6【P2】：专用服务端 `/seed` 默认权限对齐为等级 2（`LEVEL_GAMEMASTERS`）。
     - 3.8【P2】：风弹对创造飞行玩家施加 0 冲量，普通爆炸保持原有推力，同时记录 `ExplosionResult::hitPlayers`（排除创造飞行与旁观者）。
     - 3.15【P3】& 3.16【P3】：爆炸掉落堆叠对齐 `ItemEntity.areMergable` / 上限 16；爆炸方块列表先经 Fisher-Yates `Util.shuffle(toBlow, random)` 再执行命中与生火。
     - 3.24【P2】：冻结时 `World::tick(false)` 仍推进玩家及搭载玩家的实体（`Entity::countPlayerPassengers()`）。
  4. **阶段 D（容器菜单、网络协议与冷却，5 项，本提交）**：
     - 3.4【P1】：方块容器菜单接入原版眼点到方块 AABB 距离判定（`isWithinBlockInteractionRange(pos, 4.0)`，含双箱双半格检测）并在菜单同步与点击时自动关闭超距容器。
     - 3.5【P2】：修正 `handleMenuPickupAllClick` 前置条件（光标非空且点击槽为空或不可拾取）、`buttonNum` 升/降序两遍扫描与 `canTakeItemForPickAll` 过滤。
     - 3.9【P2】：`ClientboundExplodePacket` 按受击玩家写入各自可选击退向量（未命中或创造飞行/旁观者为空）。
     - 3.18【P3】：接入 `minecraft:block_destruction`（协议 775 ID 5）编码与 32 格内他玩家广播（0..9 进度及中止/完成/断连发 `-1` 清除）。
     - 3.19【P3】：补齐 `UseCooldownData`（`minecraft:use_cooldown` NBT + 线协议 ID 26）与 `ItemCooldowns`，在 `Item::useOn` 与 `Session::tryItemUseOn` 强制校验冷却。
- 构建与验证：
  - `cmake --build build --parallel 8`：0 错误、改动文件 0 新增告警；`tuff_core` 防火墙干净。
  - `ctest --test-dir build --output-on-failure -j8`：**114/114 全部通过**（含新增 `vanilla_parity_stage_a` / `b` / `c` / `d` 四套回归测试）。
- 明确没做：审查报告第 4 节标记为「尚需运行验证的候选（C2–C6）」按审查口径未直接修改；未运行真实 26.1 JVM 服务端逐刻差分。

---

### 2026-12-03 — 实体同步数据（43/43）、`EntityEvent` 广播表与发包点对齐、及 7 项实体 `GameEvent`（`entities.core.synched_data_and_events`）

- 范围（对照 26.1 Java 源码 `EntityEvent.java`、`EntityDataSerializers.java`、`ServerLevel.java`、`ServerPlayer.java`、`PlayerList.java`、`MinecraftServer.java`、`LivingEntity.java`、`Entity.java`）：
  1. **阶段 1 — `EntityEvent` 命名表、发包点对齐与 43/43 `EntityDataSerializer`（提交 `a848f7d`）**：
     - 新增 `include/tuff/world/entity/entity_event.hpp`，收录 26.1 `EntityEvent.java` 全量 61 项字节事件常量 + `ArrowTippedParticles = 0`、`EntityEventScope`、`entityEventForEquipmentBreak`、`permissionLevelEntityEvent`，全仓清除原始数字调用。
     - 对齐原版 3 类发包路由范围：`TrackingAndSelf`（`ServerLevel:1185`）、`TrackingOnly`（`SwapHands = 55`，`LivingEntity:2931`）、`SelfOnly`（`UseItemComplete = 9`、`ReducedDebugInfo/FullDebugInfo = 22/23` + `reduced_debug_info` 规则、`PermissionLevelAll..Owners = 24..28`）。
     - 补齐缺失原版发包点（`LivingEntity` 溺水 67 / 烟雾 60 / 传送 46 / 装备损坏 47..52/65/68、`Mob::spawnAnim`/蠹虫 20、`ArmorStand` 32、`Wolf` 8/56、`IronGolem` 11/34、`Villager` 42、`Witch` 15、`Snowball`/`ThrownEgg` 3、`Arrow` 0、`MinecartTNT` 10、`HoneyBlock` 53/54，及 `wave2_animals.hpp/.cpp` 中 `Dolphin`/`Fox`/`Parrot`/`Goat`/`Armadillo`）。
     - 补齐 `EntityDataSerializer` 全量 43/43 线协议编码（含 `Particle` ID 16、`Particles` ID 17、修正 `dragon_breath` 粒子 ID `15 → 8`，接线 `LivingEntity` `DATA_EFFECT_PARTICLES` ID 10 与 `DATA_EFFECT_AMBIENCE_ID` ID 11）。
  2. **阶段 2 — 全部 7 项实体 `GameEvent` 发包接线与文档同步（本提交）**：
     - 在 `entity.hpp` / `entity_base.cpp` / `player.cpp` 及各实体子类补齐 26.1 `Entity::MovementEmission`、`applyMovementEmissionAndPlaySound`、`doWaterSplashEffect`、`isFlapping`/`onFlap`、`computeNextStep`，接线 `Step`（含潜行与羊毛/地毯 `#minecraft:dampens_vibrations` 减震）、`Swim`、`Splash`、`Flap`，并联合既有 `ElytraGlide`/`InstrumentPlay`/`LightningStrike` 端到端验证 `SculkSensor` 频率（1/1/2/1/4/3/14）；移除 `entity_base.cpp:789` 的 7 项 `TODO(GameEvent)`。
     - 更新 `docs/progress-tree.json`（`entities.core.synched_data_and_events` → `done`，`entities.core` 3/3 全部转绿，全仓完成节点 93 → **94 / 110**）、`docs/entities.md` 与 `docs/compatibility.md`。
- 构建与验证：
  - `cmake --build build --parallel 8`：0 错误、改动文件 0 新增告警；`tuff_core` 防火墙干净。
  - `ctest --test-dir build --output-on-failure -j8`：**116/116 全部通过**（含新增 `entity_event_and_synched_data_stage1` 与 `entity_game_events`）。
- 明确没做：未运行真实 26.1 JVM 服务端逐刻差分。

---

### 2026-12-03 — 末地传送门、末地折跃门、自定义维度传送与 `PortalForcer::ensureAreaLoaded` 测试（`mechanics.dimensions_and_portals` 全绿）

- 范围（对照 26.1 Java 源码 `EndPortalBlock.java`、`EndGatewayBlock.java`、`TheEndGatewayBlockEntity.java`、`EndPlatformFeature.java`、`NetherPortalBlock.java`、`PortalProcessor.java`、`ServerLevel.java`、`ServerPlayer.java`）：
  1. **分类型传送门处理（`PortalKind::{NetherPortal, EndPortal, EndGateway}`）**：在 `engine_types.hpp`、`entity.hpp/.cpp`、`world.hpp/.cpp`、`entity_behaviours.cpp` 与 `portal.hpp/.cpp` 区分三类传送门等待时延（下界传送门保留原规则，末地传送门与末地折跃门 0 刻即时传送）。
  2. **末地传送门与黑曜石平台**：实现 `EndPlatformFeature::createEndPlatform`（`(100, 49, 0)` 5×5 黑曜石平台 + 上方 3 层空气，冷区块调用 `WorldChunkManager::ensureChunksLoadedSync`）；非末地 → 末地传送至 `(100.5, 49.0, 0.5)`（玩家）/ `(100.5, 50.0, 0.5)`（非玩家）、朝向 90°；末地 → 主世界返回玩家重生点或世界出生点并处理 `seenCredits`/`wonGame` 与 `WIN_GAME` 事件。
  3. **末地折跃门（`EndGatewayBlockEntity`）**：升级为完整服务端逻辑（`age`、`teleportCooldown`、`exitPortal`、`exactTeleport`、`Age`/`exit_portal`/`ExactTeleport` NBT 往返、`tickServer`、`triggerEvent(1, 0)` 冷却 40 刻、外岛出口探索、同维传送 `Session::teleportPlayer`）；骨架方块实体由 16 项降至 15 项。
  4. **自定义维度传送与 `ensureAreaLoaded` 测试**：`computeNetherPortalTransition` 支持任意非下界维度（含自定义维度）按 `coordinateScale` 传送至 `minecraft:the_nether` 及 `minecraft:the_nether → minecraft:overworld`；在 `tests/portal_tests.cpp` 新增 `testPortalForcerEnsureAreaLoaded` 并新增 `tests/end_portal_and_gateway_tests.cpp`。
  5. **进度树与文档同步**：更新 `docs/progress-tree.json`（`end_portals_and_gateways` 与 `portal_ensure_area_loaded` 均转 `done`，`mechanics.dimensions_and_portals` 4/4 全绿，全仓完成节点 94 → **96 / 110**）、`docs/compatibility.md` 与 `README.md`。
- 构建与验证：
  - `cmake --build build --parallel 8`：0 错误、改动文件 0 新增告警；`tuff_core` 防火墙干净。
  - `ctest --test-dir build --output-on-failure -j8`：**117/117 全部通过**（含 `end_portal_and_gateway` 与 `portal`）。
- 明确没做：未运行真实 26.1 JVM 服务端差分。

---

### 2026-12-03 — 补齐 7 类功能站菜单（铁砧/砂轮/切石/锻造/织布/制图/合成器）与实时 `CrafterBlockEntity`（`mechanics.protocol775.missing_station_menus`）

- 范围（对照 26.1 Java 源码 `AnvilMenu`、`GrindstoneMenu`、`StonecutterMenu`、`SmithingMenu`、`LoomMenu`、`CartographyTableMenu`、`CrafterMenu`、`CrafterBlock`、`CrafterBlockEntity` 及 `assets/protocol775/packet_ids.tsv`）：
  1. **阶段 1 — 铁砧、砂轮、切石机与锻造台（提交 `ef280bf`）**：
     - 在 `Session::OpenContainer` 统一引入 `StationMenuKind`，绑定 `ANVIL`/`CHIPPED_ANVIL`/`DAMAGED_ANVIL`/`GRINDSTONE`/`STONECUTTER`/`SMITHING_TABLE` 的 `useWithoutItem`、距离与方块存在校验、关闭归还/死亡掉落瞬态槽、全点击模式与 `rename_item`（48）分发。
     - **铁砧（MenuType 8）**：重命名净化、材料单步/同物品合并修复、附魔合并与 `repair_cost` 惩罚、生存 >=40 上限与经验扣除、12% 损坏与铁砧音效。
     - **砂轮（MenuType 15）**：祛魔返还经验球（`ExperienceOrb::award`）、诅咒保留、+5% 耐久合并、附魔书转普通书与砂轮音效。
     - **切石机（MenuType 24）**：`matchStonecutting`、`container_button_click`（17）选配方、Shift 批量合成、`update_recipes` 进服下发切石配方列表。
     - **锻造台（MenuType 21）**：`SmithingTransform` 与 `SmithingTrim`、补齐 `minecraft:trim` 线协议组件编解码（ID 56）与锻造音效。
  2. **阶段 2 — 织布机、制图台与合成器 + 实时 `CrafterBlockEntity`（本提交）**：
     - **织布机（MenuType 18）**：补齐 `Registry::bannerPatternId` 与 `minecraft:banner_patterns`（ID 72）线编码、6 层上限、旗帜图案物品过滤与不消耗、`container_button_click` 选图案与音效。
     - **制图台（MenuType 23）**：补齐 `minecraft:map_post_processing`（ID 48）线编码与 `MapItemSavedData::scaled()/lockedCopy()`，完整实现纸缩放（scale 0..4）、空地图复制（count=2）与玻璃板锁定。
     - **合成器（MenuType 7）与实时 `CrafterBlockEntity`**：将 `BlockEntityType::Crafter` 从 `SkeletonBlockEntity` 升级为完整 9 格 `CrafterBlockEntity`（骨架方块实体 15 → **14**），实现禁用槽掩码、`Items`/`disabled_slots`/`crafting_ticks_remaining`/`triggered` NBT、`getRedstoneSignal()` 比较器信号（移除 `signal.cpp:277` TODO）、红石上升沿 4 刻自动合成投递/弹出与容器返还物，以及协议 775 `CrafterMenu`（精确 26.1 槽位布局 `0..8` / `9..44` / `45` 非交互预览槽）与 `container_slot_state_changed`（20）。
     - 更新 `docs/progress-tree.json`（`mechanics.protocol775.missing_station_menus` → `done`，全仓完成节点 96 → **97 / 110**）、`docs/compatibility.md` 与 `README.md`。
- 构建与验证：
  - `cmake --build build --parallel 8`：0 错误、改动文件 0 新增告警；`tuff_core` 防火墙干净。
  - `ctest --test-dir build --output-on-failure -j8`：**119/119 全部通过**（含新增 `station_menus_stage1` 与 `station_menus_stage2`）。
- 明确没做：未运行真实 26.1 JVM 服务端/客户端联调差分；信标方块实体与信标菜单保留在剩余 14 种骨架方块实体范围内。

---

### 2026-12-04 — 完成最后 14 种骨架方块实体全部具象化（49/49 具象化，0 骨架剩余，`blocks.entities.skeleton_only`）

- 范围（对照 26.1 Java 源码 `DaylightDetectorBlockEntity`、`EnchantingTableBlockEntity`、`TheEndPortalBlockEntity`、`SpawnerBlockEntity`/`BaseSpawner`、`CreakingHeartBlockEntity`、`BeaconBlockEntity`/`BeaconMenu`/`ServerboundSetBeaconPacket`、`ConduitBlockEntity`、`TrialSpawner*`、`Vault*`、`CommandBlockEntity`/`BaseCommandBlock`/`ServerboundSetCommandBlockPacket`、`StructureBlockEntity`/`ServerboundSetStructureBlockPacket`、`JigsawBlockEntity`/`ServerboundSetJigsawBlockPacket`/`ServerboundJigsawGeneratePacket`、`TestBlockEntity`/`TestInstanceBlockEntity`/`ServerboundSetTestBlockPacket`/`ServerboundTestInstanceBlockActionPacket`/`ClientboundTestInstanceBlockStatus`）：
  1. **Run 1A（`c8adb9e`）**：`DaylightDetectorBlockEntity`（每 20 刻按天空光/日照角/反相重算 `POWER` 与 `useWithoutItem` 立即更新）、`EnchantingTableBlockEntity`（可选 `CustomName` 持久化与网络打开界面标题 `writeComponentTag`）、`EndPortalBlockEntity`（`shouldRenderFace` 对齐 `Axis.Y`）。新增 `tests/block_entities_batch1a_tests.cpp`。
  2. **Run 1B-1（`c8e5fb5`）**：`SpawnerBlockEntity`（`BaseSpawner` 9 字段 NBT、非空 `SpawnPotentials` 编码、`spawnerBlocksWork` gamerule、刷怪蛋右键 `useItemOn`、`triggerEvent(1,0)`、`buildUpdateTag` 去 `SpawnPotentials` 与玩家范围刷怪/上限校验）；同步更新 5 处旧骨架测试。新增 `tests/block_entities_spawner_tests.cpp`。
  3. **Run 1B-2（`218f479`）**：`CreakingHeartBlockEntity`（`creaking` UUID NBT、苍白橡木原木轴对齐校验、26.1 夜间/雷暴 `CREAKING_ACTIVE`、守护者 `Creaking` 生成与拆卸、`Creaking::hurtServer` 触发树脂 `resin_clump` BFS 蔓延与距离比较器输出）。新增 `tests/block_entities_creaking_heart_tests.cpp`。
  4. **Run 2A（`8cc29b9`）**：`BeaconBlockEntity`（1..4 层金字塔底座、增量天空光柱与染色玻璃着色、每 80 刻范围药水广播与四级放大/再生、`primary_effect`/`secondary_effect`/`Levels`/`CustomName`/`lock` NBT）+ 协议 775 `BeaconMenu`（MenuType 9、支付槽与 3 格 `ContainerData`）与 `minecraft:set_beacon`（ID 52）。新增 `tests/block_entities_beacon_tests.cpp`。
  5. **Run 2B（`8deb3b6`）**：`ConduitBlockEntity`（3×3×3 全水校验、5×5×5 正交环海晶石框架 16..42 判定、32..96 格水中/雨中玩家 `ConduitPower`、>=42 块 8 格敌对生物魔法伤害与 `Target` UUID 持久化）。新增 `tests/block_entities_conduit_tests.cpp`。
  6. **Run 3A（`5ae7646`）**：`TrialSpawnerBlockEntity`（11 字段 NBT、`TrialSpawnerConfig`、6 态试炼状态机、`BadOmen`→`TrialOmen` 不祥转换、刷怪蛋右键、波次刷怪与战利品 `ItemEntity` 喷出、冷却复位）。新增 `tests/block_entities_trial_spawner_tests.cpp`。
  7. **Run 3B（`448dd67`）**：`VaultBlockEntity`（`config`/`shared_data`/`server_data` 嵌套 NBT、4 态宝库 FSM、试炼钥匙/不祥试炼钥匙解锁、FIFO 上限 128 的 `rewarded_players`、展示物轮换、战利品弹射与仅含 `shared_data` 的 `buildUpdateTag`）。新增 `tests/block_entities_vault_tests.cpp`。
  8. **Run 4A-1（`0520cdb`）**：`CommandBlockEntity`（`Sequence`/`Auto`/`Redstone` 三模式、9 字段 NBT、`World::commandBlockExecutor` 零网络耦合执行回调、脉冲/循环/条件连锁传播、`min(SuccessCount, 15)` 比较器输出）+ `ServerboundSetCommandBlockPacket`（ID 54）。新增 `tests/block_entities_command_block_tests.cpp`。
  9. **Run 4A-2（`18552ba`）**：`StructureBlockEntity`（19 字段 NBT、`detectSize` 扫描 Corner、`World::savedStructureTemplates` 内存模板保存与镜像/旋转/完整度加载、跳过 `STRUCTURE_VOID`、红石上升沿触发）+ `ServerboundSetStructureBlockPacket`（ID 59）。新增 `tests/block_entities_structure_block_tests.cpp`。
  10. **Run 4B-1（`d36cc36`）**：`JigsawBlockEntity`（7 字段 NBT、按朝向推导默认 `joint`、`generate()` 模板生成与 `final_state` 替换）+ `ServerboundSetJigsawBlockPacket`（ID 58）与 `ServerboundJigsawGeneratePacket`（ID 27）。新增 `tests/block_entities_jigsaw_tests.cpp`。
  11. **Run 4B-2（`49ee4ce`）**：`TestBlockEntity`（`Start`/`Log`/`Fail`/`Accept`、`trigger`/`reset`/1 刻计划刻退电）与 `TestInstanceBlockEntity`（`data` 复合标签、`placeStructure`/`exportTest`/`resetTest`/`runTest`）+ `set_test_block`（ID 60）、`test_instance_block_action`（ID 65）与 `test_instance_block_status`（ID 126）；`SkeletonBlockEntity::isSkeletonType` 现对全部 49 种协议类型均返回 `false`（**0/49 骨架剩余**）。新增 `tests/block_entities_test_blocks_tests.cpp`。
  12. **进度树与文档同步**：更新 `docs/progress-tree.json`（`blocks.entities.skeleton_only` → `done`，`blocks.entities` 6/6 全绿，全仓完成节点 97 → **98 / 110**）、`docs/compatibility.md`、`README.md` 与 `BLOCK_TODO.md`。
- 构建与验证：
  - `cmake --build build -j8`：全部目标 0 错误；`tuff_core` 防火墙干净（未引入任何 `tuff/network/*` 依赖）。
  - `ctest --test-dir build --output-on-failure -j8`：**130/130 全部通过**（24.89 s，含 11 组新增方块实体测试与 `block_entity_registry`）。
- 明确没做（代码处均已留 `// TODO`）：
  - 未运行真实 26.1 JVM 服务端/客户端差分；
  - `StructureBlock`/`TestInstanceBlock` 的 `.nbt`/`.snbt` 磁盘落盘与实体捕获；
  - 运行时数据包 `TRIAL_SPAWNER_CONFIG` 与 `JigsawPlacement` 模板池注册表解析；
  - `SpawnerBlockEntity` 按生物类型的完整 `SpawnPlacements` 与 `SpawnData.custom_spawn_rules` 校验及 `TrialSpawner` 玩家视线裁剪。

---

### 2026-12-04 — 并行补齐 11 项未完成/未测试进度树节点 + 晋升 +53 闭环方块 + 修复全仓 16 项 P0/P1 审计缺陷（109/110 节点完成，139/139 CTest）

- **功能补齐与方块审计（7 个并行分支合入 `block-functionality`）**：
  1. **方块行为审计晋升（`ebec4eb`）**：逐一对照 26.1 Java 源码与 C++ 实际实现，新增晋升 **+53** 个行为闭环方块至 `SUPPORTED_BLOCKS`（`641 → 694 / 1,168`，剩余 474 项保持 `false` 并诚实保留 `blocks.registry.behavior_coverage` 为 `incomplete`），同步更新 `BLOCK_TODO.md` 与 `tests/litematic_tests.cpp`（将 `minecraft:beacon` 替换为仍未支持的 `minecraft:dragon_head`）。
  2. **3 项未测试节点补齐单测（`c99a5e2`）**：新增 `tests/untested_gaps_tests.cpp`，补齐 `blocks.building.golem_patterns`（铁/雪傀儡摆阵）、`blocks.flora.specialty_crops`（可可果/甜浆果丛含空手采摘重置 `age=1`/下界疣）与 `entities.physics.fluid_pushing`（水流推动、灭火、摔落清零）的专项行为断言。
  3. **多版本 `DataFixer` 与跨 region `AtomicJournal` WAL（`37f1846`）**：实现 `DataFixer` 历史存档结构升级管线（legacy `Level` 拆包、`Sections`/`TileEntities`/`Entities`/`TileTicks` 迁移至 26.1 DataVersion 4786）与基于 CRC32 校验的两阶段跨 region 崩溃恢复日志 `AtomicJournal`；新增 `tests/datafixer_and_atomic_save_tests.cpp`。
  4. **协议 775 压缩、加密握手套件与 `HashedStack`（`17445d8`）**：实现 Zlib 帧压缩（`set_compression`）、纯 C++20 零 OpenSSL 依赖加密模块 `crypto.{hpp,cpp}`（RSA-1024、AES-128-CFB8、Mojang 有符号 SHA-1）及 CRC32C `HashedStack` 校验编解码；新增 `tests/protocol_auth_compression_hash_tests.cpp`。
  5. **服务端权威玩家移动/爆炸击退与睡眠跳夜（`c8b3ea2`）**：在 `Session::play` 接入穿墙/非法位移回滚校验与爆炸玩家击退；将 `ServerPlayer` 睡眠判定（`playersSleepingPercentage`）接入 `ServerWorldSet`/`WorldClocks` 跳夜、停雨与唤醒；新增 `tests/player_physics_and_sleep_tests.cpp`。
  6. **世界边界、定位、放置与数据包命令（`4b2bc97`）**：新增 `WorldBorder`、`DataPackState`、`TriggerStore`，注册 `/worldborder`、`/locate`、`/place`、`/reload`、`/datapack` 与 `/trigger`；新增 `tests/world_and_datapack_commands_tests.cpp`。
  7. **41 格统一背包、计分板与数据/脚本控制流命令（`abfb09d`）**：将 `ServerPlayer` 完整 41 格背包与 `Session` 同步，新增 `Scoreboard`/团队/命令存储，实现全 41 格 `/clear`、`/item`、`/scoreboard`、`/team`、`/data`、`/function`、`/schedule`、`/title`、`/tellraw`、`/spreadplayers`、`/advancement` 与 `/execute score|store`；新增 `tests/entity_data_scoreboard_commands_tests.cpp`。
- **全仓架构与缺陷审计修复（覆盖全部 16 项 P0/P1 缺陷 + P2 清理）**：
  1. **状态/方块实体/容器组件保真（`42e485a`，审计 `#4`、`#8`、`#15`）**：修复 `blockStateFromString`/`applyItemBlockStateComponent` 的 `Extension` 悬垂引用与 Chunk-Ban 隐患；修复 5 条容器/物流链路中 `ItemStack::components` 丢失；修复 `SpawnerBlockEntity`/`TrialSpawner`/`Beehive` NBT 解码与事件触发；将 `Beacon`/`CreakingHeart` 切换至 `world.hasBlockTag` 并删除残留 `SkeletonBlockEntity` 死代码；新增 `tests/audit_fixes_be_tests.cpp`。
  2. **并发光照、区块生命周期、爆炸重入与持久化（`8094376`，审计 `#3`、`#5`、`#6`、`#7`、`#14`）**：为 `LightService` 增加 `resizeMutex` 与 `atomicSetIndexAt`；修复 `removeManagedChunk` 误删玩家与 `World::tick` 重入防护；修复 `ExplosionWorkspace` 递归爆炸帧复用损坏；修复 4 种功能矿车子类与 `ItemEntity` 组件经由 Anvil 存取丢失；修复未完成光照生成块卸载丢盘与空/纯光区段合成；新增 `tests/audit_fixes_world_tests.cpp`。
  3. **协议 775 安全加固、菜单防刷、NBT 深度/字符串上限与 `server_main` 清理（`f03fa5a`，审计 `#1`、`#2`、`#9`、`#10`、`#11`、`#12`、`#13`、`#16`）**：统一 `test_block_packets.cpp` 与 `item_wire_codec.cpp` 至 `nbt::readNetworkAny`（2 MiB 配额、512 层深度、`uint16_t` 字符串长度上限、列表剩余字节校验）并限制 `TestInstanceBlockData::size` 为 `[0,48]`；为全部 6 个操作员方块包补齐 `canUseGameMasterBlocks()`（Play + OP>=2 + Creative）鉴权；修复 `bundle_item_selected` 越界与收纳袋附魔台/禁用合成槽刷物品漏洞；修复 `keepInventory=true` 死亡丢失临时菜单/光标物品及织布机/制图台/信标死亡掉落；修复 `NbtArena::allocate` 指针算术 UB；将 `server_main.cpp` `select()` 替换为 `poll()`/`WSAPoll()`、消除全局悬垂指针、补齐 `/tp` 空间索引同步与停服 `level.dat`/`game_rules.dat` 持久化；新增 `tests/audit_fixes_net_tests.cpp`。
- **进度树与文档同步**：
  - `docs/progress-tree.json` 更新为 **`done=109, untested=0, incomplete=1, total=110`**（`commands` 16/16、`entities` 25/25、`mechanics` 37/37 全部完成，`blocks` 31/32 仅保留 `behavior_coverage` 694/1,168 为 `incomplete`）。
  - 同步更新 `README.md`、`docs/compatibility.md` 与 `TuffMC-Website`。
- **构建与验证**：
  - `tuff_core` 防火墙核查通过（未新增任何 `tuff/network/*` 依赖）。
  - `cmake --build build -j8`：全部目标 0 错误。
  - `ctest --test-dir build --output-on-failure -j8`：**139/139 全部通过**（39.85 s）。
- **明确没做**：
  - 未运行真实 26.1 JVM 服务端/客户端全量差分联调，不声称全系统线上原版等价；
  - 剩余 474 个长尾方块行为审计、`StructureBlock`/`TestInstanceBlock` 磁盘 `.nbt`/`.snbt` 导出、数据包 `TRIAL_SPAWNER_CONFIG`/`JigsawPlacement` 模板池加载与 Mojang 线上会话 HTTP 校验仍保留 `// TODO`。

---

### 2026-12-04 — 5 组并行清理 474 个长尾方块行为缺口（+455 项晋升至 1,149 / 1,168 = 98.4%，144/144 CTest）

- **5 组并行实现（全部合入 `block-functionality`）**：
  1. **Wave 1 — 花草/花盆/树叶/树苗/作物/耕地/水生与生长植物（`8bc35a9`，+138 项晋升）**：完整实现 39 种花盆双向插拔、31 种花草/灌木/睡莲/凋零玫瑰、3 种簇生花瓣落叶、7 种双格植物与高花、20 种树苗与树叶（含红树叶骨粉挂苗与胎生苗）、7 种巨型蘑菇/垂悬植物/树脂块、13 种农作物与耕地踩踏/土径退化、18 种海草/海带/藤蔓/竹子/仙人掌/甘蔗/紫颂/海泡菜，新增 `tests/blocks_clear_flora_tests.cpp` 并同步更新 `tests/bonemeal_tests.cpp` 海草海床夹具。
  2. **Wave 2 — 门/活板门/床/蜡烛/蛋糕/旗帜/混凝土粉末/头颅/灯笼/火把/梯子（`1bc21e5`，+172 项晋升）**：完整实现 21 种门（双格同步/铜氧化）、21 种活板门、16 色床（双格/反弹/下界末地爆炸）、35 种蜡烛/蛋糕/蜡烛蛋糕、32 种旗帜与墙旗、16 色混凝土粉末遇水凝固、14 种头颅与墙头颅、10 种灯笼、6 种火把与梯子，新增 `src/world/block/blocks/decor_and_furniture_blocks.cpp` 与 `tests/blocks_clear_doors_decor_tests.cpp`。
  3. **Wave 3 — 告示牌/珊瑚/架子/铜傀儡雕像/避雷针/紫水晶簇（`b051f08`，+104 项晋升）**：完整实现 48 种告示牌与悬挂告示牌、25 种活/死珊瑚白化计划刻并解除 `isDeadCoralFan` 对 `supported()` 的运行时依赖、12 种架子（含比较器 3 槽位掩码输出）、7 种氧化/涂蜡铜傀儡雕像（姿势切换/比较器/氧化）、8 种避雷针（点击面放置/8 刻红石强弱充能脉冲）与 4 种紫水晶簇/芽，新增 `src/world/block/blocks/sign_and_copper_blocks.cpp` 与 `tests/blocks_clear_signs_copper_coral_tests.cpp`。
  4. **Wave 4 — 炼药锅/气泡柱/细雪/雪层/垂滴叶/钟乳石/末地门框架/脚手架与特殊方块（`621451c`，+19 项晋升 + 10 项核心实现留显式 `// TODO`）**：完整实现 4 种炼药锅交互与灭火/滴水接液、气泡柱上下推流、`powder_snow` 冻结与免摔、8 层积雪堆叠、大小垂滴叶倾斜与钟乳石厚度/坠落伤害、末地传送门框架插眼激活 3×3 末地门、脚手架支撑距离与下落、`barrier`/`end_rod`/`infested_deepslate`/`sculk` 1 XP/`sculk_vein`/`tripwire_hook` 等，新增 `tests/blocks_clear_env_special_tests.cpp`。
  5. **Wave 5 — 22 个方块实体所在方块全闭环与菜单协议（`df1580c`，+22 项晋升）**：为 `ServerPlayer` 新增持久化 27 格 `enderChestInventory`（`EnderItems` NBT）与协议 775 `EnderChestMenu`、实现 `LecternMenu`（MenuType 17）与 2 刻脉冲、接线 `open_sign_editor`/`sign_update`、收尾 10 种存储/装饰方块实体交互、实现 `structure_block`/`test_instance_block` 防路径穿越 gzipped 26.1 `.nbt` 磁盘存取与实体捕获/恢复、`jigsaw` JSON 模板池解析与连接器对齐、`spawner` 真实 `SpawnPlacements` 与碰撞检测、`trial_spawner` 配置表与视线检测，新增 `src/network/container_menu/lectern_ender_menu.cpp` 与 `tests/blocks_clear_be_completion_tests.cpp`。
- **注册表生成与回归验证**：
  - 更新 `scripts/generate_blocks_data.py` 并重新生成 `src/generated/blocks_registry.inc`（`694 → 1,149 / 1,168` = **98.4%** 为 `true`，仅余 **19** 项因明确 `// TODO` 诚实保持 `false`）。
  - 同步更新 6 处旧测试中的历史未支持方块反例（`engine_tests.cpp`、`protocol_tests.cpp`、`terrain_codec_tests.cpp`、`litematic_tests.cpp`、`block_tick_tests.cpp`、`blocks_clear_signs_copper_coral_tests.cpp`）。
  - `tuff_core` 防火墙干净；`cmake --build build -j8` 0 错误；`ctest --test-dir build --output-on-failure -j6`：**144 / 144 全部通过**。
- **明确没做**：
  - 未运行真实 26.1 JVM 服务端/客户端差分；
  - 剩余 19 个方块因巨型蘑菇/下界植被骨粉 `ConfiguredFeature`、`CopperGolem` 实体、左键 `attack` / 工具 `playerDestroy` 引擎钩子等明确 `// TODO` 诚实保持 `supported = false`。

---

### 2026-12-04 — 4 组并行清理核心 `// TODO` 并闭环最后 19 个方块（1,168/1,168 方块 100% + 110/110 进度树 100%，148/148 CTest）

- **4 组并行落地（全部合入 `block-functionality`）**：
  1. **Wave A — 最后 16 项方块引擎钩子与骨粉特征（`e90a230`）**：新增 `Block::attack` 左键钩子（`dragon_egg`、`redstone_ore`/`deepslate_redstone_ore`）、`playerWillDestroy`/`playerDestroy` 工具参数（`ice` 精准采集、`tripwire` 剪刀 `disarmed=true`）、`BlockUseContext::permissionLevel`（`light` OP>=2 校验）、`DamageKind::HotFloor`（`magma_block`）、`RespawnAnchor` 自定义临水 `ExplosionDamageCalculator`、巨型蘑菇/巨型菌类/下界植被/age-7 瓜茎骨粉直接落盘，以及冒险模式 `minecraft:can_break`/`minecraft:can_place_on` 组件白名单校验；新增 `tests/todo_final_16_blocks_tests.cpp`。
  2. **Wave B — 26.1 `CopperGolem` 实体与最后 3 项方块（`abe61c7`）**：完整实现第 89 种受支持生物 `CopperGolem`（协议 ID 28、4 态氧化/打蜡/刮除/雷击除氧化、石化为 `oxidized_copper_golem_statue` 与铜箱→普通箱分拣 AI），落地 `CopperGolemStatueBlockEntity::createStatue/removeStatue`、未氧化雕像斧刮变活体与 `carved_pumpkin`/`jack_o_lantern` 铜傀儡摆阵（同步生成铜箱）；新增 `tests/todo_copper_golem_tests.cpp`。
  3. **Wave C — 物品/实体/生物/战利品/红石 TODO 清理（`f6302e4`）**：实现 `ExperienceOrb::tryMergeToExisting`、容器物品销毁撒落、弩烟花火箭发射、6 种水生生物桶、`MinecartCommandBlock` 实体/持久化/探测铁轨信号、`ShulkerBox` 闭盖碰撞、`Cat` 坐箱阻塞、`copper_bulb`/`comparator` 音效、下马世界边界校验、`Mooshroom`/`Bogged` 剪毛、`universal_anger`/`forgive_dead_players` 规则、`Slime` 攻击铁傀儡、`Frog`+群系 `FrogVariant`、战利品 `smokey`/`in_open_water`/`score`/`storage`/`enchantment_level`/`sum` 与 `ExplorationMap` + 制图师探险地图；新增 `tests/todo_loot_items_mobs_tests.cpp`。
  4. **Wave D — 协议 Session / 天空暗度与月相 / POI 村庄距离 / 世界生成与命令 TODO 清理（`46d3d95`）**：实现 `AttributeId::BlockInteractionRange`（4.5 / 创造 5.0）、`WanderingTrader : AbstractVillager` 交易与游荡目标、骑乘跳跃与载具背包打开、OP 命令反馈广播、`skyDarken` 与月相自动推进、`PoiStorage::sectionsToVillage` 0..6 区段 BFS 与猫/商人/巡逻队刷怪器、末地城潜影贝与鞘翅展示框、林地府邸唤魔者/卫道士/悦灵、地牢箱战利品表、`/locate structure #tag`、`/place feature` 非树特征与 `/place jigsaw` 模板池拼接；新增 `tests/todo_net_world_spawn_tests.cpp`。
- **注册表 100% 闭环与全量回归**：
  - 更新 `scripts/generate_blocks_data.py` 并重新生成 `src/generated/blocks_registry.inc`：**1,168 / 1,168（100.0%）** 方块全部为 `supported = true`（`0` 项未支持剩余）。
  - 进度树 [docs/progress-tree.json](docs/progress-tree.json) 达成 **`done = 110, untested = 0, incomplete = 0, total = 110`**；同步更新 `BLOCK_TODO.md`、`README.md`、`docs/compatibility.md` 与 `TuffMC-Website`。
  - `tuff_core` 防火墙干净；`cmake --build build -j8` 0 错误；`ctest --test-dir build --output-on-failure -j6`：**148 / 148 全部通过**。
- **明确没做**：
  - 未运行真实 26.1 JVM 服务端/客户端全量差分，不声称线上原版等价；
  - 其余少量非核心/性能/表现层 `// TODO`（如实体热路径虚调用优化、部分粒子/步进音效、闪电苦力怕头颅掉落、`.snbt` 导出、`environment_attribute` 战利品 Provider、客户端 Win32 渲染模型与数据包标签热加载细节）仍诚实保留于源码中。

---

### 2026-12-04 — 审查并合并 `redstone-cpp-worldgen-opt` 区块生成与初始光照全链路优化（纯生成 4.13× 加速，148/148 CTest）

- **审查范围（39 个文件，`+7,893 / -1,391` 行，零网络头违例）**：
  - **SIMD 与噪声/密度求值**：`noise.cpp` / `noise_chunk.cpp` 引入 `#if defined(__SSE2__)` 保护的位精确 IEEE-754 Z-pair 矢量化三线性插值与垂直 Y 平面缓存；`density_function.cpp`、`noise_router.cpp`（基于纯度检查的原子单字 `prelimSlots` 缓存与分片 `cornerShards`）、`noise_chunk_generator.cpp`、`aquifer.cpp`。
  - **气候 R-Tree、地表规则与结构地物**：`climate.cpp`（32-bit 紧凑坐标 + 按单调 `treeId` 索引的 TLS `LastLeafSlot` 缓存）、`surface_rules.cpp`（规则编译与 `fast8` 字节直读）、`feature.cpp`、`jigsaw.cpp`、`structure.cpp`、`carver.cpp`、`tree_feature.cpp`、`biome_source.cpp`、`chunk_generator.cpp`。
  - **热路径元数据与区块存储/初始光照**：`block_tags.hpp/.cpp`（release-acquire 编译期 O(1) 位图 `blockHasTagId`）、`fluid.hpp/.cpp` 与 `heightmap.cpp`（每状态 1 字节 `blockStateFastFlags` 统一高度图/随机刻/流体标志）、`chunk_section.hpp/.cpp`（内联 `getBlockState` + `bits == 8` 快路径与 `lastPalette` 缓存）、`proto_chunk.hpp/.cpp`（懒刷脏列高度图 + `heightmapMutex_`）、`initial_chunk_lighter.cpp` 与 `spsc_ring.hpp`。
- **审查发现与合并加固（3 处）**：
  1. `src/world/light/spsc_ring.hpp`：`TaskQueue` 新增 `data_` 裸指针缓存但未禁用默认拷贝/更新移动语义，补齐 deleted copy 与安全 move 构造/赋值防止悬垂指针。
  2. `src/world/chunk/chunk_section.cpp`：`BlockSection::set` 的 `bits == 8` 快路径改用 `std::atomic_ref<std::uint16_t>(nonEmpty).store(..., relaxed)`，与 `updateSectionCounters` 及光照并发修复保持一致。
  3. `src/world/light/initial_chunk_lighter.cpp`：3 处 `fast8` 字节视图入口补充 `v.packedWords.size() >= 512` 越界防护。
- **构建、全量回归与实测吞吐**：
  - `cmake --build build -j8`：全部目标 0 错误。
  - `ctest --test-dir build --output-on-failure -j6`：**148 / 148 全部通过**（`33.89 s`，全量测试耗时较合并前 `41.94 s` 下降 19%；其中 `worldgen_g3_structures` `2.35s → 0.78s`、`worldgen_g2_terrain` `1.65s → 0.65s`、`worldgen_carver` `1.65s → 0.57s`、`worldgen_g3_features` `2.13s → 0.87s`）。
  - `worldgen_throughput_benchmark --size 32`（1,024 区块）：纯生成 **`787.6 chunks/s`**（`1,300.2 ms`，`1.27 ms/chunk`，较基线 `190.6 chunks/s` 提升 **4.13×**）；`--size 32 --light --install`：含完整异步双光层 **`407.3 lit chunks/s`**（`2,514.2 ms`，较基线 `179.2 lit chunks/s` 提升 **2.27×**，`light_correct=1024/1024`、`install_mismatch=0/6144`）。
- **明确没做**：未执行真实 26.1 JVM 服务端整图同种子差分测试。

---

### 2026-12-04 — 批次 1 原版 26.1 高 ROI Bug 速杀 + 批次 2 统一 Tag 架构与硬编码重构 + 网站/README 重设计（153/153 CTest）

- **范围与源码依据（对照只读 Java 26.1 源码，排除实验性特性）**：
  - **批次 1（Commit `5a5ee1e`）**：
    - 世界生成与持久化：`server_worlds.cpp` 移除非主世界种子 FNV-1a XOR（对齐 `MinecraftServer.java:458-460`）并接入 `Raids` `SavedData`（`data/minecraft/raids.dat`）；`noise_chunk_generator.cpp` 修复 `Aquifer::shouldScheduleFluidUpdate()` 体素循环外冻结问题与 `levelMinY_`/`levelHeight_` 钳制；`noise_chunk.cpp` 修复 `ensureTerrainInitialized` 非 `finalDensity` 插值器边界与 `CacheOnceState::isYIndependent()`。
    - 方块与容器：`consumers.cpp` 与 `dripstone_and_crystal_blocks.cpp` 修复铜门氧化/打蜡/刮蜡自毁（`DoorBlock.java:105-107`）与门/活板门红石音效；`block_updates.cpp` 铜箱变种切换保留 `ChestBlockEntity`；`mechanism_and_misc_blocks.cpp` 修复音符盒顶生物头颅静音与左键播放；`containers.cpp` 禁止漏斗/投掷器潜影盒套娃、新增 `StorageContainerAdapter` 支持唱片机/饰纹陶罐/雕纹书架/置物架、修复双铜箱氧化同步、熔炉 `{2, 1}` 抽取顺序与酿造台 `1035` 事件；`block_entity.*`/`storage_entities.*` 补齐全容器 `LockCode` 持久化与开箱校验。
    - 玩法、配方与网络：`recipe.cpp` 对齐成书复制/地图扩展/烟花合成到强类型组件；`living_entity.cpp` 修复 `RaidOmen` 600 tick 倒计时；`world_tick.cpp`/`random_tick_world.cpp` 将随机刻与降水门控改回 `blockTickPositionReady`（`level <= 32`）；`session_world_interaction.cpp`/`session.cpp` 补齐急迫/挖掘疲劳/潮涌/水下/离地挖矿速度与 `hasDelayedDestroy_`、重生锚复活与 `worldSpawn` 回退，以及进服红石工具包改为 `--debug-redstone-kit` 显式开关。
  - **批次 2（统一 Tag 架构、硬编码迁移与 26.1 `EnvironmentAttributes`）**：
    - 统一架构：`scripts/generate_tags_data.py` 从 `assets/protocol775/configuration.bin` 与 26.1 只读源码生成强类型 `BlockTag`（248）、`ItemTag`（207）、`EntityTypeTag`（47）、`BiomeTag`（68）、`StructureTag`（20）；`include/tuff/core/tag_registry.hpp` + `src/core/tag_registry.cpp` 提供统一 `TagLoader`、O(1) 稠密位图 + 零堆分配 `string_view` 透明查找 `CompiledTagRegistry` 与不可变 `WorldTagBundle`（`World::reloadTags` 一次性原子重载全 5 类标签，`server_main.cpp` `/reload` 已接入）；`copper_family.hpp/.cpp` 收口 60 项单源铜氧化/打蜡表。
    - 全仓迁移（91 个文件）：迁移 `bee.cpp`（`BeeGrowables`）、`walk_node_evaluator.cpp`（`MobInteractableDoors` 铜门寻路）、`thrown_potion.cpp`（34 项蜡烛）、`living_entity.cpp`（攀爬 + `FreezeHurtsExtraTypes` 5× 冰冻伤害）、`entity.hpp`/`living_entity.hpp`（`FreezeImmuneEntityTypes`/`ImmuneToInfested`/`ImmuneToOozing`/`IgnoresPoisonAndRegen`）、`enchantment.cpp`/`potion.cpp`/`command_arguments.cpp`/`loot_table.cpp`（清除冲突局部实体标签表并补齐 26.1 `parched`/`camel_husk`/`zombie_nautilus` 与战利品群系标签）、`WorldGenRegion` 捕获只读 `WorldTagBundle` 快照清除世界生成期静态 `blockHasTag`、4 处铜氧化表合并、5 处避雷针与告示牌/珊瑚/混凝土粉末/潜影盒后缀收口、`BiomeTags`/`StructureTags`（青蛙冷暖变种、`CatSpawner` `#minecraft:cats_spawn_in`、`/locate` 群系 Y 越界修复），以及 `DimensionTypeSpec` + 26.1 `EnvironmentAttributes`（`INCREASED_FIRE_BURNOUT`、`SNOW_GOLEM_MELTS`、`PIGLINS_ZOMBIFY`、`EYEBLOSSOM_OPEN`）。
  - **文档与官网重设计（`opus-web-v2`）**：按原极简白+青色扁平化风格重设计 `TuffMC-Website`（`index.html`/`styles.css`/`app.js`）与 `README.md`，新增 TuffMC vs Fabric + Lithium 架构维度对比与诚实 Alpha 边界说明。
- **构建与测试验证**：
  - `tuff_core` 防火墙零违例；`cmake --build build -j12` 全部 536 目标 0 错误；
  - `ctest --test-dir build --output-on-failure -j12`：**153 / 153 全部通过**（`29.81 s`，新增 `tag_registry`、`batch1_worldgen_fixes`、`batch1_blocks_containers`、`batch1_gameplay_fixes`、`batch2_tag_migration` 5 套回归测试）。
- **明确没做**：未运行真实 26.1 JVM 服务端全量联机差分，兼容性结论仅代表源码对照与 C++ 回归测试，不声称与原版服务端完全等价。

---

### 2026-12-05 — 批次 3 世界生成结构模板实体/非 LootTable 方块实体、缺失地物、超平坦/调试生成器与刷怪器对齐（157/157 CTest）

- **范围与源码依据（对照只读 Java 26.1 源码，排除实验性特性）**：
  - **结构模板实体、非 `LootTable` 方块实体与处理器（`jigsaw.*`, `structure.*`, `structures/*`, `minecart.cpp`）**：
    - `StructureTemplate::loadFromGzipNbtFile` 解析 `"entities"`，`placeTemplateCore` 按旋转/镜像变换生成村庄/堡垒/雪屋/前哨站模板实体，并修复 `sanitizeTemplateEntityNbt` 中 `erase` 后悬垂 `string_view` 与 `horse`/`piglin_brute` 兼容字段清理。
    - `placeTemplateCore` 落盘全部非 `"LootTable"` 模板方块实体 NBT，恢复试炼密室 14 种 `trial_spawner` 与 2 种 `vault`、刷怪笼、感测体、讲台、酿造台等配置。
    - 补齐 `ProcessorRule` 的 `AppendLoot`（古迹废墟可疑沙砾考古战利品）与 `AxisAlignedLinearPosTest`，修复 `BlockAgeProcessor`、`BlackstoneReplaceProcessor`（全 23 映射）、`LavaSubmergedBlockProcessor`、`CappedProcessor`、`BlockRotProcessor`、多调色板位置种子与内联处理器；`ListPoolElement` 放置全部子元素（不再截断为 `.front()`）。
    - 补齐 `BuriedTreasure`（下沉掩埋 + 宝箱战利品）、`Igloo`（地表高度偏移 + `"chest"` 标记 + 活板门替换）、`NetherFossil`（灵魂沙扫描 + 26.1 `minecraft:dried_ghast`）；修复 `JungleTemple`/`SwampHut` 跨区块平均高度缓存、`MinecartChest` 战利品表解码，以及 Jigsaw/Template/SimpleBoxFill 结构片与 `TerrainAdjustment` 完整持久化。
  - **4 个缺失地物与地物/谓词/树木对齐（`feature.*`, `feature_extra.cpp`, `tree_feature.cpp`）**：
    - 实现 `coral_tree`、`coral_claw`、`coral_mushroom` 与 `pointed_dripstone`（消除 `warm_ocean_vegetation.json`/`pointed_dripstone.json` 的 `Unsupported`）。
    - 修复 `EndSpikeFeature` 生成 `EndCrystal` 实体、`EndGatewayFeature` 写入 `exit_portal`/`ExactTeleport` BE NBT、`ScatteredOreFeature` 遵守 `discardChanceOnAirExposure`（远古残骸不再暴露空气），以及 `SimpleBlockFeature`（`scheduleTick`/`MossyCarpet`/`spore_blossom` 顶悬）、`SnowAndFreezeFeature`（3D 群系 + 方块光 `<10`）、`BlockPredicate`（`HasSturdyFace` 方向/`Solid`）、`LakeFeature` 冰面与 `PaleMossDecorator`/`HugeFungusFeature`/`SculkSpreader`。
  - **生成器、维度与调度管线（`generator_factory.*`, `biome_source.*`, `chunk_generator.*`, `worldgen_scheduler.*`, `chunk_status.cpp`, `storage.cpp`, `server_worlds.cpp`, `chunk_storage.cpp`, `residency_persistence.cpp`）**：
    - 新增 `FlatLevelSource`、`DebugLevelSource` 与 `CheckerboardColumnBiomeSource`；解析 `LevelStem.generator` 与 `generate_features`，支持自定义维度生成。
    - `Carvers` 阶段填充 `r=1` 群系缓存；`WorldGenRegion` 对已落盘 `Full` 区块施加只读 `ImposterProtoChunk` 保护，并允许 `addPendingBlockEntity`/`addFreshEntity` 写入可写的 `writeRadius=1` 邻居区块；`World::installGeneratedProtoChunk` 保留计划刻与移动活塞，并在晋升/加载后处理阶段执行非流体方块的 `updateFromNeighbourShapes`。
  - **末影龙、袭击、村庄围攻与刷怪器（`end_dragon_fight.cpp`, `raid.cpp`, `custom_spawners.*`, `natural_spawner.cpp`, `mob.*`, `tamable_and_pets.cpp`, `player.cpp`）**：
    - 实现 `VillageSiege` 午夜僵尸围攻；接入运行时 `PathfinderMob::getWalkTargetValue >= 0` 与 `Ocelot` 刷怪检查；`EndDragonFight::spawnNewGatewayAt` 清理角空气并初始化 `EndGatewayBlockEntity`；`Raid` 校验 `entityTickPositionReady` 并播放 `event.raid.horn`；`WanderingTraderSpawner` 补齐 `SavedData` 持久化与羊驼拴绳 UUID；`ServerPlayer` 持久化 `TimeSinceRest`。
- **构建、全量回归与 32×32 生成验证**：
  - `cmake --build build -j12` 全部目标 0 错误；`ctest --test-dir build --output-on-failure -j12`：**157 / 157 全部通过**（新增 `batch3_structures`、`batch3_features`、`batch3_pipeline_gens`、`batch3_dragon_raid_spawn` 4 套回归测试）。
  - `worldgen_throughput_benchmark assets/worldgen26_1 --size 32 --light --install`（1,024 区块）：`installed = 1024/1024`、`light_correct = 1024/1024`、`install_mismatch = 0/6144`、`0` 实体物化报错。
- **明确没做**：未运行真实 26.1 JVM 服务端整图差分；`EndDragonFight` 的 `TicketType::Dragon` 接入 `WorldObservers`/`WorldChunkManager` 仍保留 `// TODO`。

---

### 2026-12-05 — 批次 3 后世界生成吞吐与安装延迟回归修复（Commit `d24f7a1`，157/157 CTest）

- **问题与定位**：批次 3 合并后（`f6b70dc`）在 32×32（1,024 FULL 区块）基准上纯生成回退至 `~712 chunks/s`、含光层+安装回退至 `~327 lit chunks/s`（`install_ms ~396 ms`）。热点剖析定位到三处根因：
  1. `NoiseChunkGenerator::getStructureStartsForChunk` 在并发生成时存在全局互斥锁竞争与重复计算，且 `isStructureChunk` 未先做无锁快速过滤；
  2. `WorldGenScheduler` 内层区域访问频繁触发 vanilla tag 锁与预分配 `readOnlyCache`；
  3. 批次 3 新增的 `postProcessChunk` 对 `Snowy` 草方块、海草/海带等高频方块逐格走 `World::getBlockState` 哈希查找触发冗余 `updateFromNeighbourShapes`。
- **改动文件**：`include/tuff/world/levelgen/noise_chunk_generator.hpp`、`src/world/levelgen/noise_chunk_generator.cpp`、`include/tuff/world/levelgen/worldgen_scheduler.hpp`、`src/world/levelgen/worldgen_scheduler.cpp`、`include/tuff/world/levelgen/chunk_generator.hpp`、`src/world/levelgen/chunk_generator.cpp`、`src/world/level/chunk_storage.cpp`、`src/world/level/residency_persistence.cpp`。
  - 结构起点缓存改为无锁单 seed 快路径 + 零锁 `isStructureChunk` 预过滤 + `inFlight` `shared_future` 单飞去重。
  - `WorldGenScheduler` 增加 vanilla tag 零锁快路径与 `readOnlyCache` 懒分配。
  - 拆分 O(1) `needsShapePostProcess`（排除 `Snowy` 草方块与海草/海带）并在后处理循环直接读 `chunk->getBlockState`。
- **基准与回归结果（对比 `c0f7682` 历史峰值 `787.6` 纯生成 / `407.3` 含光层）**：
  - `worldgen_throughput_benchmark --size 32`：纯生成 **`832.8 chunks/s`** 冷启动（`1,229.5 ms`，**+5.7%**）/ **`895.6 chunks/s`** 热缓存（`1,143.4 ms`，**+13.7%**）。
  - `worldgen_throughput_benchmark --size 32 --light --install`：含完整双光层+安装 **`393.1 lit chunks/s`** 冷启动（`2,605 ms`，**-3.5%**，在 5% 目标内）/ **`410.4 lit chunks/s`** 热缓存（`2,495 ms`，**+0.8%**），`install_ms = 34.4 ms`（从 `396 ms` 降至 1/11），`light_correct = 1024/1024`、`install_mismatch = 0/6144`，峰值 RSS `223 MB`。
  - `ctest --test-dir build --output-on-failure -j12`：**157 / 157 全部通过**（`22.31 s`）。
- **明确没做**：未运行真实 26.1 JVM 服务端整图同种子差分测试。

---

### 2026-12-05 — 批次 4 多人联机 DedicatedServer 持久化、异步鉴权/聊天/Tab、全量 103 物品网络组件与客户端同步协议（161/161 CTest）

- **范围与源码依据（对照只读 Java 26.1 源码，排除实验性特性）**：
  - **4A — DedicatedServer 配置、管理列表与世界/玩家持久化**：
    - 新增 `ServerProperties`（`include/tuff/network/server_properties.hpp`, `src/network/server_properties.cpp`），对齐 `DedicatedServerProperties` 解析与默认值生成。
    - 新增 `PlayerListStore`（`include/tuff/network/player_list_store.hpp`, `src/network/player_list_store.cpp`），持久化 `ops.json`、`whitelist.json`、`banned-players.json`、`banned-ips.json` 并实现登录准入与 OP 权限判定。
    - 新增 `PlayerDataStorage`（`include/tuff/world/level/player_data_storage.hpp`, `src/world/level/player_data_storage.cpp`），原子读写 `playerdata/<uuid>.dat`（含旧档 `.dat_old` 备份、位置/维度/背包/末影箱/生命/饥饿/经验/药水效果/重生点）。
    - 补齐 `Scoreboard`（`data/minecraft/scoreboard.dat`）、`MapData`（`maps/last_id.dat` + `map_*.dat`）与 `command_storage.dat` 持久化，接入 `ServerWorldSet` 生命周期；`server_main.cpp` 新增 `--server-properties`、`--admin-dir`、`--no-online-mode`、`--max-players`、`--motd` 与管理命令 `/op`、`/deop`、`/whitelist`、`/ban`、`/ban-ip`、`/banlist`、`/pardon`、`/pardon-ip`、`/kick`、`/save-all`、`/save-off`、`/save-on`、`/stop`，并修复 `onCheckDuplicateUuid` 返回值契约。
  - **4B — 异步 Mojang 鉴权、聊天/Tab/KeepAlive/玩家输入与世界边界伤害**：
    - `crypto.{hpp,cpp}` 新增非阻塞异步 Mojang `hasJoined` 验证，避免阻塞主 tick 线程；`session.{hpp,cpp}` 新增 `LoginState::Verifying` 与 `pollAsyncLogin()`。
    - `session.{hpp,cpp}` / `session_tracking.cpp` 解耦 Tab 列表与 `sentChunks_` 并携带登录皮肤属性 `loginProperties_`、重复 UUID 踢出旧连接、加入/离开广播、`chat` / `chat_command_signed` / `chat_ack`、`client_information`、7-bit `player_input`、15s 挂钟 KeepAlive 与 RTT `UPDATE_LATENCY`、死亡消息翻译键与 `immediateRespawn`。
    - `world_border.cpp` / `world_tick.cpp` 补齐边界外位置钳制与 `OutOfBorder` 伤害。
  - **4C — 全量 103/103 26.1 物品网络组件编解码**：
    - `item_wire_codec.{hpp,cpp}` 补齐全部 77 个新增网络同步 `DataComponents`，覆盖 26.1 全部 **103 / 103** 同步组件并校验网络线协议与 NBT 往返一致。
  - **4D — 客户端同步协议包、`SavedData` 迁移与命令补齐**：
    - 新增 `protocol_sync.{hpp,cpp}` 编码 `update_attributes`、5 种记分板/队伍包、6 种 `worldborder` 包、6 种 `boss_event` 操作、`damage_event`、`set_entity_link`、`stop_sound`、`tab_list`、`set_simulation_distance`、`server_data`，并在 `Session::finishJoin` 接入 `initialize_border`、全量记分板同步与实体属性同步。
    - `data_fixer.{hpp,cpp}` 与 `saved_data.cpp` 接入 `FixDomain::SavedData` 旧 `DataVersion < 4786` 自动迁移并保留未来/负数版本拒绝（同步更新 `tests/world_clock_tests.cpp` 分别断言旧版升级与未来/负版本拒绝）。
    - 新增 `BossBar`（`include/tuff/world/scores/boss_bar.hpp`, `src/world/scores/boss_bar.cpp`）并补齐 `/attribute`、`/bossbar`、`/me`、`/msg`、`/teammsg`、`/spawnpoint`、`/stopsound`、`/version`。
- **构建、防火墙与全量回归结果**：
  - `tuff_core` 头文件防火墙校验：`include/tuff/core|world|commands` 与 `src/core|world|commands` 除 `tuff_net` 专属的 `item_wire_codec.hpp` 外零 `#include "tuff/network/..."`。
  - `cmake --build build -j12` 全部 527 目标 0 错误；`ctest --test-dir build --output-on-failure -j12`：**161 / 161 全部通过**（`30.76 s`，新增 `batch4_server_persist`、`batch4_net_chat_auth`、`batch4_item_wire_components`、`batch4_client_sync_packets` 4 套回归测试）。
- **明确没做**：未针对真实 26.1 Java 客户端/服务端执行在线联机差分测试；聊天密码学签名链验签、客户端皮肤签名校验与实时 Mojang 会话服务器联调仍以源码对照与本地单测为准，不声称与原版服务端完全等价。

---

### 2026-12-05 — 批次 5 补齐 12 实体类型、11 实体化生物/6 薄 AI、26.1 重锤/长矛/拴绳、进度/统计/配方书与发射器/规则/命令（165/165 CTest）

- **范围与源码依据（对照只读 Java 26.1 源码，排除实验性特性）**：
  - **5A — 12 个缺失非玩家实体、11 个实体化生物与 6 项 AI 增强**：
    - 新增 `display_entities.{hpp,cpp}` 并补全 `hanging.{hpp,cpp}`、`projectile.{hpp,cpp}`、`minecart.{hpp,cpp}` 与 `entity_codec_general.cpp` 工厂及 NBT 编解码，落地全部 12 个剩余非玩家 26.1 实体：`block_display`、`item_display`、`text_display`、`interaction`、`marker`、`mannequin`、`ominous_item_spawner`、`painting`（51 变种）、`leash_knot`、`eye_of_ender`、`llama_spit`、`spawner_minecart`。
    - 在 `mob.cpp`（`mobClassFactoryIndex()`）接入原本退化为空基类的 11 种生物实体类及持久化：`horse`、`donkey`、`camel`、`llama`、`trader_llama`、`zombie_horse`（`equine.*`）、`panda`、`polar_bear`、`turtle`（`wave2_animals.*`）、`axolotl`（`aquatic_mobs.*`）、`nautilus`（`tadpole_and_nautilus.*`）。
    - 升级 6 种薄 AI：`Drowned`（三叉戟远程 + 水中寻路）、`Dolphin`（生鳕鱼 + 海豚的恩惠 + 湿度干燥）、`Fox`（信任 UUID + 睡/坐/拾食）、`Goat`（冲撞击退/撞硬方块掉角/挤奶）、`Armadillo`（蜷缩减伤/定时掉鳞甲/刷子互动）、`Frog`（伸舌吞食小史莱姆/小岩浆怪产对应蛙明灯）。
  - **5B — 26.1 重锤/长矛/拴绳物理、9 项缺失属性与物品交互**：
    - `attributes.hpp` / `living_entity.cpp` / `player.cpp` 补全 9 项缺失 26.1 `Attributes`（`block_break_speed`、`camera_distance`、`entity_interaction_range`、`mining_efficiency`、`spawn_reinforcements`、`submerged_mining_speed`、`sweeping_damage_ratio`、`tempt_range`、`waypoint_receive_range`）及 `ServerPlayer::updatePlayerPose()`（`Pose::Swimming` / 爬行）。
    - 实现 `Mace` 下落猛击公式（4/2/1 + `density`）、`breach` 护甲穿透、3.5 格范围击退波、坠落清零反弹与 `LevelEvent 2013`、`wind_burst` 附魔（1..3 级），并修复主目标近战调用 `EnchantmentHelper::doPostAttackEffects`。
    - 实现 26.1 `Spear` 7 档材质充能/冲刺（`kinetic_weapon`）、`performPiercingAttack`/`stabAttack`（`piercing_weapon`）与 `lunge` 冲刺附魔，并在 `session_world_interaction.cpp` 接入协议 775 `player_action` `action == 7`（`STAB`）。
    - 实现 `Entity::LeashData` + `"leash"` NBT + `tickLeash` 弹性拉扯/断裂掉落 + `ItemBehaviorKind::Lead` 拴生物与转移至 `leash_knot`，并补齐 `EyeOfEnder`、`DebugStick`、`SuspiciousStew` 与 `OminousBottle` 32 tick 饮用。
  - **5C — 进度、统计、配方书核心与协议 775 编解码**：
    - 在 `tuff_core` 新增 `advancement_system.{hpp,cpp}`（20 种 `CriteriaTriggers`、内置核心进度树、数据包 JSON 加载与 `advancements/<uuid>.json` 原子持久化）、`stats_counter.{hpp,cpp}`（全部 9 大 `StatCategory` + 77 项 `CUSTOM_STAT` 与 `stats/<uuid>.json` 持久化）、`recipe_book.{hpp,cpp}`（`ServerRecipeBook`、`KnowledgeBook` 解锁与 playerdata `recipeBook` NBT）。
    - 在 `tuff_protocol`（严守防火墙）新增 `progression_sync.{hpp,cpp}` 编解码 `update_advancements`、`award_stats`、`recipe_book_add/remove/settings` 及对应服务端解包器。
  - **5D — 发射器补全、`LockCode` 容器锁、20 条 GameRule 与剩余非调试命令**：
    - `containers.cpp` 补全 17 色潜影盒放置、滞留药水、烟花火箭、蜜脾打蜡、刷子刷犰狳、萤石充能重生锚、凋灵骷髅头召唤、水瓶浇泥巴、剪刀/玻璃瓶采蜂箱、剪拴绳、箱子装马、雕刻南瓜召唤铜傀儡、穿戴 `Body`/`Saddle` 护甲、水下骨粉与 `1000/1001/1002/1004/1018/2000` `LevelEvent`。
    - `ContainerBlockEntity::canUnlock` 落盘 `"lock"` NBT 并在 `session_world_interaction.cpp` 接入容器开箱校验。
    - `world_game_rules.hpp` / `storage.cpp` / `world_commands.cpp` 新增 15 条缺失非实验 GameRule 并暴露 5 条隐藏规则（含 `max_block_modifications` 与 `max_command_forks` 实际限流及旧名别名兼容）。
    - 新增 `/random`、`/return`（函数短路）、`/rotate`、`/fillbiome`、`/spectate`、`/swing`、`/stopwatch`、`/setidletimeout`、`/recipe`，补齐 `/execute` `on`/`summon`/`positioned over`/`if|unless biome|items|stopwatch` 与 `/data modify ... string` 子串源。
- **构建、防火墙与全量回归结果**：
  - 同步更新 3 处以 `text_display`/`marker` 充当“未建模实体”的旧断言（`tests/entity_codec_tests.cpp`、`tests/command_tests.cpp`、`tests/mob_spawning_tests.cpp`）为 `minecraft:unknown_entity`。
  - `tuff_core` 头文件防火墙校验零违规；`cmake --build build -j12` 全部 542 目标 0 错误；`ctest --test-dir build --output-on-failure -j12`：**165 / 165 全部通过**（`41.25 s`，新增 `batch5_entities_mobs`、`batch5_weapons_leash`、`batch5_adv_stats_recipebook`、`batch5_dispenser_cmds_rules` 4 套回归测试）。
- **明确没做**：未针对真实 26.1 Java 服务端/客户端执行在线联机差分；`ServerStatsCounter`/`PlayerAdvancements`/`ServerRecipeBook` 与 `Session` / `PlayerDataStorage` 逐事件实时推送接线仍留作后续集成项，不声称与原版服务端完全等价。

---

### 2026-12-05 — 批次 6 Codex `gpt-6.2-sol` 差异收口：在线闭环接线、战斗/同步/协议边界、世界/规则消费者与宏/战利品/Blender（169/169 CTest）

- **范围与源码依据（依据 Codex CLI `gpt-6.2-sol xhigh` 只读审计报告逐项对照 Java 26.1 源码，排除实验性特性）**：
  - **6A — 会话战斗统一、实时实体/拴绳/HUD 同步与协议 775 边界修复（`session.*`, `session_tracking.cpp`, `session_world_interaction.cpp`, `protocol_sync.*`, `container_menu.cpp`）**：
    - `Session` 客户端左键实体攻击统一委托 `playerEntity_->attack(*world_, *target)`，使真实 26.1 客户端近战完整触发重锤砸击、`density`/`breach`/`wind_burst`、3.5 格范围击退与主目标附魔后置效果；攻击/交互距离改为 `isWithinEntityInteractionRange(*target, 3.0)`；`INTERACT_AT` 保留点击坐标并支持主/副手回退。
    - `session_tracking.cpp` 接入实体类型追踪距离（`minecraft:marker` 追踪距离 0 不下发）、圆形 `ChunkTrackingView`、初始追踪发送 `set_entity_link`（拴绳）与非默认 `update_attributes`，并对未知实体数据序列化器安全跳过不踢线。
    - 修复 `ClientboundLoginPacket` 写入独立 `simulationDistance`、真实 `limitedCrafting` 与 `worldSpawn`；移除 `world_clock` 硬编码 `== 2` 限制；配置阶段平滑接受可选包（`cookie_response`/`resource_pack`/`accept_code_of_conduct`/`custom_click_action` 等）；接入 `teleport_to_entity`、`set_command_minecart`、水平碰撞位、生存防飞 `aboveGroundTickCount > 80`（受 `playerMovementCheck`/`elytraMovementCheck` 门控）、放置方块多玩家碰撞检测及单调递增的背包 `stateId`。
  - **6B — 进度/统计/配方书在线闭环、`recipeBook` 持久化与事务性 `/reload`（`session_progression.*`, `progression_sync.*`, `player_data_storage.*`, `server_main.cpp`, `session.*`）**：
    - 新增 `SessionProgression` 并在 `Session` / `server_main.cpp` 接通完整生命周期：登录加载 `advancements/<uuid>.json`、`stats/<uuid>.json` 与 `playerdata/<uuid>.dat` 中的 `recipeBook` 并下发初始 `update_advancements`/`recipe_book_settings`/`recipe_book_add`；游玩中响应 `client_command(1)` (`REQUEST_STATS`)、`recipe_book_change_settings`、`recipe_book_seen_recipe`、`seen_advancements`、`place_recipe`（遵循 `limited_crafting`）与每刻增量刷新；断线/保存落盘。
    - `server_main.cpp` 接入 `/recipe`、`/setidletimeout`（超时踢出）、`/stopwatch`、`#minecraft:load` 与 `#minecraft:tick` 执行、多维度事务回滚式 `/reload`（5 类标签 + 进度 + 函数 + `update_tags` 广播），以及 `worldBorderObserver`、`scoreboardObserver`、`bossBarObserver`、`entityLeashObserver`、`damageEventObserver`、`/stopsound` 与 `/spectate` 实时广播。
  - **6C — 世界观察者、龙战票据、空维度停刻、非生物右键与 GameRule 消费者（`world_observers.hpp`, `world_tick.cpp`, `end_dragon_fight.cpp`, `world_chunk_manager.*`, `piston.cpp`, `storage_entities.cpp`, `armor_stand.*`, `hanging.*`, `aquatic_mobs.cpp`, `portal.cpp`, `projectile.cpp`, `world_border.*`, `scoreboard.*`, `boss_bar.*`）**：
    - `EndDragonFight` 接入 `TicketType::Dragon`（半径 9）并实现 `ServerLevel` 空维度 `emptyTime >= 300` 暂停（有玩家或活跃票时重置）。
    - 修复活塞动态世界边界检查（`PistonBaseBlock.java:225`）、宝库允许创造玩家（`VaultConfig.java:45`）、嘎枝之心树脂拖尾粒子（`minecraft:trail`）、盔甲架按高度选槽 `ArmorStand::interactAt`、展示框 `ItemFrame::interact` 放/转物品与远古守卫者事件 `10`。
    - 落实 `allow_entering_nether_using_portals`、`projectiles_can_break_blocks`、`ender_pearls_vanish_on_death` 与 `spectators_generate_chunks` 消费者。
  - **6D — 宏函数、`/execute`、`/item modify`、剩余命令、战利品表、`LockCode` 子谓词与 `WorldGenRegion` / `Blender`（`commands/*`, `loot/*`, `block_entity.cpp`, `chunk_generator.cpp`, `density_function.*`）**：
    - 实现 `/function` 参数（`with storage|entity|block`/内联 NBT）与 `$` 宏展开、`/execute if|unless predicate|function`、`/item modify`、`/transfer`、`/fetchprofile`、`/waypoint`、`/dialog` 及 `/stopsound` 真实回调。
    - 补全战利品 `environment_attribute` 数值提供器与条件、`weather_check`/`time_check`/`value_check`/`entity_scores`/`enchantment_active_check` 条件、`set_item`/`copy_name`/`set_lore`/`set_attributes`/`set_contents`/`set_loot_table`/`set_fireworks`/`fill_player_head`/`set_custom_data` 函数与 `group`/`sequence` 组合条目。
    - `canUnlockContainer` 升级为 `DataComponentMatchers` 组件子谓词匹配；`WorldGenRegion::setBlockState` 补齐 BE 占位与过期清理；`DensityFunction` 接入 `BlendingData`/`Blender`（无 `Blender` 时零开销 `[[likely]]` 快路径）。
- **构建、防火墙、性能与全量回归结果**：
  - `tuff_core` 头文件防火墙校验零违规；`cmake --build build -j12` 全部 **601 / 601** 目标 0 错误。
  - `ctest --test-dir build --output-on-failure -j12`：**169 / 169 全部通过**（`22.04 s`，新增 `batch6_session_sync`、`batch6_progression_live`、`batch6_world_gameplay`、`batch6_cmds_loot_worldgen` 4 套回归测试）。
- **明确没做**：未运行真实 26.1 Java 客户端/服务端在线联机差分；聊天密码学签名链验签、客户端皮肤签名校验与实时 Mojang 会话服务器联调仍以源码对照与本地 C++ 回归为准，不声称与原版服务端完全等价。

---

### 2026-12-05 — 光照引擎位等价性能优化（`495.9 -> 954.1 lit chunks/s`，169/169 CTest）

- **改动文件（`include/tuff/world/light/snapshot.hpp`, `src/world/light/{common,sky_light_engine,block_light_engine,service_impl,service}.{hpp,cpp}`）**：
  - `executeSkyLayer` / `executeBlockLayer` 改为批量 chunk seeding 后统一 `seedIncoming`，并在前置以位图完成 `syncStorageEligibility(&seedSet)`，避免先分配并填充全 15 空气区段随后又丢弃。
  - 剪枝冗余 `seedIncoming` 检查（全 15 本区段、`nu - 1 <= ou`、`level - 1 <= toLevel`、无降光挂起时 `level - ownOpacity <= toLevel`）并自 `topSeedY` 起提前终止 `seedColumnFast`，队列操作量下降 **60.7%**。
  - 以持久 2048 槽 `DirectSectionCache`、`palFastKind`/`CompactOptical`、BFS 源区段提升缓存与内部 `mixedBytes` `writeCellUnchecked` 快路径、epoch 标记的 `batchMetaCache_` 替代每体素 `shared_ptr<LightSectionView>` 拷贝与哈希查找。
- **基准与正确性结果（WSL Release + jemalloc）**：
  - `worldgen_throughput_benchmark assets/worldgen26_1 --size 32 --light --install`（1,024 FULL 区块，对比 `494f020`）：
    - `lit_cps`：`495.94 -> 954.13 lit chunks/s`（**+92.4%**，3 次中位数 `889.61 lit chunks/s`）；
    - `light_flush_ms`：`1,019.8 ms -> 14.7 ms`（**-98.6%**，光照几乎完全隐藏在并行生成之后）；
    - `total_lit_wall_ms`：`2,064.8 ms -> 1,073.2 ms`（**-48.0%**）；
    - `sky_cpu_ms`：`1,770.6 ms -> 652.3 ms`（**-63.2%**）；
    - `light_queue`：`29,356,323 -> 11,526,028`（**-60.7%**）；
    - 峰值 RSS：`536.9 MB -> 275.3 MB`（**-48.7%**）；
    - 校验：`light_correct=1024/1024`、`light_incomplete_interior=0`、`light_incomplete_border=0`、`install_mismatch=0/6144`；单线程 `--threads 1` 全 24,576 区段逐行 `diff -u` 零差异（`light_sum=1069281905` 位等价）。
  - `tuff_block_light_benchmark`：`mean_pair_ms` `0.0962 ms -> 0.0788 ms`（**-18.1%**）。
  - `cmake --build build -j12` 全部 580 目标 0 错误；`ctest --test-dir build --output-on-failure -j12`：**169 / 169 全部通过**（`21.21 s`）。
- **明确没做**：未运行真实 26.1 JVM 服务端整图同种子光照差分测试。

---

### 2026-12-05 — 专用服务端启动/配置体系、用户文档与原版 26.1 世界直开兼容落地（172/172 CTest）

- **设计依据**：按 Opus 5.5 设计方案（`tuff_server_ux_and_vanilla_world_design.md`）与 Java 26.1 只读源码（`Main.java`、`DedicatedServer.java`、`LevelResource.java`、`DimensionType.java`、`FileFixerUpper.java`、`PrimaryLevelData.java`、`NoiseBasedChunkGenerator.java`、`WorldOptions.java`、`Eula.java`）实现。
- **核心改动**：
  - **26.1 世界布局、预检门禁、无损升级与资产发现（`include/tuff/world/storage/{world_layout,world_compat,world_upgrader}.hpp`, `src/world/storage/*.cpp`, `include/tuff/core/asset_locator.hpp`, `src/core/asset_locator.cpp`, `player_data_storage.*`, `stats_counter.cpp`, `advancement_system.cpp`, `storage.cpp`, `server_worlds.cpp`）**：
    - `WorldLayout` 统一 26.1 路径（`players/{data,stats,advancements}`、`dimensions/<ns>/<path>`、`data/<ns>/<id>.dat`）并只读探测 `Modern26_1`/`LegacyPre4772`/`Mixed`/`Empty`。
    - `WorldCompatReport` 实现纯只读 A（读写直开，`0`）/ B（只读，`10`）/ C（需 `--forceUpgrade`，`20`）/ D（拒绝，`30`）四档预检门禁，彻底杜绝静默半升级改写。
    - `WorldUpgrader` 实现 `--forceUpgrade` 先备份校验 → 原子迁移目录与 SavedData → 区块 DataFixer 升级 → 最后写 `level.dat`（`DataVersion=4786`、`version=19133`），含故障注入回滚测试。
    - `AssetLocator` 实现 7 级资产发现链（`--assets > TUFF_ASSETS_DIR > tuff.toml > <exe>/assets > <exe>/../share/tuffmc/assets > <cwd>/assets > compiled-in`）与必需项显式报错。
    - 双向兼容补齐：`level.dat` 写入 `version=19133`；`world_gen_settings.dat` 补全三维度 `biome_source` 与 `generate_structures`；持久化 `data/minecraft/{weather,custom_boss_events,stopwatches}.dat`。
  - **双 CLI 方言、五层配置与 EULA（`include/tuff/server/{cli/dialect,config/toml_lite,config/effective_config,eula}.hpp`, `src/server/*`, `server_properties.*`）**：
    - 全 `argv` 扫描区分 Dedicated 方言（零参数/`--server-dir`/`--init-settings`/`--accept-eula`/`--check-world`/`--forceUpgrade`/`--safeMode`/`--read-only`/`--nogui`）与 Dev/CI 方言（冻结现有 CTest 契约），混用返回退出码 2。
    - 零依赖 `toml_lite` 解析器与 `EffectiveConfig` 五层优先级（`CLI > TUFF_* > tuff.toml > server.properties > 26.1 默认值`），强制原版键与引擎键空间分离，记录每项 `ConfigSource`/`origin`，未实现原版属性显式输出 `WARN`。
    - `ServerProperties` 修复种子哈希为 Java UTF-16 `String.hashCode()`（含代理对），空 `level-seed` 新建世界随机化，默认保留注释与未知键写回（并支持 `vanilla` 模式）。
  - **运行时运维与 `server_main.cpp` 集成（`include/tuff/server/{session_lock,logging,console_input,shutdown}.hpp`, `src/server/*.cpp`, `src/network/server_main.cpp`）**：
    - 跨平台 `SessionLock`（Linux `fcntl` + Windows `LockFileEx` + UTF-8 `☃` + 只读探测）、结构化日志 `ServerLogger`（`[HH:MM:SS] [thread/LEVEL]: msg` + `logs/latest.log` 每日压缩滚动）与 `LangTranslator`、TTY 行编辑与非 TTY 管道降级 `ServerConsole`、异步信号安全的有序关服状态机 `ShutdownCoordinator`。
    - `server_main.cpp` 接入完整 Dedicated 启动链、`/tuff status` / `/tuff config [key]` / `/tuff compat`、`log_admin_commands` 仅向 OP 广播，以及关服发送 `multiplayer.disconnect.server_shutdown` 与只读模式零写入。
  - **用户文档（`README.md`, `docs/server_guide.md`, `docs/server_dev_cli.md`, `docs/storage.md`）**：补齐中文快速开服、原版 26.1 存档迁移、配置/环境变量参考、Docker/systemd 部署与 Dev CLI 契约文档。
- **构建、实测与全量回归结果**：
  - `tuff_core` 头文件防火墙校验零违规；`cmake --build build -j12` 全部目标 0 错误。
  - `ctest --test-dir build --output-on-failure -j12`：**172 / 172 全部通过**（`30.95 s`，新增 `server_world_layout_compat`、`server_config_cli_eula`、`server_runtime_ux` 3 套回归测试，原有全部 smoke/协议测试 100% 保持通过）。
  - 实机端到端 CLI 冒烟验证通过：`--version`、`--init-settings`、未同意 EULA 拦截（exit 1）、`--accept-eula --port 0` 0.536s 创建并启动 3 维度世界 + 执行 `tuff status` / `tuff config server-port` / `stop` 优雅停服、`--check-world` 输出 `A_ReadWrite (exit 0) | layout 26.1 | DV 4786 | version 19133`。
- **明确没做**：尚未针对官方 26.1 `server.jar` 执行真实双向存档读写差分（`V→T→V` / `T→V→T`），兼容性结论仍限定在源码对照、C++ 回归与本地 CLI 实测；`--eraseCache`、`--recreateRegionFiles` 与 RCON/Query 保持显式 `TODO`/报错。

---

### 2026-12-05 — 构建加速、默认仅编译服务端（关闭默认测试）与文档/官网清理

- **范围**：优化 CMake 默认构建目标与编译链路，移除普通用户文档与官网快速开始中的测试构建/运行指令。
- **改动文件**：
  - `CMakeLists.txt`：
    - 默认 `BUILD_TESTING=OFF` / `TUFF_BUILD_TESTS=OFF`、`TUFF_BUILD_TOOLS=OFF`、`TUFF_BUILD_CLIENT=OFF`，默认 `TUFF_BUILD_VANILLA_SERVER=ON`（常规构建仅产出 `tuff_server`，不再编译 170+ 测试与离线工具；开启测试时自动保留 `tuff_create_test_world`）。
    - 新增 `TUFF_USE_PCH=ON`（为 `tuff_core` 与 `tuff_protocol` 启用预编译头，跳过 C 文件与纯静态注册表单元）、`TUFF_USE_FAST_LINKER=ON`（Linux 自动探测 `mold > lld > gold`）与 `TUFF_USE_CCACHE=ON`（自动探测 `sccache > ccache`）。
    - 将 `vendor`、`vendor/lz4` 标记为 `SYSTEM` 头文件以屏蔽第三方告警。
  - `src/world/block/blocks.cpp`、`src/world/item/items.cpp`、`src/world/item/items_registry.cpp`：
    - 将 `items_registry.inc`（1,506 个静态 `Item` 构造与只读表）拆入独立单元 `items_registry.cpp`，`items.cpp` 全部运行期热路径保持 `-O3`；`blocks.cpp` 改为仅包含 `tuff/world/block/block.hpp`。
    - 对仅含启动期静态注册表的 `blocks.cpp` 与 `items_registry.cpp` 单独使用 `-O0`（MSVC `/Od`），避免 GCC/Clang 在超长静态初始化函数上的二次/三次优化开销，运行期零开销。
  - `README.md` 与 `../TuffMC-Website/{index.html,app.js,styles.css}`：移除快速开始中的 `ctest` 与 `-DTUFF_BUILD_BENCHMARKS=ON` 命令，同步新默认 CMake 选项表及 Dedicated 开服命令。
- **构建与验证结果**：
  - 全新默认 Release 构建（24 核 WSL2 + `jemalloc` + `ld.gold`）：构建步骤由带测试的 **631 步降至 282 步**；`items_registry.cpp.o` **5.09 s**（原合并 `items.cpp` `-O3` 74.6–82.5 s），`blocks.cpp.o` **12.82 s** 单核 / **23.42 s** 满载（原 `-O3` 96.6–106.0 s），`tuff_server` 链接 **0.50 s**；整库默认全新构建 **`132.52 s` wall / `2,376.0 s` user**（关闭 PCH 对比为 `192.41 s` wall / `3,623.3 s` user，PCH 单项节省 31% 墙钟 / 34% CPU）。
  - `-DTUFF_BUILD_TESTS=ON -DTUFF_BUILD_BENCHMARKS=ON -DTUFF_BUILD_TOOLS=ON` 全量重建并运行 `ctest --test-dir build --output-on-failure -j12`：**172 / 172 全部通过**（`20.74 s`）。
  - `tuff_core` 头文件防火墙校验 0 违规。
- **明确没做**：未引入 Unity Build（避免匿名命名空间冲突与增量开发退化）；未对 Windows MSVC 实测编译耗时（仅按 CMake 跨平台生成式配置 `/Od` 与 PCH）。

---

### 2026-12-05 — 26.1 Fabric + Lithium (+ EntityCollisionOptimizer) 全套同机基准对照与 4×4 苦力怕挤压基准

- **范围**：新增 `tuff_creeper_cramming_benchmark`（4×4×3 密闭石室、N=100..3000 步长 100、`maxEntityCramming=0`、平均 MSPT ≥ 100 ms 停止），扩展 `validation/random_tick_bench/mod`（`TuffBenchController.java`）并新增统一跑分脚本 `validation/random_tick_bench/run_fabric26_1_benchmarks.py`，在同台 WSL2（i9-13980HX、JDK 25、Release + jemalloc）上对 **TuffMC** vs **Fabric 26.1 + Lithium 0.24.7**（以及碰撞基准三方对照 **+ EntityCollisionOptimizer 1.0.0-mc26.1-alpha.12**）跑齐全部 7 项基准。
- **改动文件**：`benchmarks/creeper_cramming_benchmark.cpp`、`CMakeLists.txt`、`validation/random_tick_bench/run_fabric26_1_benchmarks.py`（以及 gitignore 的 `validation/random_tick_bench/mod` 中的 `TuffBenchController.java` / `MinecraftServerMixin.java`）。
- **核心同机实测结果（WSL2 Linux · MC 26.1）**：
  - **世界生成（32×32 = 1,024 FULL 区块，seed `849201745213`）**：TuffMC（含异步双光层 + 安装）`1.13 s` / **`906.3 lit chunks/s`**（纯生成 `0.986 s` / `1,038.5 chunks/s`） vs Fabric+Lithium `21.93 s` / **`46.69 chunks/s`**（**19.4×** 提速）。
  - **方块光（500 轮 × 2 红石灯亮灭）**：TuffMC **`0.0631 ms/对`** vs Fabric+Lithium **`1.1103 ms/对`**（**17.6×** 提速）。
  - **9,000 区块随机刻（`randomTickSpeed=3`，1,000 刻）**：TuffMC randomTick 中位 **`3.181 ms`** / 整刻中位 **`3.584 ms`** vs Fabric+Lithium randomTick 中位 **`7.369 ms`** / 整刻中位 **`18.689 ms`**（randomTick **2.32×** / 整刻 **5.21×**）。
  - **流体传播（1,000 刻水源调度）**：TuffMC 中位 **`0.0178 ms`**（均值 `0.0221 ms`） vs Fabric+Lithium 中位 **`0.0371 ms`**（均值 `0.0710 ms`，**2.08×** 中位 / **3.21×** 均值）。
  - **800×83×800 世吞红石（70,111 方块、2,916 区块、3,000 刻）**：TuffMC（`--lighting`，含 133 初始实体）均值 **`5.628 ms`** / 中位 **`4.658 ms`** / max `43.19 ms` / `over50=0` / **`177.7 TPS`** vs Fabric+Lithium（70,111 方块、无初始实体）均值 **`10.111 ms`** / 中位 **`9.107 ms`** / max `94.16 ms` / `over50=14` / **`98.9 TPS`**（均值 **1.80×** / 中位 **1.96×**）。
  - **自然刷怪（7 区块暗室、70 怪物）**：TuffMC（有 1 真实 `ServerPlayer`）中位 `22.16 µs`（均值 `23.38 µs`）；Fabric+Lithium 无在线玩家时 `getNearestPlayer==null` 短路为中位 `2.80 µs`（口径不等价，不可直接对比）。
  - **4×4 苦力怕挤压（N=100..3000 步长 100，`maxEntityCramming=0`，平均 MSPT ≥ 100 ms 停止）**：
    - `N=100`：TuffMC **`0.55 ms`** vs Fabric+Lithium `1.46 ms` vs +ECO `1.35 ms`
    - `N=1000`：TuffMC `25.08 ms` vs Fabric+Lithium `19.56 ms` vs +ECO **`10.94 ms`**
    - `N=1900`：TuffMC `96.49 ms` vs Fabric+Lithium `101.28 ms`（触线停） vs +ECO **`23.78 ms`**
    - `N=2000`：TuffMC `103.28 ms`（触线停） vs +ECO **`25.85 ms`**
    - `N=3000`：+ECO 跑满全程仅 **`51.64 ms`**（ECO 原生 FFM 宽相/批处理碰撞求解显著领先当前单桶 $O(N^2)$ 扫描）。
- **测试与验证**：`ctest --test-dir build --output-on-failure -j12` **172 / 172 全部通过**（`40.79 s`）。

---

### 2026-12-05 — 实体区段按类型分桶索引（对齐原版 `ClassInstanceMultiMap`）与热路径去 `dynamic_cast`

- **问题根因（2 kHz SIGPROF 采样剖析）**：在 4×4 苦力怕挤压（`N=1500`）场景下，我们的 SoA `World::pushLivingEntities` 仅占 `9.24%`（~5.0 ms）；超过 `81%` 的时间（~44 ms）耗在 `AvoidEntityGoal::canUse()`：缺少原版 `EntitySection` 的 `ClassInstanceMultiMap` 类型分桶索引，导致每只苦力怕调用 `world.entitiesIn(searchBox)` 构造全量临时向量并对全部苦力怕逐一执行 `dynamic_cast<const ServerPlayer*>`（30.13% RTTI + 30.02% `libc` 字符串/类型比较）。
- **核心改动**：
  - `include/tuff/world/entity/entity_section_manager.hpp`、`src/world/entity/entity_section_manager.cpp`：
    - 在 `EntitySectionBucket` 中新增 192 位实体类型存在掩码 `typeMask`、平行 `typeIds` 与按类型维护的稀疏 `BitPlane` 列表 `typePlanes`（100% 保持区段插入序，支持 `append`/`eraseAt`/`setTypeActive`/`compact`/`clear`），并在 `EntitySectionStorage` 维护世界级 `totalByType_` 计数。
  - `include/tuff/world/level/world.hpp`、`src/world/entity/world_entities.cpp`：
    - 新增零堆分配的 `World::forEachEntityOfTypes` / `visitEntitiesOfTypes`（世界级 → 区段级 `typeMask` → 目标类型位平面三重剪枝，多类型按位或保持精确插入序），并修复 `forEachEntityInFlags` 对左值 lambda 的 `std::remove_reference_t<F>` 推导。
  - `include/tuff/world/entity/ai/goal/ranged_and_special_goals.hpp`、`src/world/entity/ai/goal/ranged_and_special_goals.cpp`、`src/world/entity/mob/{monster,overworld_monsters,aquatic_mobs,illagers,tamable_and_pets}.cpp`：
    - 为 `AvoidEntityGoal` 增加按 `EntityTypeId` 分桶查询的重载并全量接入（苦力怕避猫/豹猫、蜘蛛避犰狳、骷髅避狼、灾厄村民避嘎枝/玩家、猫/豹猫/鱼/兔子避玩家/狼），同时消除 `AvoidEntityGoal` 与 `aquatic_mobs.cpp` 中的热路径 `dynamic_cast<const ServerPlayer*>`（改用 `isPlayer()` + `static_cast`）。
  - `tests/entity_core_tests.cpp`：新增 `testPerTypeSectionIndexAndAvoidEntityGoal` 回归测试，覆盖 >64 溢出位平面、多类型插入序、跨区段移动、压缩回收及苦力怕避猫实际行为。
- **复测结果（4×4 苦力怕挤压，N=100..3000 步长 100，`maxEntityCramming=0`，同机 WSL2）**：
  - `N=100`：`0.55 ms` → **`0.34 ms`**（快于 Fabric+Lithium 4.36× / +ECO 4.02×）
  - `N=1,000`：`25.08 ms` → **`5.00 ms`**（5.0× 提速；快于 Fabric+Lithium 3.91× / +ECO 2.19×）
  - `N=1,900`：`96.49 ms` → **`16.03 ms`**（6.0× 提速；Fabric+Lithium 为 101.28 ms 触线停止；快于 +ECO 1.48×）
  - `N=2,000`：`103.28 ms` → **`18.23 ms`**（5.66× 提速；快于 +ECO 25.85 ms 1.42×）
  - `N=3,000`：从原 2,000 触线停止变为**跑满 3,000 仅 `48.22 ms`**（快于 +ECO `51.64 ms`，仍高于 20 TPS）。
- **构建与测试**：全量编译 0 错误，`ctest --test-dir build --output-on-failure -j12` **172 / 172 全部通过**（`20.45 s`）。

---

### 2026-12-06 — 移除 `EntitySectionBucket::pendingPushDelta` 延迟推挤缓冲（改为直接写入 `Entity::deltaMovement`）

- **范围**：移除 `EntitySectionBucket` 中的 `pendingPushDelta` / `pendingPush` 延迟推挤数组与 `dirtyPushBuckets_` 脏桶队列，以及 `EntitySectionStorage::flushPendingPush` / `flushAllPendingPushes`、`Entity::flushPendingSectionPush` 等同步刷回路径；`World::pushLivingEntities` 改为直接更新目标 `Entity::deltaMovement` 并递增 `motionRevision`，同步更新单元测试与断言。
- **改动文件**：
  - `include/tuff/world/entity/entity_section_manager.hpp`、`src/world/entity/entity_section_manager.cpp`（桶头由 `464 B` 缩至 `384 B`，单实体热 SoA 由 `90 B` 缩至 `74 B`）
  - `include/tuff/world/entity/entity.hpp`、`include/tuff/world/level/world.hpp`、`src/world/entity/world_entities.cpp`、`src/world/entity/explosion.cpp`、`src/world/entity/vehicle/minecart.cpp`
  - `tests/entity_core_tests.cpp`（更新桶不变量与直接推挤语义测试）
- **构建、测试与复测**：
  - 全量编译（619 步）0 错误，`ctest --test-dir build --output-on-failure -j12` **172 / 172 全部通过**（`31.34 s`）。
  - 4×4 苦力怕挤压复测（`--start 500 --max 3000 --step 500`，`maxEntityCramming=0`）：`N=500` `2.02 ms`、`N=1000` `4.86 ms`、`N=1500` `11.54 ms`、`N=2000` `22.92 ms`、`N=2500` `36.08 ms`、`N=3000` `52.22 ms`（中位 `51.70 ms`）。
- **明确没做**：未改动 `posXZ` 水平位置缓存与按类型分桶位平面索引；未做真实 26.1 服务端针对性差分（仅 C++ 回归测试与性能复测）。

---

### 2026-12-06 — `EntitySectionBucket::typePlanes` 有序插入、移除置墓碑与周期性压缩

- **范围**：将 `EntitySectionBucket::typePlanes` 改为严格按 `typeId` 升序维护（仅在新增 `typeId` 时按序插入，`append` / `setTypeActive` / `findTypePlane` / `visitEntitiesOfTypes` 均走 `std::lower_bound` $O(\log T)$）；某类型最后一个实体离开区段时不再立即 `swap-and-pop` 释放，而是清除 `typeMask` 位并保留空 `TypePlane` 墓碑以供复用；新增 `BitPlane::setSparse` 按需扩容消除 `append()` 原先的 $O(T)$ 扫描；新增 `EntitySectionBucket::compactTypePlanes` / `shrinkExcessCapacity` 与 `EntitySectionStorage::compactPeriodic`（槽位墓碑占比 ≥ 10% 触发槽位保序压缩，否则仅清 `TypePlane` 墓碑并按需缩容），并注册为 `World` 周期性清理任务 `"entity_sections"`（由 `PeriodicCleanupManager` 默认每 100 刻错峰调度，MSPT ≥ 40 ms 自动延后）。
- **改动文件**：`include/tuff/world/entity/entity_section_manager.hpp`、`src/world/entity/entity_section_manager.cpp`、`src/world/entity/world_entities.cpp`、`src/world/level/internal.hpp`、`src/world/level/chunk_storage.cpp`、`tests/entity_core_tests.cpp`。
- **测试与构建**：全量编译（`ccache 4.14.4` + `mold 3.0.0`，629 步）0 错误，`ctest --test-dir build --output-on-failure -j12` **172 / 172 全部通过**（`31.67 s`），`assertBucketInvariants` 与 `testPerTypeSectionIndexAndAvoidEntityGoal` 已覆盖 `typePlanes` 严格有序、移除留墓碑、同类返回原地复用及 `PeriodicCleanupManager` 周期压缩验证。
- **明确没做**：未做真实 26.1 服务端针对性差分（仅 C++ 回归测试与不变量断言）。

---

### 2026-12-06 — 生物群系注册表（`BiomeRegistry`）、编译期最大世界高度 `TUFF_MAX_WORLD_HEIGHT` 与 `world.hpp` 头文件解耦

- **范围**：
  1. **统一生物群系注册表与区块生成接入**：新增 `include/tuff/world/biome/biome_registry.hpp` 与 `src/world/biome/biome_registry.cpp`，0..64 严格对齐原版 26.1 `assets/protocol775/biomes.tsv`（无锁查表与回查），支持自定义群系动态 `intern()` 及全局单群系 `SectionBiomes` 单例共享（写时复制）；将 `SectionBiomes::palette` 由 `std::vector<std::string>` 压缩为 `std::vector<BiomeId>`（2 B/项），`BaseChunk::defaultBiome_` 由 `std::string` 缩为 `BiomeId`（2 B），并将 `WorldgenRegistries`、`BiomeSource`（全部 4 类子类）、`NoiseBasedChunkGenerator::createBiomes`、`surface_rules::ChunkBiomeCache`、持久化加载、命令与协议编码全部对齐到 `BiomeId`。
  2. **编译期最大世界高度参数（`TUFF_MAX_WORLD_HEIGHT`，默认 `384`）与去高度 `std::vector`**：新增 `include/tuff/world/chunk/world_height_config.hpp` 及 CMake 缓存参数 `TUFF_MAX_WORLD_HEIGHT`（16 的正整数倍，上限 1024），`randomTickingSectionMask` 与 `nonEmptySectionMask` 扩宽为 `uint64_t`；彻底移除 `Heightmap::overflowData_`（`Heightmap` 全内联且 `trivially_copyable`，同时压缩头部字段，每区块省 ~256 B）；将 `ProtoChunk::postProcessing_` 外层改为 `std::array<..., kSectionCapacity>`，将 `CarvingMask::words_` 改为 `unique_ptr<uint64_t[]>`。
  3. **`world.hpp` 头文件解耦**：移除 `world.hpp` 对 `entity_section_manager.hpp` 与 `chunk_input.hpp` 的直接包含，改为前置声明 `EntitySectionManager`/`EntitySectionStorage`/`EntitySectionBucket`/`EntitySectionFlag`/`LightChunkInput`，并将 `Entity::syncSection*` 移至 `entity_base.cpp`、`EntityUuidHash` 移至 `engine_types.hpp`。
- **测试与验证（按用户要求仅跑针对性测试）**：
  - 10 项针对性测试全部通过（`1.39 s`）：`worldgen_g0`（含新增 `testBiomeRegistryAndUniformSharing`）、`heightmap`（含 `trivially_copyable` 与超 `kMaxWorldHeight` 拒绝校验）、`worldgen_g2_biome`、`worldgen_g2_terrain`、`chunk_generation`、`entity_core`、`natural_spawner`、`weather`、`protocol`、`world_and_datapack_commands`。
- **明确没做**：本次未跑全量 172 项 CTest（已按要求仅运行相关 10 项针对性测试）；未改动 `BlockSection` 调色板降级（留待下一步）。


---

### 2026-12-06 — 统一调色板容器 `PalettedContainer<Strategy>`（方块/群系/快照/协议/Anvil 位流四合一）

- **范围**：
  1. **Phase 1（统一 `PalettedContainer` + `BlockSection` 迁移 + Direct 16-bit + 周期压缩）**：新增 `include/tuff/world/chunk/paletted_container.hpp`（`bit_packer`、`PalettedStorageBase`、`PalettedStoragePacked<1/2/4/8>`、`PalettedStorageDirect<16>`、`BlockStateStrategy`、`BiomeStrategy`、`PalettedContainer<Strategy>`）；将 `BlockSection` 迁移至 `BlockPalettedContainer`，16-bit 改为 Direct 直存（消除旧 20 KiB 假调色板，28.7 KiB -> 8.2 KiB），`paletteTicking[256]` 压缩为 `BlockPaletteExtra` 256-bit 位图（256 B -> 32 B）；适配 `LightSectionView`/`LightService` 与 `Explosion2BitCache` 的 `isDirect()` 路径；新增 `BlockSection::compact()` 与 `World::compactDirtyBlockSections()`（经 `WorldChunk::sectionCompactDirtyMask` 跟踪脏区段并注册至 `PeriodicCleanupManager` 任务 `"chunk_sections"`）。
  2. **Phase 2（群系区段迁移）**：将 `BaseChunk::biomeSections`、`LifecycleLoadedChunk::prebuiltBiomes` 与 `World::setSectionBiomes` 全面迁移至 `BiomePalettedContainer`，移除旧 `SectionBiomes` 结构体及 `BiomeRegistry` 的单群系全局 `shared_ptr` 单例缓存；所有均匀单群系区段均为 0 B 堆分配且零原子引用计数，多群系按 1/2/4-bit 位打包（或 >16 种切 Direct16）并保持写时复制（CoW）。
  3. **Phase 3（快照、协议编码与 Anvil 位流统一）**：将 `SectionSnapshot` 简化为 `{ nonEmpty, BlockPalettedContainer blocks, BiomePalettedContainer biomes }`（`World::snapshotChunk` 直接 `clone()` 打包存储，不再展开 `indices8`/`indices16`）；删除 `ProtocolChunkSnapshot::sectionBiomes` 与 `wire.cpp::writePaletted()` 的 `std::map<int, int>` 逐格重建，`prepareChunkSnapshot` 仅原地映射调色板项，`encodeChunk` 在位宽一致时直接输出打包字否则复用 `bit_packer::packFrom`；`terrain_codec.cpp` 复用 `bit_packer::unpackAt`。
- **测试与构建（按用户要求仅跑针对性测试）**：
  - `tuff_server` 与 16 个针对性测试目标全部编译链接通过；`ctest` **16 / 16 全部通过**（`5.44 s`）：`wire`、`protocol`、`engine`、`periodic_cleanup`、`storage`、`world_and_datapack_commands`、`weather`、`terrain_codec`、`chunk_generation`、`worldgen_g0`、`worldgen_g2_biome`、`worldgen_g2_terrain`、`natural_spawner`、`mob_spawning_metadata`、`section_cache`（含新增 `palettedContainerAndCompactionTests`）、`light`。
- **明确没做**：本次未跑全量 172 项 CTest（已按要求仅运行相关 16 项针对性测试）；未做真实 26.1 服务端针对性差分（仅 C++ 回归测试与二进制夹具校验）。


---

### 2026-12-06 — `PersistedLightSection` 紧凑化（`CompactLightLayer`）与 9,000 区块 / 世界生成 / 光照复测

- **范围**：
  - 在 `include/tuff/world/light/snapshot.hpp` 新增 24 B 的 `CompactLightLayer`（三态：`Absent` 0 B 堆、`Uniform 0..15` 0 B 堆、`Mixed` 共享 `std::shared_ptr<Array>` 2048 B 页），替换 `PersistedLightSection` 中两个内联 2049 B 的 `std::optional<std::array<uint8_t, 2048>>`（`sizeof(PersistedLightSection)` 从 **4,104 B → 56 B**）；
  - 更新 `src/world/light/service.cpp`（`layerRefFromCompact` 对均一区段 O(1) 构造 `LightLayerSnapshot::uniform`）、`src/world/level/world_tick.cpp`（`readNibbleLight` 走 `CompactLightLayer::get`）、`src/world/levelgen/chunk_generator.cpp` 与 `src/world/level/chunk_manager/residency_persistence.cpp`（精确计数后 `reserve` 避免 24 段空槽预留）；
  - 为 `benchmarks/random_tick_benchmark.cpp` 新增可选 `--mem-report` / `--load-biomes` / `--compact` 分项内存统计参数（默认行为不变）。
- **构建、针对性测试与基准复测**：
  - 7 项针对性测试全部通过（`2.73 s`）：`blocks_clear_be_completion`、`chunk_map`、`storage`、`chunk_generation`、`natural_spawner`、`mob_spawning_metadata`、`light`。
  - **9,000 区块真实主世界（`tuff_random_tick_benchmark --mem-report --load-biomes --compact`）**：
    - OS RSS **`1,230.88 MB → 486.03 MB`**（**-744.85 MB / -60.5%**，单区块均值 **55.30 KB**，可核算区块+Holder 均值 **42.10 KB**）；
    - `PersistedChunkLight` 从 **845.40 MB → 109.31 MB**（**-87.1%**；其中 12,656 个均一天空光层自动折叠为 0 B 堆，另省 24.72 MB）；
    - 随机刻中位数 **2.88 ms/tick**，整刻中位数 **3.26 ms/tick**（1,000 刻后 RSS 494.36 MB）。
  - **32×32 世界生成（`worldgen_throughput_benchmark assets/worldgen26_1 --size 32`）**：
    - 纯生成（`--mem-report`）：**`940.13 chunks/s`**（`1,089.2 ms`，1,024 目标区块仅占 `51.4 MB`，群系仅 `0.5 MB`，峰值 RSS `220.5 MB`）；
    - 含完整异步双光层 + 安装（`--light --install`）：**`957.44 lit chunks/s`**（总耗时 `1,069.5 ms`，`light_flush_ms = 51.0 ms`，`light_correct = 1024/1024`，`install_mismatch = 0/6144`，峰值 RSS `269.7 MB`）。
  - **方块光基准（`tuff_block_light_benchmark 500`）**：`mean_pair_ms = 0.0617 ms`（`0` 错误）。
- **明确没做**：未跑全量 172 项 CTest（已按要求仅跑相关 7 项针对性测试 + 3 项基准）；未做真实 26.1 服务端针对性差分。


---

### 2026-12-06 — 修复 `LightService` 生成缓冲孤儿泄漏、移除卸载限额并新增 3 玩家漫游内存基准

- **范围**：
  1. **修复 `LightService` 泄漏**：
     - `src/world/level/chunk_manager/lifecycle.cpp`：`pumpGeneratedLightWork()` 提交前校验 `ChunkHolder` 仍存活且 `ProtoChunk` 句柄未过期，阻断已裁剪缓冲区块反向登记为永久孤儿；`stopGenerationThread()` 销毁调度器前排空 `unloadEvictedGeneratedLight()` 并撤销所有非驻留 `generatedLightRequests_`；`publishGenerationKeepCenters()` 在玩家移动/增删时自动调用 `scheduler->requestAsyncTrim()`；
     - `src/world/light/service.cpp` / `service_impl.hpp`：`processBatch()` 处理 `prepared.removed` 时补清 `skyColumnSources`；新增 `compactWorkerContainers()` 在周期清理与全卸载空表时缩容工作线程哈希表并释放 `skyScratch` 自由池；`unloadChunk()` 空表时缩容 `latestBlock`/`latestSky`。
  2. **移除 `WorldChunkManager` 卸载/保存人为限额**：
     - `include/tuff/world/level/world_chunk_manager.hpp`：`AutosaveLimits` 默认值改为无上限（`maxCandidateChecks` / `maxSubmissions` / `maxInFlightSaves = max()`、`candidateTimeBudget = 0` 表示不限时；显式 `setAutosaveLimitsForTest` 仍完全生效）；
     - `src/world/level/chunk_manager/lifecycle.cpp`：`pump()` 移除硬编码 `std::min(4, ...)` 限额，`processAutosaveBudget()` 支持 `candidateTimeBudget <= 0` 不限时。
  3. **新增 3 玩家 200×200 漫游内存基准**：`benchmarks/player_roam_benchmark.cpp`（注册目标 `tuff_player_roam_benchmark`）。
- **测试与基准复测（按用户要求仅跑针对性测试）**：
  - 5 项针对性测试全部通过（`2.89 s`）：`periodic_cleanup`、`chunk_lifecycle`、`world_chunk_manager`、`chunk_generation`、`light`。
  - `tuff_player_roam_benchmark --sweep 40 --sample-every 10`（3 玩家、10 视距、往返 3 趟 + 离线析构归因）修复前后对比：
    - 漫游稳态 `loaded`：`4,875`（持续攀升）→ **`2,397`（完全持平）**，`holders`/`gen_cache`：`12,267` → **`6,969`（持平）**；
    - 漫游稳态 `je_alloc`：`1,557.2 MB` → **`694.4 MB`（-55.4%）**，OS RSS：`1,462.5 MB` → **`898.3 MB`（-38.6%）**；
    - 离线 `6_post_purge` `je_alloc`：`799.4 MB` → **`233.4 MB`（-70.8%）**；
    - `LightService` 全卸载后残留（`7_after_mgr_close → 8_after_light_off`）：`145.2 MB` → **`33.3 MB`（-77.1%）**。
- **明确没做**：未改动 `ChunkLifecycleController::Impl::templates_` 整块未压缩 NBT 模板缓存与 `SerializedChunkStore` 单线程写队列峰值背压；未跑全量 172 项 CTest；未做真实 26.1 服务端差分。

### 2026-12-06 | 消除 `ChunkLifecycleController::templates_` 整块未压缩 NBT 缓存（方案 A：生成区块直出 + 磁盘模板 LZ4 压缩）+ 修复 `ChunkCacheSlot` `(-1,-1)` 哨兵冲突 + 10 玩家漫游压测
- **Commit**：待填（见本条目对应提交）
- **范围**：
  1. **在线生成区块零模板直出存盘（0 B 常驻模板）**：
     - `include/tuff/world/level/chunk_map.hpp` / `src/world/levelgen/worldgen_scheduler.cpp`：新增 `WorldGenSchedulerConfig::encodeResidencyRoot = true`，`WorldChunkManager::ensureWorldGenScheduler()` 置为 `false`，跳过生成完成时 `encodeProtoChunkToNbt()` 构造约 200 KB `nbt::RootTag` 树；
     - `include/tuff/world/level/chunk_lifecycle.hpp` / `src/world/levelgen/proto_chunk.cpp` / `src/world/level/chunk_lifecycle.cpp` / `src/world/level/chunk_manager/lifecycle.cpp` / `src/world/level/chunk_manager/residency_persistence.cpp`：新增 `DirectChunkTerrainSnapshot`、`encodeDirectChunkToNbt()`、`completeGeneratedChunkDirect()` 与 `BiomePaletteContainer::packStorage()`；在线生成区块落盘时直接从 `WorldChunk` 拍摄紧凑调色板/高度图/结构快照，在 I/O worker 线程即时编码 Anvil NBT 并立刻释放，不保留任何模板，同时对 `initialLightComplete && !lightReady` 及无 `LightService` 场景保留光照层回退。
  2. **磁盘载入与实体模板改为 LZ4 压缩存储**：
     - `src/world/level/chunk_lifecycle.cpp`：`WorkerTemplate` / `WorkerEntityTemplate` 由整棵 `nbt::RootTag` 改为 `CompressedNbtBlob`（`#include <lz4.h>`）；`processLoad()` 直接 LZ4 压缩 `raw.nbt`/`entities.nbt` 并立即销毁解码树，落盘时按需解压打补丁再重压，100% 无损保留未知/自定义顶层 NBT 字段；空表时通过 `maybeShrinkEmptyMap()` 缩容释放桶内存。
  3. **修复 `World::BlockReadCache::ChunkCacheSlot` 与区块 `(-1, -1)` 哨兵冲突**：
     - `include/tuff/world/level/world.hpp` / `src/world/level/chunk_storage.cpp`：`ChunkCacheSlot` 原本以 `key = ~std::uint64_t{0}` 作为空槽哨兵，恰好等于 `packChunkKey(-1, -1)`，导致每次 `blockReadCache_.reset()` 后 `(-1, -1)` 对 `chunkAt(-1, -1)` 不可见；改为显式 `bool valid = false;`。
  4. **测试与 10 玩家基准**：
     - `tests/chunk_lifecycle_tests.cpp`：新增 `testDirectGeneratedChunkAndLz4LosslessTemplate()` 验证直出零模板保存与 LZ4 未知字段无损往返；
     - `benchmarks/player_roam_benchmark.cpp`：支持 `--players N` 且默认改为 **10 玩家**分布在 200×200 区域往返移动。
- **测试与基准结果（按用户要求仅跑针对性测试）**：
  - 7 项针对性 CTest 全部通过（`5.81 s`）：`chunk_lifecycle`、`world_chunk_manager`、`chunk_generation`、`storage`、`terrain_codec`、`worldgen_scheduler`、`light`。
  - `tuff_player_roam_benchmark --players 3 --sweep 40 --sample-every 10 --threads 8` 与 `c88c7a4` 同口径对照：
    - `1_spawned`（`loaded=1,857`）：`je_alloc` `309.3 MB`、`RSS` `357.3 MB`；
    - 稳态 `4_leg3_fwd_settle`（`loaded=2,408`）：`other` `621.8 MB` → **`356.2 MB`（-42.7%）**，`je_alloc` `694.4 MB` → **`429.3 MB`（-38.2%）**，`RSS` `898.3 MB` → **`610.4 MB`（-32.0%）**；
    - 离线 `6_post_purge`：`je_alloc` `233.4 MB` → **`143.6 MB`（-38.5%）**；全析构 `11_after_reg_del`：`15.0 MB`（空基线 `15.9 MB`，无泄漏）。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8`（10 玩家 10 视距，累计 `+28,725` 安装 / `-28,238` 卸载）：
    - 3 趟往返稳态完全持平：`2_leg1_gen_settle` `je_alloc=1,177.3 MB / RSS=1,354.2 MB`（`loaded=7,438`）→ `3_leg2_back_settle` `1,189.7 MB / 1,433.4 MB`（`6,945`）→ `4_leg3_fwd_settle` **`1,196.0 MB / 1,415.6 MB`**（`loaded=6,536`，`holders=17,501`，`ent=1,167`）；
    - 全员离线 `6_post_purge`：`je_alloc` 降至 `186.7 MB`（-84.4%）、`RSS` 降至 `381.3 MB`（-73.1%）；`close_ok=1 unsaved=0`；全析构 `11_after_reg_del` **`je_alloc=15.8 MB`**（空基线 `15.9 MB`，零泄漏）。
- **明确没做**：未加回有界写队列背压（导致 10 玩家同刻全断连刷盘 6,536 块时瞬时 `HWM` 尖峰至 `5,225.2 MB`，稳态漫游 `HWM` 为 `1,985.0 MB`）；未裁剪 10 玩家 `holders - loaded ≈ 10,965` 缓冲 `ProtoChunk` 内存；未跑全量 172 项 CTest；未做真实 26.1 服务端差分。

### 2026-12-06 | 多线程区块 I/O + `RegionFileCache` 分片常开 FD + `AtomicJournal` 去重 `fsync`（方案 1）
- **Commit**：待填（见本条目对应提交）
- **范围**：
  1. **`RegionFileCache`（按 region 分片锁 + LRU 256 常开 FD + `pread`/`pwrite`）**：
     - `include/tuff/world/chunk/region.hpp` / `src/world/chunk/region.cpp`：新增线程安全的 `tuff::region::RegionFileCache`，维护 LRU-256 常开 `.mca` FD、内存 8 KiB 头部与 `SectorBitmap`（`liveFiles` `weak_ptr` 防 LRU 驱逐重入竞态）；`zlib`/`lz4` 压缩解压完全在 `fileMutex` 锁外全并行执行；写入仅定点 `pwrite` 新扇区 + 4B 位置 + 4B 时间戳，提交后再释放旧扇区。
  2. **`ChunkLifecycleController` 多线程按坐标邮箱调度 + `SerializedChunkStore` 并发化**：
     - `include/tuff/world/level/chunk_lifecycle.hpp` / `src/world/level/chunk_lifecycle.cpp`：`RawChunkStore` / `RawEntityStore` 新增 `supportsConcurrentAccess()`；`RegionFileStore` / `RegionEntityStore` 接入 `RegionFileCache` 并声明支持并发；`SerializedChunkStore` 对并发 store 取消读盘全局锁、写盘改用 64 路条带锁；`ChunkLifecycleController` 对并发 store 自动启用 `clamp(hw/4, 2, 6)` 条 I/O worker（mock store 仍保单线程契约），采用 per-coordinate mailbox 保证同坐标严格 FIFO，并保持读任务优先于写任务、`AtomicJournal` 批量上限提升至 64。
  3. **`AtomicJournal` 按批去重 `fsync` + `WorldChunkManager` 写背压 + `LightService` 空表自动缩容队列**：
     - `src/world/chunk/atomic_journal.cpp`：`commit()` Apply 阶段去重涉及的 `.mca` 文件与目录，整批写完后再各自 `fsync` 一次（保持崩溃恢复与故障注入语义不变，大幅减少重复 `fsync`）；
     - `include/tuff/world/level/world_chunk_manager.hpp`：默认 `AutosaveLimits::maxInFlightSaves = 512`；
     - `src/world/light/service.cpp`：`directChunks` 归零时自动调用 `compactScratchTaskQueues()` 立刻回收传播器临时队列内存。
  4. **新增并发单测**：`tests/chunk_lifecycle_tests.cpp` 新增 `testConcurrentRegionFileCacheAndMultiWorkerIo()`（8 线程跨 8 region + `maxOpenFiles=4` 压测 + 多 worker 跨 6 region 并发读改存驱逐校验）。
- **测试与 10 玩家基准结果（按用户要求仅跑针对性测试）**：
  - 7 项针对性 CTest 全部通过（`1.27 s`）：`light`、`region`、`datafixer_and_atomic_save`、`chunk_lifecycle`、`world_chunk_manager`、`chunk_generation`、`storage`。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8` 与改造前 (`6adaeaa`) 对比：
    - 总耗时：**`574.9 s` → `293.1 s`（加速 ~2.0×）**；
    - 稳态 `4_leg3_fwd_settle`：`je_alloc` `1,196.0 MB` → **`1,135.2 MB`**（`loaded=6,887`、`RSS=1,473.6 MB`）；
    - 全离线 `close()` 后 `7_after_mgr_close`：`je_alloc` `117.0 MB` → **`92.7 MB`**，其中 `LightService` 残留 `35.6 MB` → **`12.2 MB`**（`light_scratch=0.1 MB`）；
    - 全析构 `11_after_reg_del`：**`15.0 MB`**（空基线 `15.9 MB`，零泄漏）。
- **明确没做**：未引入 `io_uring`/协程；`AtomicJournal::commit()` 内 Apply 阶段写盘仍受单 `journalWorldMutex` 串行约束且默认压缩仍为 `zlib`（切换 26.1 原生 `lz4` 或平行 Apply 可进一步压低落盘耗时）；未改造单线程 `LightService` 在 10 玩家高速移动时的瞬时队列峰值（`HWM=4,940.5 MB`）；未跑全量 172 项 CTest；未做真实 26.1 服务端差分。

### 2026-12-06 | 消除卸载无需求区块 10s 冷却与 `observeTickTime()` 重复标脏死循环 + 解锁多线程常规并发直写（1+2）
- **Commit**：待填（见本条目对应提交）
- **源码依据**：对照 26.1 原版 `ChunkMap.processUnloads` / `IOWorker`（卸载区块进入异步写盘后直接落盘驱逐，不叠加常驻自动保存冷却，也不会因后续游戏刻推进反复标脏正在卸载的区块；常规区块写入直接落向各自 `.mca` 并在关服时统一 `fsync`，无需按批全局 WAL 串行）。
- **范围**：
  1. **分离无需求卸载冷却 (`noDemandCooldown`)，消除 10s 驱逐停顿**：
     - `include/tuff/world/level/world_chunk_manager.hpp`：`AutosaveLimits` 新增 `std::chrono::milliseconds noDemandCooldown{0}`（常驻自动保存 `cooldown` 维持 `10000ms`）；
     - `src/world/level/chunk_manager/lifecycle.cpp`：`applyTicketUpdate()` 在区块失去加载需求且 `noDemandCooldown <= 0 && failedVersion == 0` 时清除残留常驻冷却；`processSaveCompletions()` 在 `!status->demand && newerDirty` 分支改用 `noDemandCooldown`，`<= 0` 时立即重新入队写盘；
     - `tests/world_chunk_manager_tests.cpp`：原冻结 pump 无需求冷却单测显式配置 `noDemandCooldown = 30ms`，并新增 `testNoDemandUnloadSkipsHeldCooldownAndTickTimeLoop()` 验证默认 `noDemandCooldown = 0` 下立刻驱逐。
  2. **修复 `observeTickTime()` 卸载区块无限标脏死循环**：
     - `src/world/level/chunk_manager/residency_persistence.cpp`：`observeTickTime()` 跳过 `!status || !status->demand` 的区块，防止含未执行计划刻的卸载中区块在 `serverTick()` 推进 `gameTime` 时每刻递增 `dirtyVersion`、在异步写盘期间陷入无限重试落盘而无法驱逐；
     - `tests/world_chunk_manager_tests.cpp`：`testNoDemandUnloadSkipsHeldCooldownAndTickTimeLoop()` 补充阻塞写盘期间推进 20 刻并校验仅写盘 1 次即驱逐的回归断言。
  3. **解锁多线程并发直写 `.mca` + 关服统一 `syncAll()`**：
     - `include/tuff/world/level/chunk_lifecycle.hpp` / `src/world/level/chunk_lifecycle.cpp`：`RawChunkStore` / `RawEntityStore` 新增 `syncAll()` 并在 `RegionFileStore` / `RegionEntityStore` / `SerializedChunkStore` 实现，`ChunkLifecycleController::Impl::close()` 在 worker join 后统一调用 `syncAll()` 保证关服落盘持久；常规 `ChunkLifecycleController` 与 `WorldChunkManager` 构造默认 `journalConfig = std::nullopt`（启动仍执行 `AtomicJournal::recover()` 恢复残留日志，显式传入 `ChunkJournalConfig` 时仍保留逐批 WAL 路径），使全部 I/O worker 真正跨 `.mca` 并发写盘。
  4. **漫游基准分阶段耗时与光照队列观测**：
     - `benchmarks/player_roam_benchmark.cpp`：补充各阶段耗时拆分（`wait_ready` / `move_ticks` / `settle_ticks` / `settle_light` / `unload_loop` / `manager_close`）、`--compression deflate|lz4|none` 参数、`lscr` 光照临时队列统计以及超时残留区块诊断打印。
- **测试与 10 玩家基准结果（按用户要求仅跑针对性测试）**：
  - 7 项针对性 CTest 全部通过（`3.43 s`）：`storage`、`datafixer_and_atomic_save`、`region`、`chunk_lifecycle`、`world_chunk_manager`、`chunk_generation`、`light`（注：`chunk_generation` 的异步生成期光照用例存在既有偶发竞态，未在本改动触及范围）。
  - `tuff_player_roam_benchmark --players 10 --sweep 10 --sample-every 5 --compression lz4`：
    - 漫游期 `loaded` 全程稳定在 `5,381–5,575`（零驱逐积压）；往返重载 1,960–1,997 块 `wait_ready = 0.05–0.06 s`；
    - 全员离线 `5_unloaded`：`unload_loop` 从 **`60.74 s`（21,945 刻、滞留 55 块）降至 `0.76 s`（12 刻、0 块滞留）**，全部 5,575 块完成落盘驱逐；
    - `manager_close = 0.04 s`（含 `syncAll()`），全流程磁盘读写 I/O 合计仅 **`0.91 s`**；
    - 内存：`6_post_purge = 131.5 MB`，`7_after_mgr_close = 80.5 MB`，`8_after_light_off = 73.0 MB`，全析构 `11_after_reg_del = 15.0 MB`（零泄漏）。
- **明确没做与新暴露瓶颈**：
  - 实测同时暴露 `LightService` 卸载区块时 `clearIncomingFrom()` 对卸载边界执行暗波传播，在 10 玩家压测中产生 `8.29 亿` 光照队列项、`settle_light` 占总耗时 `109.95 s / 129.6 s`（85%）且推高 `HWM` 至 `6.5 GB`；该问题留待下一步单独处理，本次未改动 `LightService`。
  - 未修改默认压缩格式（仍保持 `deflate`）；未跑全量 172 项 CTest；未做真实 26.1 服务端差分。

### 2026-12-06 | 修复 `LightService` 区块卸载触发非原版邻居暗波传播（对齐 26.1 原版语义）
- **Commit**：待填（见本条目对应提交）
- **源码依据**：对照 26.1 原版 `ThreadedLevelLightEngine.updateChunkStatus()`（`net/minecraft/server/level/ThreadedLevelLightEngine.java:68-82`）与 `LayerLightSectionStorage.markNewInconsistencies()`（`net/minecraft/world/level/lighting/LayerLightSectionStorage.java:132-269`）：区块卸载仅调用 `retainData(pos, false)` / `setLightEnabled(pos, false)` / 清空队列与释放本块光照段，**绝不**向已加载邻居发起暗波清除传播（否则不仅造成巨量冗余 BFS 与内存尖峰，还会破坏已加载邻居边界光照并诱发无谓脏标与写盘）。
- **范围**：
  - `src/world/light/service.cpp`：
    - `prepareBatch()` 处理 `command.unload` 时同步清理同批 `computed` / `registered` / `replaced`，不再为 `prepared.removed` 调用 `markAffected()`；
    - `executeBlockLayer()` 与 `executeSkyLayer()` 移除对 `prepared.removed` 调用 `clearIncomingFrom(key)`（保留同坐标原地几何替换 `prepared.replaced` 的清理）；
    - `executeLayers()` / `executeSkyLayer()` 移除 `!prepared.removed.empty()` 对传播与资格重扫的强触发，使纯卸载批次直接跳过传播、仅回收 worker 状态并在 `directChunks` 为空时缩容临时队列。
  - `tests/light_tests.cpp`：更新 `crossChunkLightLifecycle()` 断言以对齐 26.1 原版语义——卸载西侧光源区块后东侧邻居保留跨界光照、worker 零传播队列开销（`lightQueueEntries` 增量 = 0），重载后递增 `lifecycleEpoch` 且显式移除光源仍正确清除跨界光照。
- **测试与 10 玩家基准结果（按用户要求仅跑针对性测试）**：
  - 7 项针对性 CTest 全部通过：`storage`、`datafixer_and_atomic_save`、`region`、`chunk_lifecycle`、`world_chunk_manager`、`chunk_generation`、`light`。
  - `tuff_player_roam_benchmark --players 10 --sweep 10 --sample-every 5`：
    - `lz4`：总耗时 `129.6 s` → **`20.4 s`（6.4×）**，`settle_light` `109.95 s` → **`0.00 s`**，峰值 `HWM` `6,541.9 MB` → **`950.2 MB`（-85.5%）**；
    - `deflate`：总耗时 **`22.8 s`**，`settle_light = 0.00 s`，`HWM = 940.0 MB`。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8 --compression deflate`（与 `6adaeaa` / `03281ab` 完全同口径对照，累计 `+32,772` 安装 / `-32,772` 卸载）：
    - 总耗时：`574.9 s`（`6adaeaa`）→ `293.1 s`（`03281ab`）→ **`50.3 s`（累计提速 11.4×）**；
    - 峰值 `HWM`：`5,225.2 MB` → `4,940.5 MB` → **`1,156.1 MB`（-77.9%）**；
    - 稳态 `4_leg3_fwd_settle`（`loaded=6,250`）：`je_alloc` `1,196.0 MB` → `1,135.2 MB` → **`904.5 MB`**，`RSS` `1,415.6 MB` → `1,473.6 MB` → **`1,109.0 MB`**，`lscr = 0.4 MB`；
    - 往返重载 8,875 块 `wait_ready = 0.26–0.29 s`；全员离线 6,250 块 `unload_loop = 1.47 s`（0 滞留）、`settle_light = 0.00 s`、`manager_close = 0.30 s`；
    - 离线 `6_post_purge`：`je_alloc = 127.6 MB / RSS = 213.9 MB`；`close()` 后 `LightService` 残留降至 **`6.3 MB`**；全析构 `11_after_reg_del = 15.8 MB`（空基线 `15.9 MB`，零泄漏）。
- **明确没做**：未做离线卸块时剩余邻居空天光段的 `neighborCount` 级联回收（保留已有合法天光数据不影响正确性）；未跑全量 172 项 CTest；未做真实 26.1 服务端差分。

### 2026-12-06 | 消除外圈已落盘 `Full` 区块的缓冲 `ProtoChunk` 驻留 + 预生成分项内存剖面 + `SkyColumnSources` 降宽 `int16_t`
- **Commit**：待填（见本条目对应提交）
- **源码依据**：对照 26.1 原版 `ChunkMap` / `ChunkGenerationTask`（外圈 `34..44` 级缓冲票据仅用于推进未生成完毕的区块，磁盘上已达到 `minecraft:full` 的区块无需作为 `ProtoChunk` 解码常驻，仅在相邻内圈缺失块实际生成需要依赖时按需加载）；对照 `SkyLightSectionStorage`（已持久化 `isLightOn=1` 区块直接沿用磁盘天光段）。
- **范围**：
  1. **零分配 NBT `Status` 探测与缓冲需求快路径（省 ~315–380 MB）**：
     - `include/tuff/world/levelgen/proto_chunk.hpp` / `src/world/levelgen/proto_chunk.cpp`：新增 `peekPersistedChunkStatus()` 零堆分配扫描未压缩区块 NBT 顶层 `Status` 字段；
     - `src/world/levelgen/worldgen_scheduler.cpp`：`executeAdmissions()` 对 `residency == false` 的缓冲需求，若 `ChunkMap` 已持有 `WorldChunk` 或磁盘已满足 `persistedStatus >= targetStatus`（如 `minecraft:full`），直接完成缓冲需求而不创建 `ChunkHolder` / `ProtoChunk`；若磁盘 `Missing` 则透传 `knownMissingOnDisk = true` 避免重复读盘；
     - `src/world/level/chunk_manager/lifecycle.cpp`：`applyTicketUpdate()` 仅在票据等级增强（`change.newLevel < change.oldLevel`）时调用 `requestBufferGeneration()`，玩家远离导致等级减弱不再反复投递无用缓冲需求。
  2. **`LightService` 持久化载入保护与 `SkyColumnSources` 降宽**：
     - `src/world/light/service.cpp`：`executeSkyLayer()` 纯加载阶段仅对非持久化区块（`loaded \ persistedLoaded`、`computed`、`skyOnlyCompute`）执行 `syncStorageEligibility()`，不再误删无外圈邻居的持久化边界天光段；`publishIndependentLayer()` 移除仅因 `chunk.propagated` 就把未改方块持久化区块移出 `persistedLightChunks` 的逻辑；
     - `src/world/light/sky_light_engine.hpp` / `src/world/light/sky_light_engine.cpp` / `src/world/light/service.cpp`：`SkyColumnSources` 由 `std::array<int, 256>` 缩为 `std::array<std::int16_t, 256>`（`skyColumnSourcesForTesting()` 保持 `std::array<int, 256>` 兼容接口），天空光列高缓存减半（`16.1 MB → 8.1 MB`）。
  3. **分项内存统计探针与预生成漫游模式**：
     - `include/tuff/world/light/service.hpp` / `src/world/light/service_impl.hpp` / `src/world/light/service.cpp`：新增只读诊断接口 `LightService::memoryBreakdownForTesting()`；
     - `include/tuff/world/level/chunk_lifecycle.hpp` / `src/world/level/chunk_lifecycle.cpp` / `include/tuff/world/level/world_chunk_manager.hpp` / `src/world/level/chunk_manager/lifecycle.cpp`：新增只读诊断接口 `ChunkLifecycleController::memoryBreakdownForTest()` 与 `WorldChunkManager::lifecycleMemoryBreakdownForTest()`；
     - `benchmarks/player_roam_benchmark.cpp`：新增 `--pregen`、`--reuse-dir`、`--no-worldgen-roam` 参数与全子系统内存占比剖面打印。
- **测试与 10 玩家基准结果（按用户要求仅跑针对性测试）**：
  - 8 项针对性 CTest 全部通过（`7.72 s`）：`storage`、`datafixer_and_atomic_save`、`region`、`chunk_lifecycle`、`world_chunk_manager`、`chunk_generation`、`worldgen_scheduler`、`light`。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8 --compression deflate --pregen`（预生成 14,851 块，常规挂生成器服务端模式 `roam_worldgen=1`，稳态 6,250 活跃块）：
    - 缓冲 `ProtoChunk`：`7,330` 块 / `315.8 MB` → **`0` 块 / `0.0 MB`（-315.8 MB）**；
    - `ChunkHolder + GenTaskState`：`13,586` 个 / `7.6 MB` → **`6,250` 个 / `1.2 MB`**；
    - `LightService` `skyCol`：`16.1 MB` → **`8.1 MB`**；
    - 稳态 `4_leg3_fwd_settle`：`je_alloc` `914.0 MB` → **`532.4 MB`（-41.7%）**，`RSS` `1,175.8 MB` → **`668.4 MB`（-43.2%）**，峰值 `HWM` `1,696.3 MB` → **`1,053.8 MB`**；
    - 3 趟漫游总耗时：`33.9 s` → **`27.4 s`**（往返重载 8,875 块 `wait_ready = 0.20–0.25 s`，全员离线 6,250 块 `unload_loop = 0.57 s`、`settle_light = 0.00 s`）；
    - 全析构 `11_after_reg_del = 15.8 MB`（空基线 `15.9 MB`，零泄漏）。
- **明确没做与待继续定位**：
  - 无生成器纯磁盘高速移动（`--no-worldgen-roam`）在 `step 11..20` 仍有 `settle_light = 12–17 s` / `lscr = 484–964 MB` 峰值，待进一步排查（可能是预生成阶段部分尚未完成光照的块以 `isLightOn=0` 落盘，或大批量连续到达导致的单批队列膨胀）；
  - 未扁平化 `LightChunkSnapshot::sections`（`38.7 MB`）；未跑全量 172 项 CTest；未做真实 26.1 服务端差分。

### 2026-12-06 | 全仓库深度审计 + 复审两轮全量修复（存储落盘/WCM/光照/实体/离服保存/物品组件/世界生成/POI/时钟/战利品）+ 真实 26.1 差分测试夹具编写
- **Commits**：见紧随本记录的两个本地提交（① 全量审计与复审修复；② 3 套真实 26.1 服务端差分采集脚本、golden fixture 与独立 C++ 测试源码，按用户要求暂不接入编译）
- **源码依据**：两轮 Codex CLI（`gpt-6.2-sol` `xhigh`）全仓库审查及改动复审，逐项对照 Minecraft Java Edition 26.1 只读源码（`RegionFile.java`、`SerializableChunkData.java`、`ChunkPyramid.java`、`Blender.java`、`PersistentEntitySectionManager.java`、`Raid.java`、`ServerLevel.java`、`DynamicGameEventListener.java`、`SonicBoom.java`、`Warden.java`、`Entity.java`、`ItemStack.java`、`Item.java`、`Consumable.java`、`DataComponents.java`、`DataComponentPatch.java`、`PatchedDataComponentMap.java`、`PlayerDataStorage.java`、`PlayerList.java`、`AbstractContainerMenu.java`、`Inventory.java`、`DamageTypes.java`、`DamageSource.java`、`ServerClockManager.java`、`TimeCommand.java`、`WaypointCommand.java`、`Rabbit.java`、`DataComponentExactPredicate.java`）。
- **改动范围（共 73 个核心/测试/基准文件）**：
  1. **存储持久化、WAL、`SerializedChunkStore`、`WorldGenScheduler` 与 NBT**：
     - `include/tuff/world/chunk/region.hpp`、`src/world/chunk/region.cpp`、`src/world/chunk/atomic_journal.cpp`：加入 `SectorReservationGuard` RAII 与头部分步提交/回滚/坏句柄隔离；外置 `.mcc` 与内联转换确保新头部或新 `.mcc` 持久化后再清理旧 `.mcc`，并允许已校验 WAL 修复缺失 `.mcc` 槽位；补齐跨平台 `.mcc`/目录 `fsync` 与 Windows `MoveFileExW` 覆盖语义；以按 region 去重的 `pendingEvictedSyncs` 替代字符串拼接并在后续 `syncRegion()`/`syncAll()` 持续重试直至落盘成功。
     - `include/tuff/world/level/chunk_lifecycle.hpp`、`src/world/level/chunk_lifecycle.cpp`：`syncAll(errorOut)` 返回 `bool` 并在 `ChunkLifecycleController::close()` 聚合三类存储错误；`SerializedChunkStore` 以 `std::list` 单节点 + `nextWriteSeq`/`queuedSeq` + `inFlightPerKey` 清理 `latestVersions` 并消除同步写替换异步写时的 `queued` 永跳重试问题。
     - `src/world/levelgen/worldgen_scheduler.cpp`：初始化失败自动回收空 `ChunkHolder`；在依赖邻居装配循环中捕获读盘/初始化异常并回滚 waiter 与 pin 后走 `recordStageFailure()`，防止逃逸 worker 线程；按 Blender 需求在 `runSingleStage()` 中以有界 `"blending_data"` 磁盘快路径探针补齐半径 7 邻居（不分配常驻空 `ChunkHolder`）。
     - `src/core/nbt.cpp`：通过 RAII `ScratchCapacityGuard` 确保异常路径也回收过大的 thread-local `tlScratch` 缓冲。
  2. **`WorldChunkManager`、`LightService`、`TerrainCodec` 与预生成漫游基准**：
     - `src/world/light/common.hpp`、`src/world/light/service_impl.hpp`、`src/world/light/service.cpp`：卸载时清理 `versions`/`mainVersions`/`workerVersions`/`processedGeneration` 四张历史映射并缩容；引入不可复用单调 `internalLifecycleId` 校验发布/合并队列，彻底杜绝复用显式 epoch 混入旧生命周期快照；持久化区块被传播改脏离开 `persistedLightChunks` 时主动调度已加载持久化邻居重播种。
     - `include/tuff/world/level/world_chunk_manager.hpp`、`src/world/level/chunk_manager/lifecycle.cpp`、`src/world/level/chunk_manager/residency_persistence.cpp`、`src/world/level/chunk_storage.cpp`、`src/world/chunk/terrain_codec.cpp`：`close()` 在重试完成后增加最终 `generationStore_->syncAll()` 屏障并传播错误；光学编辑且光照未收敛时强制写回 `isLightOn=0`；`installLoaded()` 后处理完成立即 `flushPendingLightCells()`；`pumpGeneratedLightWork()` 严格限定仅接受 `HeldChunkKind::Proto` 且 `GeneratedLightRequest` 记录 `ProtoChunk` 弱引用与 `lifecycleEpoch`；`World::installManagedChunk()` 未接管生成期光照时先卸载残留 `LightService` 条目防止 epoch 错位；`evictLoaded()` 递归清理嵌套乘客 UUID 并与 `removeManagedChunk()` 跨区块骑乘树卸载对齐；地形补丁与 `ProtoChunk` 编码保留显式全零 `SkyLight` 层。
     - `benchmarks/player_roam_benchmark.cpp`：预生成模式使用同步内联算光、等待 `VD+2` 完整票窗口并排空光照，关服后回读验证磁盘区块 `isLightOn=1` 与 `close().complete`。
  3. **实体、袭击、Allay、休眠漏斗、跨维 AI 与重锤伤害**：
     - `include/tuff/world/level/raid.hpp`、`src/world/level/raid.cpp`、`include/tuff/world/entity/mob/illagers.hpp`、`src/world/entity/mob/illagers.cpp`：`Raid` 改为 `shared_ptr` 管理、`Raider` 仅持 `weak_ptr<Raid>`（移除裸 `unmanagedRaid_` 回退），`Raid::stop()` 解绑全部成员与队长，`Raid::updateRaiders()` 清理跨维成员。
     - `include/tuff/world/entity/entity.hpp`、`include/tuff/world/entity/mob/allay.hpp`、`src/world/entity/mob/allay.cpp`、`src/world/level/entity_section_manager.cpp`、`src/world/level/chunk_storage.cpp`、`src/world/level/gameevent/game_event.cpp`：新增 `Entity::onUnloadFromWorld()` 与 `Entity::onSectionChanged()`，Allay 监听改为弱引用令牌注册表并在跨区段移动时立即迁移、卸载时注销；`GameEventDispatcher::post()` 自动修剪空位置动态监听；`World::removeManagedChunk()` 递归卸载根载具归属本区块的跨区块非玩家乘客树。
     - `src/world/entity/mob/warden.cpp`、`src/world/entity/world_entities.cpp`、`src/world/entity/mob.cpp`、`src/world/entity/living_entity.cpp`、`src/world/entity/player.cpp`、`src/world/entity/ai/goal/combat_goals.cpp`、`src/world/level/portal.cpp`、`src/commands/builtin/entity_and_execute_commands.cpp`：抽取共享 `prepareEntityDimensionTransfer()` 清理 AI/仇恨/Brain 记忆并解绑原 `Raid`，接入传送门、`/tp` 与跨维分离入口；监守者音波与 `LivingEntity::hurtServer()` 校验目标世界归属且不覆写跨维目标 `lastWorld_`；新增 `DamageKind::MaceSmash` 并贯通攻击判定、`minecraft:damage_type` 覆盖、`/damage` 与死亡消息；装备与攻击路径统一读取有效组件属性。
     - `src/world/level/block_updates.cpp`、`src/world/block/entity/block_entity.cpp`、`src/world/block/entity/containers.cpp`：漏斗休眠观察者解绑覆盖 7 格方块映射、吸取区段映射、相邻容器 `watchers` 以及所有离开 `SleepIndefinite` 的转换路径。
  4. **离服保存顺序与物品 `DataComponent` `!removal` 语义**：
     - `include/tuff/network/session.hpp`、`src/network/session.cpp`、`src/network/session_world_interaction.cpp`、`src/network/container_menu/container_menu.cpp`、`src/network/server_main.cpp`：统一断连/背压/退出/停服路径为幂等的“关菜单归还光标与 2×2 合成栏（满包且区块未加载时保留未返还余量随玩家数据持久化）→ 分项独立 `try/catch` 持久化 `.dat` / 进度 / 统计（失败项保留快照供重试）→ 分离实体与票据”；同步所有已注册世界时钟与重锤死亡消息。
     - `include/tuff/world/item/item.hpp`、`src/world/item/items.cpp`、`src/world/item/item_use.cpp`、`src/world/item/item_nbt_codec.cpp`、`src/world/item/item_wire_codec.cpp`：实现 `removedComponents` 显式移除语义，贯通运行时查询、实际装备/攻击、`!food` 与 `!consumable` 分离消耗、按原型归一化冗余移除以对齐堆叠与协议 775 哈希、NBT 过滤非持久化组件移除（`creative_slot_lock` 等）。
  5. **世界生成 `Blender`、高维 POI、自定义世界时钟、`/waypoint` 与战利品组件谓词**：
     - `include/tuff/world/chunk/chunk_section.hpp`、`include/tuff/world/levelgen/density_function.hpp`、`include/tuff/world/levelgen/noise_chunk.hpp`、`src/world/levelgen/density_function.cpp`、`src/world/levelgen/noise_chunk.cpp`、`src/world/levelgen/proto_chunk.cpp`、`src/world/levelgen/noise_chunk_generator.cpp`：打通 `blending_data` NBT 编解码、`BaseChunk` 挂载、惰性计算、`NoiseChunk`/群系解析器/雕刻过滤接入与 `ProtoChunk` 显式零天光保留。
     - `include/tuff/world/level/poi.hpp`、`src/world/level/poi.cpp`、`benchmarks/storage_codec_benchmark.cpp`：以 256 位 `PoiSectionBitset` 与动态段数组移除 24 段（384 格）截断并修复存储基准编译。
     - `include/tuff/world/chunk/storage.hpp`、`src/world/chunk/storage.cpp`、`src/world/level/server_worlds.cpp`、`include/tuff/commands/command.hpp`、`src/commands/command.cpp`、`src/commands/builtin/scoreboard_and_data_commands.cpp`：自定义世界时钟改为按键遍历并打通 `/time`、客户端同步与按唤醒标记睡眠跳时；移除 `/waypoint` 进程静态表并以实体 NBT 作为唯一可变数据源。
     - `include/tuff/world/loot/loot_table.hpp`、`src/world/loot/loot_table.cpp`、`src/world/loot/loot_table_registry.cpp`：升级实体组件谓词为类型化值与实体 getter 匹配（覆盖 `rabbit/variant`、JSON 对象 `custom_name` 及多类 26.1 生物变体组件）。
  6. **真实 26.1 差分测试资产（仅采集与编写，按要求暂未编译运行）**：
     - `validation/vanilla26_1/capture_diff_{redstone,entities,world}.py`、`golden_{redstone,entities,world}_26_1.json`、`fixture_world_26_1_r.0.0.mca`（32 KB）、`tests/vanilla26_1_diff_{redstone,entities,world}_tests.cpp`：使用真实 Vanilla 26.1 `server.jar` + JDK 25 采集红石/机械（17 场景）、实体/战斗/药水（19 场景）、Anvil/光照/时钟/命令（含双向 `.mca` 校验钩子）golden oracle，并编写独立 C++20 差分测试源码（零 `tuff/network/*` 依赖）。
- **构建、测试与基准结果**：
  - `tuff_core` 边界检查：`include/tuff/{core,world}` 与 `src/{core,world}`（除隶属 `tuff_protocol` 的 `item_wire_codec`）含 `0` 条 `tuff/network/*` 引用。
  - 编译通过目标：`tuff_server`、`tuff_player_roam_benchmark`、`tuff_storage_codec_benchmark` 及 27 个定向测试可执行文件。
  - 定向 CTest：**27/27 全部通过（25.58 s）**——`audit_fixes_be`、`audit_fixes_net`、`audit_fixes_world`、`batch1_worldgen_fixes`、`batch4_item_wire_components`、`batch6_cmds_loot_worldgen`、`block_entities_command_block`、`boss_and_warden`、`chunk_generation`、`chunk_lifecycle`、`command`、`containers`、`datafixer_and_atomic_save`、`entity_data_scoreboard_commands`、`illagers_and_raid`、`light`、`light_protocol`、`loot`、`poi`、`region`、`storage`、`todo_loot_items_mobs`、`world_and_datapack_commands`、`world_chunk_manager`、`world_clock`、`world_clock_protocol`、`worldgen_scheduler`。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8 --compression deflate --pregen`：
    - 预生成：`15,125` 块（`unique=13,325`）耗时 `19.95 s`，关服后读盘校验 **`verified_light_on=257/257（100%）`**，`close_ok=1 unsaved=0`；
    - 稳态 `4_leg3_fwd_settle`（6,250 活跃块）：`je_alloc = 528.1 MB`、`RSS = 643.2 MB`、`Buffer ProtoChunk = 0.0 MB`，3 趟漫游总耗时 `27.1 s`，`light_q` 从 `272,081,757` 降至 `120,601,477`，`unload_loop = 0.59 s`、`manager_close = 0.18 s`、`settle_light = 0.00 s`；全析构 `11_after_reg_del = 15.1 MB`。
- **兼容性边界说明与明确没做**：
  - 本次验证属于 **26.1 源码对照 + C++ 回归测试（27/27）+ 压测基准**；3 套真实 26.1 服务端差分 C++ 测试（`tests/vanilla26_1_diff_*_tests.cpp`）已基于真实 26.1 服务端采集完成 golden fixture，但按用户要求**尚未接入 CMake、编译或执行运行期差分**（其中 `neon-diff-entities` 静态对照已提前暴露 4 项独立实体/投掷物/药水/矿车差异待后续处理）；未跑全量 172 项 CTest。


---

### 2026-12-06 — 彻底移除生成期独立算光与旁路光照生命周期（收敛为 `World::loadChunk` / `unloadChunk` 单入口）

- **范围**：彻底删除世界生成期独立 3×3 离线算光器、旁路生成光照队列、`Proto -> World` 光照接管/重定基及 `LightService` 三态 Deferred/Precomputed/Rebind 分支，使所有区块统一在进入 `World::loadChunk()` 时提交 `LightService`、在 `World::unloadChunk()` 时注销；顺带修复基准暴露的 `WorldChunkManager::processLightSaveCompletions()` / `saveChunk()` 漏置 `initialLightComplete = true` 潜伏 bug。
- **源码依据**：对照 Minecraft Java Edition 26.1 只读源码 `net/minecraft/server/level/ThreadedLevelLightEngine.java`（单一 `ConsecutiveExecutor` 邮箱 + `CompletableFuture<ChunkAccess>`，不存在生成线程离线算光旁路或 `Proto -> World` 重定基状态机）。
- **改动文件（44 个文件，+226 / -3,896 行，净删 3,670 行）**：
  1. **删除离线算光器与 `LightService` 三态/预计算/重定基路径**：
     - 删除 `include/tuff/world/light/initial_chunk_lighter.hpp`、`src/world/light/initial_chunk_lighter.cpp`，从 `CMakeLists.txt` 移除。
     - `include/tuff/world/light/{snapshot,chunk_input,service}.hpp`、`src/world/light/{chunk_input,common,service_impl,service,block_light_engine,sky_light_engine}.{hpp,cpp}`：移除 `PrecomputedChunkLight`、`Completion::Deferred`、`DeferredSectionInbox`/`DeferredChunkInbox`、`requestChunkCompute`、`rebindChunkGeometry`、`ChunkStatus::needsCompute`、`Stats::rebindings` 及相关 `deferIncoming`/`applyDeferred`/零拷贝采纳壳逻辑。
  2. **删除生成期光照旁路队列、`asyncWorldGenLight` 开关与 `Proto -> World` 接管生命周期**：
     - `include/tuff/world/levelgen/{proto_chunk,chunk_generator,worldgen_scheduler}.hpp`、`src/world/levelgen/{proto_chunk,chunk_generator,noise_chunk_generator,surface_rules,worldgen_scheduler}.cpp`：移除 `ProtoChunkLightSummary`、`precomputedLight_`、`deferredLightSubmitted_`、`lightGeneration_`、`blockMutationSeq_`、`GeneratedLightWork`、`GeneratedLightQueue`、`LightOpticalContext` 与 `asyncWorldGenLight`；`InitializeLight`/`Light` 阶段仅刷新高度图，`WorldGenRegion::lightAt()` 继续优先读取已有持久化光照层，否则使用垂直天空柱估算。
     - `include/tuff/world/level/{chunk_lifecycle,chunk_map,world,world_chunk_manager,server_worlds}.hpp`、`src/world/level/{chunk_map,chunk_storage,server_worlds}.cpp`、`src/world/level/chunk_manager/{lifecycle,residency_persistence}.cpp`、`src/network/server_main.cpp`：移除 `generatedLightQueue_`/`generatedLightRequests_`/`generatedLightAdoptions_`/`pumpGeneratedLightWork()`/`unloadEvictedGeneratedLight()`、`--sync-worldgen-light`/`--async-worldgen-light`；`World::installManagedChunk()` 与 `installGeneratedProtoChunk()` 统一走 `World::loadChunk()` 单入口提交 `LightService`。
     - `src/world/level/chunk_manager/residency_persistence.cpp`：修复 `processLightSaveCompletions()` 与 `saveChunk()` 在初始光照首次收敛后未置 `chunk.initialLightComplete = true` 导致后续卸载若恰逢 `LightService` 忙于其他区块即被误判 `lightInvalidated` 并写回 `isLightOn=0` 的潜伏 bug。
  3. **测试与基准同步清理**：
     - 更新 `tests/{light,chunk_generation,batch3_features,batch3_pipeline_gens,worldgen_g0,worldgen_scheduler,worldgen_spawn_stage}_test*.cpp` 与 `benchmarks/{player_roam,storage_codec,worldgen_throughput}_benchmark.cpp`（保留 54×54 静态遮挡表、持久化光照覆盖与单入口光照回归断言）。
- **构建、测试与基准结果**：
  - `tuff_core` 边界检查：零新增 `tuff/network/*` 依赖；残留已删符号 grep 清零。
  - 编译通过：`tuff_server`、4 个基准工具（`tuff_player_roam_benchmark`、`tuff_storage_codec_benchmark`、`worldgen_throughput_benchmark`、`tuff_block_light_benchmark`）及 17 个定向测试可执行文件全部零错误链接。
  - 定向 CTest：**17/17 全部通过（30.73 s）**——`light`、`light_protocol`、`world_chunk_manager`、`chunk_generation`、`worldgen_scheduler`、`worldgen_g0`、`worldgen_spawn_stage`、`batch3_features`、`batch3_pipeline_gens`、`worldgen_g2_terrain`、`worldgen_g2_biome`、`worldgen_g3_features`、`worldgen_g3_structures`、`worldgen_carver`、`batch1_worldgen_fixes`、`batch6_cmds_loot_worldgen`、`audit_fixes_world`（修复 `initialLightComplete` 后重跑 `audit_fixes_world`、`chunk_generation`、`world_chunk_manager` 3/3 通过）。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8 --compression deflate --pregen`：
    - 预生成 `15,125` 块（`unique=13,325`）耗时 `22.28 s`，关服后读盘校验 **`verified_light_on=257/257（100%）`**，`close_ok=1 unsaved=0`；
    - 稳态 `4_leg3_fwd_settle`（6,250 活跃块）：`je_alloc = 529.8 MB`、`RSS = 639.1 MB`、`Buffer ProtoChunk = 0.0 MB`，3 趟漫游总耗时 `28.4 s`，`light_q = 117,302,426`，`light_scratch = 0.1 MB`，全卸载 `world_chunks = 0 holders = 0`，全析构 `11_after_reg_del = 15.6 MB`。
- **兼容性边界与明确没做**：
  - 本次验证属于 **26.1 源码对照 + C++ 定向回归测试（17/17）+ 预生成漫游压测**，未运行全量 172 项 CTest，亦未运行真实 26.1 服务端差分测试。
  - 当前阶段仅为删减清理，尚未在 `WorldGenScheduler` 的 `InitializeLight`/`Light` 阶段接入对齐 26.1 `ThreadedLevelLightEngine` 的异步 `future`/回调等待机制（因此 `SPAWN` 阶段当前仍使用垂直天空柱估算；完整生成期单邮箱光照等待留待下一步重构）。


---

### 2026-12-06 — 合并光照生命周期代次（移除 `BaseChunk::loadEpoch/lightEpoch` 与 `LightService::internalLifecycleId`）

- **范围**：把原本叠加在 `BaseChunk`、`World`、`WorldChunkManager` 与 `LightService` 四处的多层光照代次收敛为由 `LightService` 独占分配的单一严格单调、永不复用的 `lifecycleEpoch`。
- **改动文件（18 个文件，+93 / -190 行）**：
  - `include/tuff/world/light/{snapshot,chunk_input,service}.hpp`、`src/world/light/{chunk_input,common,service_impl,service}.{hpp,cpp}`：删除 `LightChunkInput::lifecycleEpoch` 与全部内部 `internalLifecycleId` / `pendingInternalLifecycleId` / `nextInternalLifecycleId` 字段；`LightService::submitChunk()` 对每次新加载严格递增 `nextLifecycleEpoch`，并暴露无锁主线程查询 `LightService::chunkEpoch(x, z)`。
  - `include/tuff/world/chunk/chunk_section.hpp`、`include/tuff/world/level/{chunk_map,world,world_chunk_manager}.hpp`、`src/world/level/{chunk_map,chunk_storage}.cpp`、`src/world/level/chunk_manager/{lifecycle,residency_persistence}.cpp`、`src/world/levelgen/worldgen_scheduler.cpp`：删除 `BaseChunk::loadEpoch`、`BaseChunk::lightEpoch`（每个 `ProtoChunk`/`WorldChunk` 省 16 字节）、`World::loadChunk` 的 `lightEpoch` 参数、`World::chunkLoadEpochForTest` 与 `WorldChunkManager::nextLightLifecycleEpoch_`；`WorldChunk::lightLifecycleEpoch` 改为在 `submitChunk()` 后直接同步 `lightService_->chunkEpoch()`。
  - `tests/{light,chunk_generation}_tests.cpp`：适配服务独占单调 `lifecycleEpoch` 与控制器 `lifecycleStatus()->epoch` 断言。
- **构建与测试**：
  - 编译通过：`tuff_server`、`tuff_player_roam_benchmark` 及 10 个定向测试可执行文件。
  - 定向 CTest：**10/10 通过（30.87 s）**——`light`、`light_protocol`、`world_chunk_manager`、`chunk_generation`、`worldgen_scheduler`、`worldgen_g0`、`worldgen_spawn_stage`、`audit_fixes_world`、`batch3_features`、`batch3_pipeline_gens`。
- **兼容性边界**：属于 C++ 定向回归验证（10/10），未运行全量 172 项 CTest 及真实 26.1 服务端差分测试。


---

### 2026-12-06 — 单邮箱 `LightService` + `ChunkHolder` 统一几何视图 + `WorldGenScheduler::WaitingLight` 回调/`future` 架构

- **范围**：对齐 Minecraft Java Edition 26.1 `ThreadedLevelLightEngine` 设计，将 `LightService` 控制入口升级为线程安全 MPSC 单邮箱并提供完成回调与 `std::future` 接口，在 `WorldGenScheduler` 引入非阻塞 `ChunkHolder::ExecState::WaitingLight` 挂起态（取消/落盘严格回退至 `InitializeLight`、`isLightOn=0`），并复用 `ChunkMap::directReadSection` 统一几何视图实现 `ProtoChunk -> WorldChunk` 零重算晋升。
- **源码依据**：对照只读 26.1 源码 `net/minecraft/server/level/ThreadedLevelLightEngine.java` 与 `ChunkStatusTasks.java`（单一串行光照执行器 + `CompletableFuture<ChunkAccess>` 回调完成，挂起期间不推进持久状态）。
- **改动文件（15 个文件，+827 / -159 行，其中生产代码净增约 400 行、新增测试 260 行）**：
  1. **MPSC `LightService` 控制邮箱 + 回调 / `std::future`**：
     - `include/tuff/world/light/service.hpp`、`src/world/light/service_impl.hpp`、`src/world/light/service.cpp`：将控制队列改为受 `mutex` 保护的 MPSC `std::deque<PendingChunk>`（高频 `reportBlockCell` 保持无锁 SPSC），确立严格锁序 `drainMutex -> latestMutex -> mutex` 并移除冗余 `mainVersions`；新增 `LightCompletionResult`、`enqueueChunkLight(input, callback)`、`lightChunkAsync(input)`（`std::future` 包装）与 `chunkSubmittedGeneration()`；在工作线程完成批传播后于锁外触发回调，卸载或关闭时立即以 `ok=false` 结算防挂死。
  2. **`WaitingLight` 非阻塞挂起、严格回退与零重算晋升**：
     - `include/tuff/world/level/chunk_map.hpp`、`include/tuff/world/chunk/chunk_section.hpp`、`include/tuff/world/levelgen/{chunk_generator,worldgen_scheduler}.hpp`、`src/world/levelgen/{chunk_generator,worldgen_scheduler}.cpp`：新增 `ExecState::WaitingLight`、`BaseChunk::litByCurrentLightService_`（利用现有对齐空隙，0 字节增量）、`applyLightSnapshotsToProtoChunk()` 与 `CallbackGate` 析构安全闸门；`Light` 阶段提交 `LightService` 后立刻释放生成 worker 线程，挂起期间**绝不推进** `currentStage` 或 `proto->persistedStatus()`（停留在 `InitializeLight`、`isLightCorrect=false`），取消/关闭时经 `cancelHolderWorklist()` 递增 `generationId`、释放 3×3 钉住依赖并回退到 `Idle`，确保落盘绝不写出未完成的 `Light` 状态；回调成功时回填光照层、置 `isLightCorrect=true` 并推回 `readyQueue_` 由生成线程继续 `Spawn -> Full`；缓冲 `ProtoChunk` 淘汰或 `takeProtoChunk` 时主动 `unloadChunk`。
     - `src/world/level/chunk_map.cpp`、`src/world/level/chunk_storage.cpp`、`src/world/level/chunk_manager/residency_persistence.cpp`：晋升 `WorldChunk` 时直接复用同一 `ChunkHolder` 槽位与活 `LightService` `lifecycleEpoch`（零重复提交、零重定基）。
  3. **新增与适配测试**：
     - `tests/light_tests.cpp`：新增 `mpscEnqueueLightCallbackAndFuture`（4 线程并发 `lightChunkAsync` + 暂停卸载/关闭不挂死）。
     - `tests/worldgen_scheduler_tests.cpp`：新增 `testWaitingLightLiveNeighborAndCancelRollback`（验证 `WaitingLight` 直接读到相邻活 `WorldChunk` 荧石的跨区块光 `14` + 零重算晋升同 `lifecycleEpoch` + 暂停态取消落盘严格回退 `InitializeLight` / `isLightOn=0` 后重载收敛）。
     - `tests/audit_fixes_world_tests.cpp`：适配 `WaitingLight` 语义，在安装后暂停光照并触发光学编辑以验证 `close()` 与驱逐均正确写回 `isLightOn=0`。
- **构建、测试与基准结果**：
  - 编译通过：`tuff_server`、`tuff_player_roam_benchmark` 及 10 个定向测试可执行文件全部零错误链接。
  - 定向 CTest：**10/10 全部通过（30.81 s）**——`light`、`light_protocol`、`world_chunk_manager`、`chunk_generation`、`worldgen_scheduler`、`worldgen_g0`、`worldgen_spawn_stage`、`audit_fixes_world`、`batch3_features`、`batch3_pipeline_gens`。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8 --compression deflate --pregen`：
    - 预生成 `15,125` 块（`unique=13,325`）耗时 **`20.95 s`**（较前版 `22.28 s` 更快），关服读盘校验 **`verified_light_on=257/257（100%）`**，`close_ok=1 unsaved=0`；
    - 稳态 `4_leg3_fwd_settle`（6,250 活跃块）：`je_alloc = 528.1 MB`、`RSS = 635.5 MB`、`HWM = 1088.5 MB`（低于前版 `1113.8 MB`），`Buffer ProtoChunk = 0.0 MB`，3 趟漫游 `29.2 s`，`light_q = 118,210,077`，全卸载 `world_chunks = 0 holders = 0`，全析构 `11_after_reg_del = 15.6 MB`。
- **兼容性边界**：属于 **26.1 源码对照 + C++ 定向回归测试（10/10）+ 预生成漫游压测**，未运行全量 172 项 CTest 及真实 26.1 服务端差分测试。

---

### 2026-12-06 — 修复 Codex 对抗审查 `61e885f..8a1510f` 的全部 13 项问题（2 P0 + 9 P1 + 2 P2）

- **范围**：逐条修复 Codex CLI（`gpt-6.2-sol`，`xhigh`）对抗审查发现的 `LightService` / `World` / `WorldGenScheduler` / `WorldChunkManager` 并发安全、生命周期、天光邻区存储资格、存盘收敛、异常收尾及基准验收问题，补齐全部回归测试并通过完整 172/172 CTest 与三项性能基准验证。
- **源码依据**：只读 26.1 源码 `ThreadedLevelLightEngine.java`、`SkyLightSectionStorage.java`、`ChunkStatusTasks.java` 与本次对抗审查报告（`codex_light_refactor_review.md`）。
- **改动文件**：
  1. **`LightService` 与天光传播器（P0-1/P1-1 支持、P1-3、P1-4、P1-5、P1-6、P1-7、P1-9）**：
     - `include/tuff/world/light/service.hpp`、`src/world/light/service_impl.hpp`、`src/world/light/service.cpp`：新增全局单调 `instanceId()`、`enqueueChunkLight(..., outEpoch)`、按 `(expectedEpoch, expectedMaxGeneration)` 条件卸载的 `unloadChunkIfEpoch()`、供后台逐出线程安全读取的 `evictionSnapshotForEpoch()`（基于受 `mutex` 保护的 `settledBlock`/`settledSky` 共享镜像）以及 `LightCompletionResult::complete`；新增叶锁 `sequenceMutex`（严格锁序 `drainMutex -> latestMutex -> mutex -> sequenceMutex`）把 SPSC `reportBlockCell(s)` 与 MPSC `enqueueChunkLight`/`unloadChunk` 放进同一线性化点；将 `chunkStatus()` 从全局 `busy`/`resultQueue` 改为按区块（`busyKeys` 3×3、`queuedControlCounts`、`settled*` vs `latest*` 修订对比）；`drainPublished()` 在离开 `drainMutex` 后再派发 `publishCallback`；`close()` 防工作线程自 `join`。
     - `src/world/light/sky_light_engine.hpp`、`src/world/light/sky_light_engine.cpp`：新增 `expandNeighborEligibility()`，晚到邻区携带非空方块段时为已加载 3×3 邻区增量补齐新获得资格的天空光段（不剥离既有持久化段）并触发 `seedIncoming()`。
  2. **`World` / `BaseChunk` / `ChunkMap` / 存盘与 `WorldGenScheduler`（P0-1、P0-2、P1-1、P1-2、P1-4、P1-5、P1-8）**：
     - `include/tuff/world/chunk/chunk_section.hpp`、`include/tuff/world/level/chunk_map.hpp`、`src/world/level/chunk_map.cpp`：将 `BaseChunk::litByCurrentLightService_` 升级为精确 `(litLightServiceId_, litLightEpoch_)`；`GenTaskState` 增记 `(pendingLightServiceId, pendingLightEpoch, pendingLightGen)`；晋升仅在 `(instanceId, epoch)` 精确匹配时跳过 `persistedLight` 构建。
     - `include/tuff/world/level/world.hpp`、`src/world/level/chunk_storage.cpp`：`lightService_` 改为受 `lightServiceMutex_` 保护的 `std::shared_ptr<LightService>` 并提供线程安全 `lightServiceShared()`；`~World()` 与移动赋值先 `disableWorldGen()` 再 `disableLighting()`；`disableLighting()` 摘出句柄后显式 `close()`。
     - `src/world/level/chunk_manager/residency_persistence.cpp`：`installLoaded` 校验精确 `(instanceId, epoch)`；`processLightSaveCompletions()` 未就绪候选保留在 `pendingLightSave_` 不再丢弃一次性通知；`saveChunk()` 写盘前先 `drainLightPublications()`，未通过完整收敛校验的直编码路径一律写 `isLightOn=0` 并保留待补存。
     - `include/tuff/world/levelgen/worldgen_scheduler.hpp`、`src/world/levelgen/worldgen_scheduler.cpp`：后台线程全程改用 `lightServiceShared()` 且彻底移除对主线程专用 `World::isChunkLoaded()` 的调用；`executeHolder` 在 `enqueueChunkLight` 期间保持 `Running` 并 pin 住 `generationRefCount`，关闭取消/重投与入队窗口；`onLightStageDone` 在同一 `gen.mtx` 临界区校验 `expectedProto` 身份与 `lightGenId` 并原子提交失败/完成态，完整 `try/catch` 确保任意异常均释放 pin、回退 `Idle`、递减 `activeHolders_` 并唤醒等待者；处理 `ok && !complete` 保持 `isLightCorrect=false`，读盘 `Status>=Light && !isLightCorrect()` 自动回退 `InitializeLight` 重跑 `Light`；`evictIdleOutsideRadius` 写盘前通过 `evictionSnapshotForEpoch` 刷新最新跨界光（未收敛写 `isLightOn=0`）。
  3. **测试与基准（P2-1、P2-2）**：
     - `tests/light_tests.cpp`：新增 `skyLightLateNeighborExpandsRoofedStorageOrderParity` 与 `mpscSpscOrderingEpochUnloadIncompleteAndReentrySafety`（覆盖 P1-6 顺序互换一致性、`unloadChunkIfEpoch`、`future_light_probe`、`chunkStatus` 隔离、`publishCallback` 重入、`close()` 回调自调用、SPSC+MPSC 并发压测）。
     - `tests/worldgen_scheduler_tests.cpp`：Part A 增断言 `stats().submitted` 与 `chunkSubmittedGeneration` 晋升零增量；新增 Part C（晚到邻区更新 `C` 逐出写盘刷新 / 暂停态写 `isLightOn=0`）、Part D（磁盘 `Status=light, isLightOn=0` 重跑 + `future_light_probe` 不误标 `isLightOn=1`）、Part E（取消+立刻重投竞争 + `disableLighting()` 并发安全）。
     - `tests/audit_fixes_world_tests.cpp`：新增 `2c)`（`WaitingLight` 期间关服不挂死且不写 `isLightOn=true`）与 `2d)`（邻区边界光在途时保存本块写 `isLightOn=false` 并在收敛后自动补存 `isLightOn=true`）。
     - `tests/chunk_map_tests.cpp`：清理旧提交遗留的 `setLightSubmissionGeneration` 测试调用。
     - `benchmarks/worldgen_throughput_benchmark.cpp`：校验 `generateAndInstallIntoWorld` 与 `flushAndWait` 返回值，要求同 epoch 双层快照满足 `complete` 与 `generation` 后才计入 `light_correct` / ready。
- **构建、测试与基准结果**：
  - 全部 166 个 CTest 目标、`tuff_server` 及 3 个基准可执行文件零错误编译链接；`tuff_core` 变更文件零 `tuff/network/*` 依赖。
  - 完整 CTest：**172/172 全部通过（25.96 s）**。
  - `tuff_block_light_benchmark 500`：`mean_pair_ms=0.0893`，`error=none`。
  - `worldgen_throughput_benchmark assets/worldgen26_1 --size 32 --light --install --repeat 3`：中位 **`795.65 lit_cps`**（峰值 `835.63`），`light_flush_ms=1.4~1.6 ms`，严格校验 `light_correct=1024/1024`、`install_mismatch=0/6144`、`no_light_chunks=0`。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8 --compression deflate --pregen`：预生成 `15,125` 块耗时 `21.36 s`，`verified_light_on=257/257`，峰值 `HWM=1071.0 MB`，稳态 `je_alloc=529.4 MB`、`RSS=652.5 MB`，`close_ok=1 unsaved=0 world_chunks=0 holders=0`。
- **兼容性边界**：属于 **26.1 源码对照 + C++ 全量回归测试（172/172 CTest）+ 吞吐/漫游压测**；未运行真实 26.1 服务端差分测试与 TSAN。
- **Commit**：`eccde19`

---

### 2026-12-06 — Codex 复审收敛修复（`codex_light_refactor_reaudit.md` 全部 2 P0 + 9 P1 + 2 P2 + waiter 跨批竞态）

- **范围**：在独立最小沙箱内由 Codex（`gpt-6.2-sol`，`high`）完成针对 `eccde19` 复审报告全部 13 项残余/新引入问题的最小外科手术式修复（13 文件净增 +42 行），人工逐行复核并补充 2 处细节修复（`onHolderFailed` buffer-only 失败回收 + `LightService::Impl::run()` `completionWaiters` 跨 `unload->reload` 批次误杀未来 epoch waiter）。
- **改动文件（13 个代码/测试文件 + `task/TASKS.md`）**：
  - `include/tuff/world/light/service.hpp`、`src/world/light/service_impl.hpp`、`src/world/light/service.cpp`：
    - `close()` 检测到工作线程自身调用时绝不 `detach()`（在 `sequenceMutex` 下置 `acceptingCells=false; accepting=false; closing=true` 并唤醒退出，留给所有者线程正常 `join()`），彻底消除析构 UAF；`flushAndWait()`/`waitForChunk()` 同线程调用直接返回 `false` 防止自阻塞。
    - `hasPendingForChunkLocked()` 邻居检测扩至 3×3（覆盖对角桥接传播）；`chunkStatus()` 增加 `error.empty()` 及持久化基线修订字段（`persistedBlockRevision`/`persistedSkyRevision`）；`applyOrderedControlLocked()` / `prepareBatch()` 同 epoch 持久化重载保留未应用 `ownedCells` 并禁走持久化捷径。
    - `run()` 校验 `completionWaiters` 改以实时 `versions` 判失效、以 `workerVersions` 判完成，修复前批 `unload(epoch=2)` 误杀已在 `controlQueue` 中等待的未来 `load(epoch=3)` waiter。
  - `src/world/light/sky_light_engine.cpp`：`expandNeighborEligibility()` 增加 `nKey == dKey` 分支，同步扩展晚到持久化块自身因已加载 3×3 邻区非空方块而新获资格的天空光段。
  - `include/tuff/world/chunk/chunk_section.hpp`、`include/tuff/world/level/chunk_map.hpp`、`src/world/level/chunk_map.cpp`、`src/world/level/chunk_manager/residency_persistence.cpp`：`BaseChunk` 增记 `litLightGen_` 供条件卸载传 `expectedMaxGeneration`；`processLightSaveCompletions()` 首次基线仅在修订匹配 `persisted*Revision` 时静默记基线，否则标脏补存。
  - `include/tuff/world/levelgen/worldgen_scheduler.hpp`、`src/world/levelgen/worldgen_scheduler.cpp`：`takeProtoChunk()` 拒绝 `Running` 或 `generationUserCount() != 0`，`runSingleStage()` 持 `gen.mtx` 拷贝 `stagePinnedDeps` 副本再遍历；`GenTaskState` 记录 `activeResidencyEpoch` 供 `onHolderFailed` 精确过滤；`recordStageFailureLocked()` 先完成全部无分配状态清理再在 `try/catch` 中写 `lastError_`，`onLightStageDone()` 整体纳入 `try/catch`；`complete=false` 保留 `litLightIdentity` 防逐出漏卸载；`evictIdleOutsideRadius()` 在原服务已关闭或更换时保守置 `isLightCorrect=false`。
  - `tests/light_tests.cpp`、`tests/worldgen_scheduler_tests.cpp`、`benchmarks/worldgen_throughput_benchmark.cpp`：补齐同坐标 SPSC+MPSC 重叠测试、同步 `owner.join()` 回调自关闭测试、`future_light_probe` 逐出零孤儿校验与飞行基准 `workerError().empty()` 检查。
- **构建、测试与基准结果**：
  - 全部 166 个 CTest 目标、`tuff_server` 及 3 个基准零错误编译链接；`worldgen_scheduler` 与 `chunk_generation` 各连跑 5 轮 5/5 通过。
  - 完整 CTest：**172/172 全部通过（25.66 s）**。
  - `tuff_block_light_benchmark 500`：`mean_pair_ms=0.0682`，`error=none`。
  - `worldgen_throughput_benchmark assets/worldgen26_1 --size 32 --light --install --repeat 3`：中位 **`816.48 lit_cps`**（峰值 `817.13`），`light_flush_ms=1.3~1.9 ms`，`light_correct=1024/1024`，`install_mismatch=0/6144`，`no_light_chunks=0`。
  - `tuff_player_roam_benchmark --players 10 --sweep 40 --sample-every 10 --threads 8 --compression deflate --pregen`：预生成 `15,125` 块耗时 **`19.61 s`**，`verified_light_on=257/257`，3 趟漫游 `25.1 s`，稳态 `je_alloc=529.9 MB`、`RSS=650.3 MB`、`HWM=1083.4 MB`，`close_ok=1 unsaved=0 world_chunks=0 holders=0`。
- **兼容性边界**：属于 **26.1 源码对照 + C++ 全量回归测试（172/172 CTest）+ 吞吐/漫游压测**；未运行真实 26.1 服务端差分测试与 TSAN。
- **Commit**：见本次提交 hash。


---

### 2026-12-15 — 模拟内核独立编译解耦（阶段 1–4 + 实体 E1–E4 + 世吞模板包与 `FixedGridWorld` 双后端验证）

- **范围**：将 TuffMC 核心模拟底座从 `tuff_core`（`World` / `ChunkMap` / `WorldGen` / `LightService` / `Mob` / `Loot` / `Protocol`）中分层拆出为可独立编译的静态库链（`tuff_block_data` → `tuff_item_data` / `tuff_scheduling` → `tuff_simulation`），并经 `gpt-6.3-astra` 分阶段复查收敛全部 P0/P1/P2 问题：
  1. **阶段 1（方块/物品纯数据表解耦）**：剥离 `Block`/`Item` 静态注册期反向拉取 `tuff_core` 玩法绑定的链路，抽出 `tuff_block_data`（`block_state_info.{hpp,cpp}`）与 `tuff_item_data`（`items_gameplay.cpp` / `gameplay_bindings.{hpp,cpp}`）。
  2. **阶段 2（调度与方块事件队列）**：抽出零 `World` 依赖的 `tuff_scheduling`（`pos.hpp`、`scheduled_tick.{hpp,cpp}`、`tick_queue.hpp`、`block_event.{hpp,cpp}`、`block_event_queue.hpp`）。
  3. **阶段 3A / 3B（邻居更新、19 步方块写入与三态行为表）**：抽出 `CollectingNeighborUpdater`、`executeSetBlock` / `executeUpdateOrDestroy` 与零虚表 `BlockBehaviourTable<W>` 至 `tuff_simulation`。
  4. **实体 E1–E4（实体调度、几何碰撞、SoA 空间索引、简单实体内核）**：抽出 `EntityTickListOf<E>` / `entity_tick_pass`、`geometry.{hpp,cpp}` / `collision_kernel`、`EntitySectionBucketOf` / `EntitySectionStorageOf`（保留 SoA 位平面与延迟压缩安全）、以及 `stepPrimedTnt` / `stepItemEntity` / `stepFallingBlock` 共享步进内核。
  5. **阶段 4 + 世吞模板包（`FixedGridWorld` 示例宿主与共享模板内核）**：抽出 `redstone_core_pack.hpp`、`shapes_core.{hpp,cpp}`、`piston_core.hpp`、`rail_core.{hpp,cpp}`、`grid_entities.hpp`、`world_eater_pack.hpp` 与 16×16×16 分块平铺的 `FixedGridWorld<SizeX, SizeZ>`；原 `World` 侧 `shapes.cpp` / `piston.cpp` / `rail.cpp` / `mechanism_and_misc_blocks.cpp` 直接转发同一份模板真源。
- **源码依据**：对齐 Minecraft Java Edition 26.1 `LevelTicks`、`CollectingNeighborUpdater`、`Level.setBlock` 19 步写入、`EntityTickList`、`EntitySectionStorage`、`PistonStructureResolver` / `PistonBaseBlock` / `PistonMovingBlockEntity`、`BaseRailBlock` / `DetectorRailBlock` / `PoweredRailBlock`、`OldMinecartBehavior`、`ServerExplosion`、`PrimedTnt` / `ItemEntity` / `FallingBlockEntity`。
- **新增/改动文件**：
  - `CMakeLists.txt`、`include/tuff/core/{pos,geometry,hash,shapes,tag_registry}.hpp`、`src/core/{geometry,shapes,tag_registry}.cpp`
  - `include/tuff/simulation/*`、`src/simulation/*`
  - `src/world/block/block_state_info.{hpp,cpp}`、`src/world/gameplay_bindings.{hpp,cpp}`、`src/world/item/{items_gameplay.cpp,items_internal.hpp}` 及 `World` 侧转发改造文件
  - 新增 9 个独立链接单测（`standalone_*_test.cpp`）、双后端差分测试（`tests/fixed_grid_differential_test.cpp`）与 800×800 世吞双后端基准（`benchmarks/world_eater_grid_benchmark.cpp`）
- **构建、测试与基准结果**：
  - WSL 全量构建 360 个目标通过（0 错误）；`nm -C` 验证 `libtuff_simulation.a`（62 KB）与 `standalone_fixed_grid_world_test`（6.81 MB raw / 6.55 MB stripped，相对 `tuff_tick_benchmark` 30.90 MB 下降 78.0%）均 **0 `tuff_core` 符号泄漏**。
  - 全量 CTest：**182/182 全部通过（25.35 s）**。
  - `tuff_creeper_cramming_benchmark`：无性能回退（`n=1000: 4.65 ms` / `n=2000: 16.33 ms` / `n=3000: 45.16 ms`，快于重构前基线）。
  - 800×800 世吞（1000 刻、无光照、3 轮独立运行）：
    - `FixedGridWorld<864, 864>`：均值 **`1.62 ms/tick`**（~615 TPS，中位 `1.34 ms`，P99 **`5.03 ms`**）；
    - 完整 `World`（`tuff_tick_benchmark`）：均值 `2.76 ms/tick`（中位 `2.02 ms`，P99 `16.56 ms`），加速 **1.70×**；
    - `tick=250 / 500 / 750 / 1000` 四个检查点的方块全图、计划刻队列、方块事件、实体数（1197）与移动活塞数（2003）**100% 逐比特一致**。
- **明确没做**：其余大多数原版方块家族（红石粉/火把/中继器/比较器、容器/漏斗/发射器/投掷器、门/活板门/栅栏/楼梯、流体、植物/火/幽匿/铜等）尚未批量模板化解耦，留待后续分阶段推进；底层网络线协议 `tuff_wire` 与 `tuff_block_data` 按需子集裁剪暂未拆分。
- **兼容性边界**：属于 **26.1 源码对照 + C++ 全量回归测试（182/182 CTest）+ `World` / `FixedGridWorld` 双后端逐比特差分**；未运行真实 Minecraft Java 26.1 服务端在线差分。
- **Commit**：见本次提交 hash。


---

### 2026-12-18 — 方块家族、流体与变换模板化解耦（阶段 B1–B5 + 统一 `registerStandardBlocksPack`）

- **范围**：将 TuffMC 绝大部分原版方块家族、流体模型/流向引擎以及方块旋转/镜像变换解耦为面向任意模板宿主 `W`（`World` / `FixedGridWorld` / 自定义轻量世界）的单真源模板包，并合入 `tuff_simulation`，同时保持 `World` 侧转发同一模板真源、无性能回退：
  1. **阶段 B1（全套红石家族与模拟信号体系）**：新增 `include/tuff/simulation/redstone/{common,wire_core,torch_core,diode_core,controls_core,consumers_core}.hpp` 与 `redstone_full_pack.hpp`；在 `BlockBehaviourTable<W>` 新增 `GetAnalogOutputSignalFn` 与 `block_mutation` 可选比较器输出钩子；覆盖红石粉、火把/墙火把、中继器/比较器、拉杆/按钮/踏板/绊线/绊线钩、红石灯/音符盒/门/活板门/栅栏门/铜灯泡/测重/避雷针/钟等。
  2. **阶段 B2（建筑结构、几何连结、装饰与铜氧化家族）**：将 `src/world/block/copper_family.cpp` 移入 `tuff_simulation`，将 `blocksMotion` / `fenceUpdateShapeT` / `ironBarsUpdateShapeT` / `stairUpdateShapeT` 抽至 `shapes_core.{hpp,cpp}`；新增 `include/tuff/simulation/blocks/{common,building_core,decor_core,sign_and_copper_core}.hpp` 与 `building_decor_pack.hpp`，覆盖墙/楼梯/栅栏/铁栏杆/玻璃板/台阶/告示牌/悬挂告示牌/蜡烛/蛋糕/箱子/床/地毯/铜族等。
  3. **阶段 B3（流体模型与流动、火、水生方块、滴水石锥与紫水晶）**：将 `src/world/fluid/fluid.cpp` 移入 `tuff_simulation`（`LavaFluid::randomTick` 拆出至 `tuff_core` 侧 `src/world/fluid/fluid_random_tick.cpp` 并由 `gameplay_bindings.cpp` 绑定）；在 `FixedGridWorld` 新增 `TickQueueOf<Fluid> fluidTicks_`（严格按 26.1 顺序在 `blockTicks_` 后、`runEvents()` 前推进）；新增 `fluid/fluid_flow_core.hpp`、`src/simulation/{fluid_flow_core,fire_core}.cpp`、`blocks/{fire_core,aquatic_core,dripstone_core}.hpp` 与 `fluid_env_pack.hpp`。
  4. **阶段 B4（农作物、瓜茎、生长植物、普通植物/花卉、树叶与眼眸花）**：新增 `include/tuff/simulation/blocks/{plant_common,crop_and_stem_core,growing_plant_core,plant_and_flora_core,leaves_and_eyeblossom_core}.hpp` 与 `plant_flora_pack.hpp`；同步修复 `grid_entities.hpp` 与 `src/world/level/types.cpp` 中 `Random::nextDouble()` 的 `next(26)`/`next(27)` 未定求值顺序问题。
  5. **阶段 B5（幽匿族、剩余机关、方块旋转/镜像变换与统一装配入口）**：将 `enum class Rotation` 归口至 `include/tuff/world/block/property.hpp`，将 `src/world/block/block_transform.cpp` 与 `block_transform_overrides.cpp` 移入 `tuff_simulation`；新增 `blocks/{sculk_core,mechanism_misc_core}.hpp`、`mechanism_sculk_pack.hpp` 与一站式 `standard_blocks_pack.hpp`（`registerStandardBlocksPack`）；将 `tests/fixed_grid_differential_test.cpp` 扩充至 9 组 `World` / `FixedGridWorld` 全量差分场景。
- **源码依据**：对齐 Minecraft Java Edition 26.1 `RedStoneWireBlock` / `RedstoneTorchBlock` / `DiodeBlock` / `ComparatorBlock` / `TripWireHookBlock` / `DoorBlock` / `FenceBlock` / `StairBlock` / `WallBlock` / `WeatheringCopper` / `FlowingFluid` / `WaterFluid` / `LavaFluid` / `FireBlock` / `PointedDripstoneBlock` / `CropBlock` / `StemBlock` / `GrowingPlantBlock` / `LeavesBlock` / `EyeblossomBlock` / `SculkSensorBlock` / `SculkCatalystBlock` / `SculkShriekerBlock` / `Rotation` / `Mirror` 变换。
- **新增/改动文件**：
  - `CMakeLists.txt`、`include/tuff/world/block/property.hpp`、`include/tuff/world/fluid/fluid.hpp`、`include/tuff/world/level/engine_types.hpp`
  - `include/tuff/simulation/{redstone/*,blocks/*,fluid/*,redstone_full_pack.hpp,building_decor_pack.hpp,fluid_env_pack.hpp,plant_flora_pack.hpp,mechanism_sculk_pack.hpp,standard_blocks_pack.hpp,block_behaviour_table.hpp,block_mutation.hpp,fixed_grid_world.hpp,grid_entities.hpp,shapes_core.hpp}`
  - `src/simulation/{fire_core.cpp,fluid_flow_core.cpp,shapes_core.cpp}`
  - `src/world/block/{redstone/world_traits.hpp,blocks/*_world_traits.hpp,block_behaviours.cpp,block_transform.cpp,block_transform_overrides.cpp,block_families_internal.hpp,block_leaves.cpp,block_eyeblossom.cpp}` 及 `World` 侧转发改造文件
  - `src/world/fluid/{fluid.cpp,fluid_flow.cpp,fluid_random_tick.cpp,fluid_world_traits.hpp}`、`src/world/gameplay_bindings.cpp`、`src/world/level/types.cpp`
  - 新增 5 个独立链接单测（`standalone_redstone_full_test.cpp`、`standalone_building_decor_test.cpp`、`standalone_fluid_env_test.cpp`、`standalone_plant_flora_test.cpp`、`standalone_mechanism_sculk_test.cpp`）并扩展 `tests/fixed_grid_differential_test.cpp`
- **构建、测试与基准结果**：
  - WSL 全量构建 **389/389** 目标通过（0 错误）。
  - 全量 CTest：**187/187 全部通过（100%）**，含 5 个 B1–B5 独立链接单测、`block_transform_tests` 与 9 场景 `fixed_grid_differential_test`。
  - `nm -C` 符号边界检查：`build/libtuff_simulation.a`（267 KB，对比 `libtuff_core.a` 50 MB）与全部 5 个独立测试可执行文件（6.4–6.8 MB，对比 `tuff_tick_benchmark` 30 MB）均为 **0 `tuff_core` 符号泄漏**。
  - 800×800 世吞回归基准（500 刻，`FixedGridWorld<864, 864>`）：均值 **`1.377 ms/tick`**（~726 TPS，P99 `4.451 ms`），无性能回退。
- **明确没做**：容器内部物品传输与方块实体复杂状态（漏斗吸取/传输、熔炉烧炼、发射器/投掷器物品派发）、随机刻生态演化（`randomTick` 仍挂在 `tuff_core`）、玩家右键交互与生物 AI 仍保留在 `tuff_core`；底层网络线协议 `tuff_wire` 尚未拆出。
- **兼容性边界**：属于 **26.1 源码对照 + C++ 全量回归测试（187/187 CTest）+ `World` / `FixedGridWorld` 9 场景双后端差分**；未运行真实 Minecraft Java 26.1 服务端在线差分。
- **Commit**：见本次提交 hash。


---

### 2026-12-18 — 容器与核心方块实体模板化解耦（方向 A：阶段 A1–A4 + 统一 `container_pack.hpp`）

- **范围**：将 TuffMC 容器库存核心与主要生电/红石容器方块实体解耦为面向任意模板宿主 `W` 的单真源模板包并合入 `tuff_simulation`（接入零 `tuff_core` 依赖的 `tuff_item_data`），同时 `World` 侧通过 `ContainerWorldTraits<World>` 转发同一模板真源、完整保留 Lithium 休眠唤醒观察者与扩展玩法钩子：
  1. **阶段 A1（容器库存核心与基础存储方块）**：`tuff_simulation` 链接 `PUBLIC tuff_item_data`，新增 `containers/container_inventory.hpp`、`src/simulation/container_inventory.cpp` 与 `containers/storage_blocks_core.hpp`；解耦 `ContainerInventory`（`modCount` 惰性摘要缓存、槽位上限与放置规则）、双箱合并与阻塞判定（排除 `ENDER_CHEST`）、箱子/陷阱箱/铜箱、木桶、潜影盒（禁套娃）、堆肥桶（7→8 20 刻延时与骨粉提取）、比较器模拟信号与拆箱掉落；`FixedGridWorld` 接入 `GridEntityKind::Item`（由 `stepItemEntity` 驱动物理与合并）与轻量 `GridContainerBlockEntity` 存储。
  2. **阶段 A2（漏斗核心）**：新增 `containers/hopper_core.hpp`，解耦漏斗推/吸、26.1 链式 8/7 刻冷却语义、面向槽位规则（熔炉/酿造台/合成器）、双箱 54 槽传输、堆肥桶顶插底取（含 `OutputContainer` 清零语义）、`BlockTag::DoesNotBlockHoppers` 与掉落物 AABB 吸取；`FixedGridWorld` 建立统一方块实体刻队列（按注册顺序推进活塞与漏斗）；`World` 侧完整保留 Lithium 休眠唤醒观察者、`StorageContainerAdapter` 与 `ContainerEntity` 钩子。
  3. **阶段 A3（发射器与投掷器核心）**：新增 `containers/dispenser_core.hpp`，并在 `GridRandom` / `Random` 补齐 Marsaglia `nextGaussian()`；解耦 4 刻 QC 触发、蓄水池随机抽槽、投掷入容器（满箱不弹射）/弹射掉落物，以及水/岩浆/空桶、TNT、打火石、潜影盒、矿车等世界无关发射行为；`World` 侧通过 `tryHostCustomDispense` 保留全部原版扩展发射行为。
  4. **阶段 A4（合成器 Crafter、熔炉状态机与统一装配）**：新增 `containers/crafter_core.hpp`、`containers/furnace_core.hpp` 与统一入口 `container_pack.hpp`（接入 `standard_blocks_pack.hpp`）；解耦 Crafter 禁用槽位与 0..9 比较器信号、4 刻合成与 6 刻 `crafting` 复位、余料弹出，以及熔炉/高炉/烟熏炉燃料燃烧（含高炉/烟熏炉半时燃烧、岩浆桶返空桶、湿海绵变水桶、熄火 `-2/刻` 冷却与 `lit` 状态切换）；`FixedGridWorld` 支持轻量化配方回调注入。
- **源码依据**：对齐 Minecraft Java Edition 26.1 `ContainerHelper`、`AbstractContainerMenu.getRedstoneSignalFromContainer`、`DoubleBlockCombiner`、`ChestBlock` / `BarrelBlock` / `ShulkerBoxBlock` / `ComposterBlock`、`HopperBlock` / `HopperBlockEntity`、`DispenserBlock` / `DropperBlock` / `DefaultDispenseItemBehavior`、`CrafterBlock` / `CrafterBlockEntity`、`AbstractFurnaceBlockEntity`。
- **新增/改动文件**：
  - `CMakeLists.txt`、`include/tuff/world/level/engine_types.hpp`、`src/world/level/types.cpp`
  - `include/tuff/simulation/container_pack.hpp`、`include/tuff/simulation/containers/{container_inventory,storage_blocks_core,hopper_core,dispenser_core,crafter_core,furnace_core}.hpp`、`src/simulation/container_inventory.cpp`
  - `include/tuff/simulation/{fixed_grid_world,grid_entities,standard_blocks_pack}.hpp`
  - `src/world/block/entity/{container_world_traits.hpp,containers.cpp}`
  - 新增 4 个独立链接单测（`standalone_container_storage_test.cpp`、`standalone_hopper_test.cpp`、`standalone_dispenser_dropper_test.cpp`、`standalone_crafter_furnace_test.cpp`）并将 `tests/fixed_grid_differential_test.cpp` 扩展至 17 组场景（新增场景 10–17）
- **构建与测试结果**：
  - WSL 全量构建 **202** 目标通过（0 错误、0 新警告）。
  - 全量 CTest：**191/191 全部通过（100%）**，含 4 个方向 A 独立单测与 17 场景 `fixed_grid_differential_test`（含 Etho 漏斗时钟、单片 impulseSV 分类机、投掷器电梯、发射器桶/TNT/QC/潜影盒、Crafter、漏斗超熔）。
  - `nm -C` 符号边界检查：`build/libtuff_simulation.a`（297 KB，对比 `libtuff_core.a` 50 MB）与全部 4 个方向 A 独立测试二进制（8.6 MB）均为 **0 `tuff_core` 符号泄漏**。
- **明确没做**：酿造台完整酿造状态机、非容器/特殊存储方块实体（留声机、雕纹书架、饰纹陶罐、告示牌文本、信标、刷怪笼等）、战利品表展开、`RecipeRegistry` 本身与容器矿车（`ContainerEntity`）仍保留在 `tuff_core`；底层网络线协议 `tuff_wire` 尚未拆出。
- **兼容性边界**：属于 **26.1 源码对照 + C++ 全量回归测试（191/191 CTest）+ `World` / `FixedGridWorld` 17 场景双后端差分**；未运行真实 Minecraft Java 26.1 服务端在线差分。
- **Commit**：见本次提交 hash。

### 2026-12-21 · feat(storage): optionally preserve block state NBT extensions on repack

增量保存支持可选的 storage.preserve_block_state_nbt，默认关闭。配置通过 ServerWorldOptions 和区块保存队列传入 terrain_codec。按状态匹配仍在使用的调色板条目，保留容器扩展字段。已验证配置优先级、调色板重排与收缩、写盘失败重试。该选项无法恢复已丢失的标签。

### 2026-12-21 · fix(server): save departing players after two-phase connection removal

保留两阶段断连清理，通过弱引用定位离线连接，按 PlayerList.remove 的顺序在菜单关闭后、玩家实体释放前保存。Linux TCP 测试检查两名玩家移除后的指令回复，以及断开和到达 tick 上限时的玩家数据、统计、进度文件。修复前复现漏存，修复后通过。

### 2026-12-21 · fix(network): allow overload recovery on the first slow server tick

TickPacingClock 按 26.1 MinecraftServer.runServer 初始化上次过载警告时间。light_protocol 验证首刻耗时 5 秒时跳过 99 个积压 tick，并覆盖再次过载和 sprint 重置。

### 2026-12-21 · fix(explosion): restore float ray decay and preserve callback RNG draws

按 26.1 ServerExplosion.calculateExplodedPositions 逐步扣减 float 威力，移除半径 4 的阈值表。混合射线直接推进世界随机数，保留回调抽样。entity_stage2 使用独立 Java 射线循环生成的种子 3425、967 结果。验证了 GCC 13 的 -O3 -march=native 爆炸路径。以上四项合并后在 Linux 和 jemalloc 下构建，191/191 CTest 通过。未运行完整 Java 服务端差分或性能基准。

### 2026-12-21 · 共享世界模拟逻辑与独立构建

- `4e98d70` 对照 26.1 `ServerExplosion.calculateExplodedPositions`，将射线步进、威力和抗性提取到 `simulation/explosion_kernel.hpp`。完整世界与网格共用计算，修复网格含水台阶抗性，`fixed_grid_differential` 新增负坐标跨区段遮挡对照。
- `78a1cea` 对照 `ServerLevel.tick` 与 `Level.getBlockRandomPos`，在 `simulation_tick.hpp` 和 `section_random_ticks.hpp` 统一阶段顺序、计划刻预算与位置抽样。网格随机刻显式启用，测试覆盖冻结、空维度、负坐标和不完整区段。
- `71f5109` 在 `CMakeLists.txt` 增加 `TUFF_SIMULATION_ONLY`。将 `RandomTickAccess` 与草方块蔓延判定移到模拟库，在 `blocks/crop_random_tick.hpp` 共享七种作物行为。对照 `CropBlock`、`CocoaBlock`、`NetherWartBlock` 和 `TorchflowerCropBlock`，验证亮度缺失、成熟和单格宿主。
- Linux GCC 13、Release -O1。完整构建用 jemalloc，CTest 191/191 通过。无 assets 的独立构建用系统分配器，18/18 通过。编译运行 `docs/simulation.md` 示例，编译依赖无 `world.hpp`。用 nm 检查示例、独立网格和植物测试、模拟静态库，均无 `tuff::World::` 符号。
- 未运行真实 Java 服务端差分和性能基准。世界间允许不同随机数流。网格暂未接入所有随机刻、完整实体 AI、存档或在线区块服务，详见 `docs/simulation.md`。

### 2026-12-22 · 矿车物理、方块实体调度与植物随机刻解耦

- `24e7d04` 参考 26.1 `OldMinecartBehavior` 与 `AbstractMinecart`，在 `simulation/minecart_motion.hpp` 共享默认轨道运动、脱轨、重力和阻力。修正网格实体浸没深度、上下层流体高度和矿车驶入含水轨后的减速。`fixed_grid_differential` 场景 19 与独立网格测试先复现位置、速度、浸没深度差异，修复后通过。
- `4cfc93a` 对照 `Level.tickBlockEntities`，通过 `simulation/block_entity_tick_pass.hpp` 统一待处理列表合并、遍历与清理。先清理混合列表的引用，再回收活跃和待处理槽位。完整世界每轮统一清理只扫描一次混合列表。测试覆盖同刻移除重建、下一刻注册顺序和异常恢复。
- `fa204fb` 对照 `SugarCaneBlock`、`CactusBlock`、`GrowingPlantHeadBlock`，将甘蔗、仙人掌、竹子、竹笋、海带和三种藤蔓的随机刻提取到 `simulation/blocks/plant_random_tick.hpp`。独立测试覆盖高度上限、光照、水体、茎段转换和浆果。
- Linux GCC 13、Release -O1，完整构建使用 jemalloc，CTest 191/191 通过。无 assets 的独立构建使用系统分配器，18/18 通过。三个新增头分别独立编译，植物示例运行通过。示例依赖无 `world.hpp`，nm 检查独立模拟库、网格与植物测试和示例未发现 `tuff::World::` 符号。
- 网格没有接入乘客、特殊矿车或实验性矿车行为。植物随机刻按需启用，尚未覆盖普通藤蔓、树苗生成与紫颂花分枝。未跑 Java 服务端差分或性能基准。

### 2026-12-22 · 轻量世界碰撞、爆炸与实体掉落

- `ec08246` 对照 26.1 `ServerExplosion`、`ExplosionDamageCalculator` 与 `BlockGetter.traverseBlocks`，在 `simulation/explosion_exposure.hpp` 共享实体候选快照、包围盒采样、逐格射线和伤害计算。`explosion_kernel.hpp` 计入海带携带的水。`fixed_grid_world.hpp` 实现 `BlockCollisionReader`，`grid_entities.hpp` 的占位与移动查询使用移动活塞实时形状。
- 同一提交在 `simulation/entity_damage.hpp` 提取载具伤害、物品抗性、生命值与内容物散落逻辑，接入 `src/world/entity/explosion.cpp`、`item/item_entity.cpp`、`vehicle/boat.cpp` 与网格。独立测试覆盖穿透方向、免疫组件、矿车掉落开关、潜影盒与收纳袋。双世界测试场景 18、20 检查海带、地毯、下半砖与直接命中。修复前已复现活塞占位、地毯遮挡和海带抗性差异。
- `58a25be` 对照 `FallingBlockEntity.tick`，在 `simple_entity_kernels.hpp` 共享物品初速度。网格超时或落地失败时按实体与世界开关生成物品。`standalone_fixed_grid_world_test.cpp` 先复现缺失掉落，修复后检查超时边界、落在下半砖、当刻不提前推进物品及拾取延迟。
- Linux GCC 13、Release -O1，两次完整构建使用 jemalloc，CTest 均为 191/191。无 assets 的独立构建使用系统分配器，两次均为 18/18。爆炸射线、暴露率和伤害头文件分别独立编译通过。nm 检查独立库与网格测试未发现 `tuff::World::` 符号。
- 未跑真实 Java 服务端差分或性能基准。网格暂不覆盖完整方块战利品、装备相关碰撞形状、混凝土粉末遇水硬化和完整游戏事件。两种世界允许随机序列不同。详见 `docs/simulation.md`。

### 2026-12-22 · 脱离两种世界实现的模拟内核

- `e1af3d5` 在 CMake 中分离 `tuff_simulation_kernels`。对照 26.1 的 `Entity.move`、`OldMinecartBehavior`、`PrimedTnt`、`ItemEntity` 与 `FallingBlockEntity`，在 `simulation/collision_kernel.hpp`、`entity_motion.hpp`、`minecart_motion.hpp`、`simple_entity_kernels.hpp`、`falling_block_core.hpp` 和 `fluid/entity_fluid.hpp` 共享轴向裁剪、普通矿车移动与推挤、TNT、物品合并、混凝土粉末触水与流体推力等算法。接入完整实体与网格，新增小型物理宿主断言和 `fixed_grid_differential_test.cpp` 场景 21。该次完整 CTest 191/191，独立构建 18/18。
- `7e9f190` 对照 `ServerLevel.tickBlock/tickFluid` 和流体逻辑，在 `simulation/scheduled_dispatch.hpp`、`fluid_env_pack.hpp`、`fluid/fluid_flow_core.hpp` 与 `src/world/level/level_ticks.cpp` 共享过期计划刻过滤和事件分发。新增 `tests/standalone_custom_host_test.cpp`，用稀疏存储验证水、岩浆、水浸和气泡柱。
- `8a7c934` 对照 `BrewingStandBlockEntity.serverTick/doBrew`、`ItemStack.typeHolder`，拆分 `world/item/potion_registry.*`、`potion_brewing.*`，在 `simulation/containers`、`block_entity_tick_pass.hpp`、`src/world/level/world_tick.cpp`、`block_updates.cpp` 共享槽位更新、酿造和方块实体调度。独立宿主验证 400 刻酿造、取消、余物、暂停与弱引用过期。
- `341ca34` 在 `simulation/block_dispatch.hpp`、`blocks/liquid_callbacks.hpp`、`src/world/block/block_behaviours.cpp` 和 `redstone/signal.cpp` 共享七种方块生命周期回调、四种信号查询和流体行为绑定。验证回调顺序、默认值与过期事件。以上三次完整 CTest 均为 192/192。
- `59dfbcf` 增加 `TUFF_KERNELS_ONLY` 和 `simulation/containers/hopper_core.hpp` 的单容器按面插入，补齐 `falling_block_core.hpp` 的坐标依赖。独立测试覆盖按面插入、溢出及比较器信号，并按 `ServerExplosion` 与 `ExplosionDamageCalculator` 的规则测试爆炸射线、整块遮挡、物品抗性和目标快照。
- 最终 Linux GCC 13 Release -O1，完整构建使用 jemalloc，CTest 192/192。系统分配器、无服务端资源时，含网格构建 19/19。另在源码副本移除两种世界实现、完整实体基类及原生方块实体，关闭编译缓存后从零构建内核，9/9 通过。14 个相关头文件逐一独立编译通过。Ninja 依赖未引用上述世界头文件，nm 检查四个静态库未发现两种世界或网格实体符号。旧注册与方块修改测试各有一个接受 `World&` 的回调，只使用前置声明。
- 保留宿主的实体所有权、区块读写、动态形状、游戏事件、战利品与完整游戏行为。允许 RNG 序列不同。未跑 Java 服务端差分或性能基准。接口和构建方法见 `docs/simulation.md`。

### 2026-12-22 · P0 方块回调、方块实体生命周期与漏斗传输

- `8c57c0f` 在 `simulation/block_callbacks.hpp` 与 `world/block/block.hpp` 共用七个更新回调和四个信号回调。注册包经 `block_behaviour_table.hpp` 保留既有槽位。对照 26.1 `ObserverBlock.tick/updateShape`，在 `redstone_core_pack.hpp`、`redstone/state_output.hpp` 与 `src/world/block/redstone/signal.cpp` 共享红石核心和属性比较器绑定。`standalone_custom_host_test.cpp` 检查观察者脉冲、方向、附加随机源、叠加注册和零输出回调。
- `86f8ddd` 参考 `LevelChunk.setBlockEntity/removeBlockEntity/clearAllBlockEntities`，将 `src/world/level/block_updates.cpp` 的加载、放置、状态更新、替换、Tick 注册和卸载顺序抽到 `simulation/block_entity_lifecycle.hpp`，保留现有宿主专用槽位和移除副作用顺序。`standalone_lifecycle_test.cpp` 使用自定义节点和类型描述，检查同类型替换、跨类型注销、弱引用失效、移除顺序和两阶段卸载。
- `d4964ba` 对照 `HopperBlockEntity.tryMoveItems/tryTakeInItemFromSlot/tryMoveInItem` 和 `PotionBrewing`，在 `simulation/containers/hopper_core.hpp`、`inventory_transfers.hpp`、`fixed_grid_world.hpp` 与 `src/world/block/entity/container_world_traits.hpp` 共享跨容器推拉、双箱、冷却和通知。独立测试 `standalone_transfers_test.cpp` 在修复前复现接收漏斗被回调移除后继续扣减下一槽的问题。修复后验证来源通知、停止扫描、传输失败回滚、熔炉出料顺序和酿造台接受石头、拒收泥土。
- 最终代码使用 Linux GCC 13 Release -O1，完整 CTest 194/194，独立模拟 21/21，删除两种世界实现及原生实体和方块实体后的纯内核 11/11。四个新头文件逐一独立编译通过。Ninja 依赖和 nm 检查未发现完整世界或网格实现依赖。新增生命周期、传输测试的翻译单元另以 ASan 和 UBSan 编译并运行通过，链接普通内核库。
- 原生存储、类型注册、菜单、休眠监听、战利品和具体玩法回调仍由宿主提供。共享注册覆盖的方块族及容器专用入口限制见 `docs/simulation.md`。未跑 Java 服务端差分或性能基准。

### 2026-12-22 · P0 后漏斗与方块实体性能复核

- `40ed6e4` 对照 Java 26.1 `HopperBlockEntity.tryTakeInItemFromSlot/addItem/tryMoveInItem` 和 `LevelChunk.addAndRegisterBlockEntity/setBlockEntity`。在 `include/tuff/simulation/containers/hopper_core.hpp` 跳过空来源槽并让目标槽共用剩余物品栈。在 `src/world/level/block_updates.cpp` 复用自动创建实体前已查到的区块，保留共享安装、回滚与通知顺序。说明见 `docs/simulation.md`。
- `tests/standalone_transfers_test.cpp` 断言稀疏来源拒收与重试、多个槽位合并后的余量和通知。`tests/block_entity_registry_tests.cpp` 断言负坐标边界的实体重建、重复确保和缺失区块。WSL2 GCC 13 Release -O1，完整 CTest 194/194，独立模拟 21/21，移除两种世界实现的内核 11/11。
- GCC 13.3 -O3、jemalloc、逻辑 CPU 2 和 6，各 10 轮随机顺序配对。相对 `aac61ff`，网格堵塞漏斗耗时中位变化 -28.92% / -28.34%，活跃漏斗 -3.22% / -4.17%，完整 World 批量方块实体生命周期 -4.26% / -7.08%。相对解耦前 `1f604ef`，三项分别为 -20.72% / -20.21%、+1.65% / +0.27%、-0.53% / -0.14%。后两项的 95% 重采样区间均跨零。
- 800×800 世吞两种宿主各 6 轮 1000 刻，未见稳定回退，各自 4 个指纹与解耦前一致。完整 World 的休眠漏斗另测每核 14 轮，相对解耦前 +1.48% / +1.41%，仅 CPU 2 区间不跨零。相对本次修复前两核方向不同，额外 256 个休眠刻的 Callgrind 指令数相同。未跑真实 Java 服务端差分，计时未覆盖光照、网络和存档。

### 2026-12-22 · P1 活塞和方块行为注册

- `dfcd754` 对照 Java 26.1 的 PistonBaseBlock、PistonHeadBlock、PistonMovingBlockEntity、PistonStructureResolver、BaseRailBlock、DetectorRailBlock、RedStoneWireBlock、红石火把、二极管、按钮和压力板的事件、计划刻与信号回调。保持 Tick Loop 由各宿主安排，未改阶段顺序。
- `simulation/piston_core.hpp` 和 `grid_entities.hpp` 共享独立移动记录。新增按记录推进和实体适配接口，完成及提前移除前保存落位参数，恢复嵌套移动与异常后的碰撞方向。保留宿主处理边界、声音、掉落和游戏事件。普通方块读取元数据，扩展状态保留 hardness 和 has_block_entity 的字符串覆盖。
- 新增 `simulation/blocks/{piston,rail}_callbacks.hpp`、`simulation/redstone/circuit_callbacks.hpp`。由 `world_eater_pack.hpp`、`redstone_full_pack.hpp` 和原生 `block/blocks`、`block/entity/piston.cpp`、`block/rail.cpp`、`block/redstone/signal.cpp` 共用绑定。移除 `level/internal.hpp` 的重复判断。保留原生矿车模拟量、玩家交互及其余方块族专属绑定。接口说明见 `docs/simulation.md`。
- CMake 新增 `standalone_piston_test.cpp`，扩展 `standalone_redstone_full_test.cpp`。WSL2 GCC 13 Release -O1，完整 CTest 195/195，独立模拟 22/22，物理移除两种世界、网格实体、原生实体基类和原生方块实体目录的内核 12/12。四个内核头文件独立语法编译通过。新增稀疏宿主测试翻译单元启用 ASan/UBSan 后通过，链接库为常规构建。未做真实 Java 服务端差分。
- GCC 13.3 -O3、jemalloc，800×800 世吞与 `b08c34c` 比较。初版网格复测慢 4.60% 和 6.05%，省掉原版状态的两次字符串查找后，最终两核各 8 轮配对变化 −0.20% / −0.14%，完整 World 8 轮 −5.67%。95% 重采样区间均跨零，不能断言提速。两种宿主各自在第 250、500、750、1000 刻的指纹与基线一致，未含光照、网络及持久化。

### 2026-12-22 · 实体移动、空间查询与碰撞筛选

- `c558b12` 对照 Java 26.1 的 Entity.move、EntitySectionStorage.forEachAccessibleNonEmptySection、EntitySection.getEntities 和 EntityGetter.getEntityCollisions。各宿主仍自行安排 Tick Loop，保留碰撞许可、支撑查询、摔落伤害、声音与游戏事件。未移植生物 AI、乘客、计分板和完整的生物推挤。
- `include/tuff/simulation/entity_motion.hpp` 共用移动状态更新，新增 `entity_queries.hpp` 提供按区段、标志、多类型筛选和扫掠与重叠查询。回调后重新读取活动位与类型位图，规避回调插入新类型使指针失效。接入 `grid_entities.hpp`、`fixed_grid_world.hpp`、`src/world/entity/{entity_base.cpp,internal.hpp,world_entities.cpp}`，更新 `docs/simulation.md`。
- `tests/standalone_entity_spatial_test.cpp` 和 `tests/standalone_simple_entities_test.cpp` 验证跨字插入与移除、提前终止、碰撞边界、移动回调顺序和稀疏宿主。WSL2 GCC 13 Release -O1，完整 CTest 195/195，独立模拟 22/22，移除两种世界实现、网格实体与原生实体基类的内核 12/12。两个内核头独立语法编译通过。两个测试翻译单元启用 ASan/UBSan 后通过，链接库为普通构建。
- 相对 `af8e56f`，GCC 13.3 -O3、jemalloc，800×800 世吞每组 8 对 1000 刻，完整 World 耗时配对中位变化 +0.26%（95% 重采样区间 −2.12% 至 +5.62%），网格 −8.34%（−9.76% 至 +1.37%）。两组区间均跨零。两宿主各自在 250、500、750、1000 刻的指纹与基线一致。未含光照、存档、网络或真实 Java 服务端差分。

### 2026-12-22 · 实体移动后的空间索引同步

- `aa47124` 对照 Java 26.1 的 Entity.setPosRaw 和 PersistentEntitySectionManager.Callback.onMove/updateStatus。在 `include/tuff/simulation/entity_tracking.hpp` 共享同区段刷新与跨区段迁移。槽位失效时先校验实体身份，在原区段重新找回索引，不覆盖其他实体。目标区段沿用宿主的可见性。
- `src/world/entity/entity_base.cpp`、`entity_section_manager.cpp`、`include/tuff/simulation/fixed_grid_world.hpp` 和独立稀疏宿主接入，网格复用未配置区块默认 Ticking 的行为。说明见 `docs/simulation.md`。区块计数、刻名单、区段变化通知与 Tick Loop 仍由宿主管理。实体基类、推挤及计分板规则仍依赖完整世界。
- `tests/standalone_simple_entities_test.cpp` 验证同区段移动、失效槽位、遍历中迁入隐藏区块、跨负坐标区段、空区段回收、顺序和类型计数。WSL2 GCC 13 Release -O1，完整 CTest 195/195，独立模拟 22/22，去掉两种世界实现和原生实体基类的内核 12/12。新头独立语法编译通过，独立宿主测试翻译单元启用 ASan/UBSan 后通过，链接库为普通构建。
- 两轮累计相对 `af8e56f`，GCC 13.3 -O3、jemalloc、逻辑 CPU 2，800×800 世吞每组 8 对 1000 刻。完整 World 耗时配对中位变化 −0.45%（95% 重采样区间 −6.10% 至 +0.88%），网格 −3.56%（−5.56% 至 −2.29%）。两宿主各自的四个指纹与基线一致。未测光照、网络、存档和真实 Java 服务端差分，结论仅限本场景。

### 2026-12-22 · 生物推挤与拥挤伤害，世界自行加速搜索

- `1faa299` 对照 Java 26.1 的 LivingEntity.pushEntities/doPush、EntitySelector.pushableBy 和 Entity.push。新增 `include/tuff/simulation/entity_push.hpp`，处理候选筛选、队伍碰撞规则、普通实体冲量与拥挤判定。以全部候选数决定是否抽取随机数，再用非乘客数量判定 6 点伤害，伤害回调后重读位置和骑乘状态。
- `src/world/entity/world_entities.cpp` 自行搜索区段、缓存包围盒及水平坐标，完整 64 位普通目标直接连续遍历。内核只依赖标准库，接受世界提供的搜索回调。宿主负责攀爬与队伍查询、特殊碰撞、随机数、伤害结算、对象生存期和 Tick Loop。未改通用实体继承树、AI、载具专属物理或原有双精度冲量近似。说明见 `docs/simulation.md`。
- `CMakeLists.txt` 新增 `tests/standalone_entity_push_test.cpp`，线性搜索宿主无空间索引，覆盖可见性、乘客、受伤后移动与重新骑乘、递归调用及超过 32 个目标。`tests/living_entity_tests.cpp` 新增完整世界的密集区段与末尾部分位图回归。WSL2 GCC 13 Release -O1，完整 CTest 196/196，独立模拟 23/23，移除两种世界实现的内核 13/13。只复制新头和测试到独立目录，-O3 严格警告和 ASan/UBSan 两种构建均通过。
- 相对 `9ebea07`，GCC 13.3 -O3、jemalloc，逻辑 CPU 2 和 6 各 12 对。初版 900 苦力怕整刻慢 5.49%，调整水平轴过滤和连续遍历后，最终 96 刻配对耗时中位变化 −5.46% / −6.13%。192 实体各 1500 轮纯推挤 −11.46% / −11.49%，拥挤上限 24 时 −15.49% / −15.04%。两种探针均核对速度与运动版本校验值，后者每次 73,082 次伤害回调一致。探针只统计伤害请求，苦力怕场景关闭拥挤伤害，仅核对最终存活数。未做 Java 服务端差分。

### 2026-12-22 · 实体基础状态、基础刻和骑乘树

- `e39f419` 对照 Java 26.1 的 Entity.baseTick、rideTick、positionRider、startRiding、removeVehicle、addPassenger、removePassenger、ejectPassengers、getRootVehicle、hasIndirectPassenger 和 setRemoved。保留 Tuff 原有拴绳处理时机、宿主的 Tick Loop 与乘客刻调度。
- 新增 `include/tuff/simulation/{entity_body,entity_base_tick,entity_riding}.hpp`。共享运动状态、环境状态更新、一次性移除、双向骑乘关系、玩家优先、逆序弹出、下车冷却和换乘后的座位定位。使用父链检查间接乘客和成环。轻量宿主可使用稳定地址，销毁前须解除关系。完整实体使用弱引用，拒绝没有共享所有者的端点，避免留下无效座位。
- `include/tuff/world/entity/entity_base.hpp` 和 `src/world/entity/entity_base.cpp` 接入三组件。原生 Entity 仍依赖完整世界处理方块、特殊载具、事件、拴绳、安全下车、网络、存档等。搜索加速和空间索引由宿主负责，未给固定网格增加乘客玩法。见 `docs/simulation.md`。
- `CMakeLists.txt` 注册 `tests/standalone_entity_riding_test.cpp`，扩展 `tests/entity_core_tests.cpp`。覆盖多层环、强制挂接、乘客转移、冷却、弱引用失效、嵌套弹出、移除重入、环境状态和座位偏移。WSL2 GCC 13 Release -O1，完整 CTest 197/197，独立模拟 24/24，移除两种世界实现和原生实体基类后内核 14/14。三个头单独语法编译通过，独立骑乘测试不链接项目库，-O3 严格警告及 ASan/UBSan 构建通过。未做真实 Java 服务端差分或本轮性能对比。

### 2026-12-23 · 原版实体区块、预检与生电产出

- `2e792ff` 对照 26.1 Entity、EntityType、Cow、Pig 与 ExperienceOrb。更新 entity_codec、entity_codec_general、mob、world_entities、experience_orb 及 chunk_manager/residency_persistence。保留猪牛变体键，经验球支持读写、快照和卸载。区块安装遇到不完整乘客树时拒绝部分结果，命令路径仍允许跳过无效子树。覆盖 tests/entity_codec_tests.cpp。
- `87d6f2d` 更新 world_compat、docs/storage.md、tests/server_world_layout_compat_test.cpp。地形和实体区域各自采样，--full 扫描全部槽位，复用实际区块及实体树解码。仅检查同一实体区块的 UUID 冲突。未知乘客字段测试的普通和全量预检均为 D_Refuse，34 个文件内容保持不变。
- `878bac7` 对照 Creeper.killedEntity、LivingEntity.die、Animal.finalizeSpawnChildFromBreeding 与嗅探兽、青蛙、海龟繁殖流程，更新 monster、living_entity、ageable_mob、sniffer、tadpole_and_nautilus、docs/entities.md、tests/{loot,overworld_mobs_o2}_tests.cpp。高压苦力怕复用 charged_creeper/root 战利品表，繁殖按 mob_drops 生成单个 1–7 经验球。玩家统计与进度未补。
- WSL2 GCC 13 Release，专项 4/4、完整 CTest 197/197。使用官方 26.1 server.jar 和 Tuff --nogui 分别运行独立 TickLab 副本。原版 → Tuff → 原版保留矿车猪乘客、3 头牛、经验球、头颅、箱子 3 颗钻石及红石灯熄灭结果。Tuff 农场直接测试得到骷髅头和繁殖经验，所有最终 Tuff 测试均正常关服且 unsaved=0。未覆盖所有实体类型、客户端变体显示、长期多人存档或离线 --world 导入。

### 2026-12-23 · 模拟器首页与图标

- `a7cc628` 重写 README.md，按离线运行、嵌入开发、性能测试和可选服务端组织。重绘 .github/assets/tuff-logo.svg，新增 tick-trace.svg。示例依据 src/main.cpp 的内置场景和 benchmarks/creeper_cramming_benchmark.cpp 的计时逻辑，不涉及游戏行为修改。
- WSL2 Release 验证关闭服务端目标仍可构建离线工具和推挤基准。8 刻输出 9 帧，第 2 刻通电，第 4 刻回缩，第 6 刻复位。512 实体预热 100 刻、采样 256 刻，结束时仍有 512 只。完整回归 197/197，独立模拟 24/24，内核 14/14。离线导入完整区块样本成功，遇到半生成区块可能在筛选前失败，已注明。使用现有构建目录及本地资源，未重新提取 JAR 或进行跨端性能比较。

### 2026-12-23 · TUFF 入门指南与 TickLab 对比

- `89ef291` 精简 README.md，更新 docs/README.md，在 docs/guide.md 说明模拟器目标、世界与共享逻辑的分工、运行方式和限制。依据 CMakeLists.txt、src/main.cpp、include/tuff/simulation/ 和独立世界测试。仅改文档和绘图工具。
- docs/benchmark.md 与 docs/ticklab/ 摘录 TickLab-4-load 和 TickLab-3000 中 TUFF 26.1 1259d70 与 Fabric 26.3 + Lithium 0.26.3 的记录。核对可执行文件哈希、首尾及分段标记、有效窗口、世吞计数，排除 Fabric D4 物品检查失败的一轮。复算 74 个均值，六张 SVG 重绘一致，Markdown 本地链接和锚点检查通过。
- WSL2 GCC Release 构建 tuff_cli、tuff_server，离线 8 刻共 9 帧，隔离目录验证 --init-settings，完整 CTest 197/197。未重跑跨端性能或真实原版差分。图表使用历史单轮数据，无逐刻分布或世吞推进距离验证。

## 2026-12-24 Windows 堆损坏、回归测试与同版本 TickLab

- `47aaeff` 按 src/world/levelgen/noise_chunk_generator.cpp 的 structureStartsAt 缓存所有权修正 promise 生命周期。Windows 调试栈在未兑现的 promise 析构时进入 __std_exception_destroy / RtlFreeHeap 并报告 0xc0000374。只有生产者创建 promise，命中缓存与等待分支不再创建。用 unique_lock 管理解锁，tests/worldgen_g3_features_tests.cpp 增加重复读取结构测试。单独恢复提前构造可复现三项测试失败，切换到系统分配器仍会失败。未确定更底层的运行库原因。
- `b5b53c3` 依据 src/commands/builtin/scoreboard_and_data_commands.cpp 进度树遍历期间 vector 扩容导致的引用失效，改用稳定节点指针。tests/entity_data_scoreboard_commands_tests.cpp 增加分支回归。
- `db4c6e5` 依据包读取器的借用语义、实际发送队列双上限及 Windows 文件锁行为，修改 tests/batch4_client_sync_packets_test.cpp、tests/protocol_tests.cpp、tests/server_runtime_ux_test.cpp。validation/protocol775/backpressure_test.py 在登录前冻结模拟，消除漏掉首批更新的竞争。调整 CMakeLists.txt、src/world/chunk/{atomic_journal,region}.cpp 以支持 clang-cl 构建。
- `461f290` 在 benchmarks/worldgen_throughput_benchmark.cpp 和 CMakeLists.txt 用 Windows 进程计时和工作集接口替代 Windows 缺失的 sys/resource.h。无模拟逻辑变更。两端 Release 完整 CTest 均为 197/197。8×8、seed 123456789、光照/安装/生成生物检查均有 64/64 区块与 0/384 安装差异，单线程两次 light_sum 各自一致但 Windows 为 540236934，Linux 为 540231148。未查明跨平台生成差异。Windows 临时目录专用服启动、生成、保存和重载检查通过。未进行原版 26.1 实服差分或多人验证。
- 仅对 db4c6e5 修复版做跨平台 MSPT 对比。同机 Windows Clang 19.1.7 与 WSL2 GCC 13.3，Release -O3、jemalloc 5.3.0，使用相同世界模板副本与 TickLab 函数，视距和模拟距离均为 3，默认光照。核对启动进程 SHA256、游戏时间与工作量。34 项各三对，Windows D1 第二轮通断检查失败，排除该对并补跑，原因未定位。31 个增压场景中 Windows 有 27 项三轮中位数更高，Windows/Linux 的场景比值中位数 1.21。Windows 首轮偏慢，未锁频或绑核。世吞仅检查各时点矿车、TNT 与总实体数量，未验证推进距离。专用服采用窗口均值，无逐刻 P95。另测单房间 512 实体 10 轮。日志和复核脚本随 TUFF-MSPT-data.zip 交付，离线重算 HTML 与 CSV 一致。

## 2026-12-24 同版本 TickLab 与落井诊断

- `0fc3bc3` 更新 docs/benchmark.md、docs/ticklab/ 下的六张 SVG、绘图参数、采样数据、世吞检查点和三份 F1 诊断表。以实际 26.1 server.jar 和 Fabric 启动日志为版本依据，使用 Fabric Loader 0.20.1、Lithium 0.24.7 默认配置和 TUFF v0.1.0-alpha.2 的 Linux 发行二进制。同机 WSL2、同模板副本、相同场景和窗口，布置前增加区块就绪及 D1 和 F1 方块检查。未改引擎或原存档。
- 33 项常规场景和独立 3,000 刻世吞两端均通过工作量检查。核对 74 行计时（含长窗口分段），重绘六张图并复核网站数据。F1 另行运行实体快照、稀疏时间标记、四波投放和同进程五次单波重测。TUFF 前 100 刻占 97.3%–97.8% 的窗口耗时，Fabric 同进程后续轮次显著降低。日志及可离线重算脚本另以 TickLab-26.1.zip 交付。
- 本轮 CMake Release 增量构建完成，WSL2 CTest 197/197。主图每场景仅一轮，未测逐刻分位数、世吞推进距离、完整地形和多人长期性能。没有将分段计时当作单刻样本或将同版本工作量检查推断为完整原版等价。

## 2026-12-24 TickLab 同进程五轮复测

- `1dbe185` 更新 docs/benchmark.md、docs/ticklab/samples.csv、render.py 和五张图。TUFF v0.1.0-alpha.2（d99a40d）对比 Minecraft 26.1、Fabric Loader 0.20.1、Lithium 0.24.7，WSL2 同机串行运行专用服。沿用 TickLab 数据包、测试副本、窗口和游戏规则。依据各轮进程文件哈希、START/END 标记、游戏时间和 PASS 检查复核 320 个窗口，每端每场景连续五轮只取第 4、5 轮均值。世吞不复跑，图表及数据保留此前的单轮结果。
- Fabric 首次 D4s 物品合计失败。整组复跑中 D4 两轮、D4s 一轮少 1 件，原因未定位。D4 采用首次通过的整组五轮，D4s 两端各开进程单测，分别五轮均为 27,648 件。原始尝试和重算脚本见 TickLab-26.1-warm5.zip。解压离线重算两份 CSV 逐字节一致，网站 74 个值和 SVG 柱长全部核对通过。
- Release 增量构建完成，WSL2 CTest 197/197。无引擎修改。未检验长期稳态、逐刻尾延迟或完整原版等价，未分离 JIT、GC 和调度影响。

## 2026-12-24 空漏斗与容器实体唤醒

- `69beb74` 移除 entity_spatial_index.hpp、fixed_grid_world.hpp 和 containers.cpp 中按全世界实体为空提前返回的路径。保留按局部区段和实际查询结果过滤。containers.hpp/.cpp 复用输入、输出格订阅。entity_base.hpp/.cpp、entity_section_manager.hpp/.cpp、boat.cpp、minecart.cpp 在容器实体加入、移除、碰撞箱覆盖范围变化、可见性变化和库存改变时通知漏斗。补充 tests/containers_tests.cpp、docs/guide.md。
- 对照 26.1 HopperBlockEntity.java 的 getContainerAt 和 getEntityContainer。方块容器优先，多个实体候选随机选取，失败后继续尝试。单个停靠容器无法转运时可休眠，可能少消耗 nextInt(1)。未验证全局 RNG 一致性或真实原版服务端差分。
- WSL2 GCC 13.3 Release -O3 jemalloc 全量构建成功，CTest 197/197。覆盖跨区段和同格边缘移动、静止时加货和腾出输出空间、箱船移除、可见性及重叠候选重试。实测入口为 tuff_server --nogui。TickLab E4 共 8192 个启用漏斗，每组同进程 5 轮，预热 160 刻，取第 4、5 轮 640 刻窗口的平均 MSPT。
- 依次列出 alpha.2、仅删除全局特判、事件版。无实体 0.305 / 0.835 / 0.052，远处单实体 0.840 / 0.795 / 0.056，512 辆空箱子矿车停靠 1.974 / 2.322 / 0.933。核对 45 个窗口、实体数、启用方块数、矿车位置和进程哈希。原始记录与复核脚本见 TickLab-E4-events.zip。没有测移动矿车吞吐、逐刻尾延迟或 Windows 性能。

## 2026-12-24 TickLab E4c 空箱子矿车停靠

- `dd525b7` 更新 docs/benchmark.md 和 docs/ticklab 下的 e4c.py、samples.csv、render.py、parked.svg。基于既有 TickLab E4 的布置和调度函数，前 512 个漏斗上方各停一辆空箱子矿车。按 e4_arm.mcfunction 和冲刺日志把原 E4 预热记录从 0 改为 160 刻，旧窗口计时不变。未修改模拟器。
- WSL2 独立模板副本串行补测。每组同进程五轮，预热 160 刻，取 640 刻窗口第 4、5 轮均值。26.1 的 Alpha 2 为 1.648 MSPT，Fabric + Lithium 为 1.153。事件版 69beb74 为 0.582，单列诊断。网站 fde3568 另含 Horizon 4d72ee1 的 26.4.1 参考值 32.717。核对 20 个窗口、实际二进制、实体总数、停靠位置和漏斗启用数。日志与独立复核脚本见 E4c-results.zip。
- Release 增量构建完成，CTest 197/197。重绘七张图，复核 340 行数据和新场景生成器。网站 1280、360 宽度中英文测试通过。未测动态装卸、逐刻尾延迟或完整原版等价。

## 2026-12-24 主分支 TickLab 全套复测

- `54ca8f8` 更新 docs/benchmark.md、docs/ticklab 的七份 SVG、samples.csv、w1-counts.csv 和 F1 分段与轮次数据。以事件唤醒实现 `69beb74`、26.1 HopperBlockEntity.java 源码对照及 TickLab 场景调度和校验函数为依据。未修改引擎、原存档或 Release。
- 同机 WSL2 将 TUFF 32 个常规场景每项复测五轮，E4c 使用同一二进制的独立五轮。Fabric 26.1 + Lithium 沿用同条件记录，连续世吞采用网站 w3a-fab.log。核对实际运行文件 SHA-256、游戏时间、工作量和 340 行计时记录。新版 TUFF 的独立 1,000 刻、连续 3,000 刻世吞分别通过 15 和 39 项计数核验，F1 独立诊断重跑并复核。原始日志及重算程序见 TickLab-69beb74.zip。
- Release 增量构建完成，完整 CTest 197/197 通过。离线重算五份 CSV 逐字节一致。未重新运行 Fabric 和 Horizon，未测逐刻尾延迟、世吞推进距离或完整地形等价性。

## 2026-12-25 漏斗长期监听与猪人塔复测

- `2a43c73` 根据 `69beb74` 的 attachSleepWatchers、唤醒与方块实体生命周期及猪人塔 perf 采样，修改 containers.hpp / .cpp、block_entity_tickers.hpp、block_updates.cpp 和 block_entity.cpp。普通唤醒、搬运与当前刻跳过均保留订阅。区段广播后暂停重复派发，有漏斗再次休眠时恢复。监听位置的方块状态变化、依赖容器替换、ticker 重绑和移除卸载会解绑。容器反向弱引用改由漏斗持有。未改区段范围、随机选择和刻顺序。同步 docs/hash-tables.md。
- tests/audit_fixes_be_tests.cpp 增加共享区段反复唤醒、活动中拆除、单刻跳过、实际转运、转向和同位置重装容器检查。WSL2、i9-13980HX、GCC 13.3 Release -O3 jemalloc，完整构建通过，CTest 197/197。测试用独立副本，核对实际进程哈希。
- 依次为旧 TUFF、新 TUFF、Fabric 26.1 + Lithium 0.24.7。每端每项同进程五轮，取第 4、5 轮窗口均值。抢夺 III 猪人塔每刻 180 只，8,640 个漏斗，48 刻后计时 96 刻，44.961 / 32.642 / 55.216 MSPT。E4c 停靠 512 辆空箱子矿车，160 刻后计时 640 刻，0.653 / 0.635 / 1.204 MSPT。
- 连续 1,200 刻每端一轮，跳过 48 刻，旧版沿用同机同参数记录，44.134 / 31.915 / 54.172 MSPT。各端均击杀 216,000 只，排空后三种物品合计 875,097 件，计时结束时散落物实体数和中间库存有差异。复核脚本为部分 Fabric 裁剪区块补齐扇区末尾空白，逐块核对坐标并复算物品数。单独 perf 采样主线程漏斗与容器栈占比 43.82% → 22.64%。原始数据、补丁、校验程序见 TickLab-Hopper.zip。控制台时间含日志延迟，未验证引擎内部逐刻延迟、跨维或原版逐刻等价性。未推送或发布。

## 2026-12-25 矿车流体状态与分流器回收时序

- `7de4acc` 对照 26.1 AbstractMinecart.tick/move/applyEffectsFromBlocks、OldMinecartBehavior.tick 及 AbstractMinecartContainer.applyNaturalSlowdown。entity_base.hpp、vehicle/minecart.hpp 与 minecart.cpp 统一首刻标志，运动后更新流体接触，旧版移动结束和行为刻末各在当前位置检查一次方块效果。grid_entities.hpp 同步轻量矿车的采样时序。调整 storage.cpp、world_entities.cpp、residency_persistence.cpp 及 storage_codec_benchmark.cpp 的首刻读写，保持 HasTicked 语义。
- entity_tests、fixed_grid_differential_test、entity_codec_tests、storage_tests 和 world_chunk_manager_tests 覆盖含水弯道、下一刻限速、炼药锅回收与存档。WSL2 GCC 13 Release -O3 jemalloc，最终完整 CTest 197/197。弯道用例按原版轨迹修正初始加载为四辆车和一颗金粒。
- 同机原版 26.1 裸端及 TUFF 各用独立含水投影副本，跳过展示框，触发第五层邻居更新，临时拉杆开机，无猪群、无手放 TNT 假人。前三辆矿车位置、速度、已占槽数和最后可见刻均逐刻一致。1,200 GT 内 60 路发射器每 8 GT 取样，9,000 对库存一致，报警灯均未亮。六层弹射活塞一致，但门底状态有差异。独立 132 GT 核查六个完整门洞，原版每门只开启一次，TUFF 每 6 GT 重开。此差异修复前已有，尚未定位原因。TUFF 关服仍有不支持持久化的实体，本次只验证在线行为。记录见 TickLab-Gold/Collection/Border/CartFix/CartFix.zip。

## 2026-12-25 发射器火焰弹与边境猪收集六层点门时序

- `b3b128c` 对照 26.1 FireChargeItem.asProjectile、ProjectileDispenseBehavior 和 Projectile.spawnProjectileUsingShoot。containers.cpp 保留构造时世界随机数消耗，再用速度 1 和散布 6.6666665 调用 shoot。projectile.cpp 对齐公共投射物的实体随机源和三角分布系数 0.0172275。containers_tests.cpp 覆盖首步速度、越过接触面与三轴确定性样本。WSL2 GCC 13 Release -O3 jemalloc，完整 CTest 197/197。仅火焰弹做了双端实机弹道对照，其他 shoot 调用方未逐个实机核查。
- 原投影不改，另存副本将六层侦测器改为侧读相同脚手架，通过独立的一档中继器延迟 2 GT。原版 26.1 裸端与修复后 TUFF 每种时序各跑 1,200 GT。原时序六门各只开一次、持续 3 GT。延时版每 6 GT 完整开启 1 GT，自上而下 190、190、189、189、188、188 次。两种时序下两端逐刻探针一致。各端延时前后六路点火触发信号均后移 2 GT，熔岩、活塞等其他探针不变，分流器损坏灯未亮。
- 测试副本省略展示框，刷新第五层并用临时旁路拉杆启动，无猪群、无手放 TNT 假人。TUFF 关服有 3 个区块未能卸载，仅核对在线行为。独立投影、改动坐标、逐刻 CSV 与日志见 TickLab-Gold/Collection/Border/FireFix/FireFix.zip。

## 2026-12-25 漏斗矿车吸取与货物散落、可选死亡清理及边境猪收集 perf

- `df4696a` 对照 26.1 MinecartHopper、HopperBlockEntity、AbstractMinecartContainer、VehicleEntity、Containers。minecart.cpp、containers.cpp/.hpp 修复向上吸取与近身回退、部分吸取及破车货物按方块位置拆分散落，车体物品仍在车辆位置掉落。living_entity.cpp/.hpp、world.hpp、server_main.cpp、toml_lite 与 effective_config 及 docs/server_guide.md 增加 simulation.immediate_mob_removal，默认关闭。启用后普通生物完成死亡事件、掉落与经验处理后立即结束死亡流程，死亡效果和粒子提前。玩家、末影龙和嘎枝除外。
- entity_tests、entity_event_and_synched_data_stage1_tests、server_config_cli_eula_test 覆盖吸取、散落、死亡流程及配置。WSL2 GCC 13.3 Release -O3 jemalloc，完整 CTest 197/197。单路喂料与已有原版裸端 26.1 的 470 GT 探针对照，矿车装载、发射器和回收漏斗探针一致，散落实体存在性 at_48 有 48 GT 差异。未验证所有掉落轨迹等价。
- i9-13980HX，真实 tuff_server --nogui，火焰弹延迟 2 GT 的六层投影测试副本，地狱每刻 180 只，主世界抢夺 III 数据包处死。预热 120 GT、计时 600 GT，停供 960 GT 另计。原实验包与合入版各一轮不采样和独立 perf。原实验包不采样 63.502 MSPT，合入版开启立即清理 67.000 MSPT。四轮均为 720 波共 129600 只到达，双维无残余猪灵，报警累计 0 GT，60 路发射器均有车。同版三次快照统计可重复，停供 960 GT 后库存黄金折金粒净增分别为 180534、178283，地面剩余 0、18。未验证无损，关服仍有三个区块无法卸载，未测重启。
- perf cpu-clock:u 997 Hz DWARF 16 KiB。原实验包与合入版计时窗主线程用户态样本 28020、29401，掉落物更新 22.96% / 23.21%，方块计划刻 20.12% / 20.20%。拆除漏斗监听占 5.59% / 5.71%，绝大部分位于侦测器更新链。未改监听或传送路径，未作多轮配对和逐刻尾延迟推断。报告与符号化栈、库存、脚本、日志见 TickLab-Gold/Collection/Border/PigFull/MergedPerf/PigPerf.zip。

## 2026-12-25 漏斗锁定保留监听及容器载具按槽位插入

- `ffd817e`、`1ef3404` 对照 26.1 LevelChunk、Lithium 0.24.7（f230894b）HopperBlockEntityMixin。containers.hpp/.cpp、block_updates.cpp、block_entity.cpp 区分无监听、仅自身和完整监听。漏斗仅切换 enabled 时保留绑定，改向、方块替换与卸载仍失效。首次锁定后能补齐输入输出及物品区段。audit_fixes_be_tests.cpp 覆盖连续脉冲、上游监听、换容器和冷却。第一版同时改了唤醒时序，停供 120 GT 后 6 个冷却、8 处库存不同，第二版恢复主动唤醒语义。修正后与 df4696a 三次主世界目标区快照对比，容器槽、漏斗冷却、散落物品种类件数和位置（0.01 格）一致。仅 P0 独立 perf 主线程用户态拆除监听占比由 5.707% 降至 1.576%，不推断墙钟收益。
- `b43a846` 根据 26.1 HopperBlockEntity.addItem/tryMoveInItem、DropperBlock、CrafterBlock 和 Lithium HopperHelper.tryMoveSingleItem 修改 src/world/entity/vehicle/boat.cpp 的 ContainerEntity::addItemToContainer，向矿车与运输船按槽号依次插入或合并。tests/entity_tests.cpp 覆盖五槽过滤、补栈后遇空、满槽拒收和部分转移。docs/simulation.md 记录两项行为。WSL2 GCC 13.3 Release -O3 jemalloc，三次完整 CTest 均 197/197。
- 真实 Minecraft 26.1、Fabric Loader 0.20.1、Lithium 0.24.7+mc26.1.2（无死亡模组）与 TUFF 独立副本，五组小场景共 31 次逐刻观察，修复后 CSV 完全一致。修复前连续推送、吸取与空槽优先三组有差异。未验证所有容器、侧面规则与更新顺序。
- 六层延迟 2 GT 边境猪投影，模拟与视距 3，180 只/GT，抢夺 III，立即移除。预热 120、计时 600、停供 960 GT。Fabric 整机用额外测试模组在 die 尾部推进僵尸猪灵最终死亡刻，退出实计 129600 只。TUFF 旧版、仅 P0、P0 加逐槽、Fabric + Lithium 单轮分别为 67.05、72.51、62.30、65.30 MSPT。各完成 720 波，无残余猪灵、报警 0 GT、60 路有车。后三者停供后库存黄金净增折金粒 178283、293919、291258。逐槽修复后双端地面黄金均为 0。每端只有一轮，未证明显著加速、无损收集或所有轨迹一致。TUFF 关服 3 个区块未卸载，未测重启。实测资料与模组见 TickLab-Gold/Collection/Border/PigFull/HopperP0/HopperP0.zip，原投影与存档不改。

## 2026-12-25 目标世界传送门查询和区块调度

- `d6e6a37` 对照 26.1 PoiManager.ensureLoadedAndValid、PortalForcer 的搜索范围和现有 ticket 生命周期，修改 world_chunk_manager.hpp、chunk_manager/{lifecycle,residency_persistence}.cpp、portal.cpp。每维度在世界模拟线程上记录最多 4096 个成功装入且没有下界传送门 POI 的搜索列，区块安装或 POI 变化时失效。存在传送门、读取失败或缺失的列后续仍会检查。世界生成继续异步运行，worldgen_scheduler.cpp 保留控制命令顺序，空队列首次入队且无活动处理者时通知工作线程。
- docs/simulation.md、portal_tests.cpp 与 worldgen_scheduler_tests.cpp 覆盖空列卸载、常规读取、建门破门重建、冷门回读、单工作线程多轮突发命令。WSL2、GCC 13.3、Release -O3、jemalloc，完整 CTest 197/197。未声称与原版所有 POI、票据及并发时序等价。
- 边境猪收集，原投影火焰弹延迟 2 GT，视距和模拟距离 3，地狱每刻 180 只，主世界抢夺 III，立即清除。各轮使用独立副本，预热 120 GT，计时 600 GT。无探针旧新新旧分别为 61.19、36.84、34.36、62.36 MSPT，均值 61.77 降至 35.60。只改世界端的单轮 37.62 MSPT。全进程缓冲请求 392612 降至 5610。独立 libc 探针每刻 pthread_cond_signal 调用约 1800 次降到 58 次。两次新版在线快照与第一轮旧版的目标区容器库存、冷却、物品和矿车一致，位置精度 0.01 格。第二轮旧版两个相邻漏斗间有一件 TNT 的差异。关服仍有三个区块未卸载，未做重启验证。复核包见 TickLab-Gold/Collection/Border/PigFull/PortalWorld/PortalWorld.zip。
- 另用不入库的 TUFF RAII 计时副本与 Java Agent，对比 Minecraft 26.1 + Fabric Loader 0.20.1 + Lithium 0.24.7+mc26.1.2 + 猪灵立即移除测试模组。两端各 2 轮，四轮各 52 个标记对齐。整刻主线程墙钟均值 37.16 / 63.05 MSPT，传送门处理 2.64 / 11.01，物品合并 0.95 / 6.67，物品移动 3.66 / 2.78。TUFF 以世界处理待传送批次为界，Fabric 计入每次 Entity.handlePortal；按最内层计时，含等待和 GC，不含后台线程 CPU。各端共 1200 刻中超过 50 ms 的分别为 54、1043 刻。分项与逐刻数据见 PortalWorld/Stages/Stages.zip。未把探针轮与无探针轮混用。

## 2026-12-25 物品移动与区块段碰撞候选复用

- 实现提交 `8cb17ebb91f6b47dc1cb7d7d144d18412ce73584`。参考 26.1 的 Entity.java 中 collectColliders、collideWithShapes 及 BlockCollisions.java 的扩展边界和角点判定。保持实体、世界边界、方块及 Y 优先、较大水平分量优先的裁剪顺序，沿用 1e-7 容差。未做真实 26.1 服务端逐刻差分。
- chunk_section.hpp、chunk_section.cpp、chunk_storage.cpp、residency_persistence.cpp 为区块段维护越界静态形状和移动活塞计数，覆盖单值、调色板、直接存储、共享和加载。在 world_entities.cpp 按相邻区段实际计数收窄外圈，读取状态前过滤三轴扩展角点。entity_base.cpp 中普通移动的三个轴共用扫掠候选，上台阶重新查询，超大范围仍逐轴裁剪以限制内存。轻量宿主不增加接口要求，见 docs/simulation.md。
- section_cache_tests.cpp 增加区段更新、导入、跨边界和 1080 组逐轴对照，piston_tests.cpp 覆盖被活塞推出并跨区段的栅栏。WSL2、GCC 13.3、Release -O3、jemalloc，分阶段回归及完整 CTest 197/197。
- 六层双维度边境猪收集，延迟 2 GT 的投影副本，视距与模拟距离 3，抢夺 III、死亡立即清除，每刻 180 只，预热 120 GT、计时 600 GT。与 d6e6a37 基线无探针旧新新旧为 37.22、33.57、34.41、38.02 MSPT，均值 37.62 降至 33.99。独立计时探针各两轮，物品每刻移动 2303.645 次，collide 从 3.272 降至 1.478 MSPT，含 collide 的物品移动从 3.820 降至 1.997 MSPT。独立计数每次移动主扫描格位 88.59 降至 20.67，三轴角点 19.52 降至 0，未触发超大扫掠回退。旧计数不含额外微位移判空，两端均不含脚下中心格预检。
- 十轮每轮六层各到达 21600 只，共 129600，无报警或错层。主世界 r.0.0 的 1761 个地面物品实体和 510 辆矿车坐标、速度及物品栈一致，净存入 231084、地面 65162 金粒当量。20111 条容器记录中，cpNew1 和 cpProbeNew2 的 (25,119,63)、(25,119,64) 漏斗与首轮旧版相差一件 TNT 的分布，合计 418、冷却 7/3 不变。旧计时探针相同哈希的历史 movT1、movT2 也有两种分布，成因未确定。在线保存后比对，关服均有 unsaved=3，未验证重启。复核包见 TickLab-Gold/Collection/Border/PigFull/PortalWorld/CollisionP0/CollisionP0.zip。

## 2026-12-25 合成器配方缓存与相邻漏斗监听

- 以 8cb17eb / 2301844 碰撞版为基线。d792effa4b08b5548bd4f46d3c5df7713bf057c1 参考 26.1 RecipeCache.java、CraftingContainer.java 和 CrafterBlock.java，在 include/tuff/world/item/recipe.hpp、src/world/item/recipe.cpp 和 src/world/block/entity/containers.cpp 增加 10 项配方选择缓存。按配方表代次、裁剪后的格子形状、物品及组件匹配，记忆普通失配，重新生成结果，地图扩展检查外部数据，修复每次验证数量。不改变轻量宿主接口。
- a8f9856c0cfa1f30dd35ddca5abb77b98c3eda9f 在 src/world/level/block_updates.cpp、chunk_storage.cpp 和 internal.hpp 保留同类同朝向同库存实例的合成器、投掷器、发射器脉冲监听，沿用原有唤醒与冷却跳过。容器替换、旋转、活塞移动、区块临时卸载和恢复仍使相关监听失效。
- docs/simulation.md、tests/recipe_tests.cpp、tests/audit_fixes_be_tests.cpp 覆盖重载、动态匹配、组件、跨区块库存和空间监听等。WSL2、GCC 13.3、Release -O3、jemalloc，先完成缓存版专项 4/4、全量 CTest 197/197 及单独测量，再实施监听优化，专项 6/6、全量 197/197。
- 六层双维度边境猪收集投影副本，延迟 2 GT 火焰弹、抢夺 III、死亡立即清除、视距和模拟距离 3、180 只/GT，预热 120 GT、计时 600 GT。五组无探针均值 33.380 → 32.481 → 31.790 MSPT。首组三版之间隔有开发和诊断，之后按 CBA、ABC、CBA、ABC 交替，后四组均值为 33.182 → 32.291 → 31.242。
- 每版另测一轮独立探针。配方候选 176322.94 降至 22.42 次/GT，含空网格命中率 99.973%。监听拆除和完整重建从 1165.18、1163.925 次/GT 均降至 0。计时 600 GT 内锁定状态多 98 次空转，未锁定少 6 次，逐刻汇总的成功传输、推、拉和合成数量相同。
- 18 轮每轮到达 129600 只，无报警，510 辆漏斗矿车和 1761 个物品实体位置、速度、物品栈一致，净存入 231084、地面 65162 金粒当量。20111 条库存记录中 4 轮有 (25,119,63) 与 (25,119,64) 分配一件 TNT 的差异，合计 418、冷却 7/3 不变。相同基线哈希历史已有两种分布，成因未查明。在线保存后核对，关服均有 unsaved=3，未验证重启或独立原版逐刻等价。复核包 TickLab-Gold/Collection/Border/PigFull/PortalWorld/CrafterHopper/CrafterHopper.zip 解压后复算八张表，哈希均一致。

## 2026-12-25 TickLab F8 六层双维度猪人塔

- TUFF 提交 71ffa98，网站提交 b45136f。将远距玩家、无死亡立即清除的六层猪人塔单列为 F8。复用同机四端各一轮的服务端日志、计分板与在线存档核对结果。使用 a8f9856、Lithium 0.24.7、Calcite fb3ffea、Horizon 4d72ee1，180 只/刻，预热 120 刻后计时 600 刻。
- 更新 docs/benchmark.md。docs/ticklab 下新增 f8.md、f8.py、f8_world.py、f8_results.py、f8-runs.csv、f8-segments.csv 和 pig-farm.svg，扩展 render.py 导出网站数据。网站 index.html、app.js、styles.css 和 data 下的三份 F8 数据提供中英文图表与下载。
- 同源码 WSL 增量构建及完整 CTest 197/197 通过，25.58 秒。四端实测数据包和新脚本输出逐文件一致，区域文件与实测模板逐字节一致。核对 50 段与全程、工作量、文档表格、八张 SVG 和本地链接，三组错误输入均被拒绝。Chrome 1280 和 360 像素下中英文分类、分段、公开直达链接和下载均通过，线上 CSV、JS 与导出内容一致。
- 本次未改引擎、未重跑四端、未分发存档和投影。保留旧模板导入时多出的 925 个方块。版本、经验球、矿车与 TNT 终态有差异，未拆分其耗时，未测逐刻延迟或重启持久化。

## 投掷物发射与归属查询（9956d3e2d93cdeef18cdd75e096fd0b45d7775c1）

- 按 26.1 Projectile.java、EntityReference.java、ThrowableItemProjectile.java、AbstractArrow.java、ThrownEnderpearl.java 和对应物品 use 方法调整手投位置、速度继承、经验瓶角度、药水及经验瓶声音。用弱引用和世界 UUID 索引解析归属，避免复用旧 ID 及每刻遍历实体。保留死亡玩家的珍珠规则和续票判断。
- 改动文件为 include/tuff/world/entity/entity_section_manager.hpp、include/tuff/world/entity/projectile/projectile.hpp、include/tuff/world/item/item_use.hpp、src/world/entity/entity_section_manager.cpp、src/world/entity/projectile/projectile.cpp、src/world/item/item_combat_use.cpp、src/world/item/item_use.cpp、tests/batch6_world_gameplay_test.cpp、tests/item_behaviors_tests.cpp。
- WSL Release O2 + jemalloc，开启 TUFF_BUILD_TESTS 和 TUFF_FAST_TEST_COMPILE，完整 CTest 197/197 通过（32.83 秒）。覆盖地面及空中投掷、物品声音、ID 复用、UUID 恢复、维度摘除及死亡规则。
- 未运行真实 26.1 服务端差分或性能测量。UUID 查询仅限传入世界，死亡玩家回退依赖仍存活的对象引用，未实现全服玩家列表及跨维度自动解析。

## 跨维度投掷物归属与珍珠死亡回退（99b74650f509d6c51784169fff33b1636f463cd8）

- 对照 26.1 EntityReference.java、Projectile.java、ThrownEnderpearl.java。世界内 UUID 查询失败时查同一服务端的其他维度，珍珠死亡规则可查未断开的会话并按主人世界判定。跨维命中通过玩家会话或模拟实体迁移，避免传送门加载票。
- 修改 include/tuff/world/level/portal.hpp、include/tuff/world/level/world_observers.hpp、src/network/server_main.cpp、src/world/entity/projectile/projectile.cpp、src/world/level/server_worlds.cpp、tests/end_portal_and_gateway_tests.cpp、tests/player_protocol_tests.cpp。
- WSL Release O2、jemalloc、TUFF_FAST_TEST_COMPILE，完整 CTest 197/197（50.60 秒）。覆盖 UUID 恢复、断线和死亡回退、wonGame、跨维玩家伤害、速度、切维包、ID 与区块视图票。
- 回退用模拟在线查询，协议测试使用进程内 Session，未跑外部客户端或真实 26.1 差分。独立 World 无服务端时只回退到同世界留存的死亡玩家。未测性能。

## 末影龙生成、追踪与飞行（0abb748ec921dc74617fdb6a421eb148b399f32f）

- 对照 Java 26.1 ChunkMap、ServerGamePacketListenerImpl、EnderDragonFight、EnderDragon、DragonLandingApproachPhase 与 DragonHoldingPatternPhase。部件保留空间查询和攻击判定，排除独立网络追踪。修正生成朝向、事件生成原因、水晶决定的寻路范围、同节点终点和祭坛选人。
- 文件 src/network/session.cpp、src/network/session_tracking.cpp、src/world/entity/mob/ender_dragon.cpp、src/world/level/end_dragon_fight.cpp、tests/ender_dragon_tests.cpp、tests/player_protocol_tests.cpp。
- WSL Release O2 + jemalloc，完整 CTest 197/197 通过（57.26 秒）。进程内 Session 775 实验中每龙从 9 个生成包降至 1 个，覆盖远近攻击。零颗和一颗水晶各运行 1200 tick，验证外圈可达性。无外部客户端渲染或原版逐刻差分。独立 worktree 验证，未合入并行工作目录。


## 漏斗矿车从大箱子吸取时的比较器通知

- 在 a6d9a72 上修改 src/world/entity/vehicle/minecart.cpp 和 tests/containers_tests.cpp。按 26.1 的 MinecartHopper、HopperBlockEntity.tryTakeInItemFromSlot、BaseContainerBlockEntity 和 CompoundContainer.setChanged 对齐。即使矿车满载也尝试从箱子取物，取出时通知该半箱，成功后通知整个容器，失败回填单件时再通知取物侧。保留其他容器的满载提前返回。
- 原版 26.1 独立服务端两轮各 12 组，矿车运行一刻后禁用，连续六刻读取左右比较器 OutputSignal，核对两侧槽 0 与矿车五槽。两轮原版数据一致，TUFF 和 TuffViewer 的动态 litematicWorld 均匹配。回归覆盖空箱、满载、部分填充、物品不兼容、单双侧库存、遮挡和成功取走最后一件。
- 复用 a6d9a72 的独立 WSL Release 构建副本，完整 CTest 197/197 通过。TuffViewer 的投影测试 4/4 通过。未核对内部通知次数、其他容器或运行中的大型投影。未推送。

## 玩家疾跑、游泳和配方书自动选材

- 对照 26.1 ServerGamePacketListenerImpl、Entity、Player 和 Inventory。修改 session.cpp 的疾跑包处理、entity_base_tick.hpp 及 Entity 和 ServerPlayer 的游泳入口、session_progression.cpp 的选材检查，补充 batch4_net_chat_auth、batch5_weapons_leash 和 batch6_progression_live 测试。
- 独立 WSL GCC/Ninja 构建 tuff_server（-O0，测试开启断言）。玩家协议、物理、实体、骑乘、配方、配方书及 batch3_features 等定向 CTest 10/10 通过。未做完整 CTest、原版实机差分或 P1 修复，未提交。

## 末影珍珠传送与末地门区块同步

- 对照 26.1 ThrownEnderpearl、Relative、ClientboundLevelChunkPacketData.BlockEntityInfo 与 LevelChunk.replaceWithPacketData。修改 player.hpp、projectile.cpp、session.hpp、session.cpp、session_gameplay_and_peers.cpp 和 player_protocol_tests.cpp。命中后通过回调发送位置并保留相对旋转和速度，等待有效确认。WSL 构建和 player_protocol、entity_stage2 通过。
- chunk_storage.cpp 在完整区块中保留空标签方块实体。block_entity_tests.cpp 覆盖末地门完整包解码、箱子空标签及增量更新。独立 WSL 构建 tuff_server，block_entity、block_entity_registry、player_protocol 通过。3×3 探针整区块方块实体数由 0 恢复为 9。未做客户端画面验证或全量 CTest，未提交。


## 普通漏斗从箱子吸取的比较器通知和休眠

- 以 a6d9a72 和上轮矿车修复为基线，对照 Java 26.1 HopperBlockEntity.tryMoveItems、tryTakeInItemFromSlot、BaseContainerBlockEntity 和 CompoundContainer。修改 hopper_core.hpp、container_world_traits.hpp、containers.hpp / .cpp、block_updates.cpp、internal.hpp、chunk_storage.cpp 及 containers_tests.cpp、standalone_transfers_test.cpp。先输出再检查满载。取出时通知取物侧，插入成功通知完整容器，失败时只在回填单件时再通知取物侧。
- 参考 Lithium 的比较器休眠条件。有物品的参与半箱在水平轴向一至两格内存在比较器时，失败拉取后继续运行。此判定保守覆盖中间方块和朝向变化。新放置或重新加载比较器时，通过箱子已有的监听唤醒漏斗。未实现失败尝试的更新模式缓存。
- 本机原版 26.1 服务端在独立存档运行，普通漏斗 12 组各 6 GT，之前 7 组信号不一致，修复后双侧信号和最终库存均一致。再做 2 组延后放置、遮挡与解除遮挡，各 11 GT 输出一致，拆除比较器后两端恢复休眠。WSL 独立构建 CTest 197/197。TuffViewer 的 litematicWorld 使用构建目录中的共享头文件补丁，4/4 通过，本地新内核直连和实时预览冒烟通过。未对照原版内部回调次数或测量性能，未推送。

## 合并回归与提交记录

- `f90ab81` 普通漏斗与漏斗矿车从箱子抽取时的比较器更新与唤醒。范围含 hopper_core、containers、minecart、区块加载与相应测试。26.1 依据和实测见上文，未增加比较器位置缓存。
- `b2859a2` 对照 26.1 SimpleBlockFeature、MushroomBlock 等放置和存活条件，调整 levelgen/feature、feature_extra、tree_feature、命令适配器及 batch3_features 测试。
- `4622586` 对照 26.1 Player、DamageSource、FallingBlockEntity 和 ClientboundLevelChunkPacketData 等行为，合并实体伤害与同步、玩家移动、配方书、跨维度与区块方块实体信息等变更，范围见该提交的文件清单。
- WSL 隔离副本 GCC Release -O3、jemalloc、Ninja，补齐本地 26.1 数据表后完整 CTest 197/197 通过（31.22 s）。本次合并回归未对所有功能逐一进行真实原版服务端差分。

## 26.1 方块差分回归与探测铁轨检查

- 本地代码提交 `bfd4621`。依据 BlockDataAccessor.setData 与 BlockEntity.setChanged，在 scoreboard_and_data_commands.cpp 写回方块实体后通知比较器，区分容器已有的 setChanged 与非容器。RailState.place 对应 rail_core.hpp 的默认方向后移。BucketItem.emptyContents 对应 dispenser_core.hpp 的含水容器放桶成功判定，保留原有流体调度条件。
- 新增 command_tests、redstone_components_tests、containers_tests 的运行时断言。WSL Release -O3、jemalloc 全量 CTest 197/197 通过。重新执行原差分探针，对照先前 26.1 服务端同布局记录。箱子、木桶、漏斗信号 1/1/3，四类铁轨保持水平，发射已含水半砖留下空桶。Viewer 另仓用相同内核，投影没有命令系统，验证实际编辑入口。投影 4/4 通过，MinGW 实时预览通过。
- 探测铁轨为检查项。新建 26.1 服务端世界与 World 比较空矿车入轨、装货、移走，漏斗/箱子两种车各测直读、隔石头读，20 个时点共 80 个读数一致。投影世界静止装货后的周期通知缺失，独立探针补发通知后匹配。本次未修改这条探测铁轨通知路径，未扩展至其他审查项。

## 26.1 载具交互、村民召唤、海龟蛋和动态寻路

- 本地代码提交 `1515372`。参考各载具 interact、Villager、IronGolem、RemoveBlockGoal、ServerLevel 和 PathNavigation。改动 network/session 与 session_gameplay_and_peers、mob 下 golems/villager/monster/nether_mobs 和新增的 zombie_turtle_egg_goal，接入 entity_section_manager、chunk_storage、block_updates 的导航通知，校正 walk_node_evaluator 顺序和 living_entity 输入时机。
- todo_net_world_spawn、villager_ai、nether_mobs、pathfinder 增加行为回归。WSL GCC Release -O3、jemalloc 全量 CTest 197/197。真实 26.1 协议、生成和导航实测条件及差异见 docs/entities.md。没有验证图形客户端、全 AI 等价或性能。
- 投影世界单独提交于 TuffViewer `46fba4e`，MinGW CTest 4/4 和 Vulkan live_smoke 通过。仅有本轮所需的载具编辑、召唤、破蛋和地面寻路，未移入完整 World。匹配原版玻璃隔间后第 111 刻仍提前清空海龟蛋。

## 26.1 生物 AI A–D 的 14 项 P0

- 本地代码提交 `60056b4`，起点 `8b59107`。对照 Java Sensor、TargetingConditions、NeutralMob、HarvestFarmland、WorkAtComposter、UseBonemeal、GoAndGiveItemsToTarget、Guardian、ElderGuardian、Zombie、Drowned、IronGolem、PiglinAi、Raider 和服务端实体标签。
- 改动 include 与 src 的 world/entity 下 ai/brain、ai/goal、mob 及对应测试。逐项变更与回归见 [实体说明](../docs/entities.md#261-生物-ai-的-14-项-p0-回归)。WSL GCC 13.3 Release、jemalloc 全量 CTest 197/197，9 组重复各 5 次通过。896 个构建输入路径与主仓归一换行后相符。
- 新建原版世界验证守卫者、僵尸、史莱姆场景和悦灵。A/B 复用旧 Java 日志并重跑 TUFF。未验证全部生物的真实服务端差分。游泳轨迹、自然回拾和全局愤怒仍有差异，未展开 P1/P2、投影世界或性能测试。未推送。

## 26.1 守卫者复核与生物 AI A–D 的 P1

- 代码 `35837bc`，基线 `5670d22`。依据 Guardian、Mth、LevelReader、NeutralMob、TargetGoal、FlyNodeEvaluator、Zombie、Shulker、HoglinAi、Raider 等 26.1 源码及官方运行样本。修改实体控制、导航、目标、容器行为、蛛网、射线、袭击生成及对应回归。完整清单见 [逐项记录](../docs/mob-ai-p1.md)。
- WSL GCC 13.3 Release -O3、jemalloc 增量构建，CTest 198/198。守卫者受控 44 GT 与原版位置速度逐刻一致，双端验证求援、入队和疣猪兽攻击间隔。未验证全部自然轨迹与首次攻击时刻，未展开 P2、Viewer、Windows 或性能测试。

## 26.1 生物 AI A–D 的 P2 与浮点语义审查

- 基线 `81a24cf`，代码 `4487ec3`。按 NearestAttackableTargetGoal、Creeper、EnderMan、Endermite、Ghast、Raid 处理 A06、C12、C14、C15、D09、D14。变更目标、四个生物实现文件和袭击计时，新增 mob_ai_p2 测试与 CMake 登记，扩展 illagers_and_raid。
- WSL GCC 13.3 Release -O3、jemalloc。定向 9/9，全套 CTest 199/199。双端实测僵尸选村民与末影螨细雪，其他四项为源码与 C++ 回归。独立探针和双端掉落物单步见[修复及浮点清单](../docs/mob-ai-p2.md)。未修复浮点审查项，未测 Viewer、Windows、性能或全生物长期轨迹，未推送。

## 26.1 实体移动和 AI 精度修复

- 基线 `a9d54ff`，`8064c7a` 修改碰撞、移动与物品内核、两种宿主和独立用例。`710f8a4` 修改移动控制器、飞行与流体衰减、跳跃、投物、寻路预算和 CMake，新增 entity_precision。依据 Entity、Mth、ItemEntity、LivingEntity、MoveControl、Ghast、Allay、PathNavigation 和 PathFinder，详见 [F01–F11 记录](../docs/mob-ai-p2.md)。
- WSL GCC 13.3 Release -O3、jemalloc，定向 9/9，全套 CTest 200/200。新建世界清空默认平台后双端复测 F01–F05、A06 和 C15。旧 F03 服务端结果存在方块挤出干扰，已更正。16,640 组方向的地面偏航、飞行偏航和俯仰与 Java 公式逐项相同。未测 Windows、Viewer、MSPT 或长期自然轨迹。未推送。

## 完整世界与投影世界共享被动物理

- 基线 `ca602c5`，实现 `3acd626`。依据 26.1 ItemEntity.tick、LivingEntity.aiStep/travel、Entity.collide、Attributes、IronGolem 和 AbstractHorse。新增 simulation/living_motion.hpp，修改 simulation/{grid_entities,simple_entity_kernels}.hpp、living_entity.cpp、item/item_entity.cpp、docs/entities.md 和 tests/{entity_precision_tests,standalone_simple_entities_test}.cpp。共享生物移动系数与碰撞后速度计算，流体阈值由物品内核判断，网格复用移动前的流体采样。
- TuffViewer feature/litematic-world `149d4a3` 接入相同内核，恢复按属性跨步，默认关掉自主行为。原投影农场控制器可显式开启。WSL GCC 13.3 Release -O3、jemalloc 定向 3/3、完整 CTest 200/200。Windows MinGW 查看器与 CLI 编译通过，投影 CTest 4/4，live_smoke 通过。石头、冰、水和岩浆的速度与台阶场景使用两端相同初态和断言，另测物品浮力、属性导入与关停自动行为。
- 未新增 Brain、完整效果或装备属性修饰符。未做本轮原版服务端差分、长期轨迹或性能测试。两仓库均只在本地提交。

## TickLab E6 同点堆积

- 基线 `4b08a86`，实现与归档 `14a585b`。依据 26.1 ItemEntity.tick、isMergable、areMergable，新增 docs/ticklab/e6.py、e6.md、e6-runs.csv、e6-pulses.csv 和 e6.svg，更新 docs/benchmark.md、docs/ticklab/render.py。未修改引擎。
- WSL2 复用四端专用服务端，2,048 个同点石头实体，每个 63 件。两组反序各五轮，按每组末两轮等权汇总。四端全部通过前后检查及八份末轮存档复核。另测 120 个三刻区间，未提供单刻峰值。两种游戏版本、进程预热及机器负载限制比较。详见 [E6](../docs/ticklab/e6.md)。
- 增量构建无需重编，完整 CTest 200/200，验证数据包生成、图表重建和归档离线复算。仅本地提交。

## E6 掉落物合并检查

- 基线 `e3d7511`，实现 `7745533`。依据 26.1 `ItemEntity.java:205–259`，在 `src/world/entity/item/item_entity.cpp` 和 `include/tuff/simulation/grid_entities.hpp` 去掉同一候选的重复资格检查，`simple_entity_kernels.hpp` 复用候选上限，先判容量再比较组件。未跨候选缓存数量，未改变空间遍历。同步 `docs/entities.md`。
- `tests/entity_tests.cpp` 的五组新增场景在旧版和新版均通过，覆盖 30+20+20、等量方向、组件不同、容量失败、拾取与年龄限制、自定义上限及部分转移。`tests/standalone_simple_entities_test.cpp` 检查超容量不比较组件。WSL2 GCC 13.3 Release 增量构建，定向 5/5，全量 CTest 200/200。此次未跑 Java 服务端差分。
- 同机交替顺序 AB、BA、AB、BA，每进程五轮取末两轮，每轮 GT 160–800 计 640 GT。E6 2048×63 同点石头从 1.731 降至 1.386 MSPT（−19.9%）。另测每版 60 个三刻区间，合并窗口中位数 48.58 → 34.64 ms，不能据此推断单刻峰值。12 个进程的末轮存档实体状态（忽略 UUID）和场景区块一致，外围部分生成进度、天空光与时间字段有差异。仅验证这一负载，未改动四端历史基准。

## E6 掉落物区段索引

- 基线 `21932f1`，实现 `379aef4`。参考 Lithium 0.24.7 的 ItemEntityList，遵守 26.1 `ItemEntity.java:205–259` 的合并顺序和上限。修改 `entity_spatial_index.hpp` 的可选宿主数据、`entity_section_manager.hpp/.cpp` 的完整世界索引、`item_entity.cpp` 的候选查询和同步、`allay.cpp` 与 `minecart.cpp` 的部分拾取同步。更新 `docs/entities.md` 和 `tests/entity_tests.cpp`。轻量宿主没有增加该索引。
- 旧版库与新版均通过相同的扩展 entity 回归，覆盖非密集和密集区段、矿车部分拾取、换种类、多字位图、跨段与保序压缩、自定义 98 上限连续部分转移。WSL2 GCC 13.3 Release 增量构建，新版全套 CTest 200/200。没有重跑 Java 服务端差分。
- 2048×63 E6 实际服务器交替四对，五轮取末两轮，1.493 → 0.564 MSPT，降低 62.2%。独立诊断每版 60 个三刻合并窗口，中位数 36.41 → 1.72 ms。控制台标记受调度影响，不能推断单刻峰值。12 个末轮完整存档的实体状态（忽略 UUID）、原点区块及 168 个完整区块（忽略时间和天空光）校验通过。没有测混合大量不同种类的额外索引内存和普通场景的性能。

## 优化控制宏与掉落物合并索引

- 基线 `bd38e84`，实现 `7eed6be`。在 CMakeLists.txt 和 cmake/optimization_controls.hpp.in 增加默认开启的 `TUFF_OPT_ITEM_MERGE_INDEX`。在 entity_section_manager.hpp/.cpp、item_entity.cpp 按构建配置控制索引存储和维护。关闭时按区段物品位图枚举，合并规则沿用 26.1 ItemEntity.java 第 205–259 行。新增 docs/optimization-controls.md，在 README.md 和 docs/entities.md 链接。
- tests/entity_tests.cpp 增加候选数断言。WSL2 GCC 13.3 Release 实测同一目录 ON → OFF → ON。两种配置的完整 CTest 均为 200/200，11 堆大物品中有一堆改小后，开启版候选数 0 → 1，关闭版 11 → 11。关闭版服务端无索引或 syncItem 符号。重新开启后 entity 通过，服务端与变更前的索引版逐字节一致。
- 两版各启动一次 tuff_server 运行 E6 烟测，副本存档均保留 2048 个实体和 129024 件石头。未重做多轮性能比较、Windows 构建或真实 Java 端差分。


## 插件与 Mod 设计讨论

- 基线 `f660713`，方案提交 `0cee231`。在独立分支 `feat/plugins-and-mods` 增加 docs/plugins-and-mods-plan.md、docs/dynamic-plugins.md，更新 PLAN.md 与 docs/README.md 入口。插件动态加载由可选 Mod 承担。未实施加载器、注入工具或 JAR 兼容。
- 参考 Paper 插件与事件文档、Mixin 回调及调用包装文档，核对 TUFF 的 Session::tryDestroyBlock、WorldObservers、PrimedTnt::tick 和掉落物合并路径。文档本地链接与锚点检查通过。复用 WSL2 Release 构建，对照 908 份源码、测试和构建输入一致，构建及 CTest 200/200 通过，仅验证引擎基线。未运行任何插件。


## 编译期 Mixin 语法与实现计划

- 设计提交 `ec888a5`，新建 docs/mixin-syntax.md 和 docs/mixin-implementation.md，同步 PLAN.md、docs/README.md、插件及扩展总计划。插件语言确定为 C++，加载器仍由可选 Mod 提供。仅设计，不包含引擎修改或已可用的 Mixin 工具。
- 阅读 SpongePowered/Mixin 0.8.7 和 MixinExtras 0.5.5 的注入、组合与冲突实现。用本机 clang-query 对 ItemEntity 的区段合并查询得到 1 个匹配，检查 TNT 局部类与 Session 破坏逻辑的 AST。Windows Clang 19 低于本机 STL 要求，仅诊断时跳过版本检查，未验证生产工具链、改写、编译或运行生成代码。
- 检查本地链接和锚点、清单 TOML 及上游固定修订源码引用。复用已核对的 WSL2 Release 构建，Ninja 无需重编，基线 CTest 200/200。

## 编译期 Mixin 生产工具链单点初验

- 本地提交 `bd9d948`，基线 `60b2ada`。新增 tools/mixin-pilot/{wrap.cpp,probe.py} 和 docs/mixin-pilot.md，更新文档索引与构建计划。按 ItemEntity::mergeWithNeighbours 中的完整区段合并查询验证两层同步包装，不改引擎和正常构建。
- LibTooling 18.1.3 针对 Linux 与 Windows GNU 目标复验绑定，换行归一后生成结果相同。五个负例全部拒绝。WSL2 GCC 13.3 Release 带探针全量构建与 CTest 200/200。E6 原始及变换后各一轮，五处计数均 40,960、乱序 0，排除 UUID 后 2,048 个实体存档逐条相同。还原重链后服务器哈希与基线相同。
- Windows Clang 19.1.7 GNU 目标语法检查和 MinGW GCC 15.2 Release 对象编译通过，两端复核了真实 GCC PCH。未验证 Windows 整服、Java 差分、通用加载器和性能。复核材料 TUFF-Mixin-pilot-60b2ada.zip 留在本机。

## 通用 Mixin 只读规划器首版

- 本地提交 `423c394`，基线 `39b8631`，实现 tools/mixin 下的 Clang 18 扫描器、SDK 标记、清单与声明解析、目标选择、拓扑排序、组合与冲突检测、示例和测试。同步 PLAN.md、docs/README.md、mixin-syntax.md、mixin-implementation.md，新增 docs/mixin-plan.md。普通 TUFF 工程无新增依赖。
- WSL2 GCC 13.3 Release 实际编译数据库验证。ItemEntity 第 303 行双包装颠倒输入后报告相同；重定向冲突 MX301 报双方来源；PrimedTnt::tick 不跨入局部类，按预期 MX102。Session::tryDestroyBlock 定位到第 533 行和 6 个返回。五个示例头在普通模式用 GCC 编译通过。
- 独立工具 11 组测试通过，未注入 TUFF 全量构建及 CTest 200/200，服务端与原基线逐字节相同。只做指定文件集合的静态计划，未接入通用写入、Windows 编译数据库、运行时加载或 Java 差分。复核材料 TUFF-Mixin-plan-39b8631.zip 留在本机。

## 编译期 Mixin 写入、提前退出和双 Mod 构建

- 实现提交 `146a6b7`。CMakeLists.txt、tools/mixin 下的生成器与 SDK、扫描和校验、构建入口、测试、苹果和钻石块保护示例，及 PLAN.md、docs 中的使用说明。以 Session::tryDestroyBlock 的原始返回与 isBeehive 声明为选择点，不改原始引擎 .cpp。
- Linux GCC 13.3 Release 两个 Mod 同时启用，静态 6+1 处，服务端 SHA-256 为 `7fa8cd41c7cbeaf4b99d562cf23a33438f4882162cea96b34ebe806dcc9fa78f`。完整构建、CTest 201/201。苹果单独构建已用两名协议客户端对照纯版，双 Mod 实服启动后由用户试用。未单独自动验证钻石块取消路径、Windows 或 Java 差分。
- 复核现有 mod.toml、生成报告和 --version。新增 docs/mod-metadata.md 提案与索引，未变更元信息解析、查询或运行时代码。

## 服务端内嵌 Mod 清单与开发指南

- 主提交 `b75e449`。根据已复验的 Mixin 计划生成服务端只读表与 JSON，提供 compiledMods()、--list-mods 以及 --list-mods --json，保留 --version 与无 Mod 构建。涉及 CMakeLists.txt、tools/mixin 的生成与测试、include/tuff/server、src/server、src/network/server_main.cpp、tests/server_config_cli_eula_test.cpp、README 和 docs 下的开发指南与元信息说明。
- WSL2 Ubuntu 24.04、GCC 13.3、Release。纯版、单独苹果、单独钻石保护、双 Mod 及文档 mining_log 示例均复制到临时目录执行两种查询，校验静态清单、伪造外部文件无效及无开服副作用。仅改版本重编一个清单对象再重链，恢复后文件逐字节一致。双 Mod 全量构建，CTest 202/202。独立测试服务器启动摘要 f8c0f538c63a，协议 775 苹果测试通过，未替换用户正在运行的测试服。
- 未验证 Windows、Java 差分或动态插件。清单摘要仅覆盖公开字段，不代表完整代码或二进制哈希。作者清单仍使用 v1，未开放 v2 设计字段。

## 手动丢弃拾取延时与 ItemEntity 对照

- 本地提交 `d35b5aa`。原版 LivingEntity.java:3368、ItemEntity.java:119,330、ServerGamePacketListenerImpl.java:1280,1996。Session、session_world_interaction、session_gameplay_and_peers 及五个菜单实现统一走玩家抛出，保留普通掉落延时。新增 batch1_gameplay_fixes、station_menus_stage1 回归和 [掉落物对照](../docs/item-entity-parity.md)。
- WSL2 GCC Release 纯版 CTest 201/201，苹果和钻石保护双 Mod 202/202。临时世界协议 775 Q 键实测，旧纯版 1766057c4e52 初始 10 GT，修复纯版 3c4f5b2e125f 与 26.1 原版服务端 98ab064389a8 初始 40 GT，Age=39 时 1 GT，再贴近推进一刻背包恢复 4 个。未替换现有测试服。
- 未跑 Windows、所有菜单的 Java 差分或固定随机轨迹回放。其他差异仅记录，未改掉落物物理、合堆、漏斗或投射物。

## 掉落物传送、拾取与进度对齐

- 提交 `5f36455`。修改 world/entity（ItemEntity、LivingEntity、ServerPlayer、Mob 与各生物拾取入口）、world/level（传送与进度）、network（会话、统计、运行服）和 commands（传送、在线进度与选择器）。Java 26.1 依据包括 ItemEntity.java:56–76,330–367、Inventory.java:224–290、Player.java:458–461、Entity.java:1933–1939、FishingHook.java:269、LivingEntity.java:3242–3247、ServerPlayer.java:1489,1989,2085。详见 [掉落物对照](../docs/item-entity-parity.md)。
- WSL2 GCC Release、jemalloc、合堆索引开启、苹果与钻石保护 Mod，完整构建及 CTest 202/202。新增 portal、entity_stage2、batch1_gameplay_fixes、entity_data_scoreboard_commands 回归。用 26.1 原版与 TUFF 独立测试服核对冻结传送合堆、满包部分装入、创造消耗余量、悦灵投掷者、在线进度命令与 Q 键统计。两端各 7 项命令断言通过。日志在 WSL ~/tmp/tuff-mx-pilot-60b2ada/last-{java,tuff}.log 和 parity-ctest.log。
- 未替换运行中服务器。跨维度、鱼钩与箭、船上拾取、槽顺序及猪灵捡金等仅做 C++ 回归。未测自然寻路、Windows、无索引版本和性能，未扩展右键直接交易进度或全部数据包谓词。

## 活塞回缩后矿车旁放置与双漏斗吸取

- 本地提交 `380929b`，基线 `cb85d5e`。Java 26.1 依据为 PistonMovingBlockEntity.java 121–198、258–269，Entity.java 1149–1179，BlockCollisions.java 95–105，Shapes.java 156–185，IndirectMerger.java 36–52，EntityGetter.java 33–48，BlockItem.java 132–135，HopperBlockEntity.java 218–241、369–400。
- include/tuff/simulation/collision_kernel.hpp、src/world/entity/world_entities.cpp 和 src/network/session_world_interaction.cpp 对放置与非完整形状的扫掠候选比较相对面，按 1e-7 合并边界。完整方块移动仍走严格相交。保留区段过滤、一次收集多轴复用、长距离按轴遍历及实体搜索。没有改矿车尺寸、活塞修正位移、漏斗监听和吸取。
- tests/batch6_session_sync_test.cpp、tests/entity_core_tests.cpp、tests/standalone_collision_test.cpp 覆盖按钮回缩、放置、越界、双漏斗与蜂箱对照、正负轴和轻量宿主。WSL2 GCC Release、jemalloc、苹果和钻石保护两个 Mod 构建，7 处 Mixin 校验通过，完整 CTest 202/202。修复前放置回归可重现失败。
- 独立协议 775 客户端对照原版和修复版，矿车旁放置通过，真实越界约 0.001 格时拒绝。预置灵魂沙与蜂箱分别停在 X=6.510000009536743 和 6.509999990463257。16 件石头分别分为 8+8、16+0。旧 TUFF 两组均 16+0。固定矿车位置交叉验证了两端的蜂箱和灵魂沙。日志在 WSL ~/tmp/tuff-mx-pilot-60b2ada/cart-fix-{cart,hopper,bee}.log、hopper-{item,bee}-java.log、hopper-{soul_sand,beehive}-trace2.log、cart-ctest.log。
- sweep_bench.cpp 直接调用 World::collectCollisionBoxes，绑 CPU 4，18 对交替，每材质每轮 1568×900 次，旧/新单次耗时中位数（ns）石头 35.52/35.86、灵魂沙 60.00/59.94、漏斗 119.98/122.22，逐对比值中位数变化 +0.5%、−0.6%、+3.6%。各组候选总数相同。原始数据见同目录 cart-bench-final.tsv。未测整服 MSPT、Windows、全部动态或复合形状，未替换在用服务器或修改其存档。

## MOD-Carpet 原生假人、机制规则与诊断命令

- 主提交 `a30f0055d95ae950fdab53ab0e5708f9f085b8a3`，基线 `727e263`，本地分支 feat/plugins-and-mods。参考 [Fabric Carpet v26.1](https://github.com/gnembon/fabric-carpet/tree/763c0b6273b0cb20018122b549305dfdabbef777/src/main/java/carpet) 的 CarpetSettings、PlayerCommand、EntityPlayerActionPack、各命令和 mixins，对照 TUFF 26.1 的实际路径。
- [mods/carpet](../mods/carpet/README.md) 提供可选 tuff.carpet 0.1.0。CMakeLists.txt 选择 tuff_core，install.hpp、hooks.hpp 声明六个注入，额外的编译分支接入 include/tuff/simulation、src/commands、src/network 和 src/world。settings.cpp 注册 40 个配置项，包含命令权限。覆盖会话假人、漏斗计数、红石与建造、11 项生存规则、刷怪和刻耗时统计。共享 player_pickup.hpp 背包拾取顺序。tests/piston_tests.cpp 重命名同名测试函数，tests/mob_ai_p1_tests.cpp 显式引入实体基类。
- WSL2 Linux GCC 13、LLVM 18、Release O2、Ninja、mold、jemalloc，增量构建开启 PCH 和快速测试编译，关闭 Unity。使用 bash mods/carpet/configure.sh ../out -DTUFF_BUILD_TESTS=ON、ninja -C ../out -j5 和 ctest --test-dir ../out -j4 --output-on-failure，完整 208/208 通过，40.80 秒。独立无 Mod 配置编译 24 个变更的 cpp 文件通过，未链接整个普通版或重跑其全套测试。
- --list-mods --json 与 report.json 一致，6 个源码点均复验。WSL 测试服务端 SHA-256 为 `a1e3f59035f73fe57c8ceea0b0e4f7370ede12df3a4dab0b51af8f56e234652f`。本机复核目录为 `~/tmp/tuff-carpet-727e263`，保留 finalbuild.log、finalctest.log、plainbuild.log、redstone.log 及 out/Testing/Temporary/LastTest.log。
- 6 项 Carpet CTest 覆盖 14 组假人回归、配置存取与权限、13 格活塞、结构保存、物品与生存机制、真实控制台和协议 775。临时世界核对玩家列表与实体的生成移除、漏斗 63 件石头、刷怪上限、距离、方块信息和 20 刻五阶段报告。另用 mods/carpet/test_redstone.py 启动五个临时实例，20 GT 后读取状态。准连接 0/1/2 对应活塞正上方红石块最远 1/2/3 格，12 格动力铁轨单端供电上限 1/3/9 的亮起数量均一致。
- 未做 Fabric Carpet 对服差分、Windows 原生编译或长时间运行验证。没有 Scarpet、客户端协议、HUD、假人挖掘、真人替身或持久背包。profile entities 按类型报告平均数量，未按类型计时。各实现边界见 [假人](../mods/carpet/player.md) 与 [生存规则](../mods/carpet/gameplay.md)。本轮不推送、不发布。


## MOD-PlayerActions 真人与 Carpet 假人共享玩家操作

- 主提交 `2643aedd762164c09035bd1b3c20c6380e293311`，基线 `bd07bcf`，本地分支 feat/plugins-and-mods。[设计、限制与复测](../docs/player-actions.md)和[假人命令](../mods/carpet/player.md)。
- 源码依据为 Java 26.1 的 ServerPlayerGameMode.java 第 149、265、305、343 行，ServerPlayer.java 第 1176 行，Inventory.java 第 253 行，AbstractContainerMenu.java 第 647 行，以及 Fabric Carpet v26.1 的 EntityPlayerActionPack.java 第 213、369 行。复用 TUFF 现有行为，未追求所有工作站、特殊槽和边界物品与原版完全一致。
- CMakeLists.txt 将 player_game_mode.cpp、player_block_interaction.cpp 加入 tuff_core，配合 player_menu.hpp 从 Session 提取世界操作。session*.cpp、container_menu.cpp 保留协议适配。server_main.cpp 通过 command::Context 提供非 OP 保护策略。FakePlayer 继承 ServerPlayer，驱动持续挖掘、右键、睡床和普通容器操作，新增 quickMove。三份挖掘示例及相关文档迁到 tuff_core 的 ServerPlayerGameMode。
- WSL2 GCC 13、Release O2、Ninja、mold、jemalloc、LLVM 18，关闭 Unity。Carpet 构建全部 208 项 CTest 通过（51.71 秒），含 carpet_player、carpet_wire 和 carpet_server。服务端 SHA-256 为 `b749b108cf867a0364fc58ec8c43140ea256234df7b6a89cebf4cdd82479ecec`。无 Mod 构建单独编译受影响的 8 个 C++ 编译单元，未跑无 Mod 全量测试。
- 组合服启用 tuff.carpet、example.apple 和 example.protect_diamond，13 个注入点，test_list_mods.py 验证内嵌清单与生成报告相同。test_apple.py --protect-diamond --carpet 核对运行进程 SHA-256 为 `280e0f66c706d71970865d09474812ed71e039300d997b179805c70c1787a49d`。两个协议 775 客户端与假人在临时世界中验证钻石块保留、石头消失、苹果各一件、取消与旁观、创造持剑限制及生存满背包的归属回收。首次旧脚本错误期待创造模式溢出回收，可变地形也影响拾取。修订脚本分开检查两种模式，固定种子并清空测试区。
- 未实测 Windows、官方客户端、Java 原版或 Fabric Carpet 逐刻差分。仍无假人持久背包、真人替身、拖拽、完整交易和工作站界面。网络会话仍负责已发送区块、传送、进度和持续使用的同步。未推送远程。

## MOD-PlayerMenus 共享菜单和假人持久背包

- 主提交 `35d34c7aade2fbbbde6c8b1a1bf6c0f55b42be09`，基线 `62a6bf4`，分支 feat/plugins-and-mods。[命令与存档](../mods/carpet/player.md)及[复测步骤](../docs/player-actions.md)。
- 参考 Fabric Carpet v26.1 提交 `763c0b6273b0cb20018122b549305dfdabbef777` 的 EntityPlayerMPFake.java、FakeClientConnection.java、PlayerCommand.java。保留 ServerPlayer 继承，复用 TUFF 26.1 服务端菜单。命令控制和独立存档是 TUFF 扩展。
- include/tuff/network/session.hpp、src/network/container_menu/ 和 session*.cpp 抽取 MenuController，Session 处理协议。command.hpp、local_player_menu.hpp、server_main.cpp 为假人注入本地菜单。mods/carpet/ 下 fake_player.hpp、player_commands.hpp、player_persistence.* 处理菜单、库存和生命周期，更新构建与文档。
- WSL2 在 Carpet 构建中运行 ninja -j6 和 ctest -j4 --output-on-failure，最终 210/210 通过，40.44 秒。menu_tests.cpp 与 persistence_tests.cpp 覆盖合成及特殊工作站、交易结算、拖拽、末影箱、矿车、关窗、存档恢复、死亡保留、溢出与损坏文件保护。无 Mod 配置仅编译相关 12 个单元。
- test_menu_restart.py 使用临时世界和实际控制台，启动和重启均核对服务端 SHA-256 `8f3229652b25527939b3f7d78a1bb1c21a51a14cc12f783e11b5a02e9a65f60a`。工作台未关闭时保存，重启后 2 原木、4 木板、5 绿宝石，无预览复制。新手零经验村民离开工作站时可能失业，最终测试使用有 1 经验且 AI 开启的村民。支付 2 绿宝石换 3 苹果，次数 1/1，关窗、移除与同名生成后剩 3 绿宝石、3 苹果，原木和木板不变。
- 未跑原生 Windows、Java 26.1 或 Fabric Carpet 实服差分。未穷举所有配方、载具或特殊物品。无图形客户端接管、配方书自动填充和重启自动登录，未推送。

## Alpha 4 默认关闭掉落物合并索引

- 基于 727e263，代码提交 `b4a4e5b`。CMakeLists.txt 将 TUFF_OPT_ITEM_MERGE_INDEX 的默认值改为 OFF，docs/optimization-controls.md 说明显式开启和旧缓存处理。保留普通合并与容量检查。没有更改 Java 26.1 ItemEntity.mergeWithNeighbours 或 tryToMerge 的对应规则。
- Windows x64 Clang 19.1.7、LLD 和 WSL2 Ubuntu 24.04 GCC 13.3、mold 分别清除选项缓存后重新配置，CMake 均为 OFF，生成宏为 0。Release 静态 jemalloc、无 Mod。两端完整 CTest 各 200/200，entity 测试包含关闭索引时的候选遍历断言。打包的 CLI、服务端、推挤程序均与构建文件匹配。两端从压缩包验证 9 帧示例、512 实体、空 Mod 清单、26.1 资源提取、存档预检和专用服保存关停。
- 两端解压后的服务端均用协议 775 客户端复测 380929b 的装置，旁侧放置成功，实际越界时拒绝，灵魂沙下 8+8、蜂箱下 16+0。原版对照沿用 727e263 的记录。未测长期多人或发布包性能差异。日志在 Windows %TEMP%/tuff-a4-727e263 和 WSL ~/tmp/tuff-a4-727e263 的 package.log、cart.log、hopper.log、bee.log、win-ctest.log 或 ctest.log。测试用副本，未替换原运行服。

## MOD-Carpet 独立测试

- 主提交 2bc7aa48922b6bd040cadd0b2d7960b04f217423，基线 2680a86。根 CMakeLists.txt 移除 Carpet 测试定义。mods/carpet/build.cmake 引入排除默认构建的 tests 子目录，六个 C++ 测试和四个 Python 脚本迁入其中。更新 Mod 手册、docs/player-actions.md 和 PLAN.md。无模拟或 Java 行为变更。
- WSL2 / GCC / Ninja 增量验证，沿用 TUFF_OPT_ITEM_MERGE_INDEX=ON。BUILD_TESTING 与 TUFF_BUILD_TESTS 同时关闭时，carpet_check 通过六组 C++ 和三组临时服检查。另用已有 EULA 跑 test_menu_restart.py 通过，覆盖菜单、重启与交易。无服务端配置仅核对五组核心测试的构建图。
- 开启 TUFF_BUILD_TESTS 后默认构建不包含 Carpet 测试，ctest -N -R '^carpet_' 为 0 项，剩余全套 CTest 202/202 通过，38.84 秒。未跑 Windows。未推送。

## MOD-Carpet 交互菜单

- 主提交 cd7134b0683d12c02ba6dba897cf2890c45b54e1，基线 c7394b9。对照 Fabric Carpet v26.1 763c0b6273b0cb20018122b549305dfdabbef777 的 SettingsManager、Messenger、CarpetSettings 和 26.1 的 ClickEvent、HoverEvent、ExtraCodecs。mods/carpet 的 settings.cpp、settings_menu.hpp、build.cmake 和 README.md 增加首页、七组分类、搜索、详情及可确认的改值和保存提示。版本取 mod.toml。command.hpp 与 session_gameplay_and_peers.cpp 支持指令反馈携带聊天组件，保留控制台文本。
- WSL2、GCC 13、Ninja 增量构建，TUFF_OPT_ITEM_MERGE_INDEX=ON。carpet_check 独立通过六组 C++ 和三组临时服检查。mods/carpet/tests/settings_tests.cpp 覆盖设置文件、权限、静默和受限值。test_player_wire.py 在协议 775 上按下发命令依次访问首页、TNT 分类、规则详情、修改与恢复。26.1 原版服务端 JAR 的 ComponentSerialization.CODEC 成功解码这组系统聊天包，识别 35 个含悬停信息的可点击片段。引擎 CTest 202/202 通过，43.10 秒。
- 原测试服正常保存并重启，运行文件 SHA256 95bdf76f3ad964ce4cb6200cc4c118f0db35aa1f5c9417f88cc813390c4cbc27，Windows 回环状态查询返回协议 775。未在图形客户端视觉验收，未与 Fabric 实服逐项差分，未加入 TIS 等扩展或客户端协议。未推送。

## MOD-Carpet 非脚本行为扩展

- 主提交 960851462974da8bb2c613cae80aafa8d87c72c9，基线 b94aee1。对照 Fabric Carpet v26.1 763c0b6273b0cb20018122b549305dfdabbef777 的 CarpetSettings、CarpetServer、ServerNetworkHandler、LoggerRegistry、各命令和行为注入。在 mods/carpet、src/network、src/commands、src/world、src/simulation 及相关头文件接入握手、规则同步、翻译、命令与日志、假人、区块票、旋转、爆炸、感测体及结构刷怪等。上游 83 个启用项扣除 6 个脚本项后共 77，当前注册 60 项（含 5 个客户端设置）。命令、17 个缺项及行为限制见 docs/carpet.md。
- WSL2 GCC 13 Release、Ninja、jemalloc、TUFF_OPT_ITEM_MERGE_INDEX=ON。carpet_check 独立通过 10 组 C++、3 组临时服测试。协议 775 测试验证 60 条规则、增量、RPC、命令树、中文菜单、TAB、TNT 与爆炸、假人实体及服务器列表。另以 test_menu_restart.py 通过菜单、自动保存、重启、交易与再生成。首次引擎回归暴露登录握手插在实体包之后，调整握手位置并保留断言后 CTest 202/202 通过，45.68 秒。
- 测试服核对 /carpet 分类及运行文件 SHA256 b15d8c3c7e9973962af8bece07a062f37615998c50d01839911a39c18070cd45，按用户要求保存并停服，unsaved=0。未用图形客户端或 Fabric Carpet 实服做逐项差分。本批未另测无 Mod 构建。未推送。

## MOD-Carpet 创造飞行与八项规则

- 主提交 03f687d1b2f73c2b92c6a7e21cd9ae47d070ee9d，基线 de68584。对照 Fabric Carpet v26.1 763c0b6273b0cb20018122b549305dfdabbef777 的 CarpetSettings、Player、LivingEntity、Direction、活塞、潜影盒、物品放置、反作弊、屏障与珊瑚 Mixin 以及 Java 26.1 Player.aiStep、ServerGamePacketListenerImpl.handleMovePlayer。修改 mods/carpet 规则、协议、翻译、测试，src/network、src/world、include/tuff/simulation 接入视距与票、穿墙、放置、日志、交互、链条活塞、更新余量与珊瑚生成。共注册非脚本规则 69/77。详见 docs/carpet.md。
- WSL2 GCC 13 Release、Ninja、jemalloc。6 处 Mixin 验证通过。carpet_check 独立通过 11 组 C++ 及 3 组临时服测试，包括实体占位、姿态条件、传送门、推动、命名死亡日志、链条、屏障、珊瑚及 775 协议的视距包和飞行位置校正。临时受管存档重启验证 viewDistance 4、simulationDistance 4、creativeNoClip true 的写入和恢复，以及假人菜单与交易。二进制 SHA256 62abcc0a84dcb537ddb5ef1d6f67723d00999f3e0c7c455eb49f0d8eb224cfa0。无 Mod 的 19 个改动核心及网络源文件通过语法检查，未另做整套无 Mod 链接。
- 回归中修正独立 head yaw、外部 noPhysics 被覆盖的问题。tests/protocol_tests.cpp 调整附魔书架排列，保留原坐标和水下挖掘断言，新增 15 个书架及入口净空断言。最终 CTest 202/202 通过，33.10 秒。未启动用户测试服，未使用图形客户端或 Java Carpet 实服差分。未实现其他 P1 或 P2，未推送。

### TUFF Servux 双协议与精准放置（16b226a）

- 基线 b917cd7，分支 feat/plugins-and-mods。对照 Servux 26.1.2-0.10.3 ad66b57、0.10.6 af69587 与 LTS/26.1 996139a 的 network/packet、PacketSplitter、DataByteBufUtils、各 DataProvider 与 PlacementHandler。另检查 MiniHUD a6da334/dfcc985、Litematica b676754/738e5ae、Tweakeroo 4dbe27d/4b6f53d 中的版本字段、包解码和客户端前缀检查。
- 新增 mods/servux 及 docs/servux.md。CMake、.gitattributes、docs/mod-development.md 接入编译和文档。session、session_gameplay_and_peers、session_progression、session_world_interaction 增加可选通道与配方数据，recipe.cpp 与 recipe_json.hpp 复用 JSON 转换，player_block_interaction 支持放置状态回调。提供五个通道的查询、同步、分片和 Easy Place V3，/servux protocol 与 access 控制当前进程。
- 隔离 WSL Release 构建 ~/tmp/tuff-sv-b917/build/tuff_server，掉落物合并索引关闭，SHA256 0d282f6a4c12af75fd678c0fac385cd9dc93143d3f6915954f52c2d8930c52cc。--list-mods 检出 tuff.servux 0.1.0。CTest 203/203 通过（25.60 秒），包含 120 万字节分片复组测试。mods/servux/tests/play.py 通过真实协议 775 连接发指令和交互包验证新旧注册、混合协商、暂停恢复、权限、箱子与矿车、批量 NBT、出生点天气、配方、结构包、异常输入、侦测器朝向、原木轴向和双台阶限制。未改动现有存档。
- Carpet + Servux 联合生成通过 6 个 Mixin 位置，联合 9 个及关闭 Servux 后 6 个相关翻译单元通过语法检查，没有另行完整链接这两种配置。未运行 Fabric 图形客户端或上游 Java 实服差分。HUD 日志、投影上传和服务器端修改任务未实现，结构引用、特殊配方与实体序列化范围见 docs/servux.md。未推送。

### TUFF Servux 服务端投影粘贴（389408d）

- 基线 9097893，分支 feat/plugins-and-mods。对照 Servux ad66b57、af69587、996139a 和 Litematica b676754、738e5ae 的 PacketSplitter、ServuxLitematicaHandler、SchematicPlacement、LitematicsDataProvider、SchematicPlacingUtils、TaskFillArea、MixinChestBlock 与更新抑制逻辑。
- mods/servux 更新至 0.2.0。session.hpp 保存连接任务，tasks、protocol、commands、settings、codec 和构建清单接入双协议分片、多子区域、变换、镜像大箱子、裁剪、库存、乘客、计划刻、区块票、权限、取消及新版填充和删除。每次写入只对本次调用抑制放置副作用。hanging.hpp、entity_codec、world_entities 统一展示框及画的持久化支持。用法及限制见 docs/servux.md。
- WSL2 Release 隔离构建 ~/tmp/tuff-sv-b917/build/tuff_server，SHA256 0443c717e05632840211a8dda60d95c6c1c2778b28d95044ec0a5ca8a4944cb8。CTest 204/204 通过（25.63 秒），含 mods/servux/tests/tasks.cpp 和 tests/entity_codec_tests.cpp。mods/servux/tests/play.py 登录临时服验证两代协议的分片和写入，检查双区域、物品、镜像大箱子、乘客、计划刻、权限、错误数据、渲染层、跨区块取消、视距外加载、填充与删除。
- 额外使用本机 432k 换色刷沙机与世界寄录-边境猪收集fix5 的投影副本，通过新版协议发送原投影数据。测试目录 ~/tmp/tuff-sv-b917/fixture-4，原点分别为 (0,150,0) 和 (-80,80,-40)，with_non_air。分别写入 3931 和 75318 格，后者生成 15 个发光展示框。关服和重载均 complete=1、unsaved=0。重载后网络查询漏斗和箱子，读取 MCA 按坐标及类型核对 23560 个方块实体，3796 个非空 Items 列表的槽号、物品 ID 和数量一致，15 个展示框位置与物品 ID 全部匹配。没有逐字节核对组件、验证整机运行、操作 Fabric 图形客户端或对跑 Java 实服。没有更改用户存档或推送。

### Servux 投影握手恢复及关服保存诊断（7158b71）

- 基线 4c3938c。Litematica LTS/26.2 caf5b77（0.28.10）、本地同版本 JAR、MaLiLib 0.29.8 及 Servux 的 LitematicsDataProvider.register。EntityDataManager 4 秒超时会锁定请求，ServuxLitematicaHandler.reset 只在注册成功后重置。旧服在线连接的订阅及新版掩码均为 0x07，缺少投影通道。未证实该连接的首次丢包原因。
- mods/servux 0.2.1、session.hpp、session.cpp 及 docs/servux.md。支持配置和游戏阶段的通道声明、固定版本下延迟补发、玩家显式 handshake 与分阶段 status。未从 MiniHUD 猜测版本。WSL Release 的 Servux 构建 CTest 204/204 通过（28.48 秒）。Carpet + Servux 构建 SHA256 a35af369f28a4e84d3aaae39d0a69b756a86b188de08e78a45c3b1f214490e3c，临时服 play.py 通过沉默客户端、权限、补发、主动协商、读库存及新旧粘贴测试。新版使用测试服备份副本启动，未完成图形客户端重连验证。未推送。
- 旧服关停时主世界 (12,33)、(10,31)、(12,32) 的实体阻止了保存，实际实体类型未记录。检查原存档 MCA 和 chunk_storage.cpp、entity_base.hpp、entity_codec.cpp、world_entities.cpp、server_main.cpp。旧版二进制 91b934ee6cb6e3f6803b1753c2b2b8ce2790f646818b7ea9df5bf1f763c767d9 在独立世界复现，脚本 ~/tmp/tuff-sv-b917/reopen.py。骷髅对照组重启后保留钻石块，加普通箭组同样返回 Saved the game，关服未保存 1 个区块，重启后该位置为空气。仅诊断，未更改存储代码。

### 区块实体持久化与保存失败反馈（606ee8e）

- 参照 Java 26.1 EntityType.java 608–622、1107–1122 和 Entity.java 2122、3896。统一实体工厂与区块保存判定，排除玩家、闪电、浮漂、拴绳结等不随区块保存的对象，补齐箭、船及特殊矿车状态。保存命令等待写入结果，失败保留重试机会并记录维度、区块、实体 ID、UUID 和位置。
- entity_codec、world_chunk_manager 覆盖注册表 149 个通用实体的默认状态往返、专用路径、卸载重载、写入失败与重试。WSL 全套 CTest 204/204 通过，25.45 秒。
- Carpet + Servux 测试服 SHA256 c5ab58bb185f72cd03f5ee807a93ce95f73746716567a21ea73b22c1d3092c44。~/tmp/tuff-sv-b917/{fixed,failure}.{py,log} 分别验证重启保留钻石块、箭、矿车、橡木船和盔甲架，以及带 TileEntityData 的特殊下落方块触发两种 save-all 失败并在移除后成功重试。未覆盖任意自定义 NBT，无法追溯旧服三个区块当时的实体。未替换运行中的服务器，未推送。

### Java 26.1 实体审查 P0（基线 28ad2a8，本地未提交）

- 按 MinecartHopper.suckInItems、HopperBlockEntity、ComposterBlock、AbstractMinecartContainer.remove 对齐漏斗矿车上方容器实体、特殊输出、局部掉落物回退和容器矿车 /kill 货物。涉及 hopper_core.hpp、containers.cpp、vehicle/minecart.*。
- 对照 EnderMan.dropCustomDeathLoot、WitherBoss、Mob.equipItemIfPossible、HarvestFarmland、Villager.readAdditionalSaveData、Mob.readAdditionalSaveData、Allay、Fox、Panda，修正 mob.cpp 和 mob/ 对应实现及声明。实服追加验证发现并修正默认职业 AI 在读档后未重建和缺省 CanPickUpLoot 处理。按 LivingEntity.kill/remove、ArmorStand.kill、Entity.restoreFrom、EntityType.ridingOffset 修正 living_entity.*、decoration/armor_stand.*、entity_base.cpp、level/portal.cpp 的死亡、玩家记忆和乘客挂点。
- 13 个定向 CTest 和全套 204/204 通过（WSL2 Release，GCC 13.3，jemalloc，mods/servux，32.33 秒）。TUFF SHA256 51547e81ad4d054e04a571d11998217c6894a9d2f8f326db67a22253f0ca3b7b。26.1 原版与 TUFF 临时服对照包括矿车 20 场景第 1、2 GT 接收状态、驯狼归属跨维度 5 经验、死亡第 20 GT 渗浆与织网、农民、悦灵、狐狸及熊猫等。原版与 TUFF 织网 2/3 格，封闭 45 只幼年熊猫 1600 GT 自定义礼物表 148/144 件。未逐种验证乘客，未等待下界之星自然消失，未验证随机序列或概率一致，未测 MSPT。复核包 TUFF-P0-28ad2a8 含各项依据、场景脚本、MCA 快照与测试日志。

## 2026-12-31 实体 P1（基线 bd18b17，工作树未提交）

- 依据 28ad2a8 清单的 26 个 P1 与 26.1 的 Piglin、Mob、Guardian、WitherBoss、Ravager、Shulker、HarvestFarmland、DefendVillageTargetGoal、Dolphin、ExperienceOrb、FallingBlockEntity、Projectile 及派生类、LivingEntity、Player、ServerPlayer、Parrot 和对应目标类。修改 include/tuff/world/entity 与 src/world/entity 下的实体基类、生物、投射物、玩家和编解码，以及 world.hpp、level/block_updates.cpp 和 chunk/storage.cpp。补充 tests 下相关回归及新增 entity_projectile_tests.cpp。
- WSL2 复用 GCC 13.3、O3、jemalloc、mods/servux 增量构建，14 个定向目标及全套 205/205 通过。独立 Java 26.1 和 TUFF 临时服直接或局部核对 13 项，包括交易掉落、荆棘、海豚、铁傀儡、经验球、铁砧、水瓶、投射物、骑乘和协议客户端装备、鹦鹉及滑翔。实服 TUFF SHA256 为 5bd3c510b0ee4cd7d61b83be497418aa2d87ec7b7fe1bb99614152ac3c2fbe68。
- F:/source/TUFF-P1-bd18b17 含逐项路径、测试、实服快照和复核脚本。受伤离肩时 generic 绕甲、铁傀儡首击剩余血量、下落方块 Tags 和后续海豚轨迹等仍有差异。未验证全部随机分支及渲染客户端，未测 MSPT，未处理 P2，未推送。

## 2026-12-31 实体 P1 差异复修（bd18b17 上的未提交工作树）

- 对照 Java 26.1 Entity、FallingBlockEntity、Dolphin.tick、DamageTypeTagsProvider 及 DamageTypes。world_entities.cpp、entity_codec.cpp 和 storage.cpp 对带额外基础字段的下落方块保留完整 NBT，并校验精简字段。wave2_animals.* 改用完整 tick 处理陆地冲量、湿度和干燥伤害。living_entity.*、player.cpp、mob.cpp、entity_and_execute_commands.cpp 区分真实 generic 与未映射的显式伤害标识。更新 entity_codec、batch5_entities_mobs、living_entity 和 vanilla_parity_stage_a 回归。
- WSL2 Release 增量构建，5 项定向和 205 项全量 CTest 通过。26.1 原版和 TUFF 实服交叉加载、保存重启、悬空铁砧及标签、海豚陆地前 3 GT 和干燥伤害、generic 三种装备及固定攻击铁傀儡实测通过。TUFF SHA256 eae4a750a7b99b6eb364984d332e07cf893d8770daedc518156b0f6e0c736603。F:/source/TUFF-fix-bd18b17 含复核脚本、原始快照与报告。未验证随机游泳轨迹、所有扩展字段或客户端画面。未改铁傀儡公式，未测 MSPT，未推送。

## 实体 P2 · D08 区域效果云半径（基线 bd18b17，未提交）

- 对照 Java 26.1 AreaEffectCloud.java:203、228，在 src/world/entity/area_effect_cloud.cpp 的每次目标判断中先以 float 计算半径平方，再与 double 距离平方比较，保留 radiusOnUse 改变后对后续目标的影响。
- 按要求未编译、未新增测试，仅核对源码和 git diff --check。D07 仅对照 FishingHook.java、FishingRodHookedTrigger.java 与现有收竿、统计、进度路径，未修改。

## 2026-12-31 实体 P2 D07 收竿（基线 bd18b17，未提交）

- 对照 26.1 FishingHook.java:434–478、FishingRodHookedTrigger.java:26–75、FishingHookPredicate.matches、VanillaHusbandryAdvancements.addFish 和 ServerPlayer.awardStat。修改 projectile/projectile.cpp、player.hpp、session.cpp、session_progression.hpp/.cpp 和 advancement_system.hpp/.cpp。在拉拽目标后或取得完整战利品后触发 fishing_rod_hooked，支持钩到的物品、鱼竿、实体及开阔水域条件。内置 fishy_business 以四种鱼取或，fish_caught 和计分板则按 #minecraft:fishes 每堆加一。
- tests/batch1_gameplay_fixes_test.cpp 增加收竿协议回归，含空竿、钩回物品、空战利品、混合堆和条件过滤。WSL2 GCC 13.3 Release、jemalloc、mods/servux 增量构建，定向 4/4 和全套 CTest 205/205 通过。
- 26.1 与 TUFF 临时服实测，钩回 4 件鳕鱼均完成进度且不计数。自然咬钩、固定战利品为木棍 1、鲑鱼 3、鳕鱼 1 时，双方统计和计分板均为 2。用数据包将鱼类标签替换为仅含木棍后均为 1，进度仍记录鳕鱼和鲑鱼，额外推进 30 GT 后背包一致。未逐刻比对飞行和拾取时序，未覆盖全部自定义谓词、图形客户端或随机序列。复核包 F:/source/TUFF-D07-bd18b17，未推送。

## 2026-12-31 掉落物四项 P0 和投掷者关系（17b6c6f 上未提交）

- 对照 26.1 ItemEntity、CollisionGetter、Entity.moveTowardsClosestSpace 和 WaterFluid.entityInside，修改 src/world/entity/item/item_entity.cpp、entity_base.cpp。脱困检测传源实体，纳入船和世界边界，挤出用实体 RNG 及 float 运算。采样水时不再提前灭火，保留 baseTick 伤害再应用方块效果。
- 依据 TeleportCommand、LocalCoordinates、PositionMoveRotation、Relative、ExecuteCommand 与 EntityReference，更新 command.hpp、entity_and_execute_commands.cpp、scoreboard_and_data_commands.cpp、server_main.cpp、session.hpp/.cpp、session_gameplay_and_peers.cpp。按轴应用 /tp 速度，向玩家发送相应速度掩码，命令传送回调增加 SwizzleMask 参数。execute on origin 支持物品的 Thrower，区分 Owner 和跨维目标。
- command_tests.cpp、entity_core_tests.cpp、entity_tests.cpp 补充回归。首次全套发现 untested_gaps_tests.cpp 的旧断言混淆流体采样与灭火，拆为两个阶段验证。WSL2 GCC 13.3 Release、jemalloc、mods/servux，最终全套 CTest 205/205 通过。
- Java 26.1 和 TUFF 分别用临时服、协议 775 客户端跑六组。船、边界触发挤出，水中 Fire 100/99 结算一致，绝对传送归零和相对水平分量一致，物品来源能跨维查找。实际收竿两端 GT 9 入包，交叉回放分别同为 GT 9/10。未锁定随机序列，挤出距离与浮标高度不同。玩家包的速度位与朝向通过，位置编码仍可能不同。未测性能或其它 P1。复核包 F:/source/TUFF-items-fix-17b6c6f，未推送。

## 2026-12-31 异步网络接收与多人实体追踪（17b6c6f 上未提交）

- 对照 Java 26.1 的 Connection.channelRead0、ServerGamePacketListenerImpl 与 ChunkMap.tick 的职责划分。CMakeLists.txt、src/network/inbound.{hpp,cpp}、server_main.cpp、session.hpp 和协议处理文件将接收、解密、分帧、解压和协议字段解码放入 NetworkReader。主线程负责玩家权限、世界状态、模组回调及阶段确认。每连接独立有界队列，按顺序传递协议对象及错误。Carpet 和 Servux 在 mods 下接收已分离的频道与载荷，结构方块动态上限在主线程读取。
- session_tracking.cpp 按同维度视野边界划分矩形，合并候选扫描和排序，复用实体字段、追踪半径及相同版本的元数据差分。每人保留独立已发区块、距离、可见性、位置基准和移除判定。docs/protocol775.md 记录线程和队列边界。
- tests/protocol_tests.cpp 覆盖跨阶段拼包和分片，四视野对比生成、移动、数据改变与移除的完整输出及字段同步次数。测试固定了物品初始随机朝向。首次回归发现无创造权限时畸形包会错误断开，已改为按权限消费解码结果。WSL2 GCC Release + Servux 最终 CTest 205/205。Carpet 相关文件另过语法检查，未运行带 Carpet 的完整服务器。
- 临时副本经 tuff_server --nogui 实测，GDB 显示接收/解码、逻辑、编码分属三个线程，4 人各 109 区块，8 连接跨阶段分片及压缩流水共 7200 次 ping 回复全部有序。backpressure_test.py 320 GT，1 个积压断连，健康端交互与流体更新通过。
- 2048 个静止掉落物、8 人同中心，独立广播与批处理各 6 轮交替，每轮 120 次，单次广播中位数 2.018 / 1.162 ms，字段同步 16384 / 2048 次。该测量使用同一构建的两条路径，未测整服 MSPT 收益。复核文件在 F:/source/TUFF-net-17b6c6f。未做原版差分、Windows 实机及公网认证测试，保留原有工作区改动，未提交推送。

## 2027-01-01 网络实体追踪三项 P0（基线 4d9588d3d0b26889c2440a0b19d3e19c4753b7a4，未提交）

- 对照 Java 26.1 的 ServerEntity.sendChanges、sendPairingData 和 ChunkMap.TrackedEntity。include/tuff/network/{session,wire}.hpp、src/network/{session_tracking,session,server_main}.cpp 在世界线程按实体和兼容的发送状态分组，部分观察者更新时分离基准，组内复用移动与元数据等增量及只读包体。装备、乘客按需保留快照。压缩、加密和队列计费逐连接处理。更新 docs/protocol775.md，未修改模拟核心。
- tests/protocol_tests.cpp 比较独立与批量路径连续 425 次广播，覆盖单独推进、重新配对、装备和乘客清空及两种压缩阈值。WSL2 GCC 13.3 Release + Servux 全量 CTest 205/205。临时副本启动 tuff_server --nogui，4 个协议客户端观察同一掉落物，从生成到移除各 14 包，顺序和解压后内容相同。backpressure_test.py 320 GT，积压断开 1 条连接，健康端交互和流体更新通过。
- 同一视野 2048 个掉落物，固定 UUID 和初始朝向，生成后预热 60 次，计时 120 次，旧新交替 6 对。每轮单次广播均值的中位数，1/4/8 人静止分别从 0.112/0.317/0.606 降至 0.107/0.215/0.312 ms，移动旋转并周期改变物品数量时从 0.216/0.624/1.342 降至 0.209/0.352/0.509 ms。各场景包数和编码流校验值一致。仅计广播入队，不含写线程或世界模拟。GCC 对象布局从每对 376 B 变为每对 24 B 加每组 112 B，OutPacket 从 128 B 变为 144 B。未计分配器、控制块、容器容量和可选快照。
- 复核材料位于 F:/source/TUFF-track-4d9588d。未测整服 MSPT、Windows 运行、真实 Java 服务端差分和公网认证。未推送。

## 2027-01-01 Asio 多线程网络与 C++20 协程（4d9588d3d0b26889c2440a0b19d3e19c4753b7a4 加上条未提交修改）

- 参考 Horizon 92ec36f79dbf02be76a3bf427fadf54e856b23d9 的 crates/horizon-client/src/lan/io_pool.rs、Standalone Asio 1.36.0 的 co_spawn / use_awaitable 和 Java 26.1 Connection 的事件循环与游戏线程职责。CMakeLists.txt 固定 Asio 下载和校验，提供离线头文件目录。src/network/network_pool.{hpp,cpp} 和 server_main.cpp 将监听与收发改成固定归属的异步连接，每个线程独占 io_context，每连接读写各一个长期协程。入站批次、解码阶段确认、独立加密流、SPSC 出站限额和积压隔离保留。游戏逻辑、KeepAlive 的生成和超时策略仍留在主线程。
- include/tuff/server/config/effective_config.hpp、src/server/config/{effective_config,toml_lite}.cpp 启用 threads.network 和 TUFF_THREADS_NETWORK。0 自动选择，1 到 64 显式指定，开发模式另有 --network-threads。README.md、docs/{server_guide,protocol775}.md 记录依赖与配置。未改动用户存档或已安装服务器。
- tests/server_config_cli_eula_test.cpp 和 validation/protocol775/socket_test.py 覆盖配置边界、环境变量、单线程和 3 线程 TCP、批量有序回复及交错断连。WSL2 GCC 13.3 Release、jemalloc、Servux 全量 CTest 205/205，含慢连接背压。Windows MinGW G++ 15.2 仅对两个服务端源文件做语法检查，未运行 Windows、在线认证或真实 Java 端差分。
- 通过 tuff_server --nogui 启动独立测试副本，16 个协议 775 连接，旧版一读一写与新版 6 个 I/O 线程在每场景交替 6 对，各核验 9384960 次按序回复。默认阈值 256 的连续单包吞吐中位数 26391 → 23537 次/秒，128 包一批 1810146 → 1791755 次/秒。4 KiB 可压缩自定义入站载荷后接 ping，每批 64 组，227037 → 473045 组/秒。强制压缩小包每批 128 次，246024 → 661463 次/秒。6 线程在高频小包上有 CPU 和延迟回退，另补 3 轮未配对的 2 线程控制。未用全程 STOPPED 统计推算计时段整服 MSPT。
- 复核包在 F:/source/TUFF-asio-p0，含旧基线和增量补丁、二进制哈希、构建参数、原始逐批时间、每线程 CPU、日志和复跑脚本。本轮未提交、未推送。


## 2027-01-01 网络主线程开销 P0 和 P1

- 基线 commit 4d9588d3d0b26889c2440a0b19d3e19c4753b7a4 加工作树中已有实体追踪和多线程 Asio，沿用上次 6 线程产物，SHA256 5c1558cfcbd807320c4c7cbe0e3aff8c7ddddb4e2c91f820a821065ebc0166b4。本轮本地修改未提交、未推送。
- 依据本仓库 NetworkPool 的读写协程与 OutboundQueue 生产者/消费者边界、Session 的协议阶段切换和 26.1 导出 packet_ids.tsv、server_main 的票据刷新和 TickPacing 截止时间。P0 在 src/network/network_pool.{cpp,hpp}、src/network/server_main.cpp、include/tuff/network/tick_pacing.hpp 实现按 I/O 线程合并写通知、精确截止时间等待、区块票需求去重及独立维护节奏。仍然逐连接检查需求，登录、出站和断连检查未移出主线程。
- P1 在上述网络入口登记非空接收队列，按原连接顺序每轮每连接最多处理一个批次，保留异步登录恢复。include/tuff/network/{session,wire}.hpp 和 src/network/{session,session_gameplay_and_peers,session_world_interaction,wire}.cpp 预解析常用包 ID，单值回复内联，转移已有 Writer 的所有权。GCC x64 的 OutPacket 由 144 增至 152 字节，队列继续按 sizeof 计费。同步 docs/protocol775.md。
- tests/light_protocol_tests.cpp、tests/protocol_tests.cpp、validation/protocol775/socket_test.py 检查亚毫秒截止时间、单值边界、压缩封帧和断线压缩后的槽位复用。WSL2 GCC 13.3 Release + jemalloc + Servux 增量构建，P0 与 P1 阶段定向各 7/7，新增回归后 CTest 205/205。8 连接流水线另验 7200 条按序回复。Windows MinGW GCC 15.2 对改动网络源文件和协议测试作语法检查，补上 -Isrc 后会话单元通过，保留原有 NOMINMAX 重定义警告，未运行 Windows 实服。
- i9-13980HX，三个版本均由 tuff_server --nogui 启动，16 个回环连接，视距与模拟距离 3，独立测试副本。每场景 6 轮覆盖全部版本顺序，共 90 次实服启动、28154880 条正式回复，无背压断开。每条回复主线程 CPU 微秒中位数按基线、P0、P0+P1 排列，20 Hz 为 114.563 / 72.765 / 69.082，连续单包为 20.680 / 17.435 / 16.521，128 包为 0.352 / 0.347 / 0.205，4 KiB 自定义载荷加 Ping 为 1.273 / 1.256 / 1.034，阈值 1 强制压缩为 0.558 / 0.547 / 0.331。4 KiB 吞吐中位数仍低 2.2%。独立诊断每 48000 回复主线程 EPOLL_CTL_MOD 调用中位数 37429 / 31565 / 28889。调用量不能直接换算线程唤醒次数。每轮请求生成 109 区块，缓冲生成 1551，保存 88，驻留安装和淘汰次数随异步时序变化。
- F:/source/TUFF-net6-4d95 收录原始 RTT、CPU、测试日志、补丁和复跑方式。主线程 CPU 含并行窗口中的游戏刻与维护工作，未测真实多人跑图、重负载生电 MSPT、公网、原版 26.1 服务端差分，未改模拟核心。


## 2027-01-01 动态插件 API 规划与任务拆分

- 基线 commit 4d9588d3d0b26889c2440a0b19d3e19c4753b7a4，feat/plugins-and-mods 工作树含既有 Asio、网络主循环与 Mixin 增量扫描改动。用户确认 API 与加载器作为一个 TUFF Mod，具体 C++ 插件动态加载。只完成设计与计划，未提交或推送。
- 核对 CMakeLists.txt、tools/mixin 的单目标与 MX201 边界、Carpet/Servux 构建和命令注入、Node::addChild、runServer、Session::playerAction、ServerPlayerGameMode::tryDestroyBlock 及假人路径。参考 Paper 官方生命周期、事件、调度、命令与持久数据文档，链接收录于设计稿。
- 新增 docs/plugin-api.md、docs/plugin-roadmap.md，更新 PLAN.md、docs/dynamic-plugins.md 和 docs/plugins-and-mods-plan.md 的导航、旧版说明和失效的定位。PL-001～096 分为六组，第一组仅验证工具链、跨库调用、生命周期与默认构建隔离。
- 通过脚本核对 96 个编号连续、不重复、依赖存在且无环，PL-096 传递覆盖其余 95 项。M3 运维与 M4 玩法可按直接前置分线推进。检查五份规划文件的本地链接、章节锚点、表格列和代码围栏。未修改运行时代码，不构建、不跑 CTest 或实服，未验证 DLL/SO 加载及 Paper 行为兼容性。

## 2027-01-01 PL-001～030 动态插件 M0 与 M1 预览

- 本地分支 feat/plugins-and-mods，基线 4d9588d3d0b26889c2440a0b19d3e19c4753b7a4。以启动时工作树为准，包含既有 Asio、网络、玩家、Mixin 及规划修改。WSL2 独立镜像和增量构建目录，Ubuntu x86-64、GNU 13.3、LLVM 18、Ninja、Release、jemalloc、关闭 Unity。五名子智能体均用 medium 分别负责跨库探针与 SDK、实服脚本、清单与依赖、命令根、共享库，主线程集成宿主与验收。未提交、未推送、未发布，新增提交号无。
- 源码范围为根 CMakeLists.txt、src/network/server_main.cpp、src/network/session_gameplay_and_peers.cpp 和 mods/plugin_loader。命令锚点为 src/commands/command.cpp 的 registerTickCommand 调用之后。runServer 在启动检查后创建宿主，控制台轮询前处理队首，按全服实际模拟步调度，退出时关闭。客户端命令入口只在选用 Mod 后标记直接调用来源。PLAN.md、docs/plugin-api.md、docs/plugin-roadmap.md、docs/dynamic-plugins.md、docs/plugins-and-mods-plan.md 更新导航。[操作及复测命令](../mods/plugin_loader/README.md)。
- PL-001～005 先分别构建不带 Mod、仅加载器、Carpet + Servux + 加载器三种服务端。plain 的 nm 插件符号计数为 0，启动 inotify 未见 plugins 目录访问，无追踪文件。组合注入数为 6 + 1 + 1，故意打错锚点得到 MX102。core 薄桥检查无网络引用。--list-mods --json 和不接受 EULA 的退出不创建宿主。独立三维度临时服的启动与停止各一次，普通 4 步、冻结后 1 + 5 步合计 10 步，未按维度重复计数。
- PL-006～008 独立 C 宿主与 C++ 库、单导出符号和 21 个协商与双向回调用例通过。关闭引擎测试后仍可运行 plugin_loader_probe。M0 空世界每个组合轮换 3 轮，每轮 sprint 3000 步。无 Mod、仅加载器、三 Mod 启动中位数分别为 391.618、415.237、425.358 ms，控制台发令至报告的墙钟中位数为 33.910、25.860、27.309 µs/步。首个 plain 为 109.759 µs/步，波动大，不能推断优化收益。M0 无追踪空桩单独微测 5 轮每轮一千万次，管理边界和模拟步中位数分别为 0.809 和 0.823 ns，不代表 M1 调度成本或真实 MSPT。
- PL-009～015 sdk/、examples/、runtime/catalog 和 runtime/library 实现预览 C ABI、可迁移 CMake 包、独立构建、严格清单、目录与能力校验、依赖排序、元数据复核和密封内存映像。关闭 BUILD_TESTING 和 TUFF_BUILD_TESTS 运行 ninja -C b plugin_loader_tests 通过。验证 C11/C++20 布局、异常、ELF 导出、31 个隔离加载用例、目录别名、替换和依赖图。不提供任意目录安装、非可信代码隔离或恶意文件篡改认证。
- PL-016～021 host/ 下的 Host 与 Instance 实现后台准备、主线程安装、代际、命令和任务回滚、仅直接本地控制台可用的管理请求、依赖保护、重新启用和退出逆序清理。两种带加载器的实服均用 tests/transactions.py 验证 create/load/enable 故障、命令冲突、依赖撤回、拒绝停用仍被依赖的插件、状态查询和启动名单。未注入进程崩溃、内存耗尽或任意析构故障。停用不会 dlclose。
- PL-022～028 host/game、host/commands、bridge/ 和 runtime/scheduler.hpp 提供只读玩家快照与已加载方块、权限覆盖、独占命令根、补全重发、同步调度。实测旧代际、过期回复、错宿主、错类型、错误线程、同名断线重连、主世界与下界往返。换维度后玩家句柄保持、实体代际和世界句柄变化，冻结后刚传入下界时目的区块未装入，返回 TP_NOT_LOADED。实测 freeze、step、sprint、嵌套任务次步派发、停用清理。SDK 测试覆盖自行取消与单次回调抛异常后的捕获释放。未单独实测死亡换体、真实命令方块发起管理请求、区块票计数及大规模并发压力。
- PL-029～030 通过 tests/live.py，真实协议 775、本机回环 TCP、两名玩家先加入，随后安装独立编译的 demo.hello。检查原版命令树包、命名空间与短名称补全、控制台和玩家执行、错误参数位置、OP/撤权、UUID 授权与拒绝、execute 转发管理命令失败、每 20 步消息及重启。独立版 100 轮停用和再启用，每客户端与日志各 102 次，包含起始两次。三 Mod 组合另测 2 轮，每客户端与日志各 4 次。均干净停止并验证无启用名单重启。全量构建后 ctest --test-dir b --output-on-failure -j5 通过 204/204，用时 27.48 秒。Mod 测试未加入引擎 CTest。
- 最终独立版 SHA256 94dca27bf988101c2366b435321abd4d648db4eddaab0c3d4be12cc6d64f9ab3，三 Mod 版 6940cec6f4934b7f5b6eaf72205551d4c719120daaba8fc7bd95d5f12c6672ea，Hello 346237ecfe2c82434d2f2b5ad07d569fcee78d990103f65b15b8ba8d6b516ad2。本机证据目录 F:/source/TUFF-PL-0101/evidence。当前 Linux glibc 和密封 memfd 加载路径依赖 Linux Mixin 工具链，未验证原生 Windows、Paper/JAR 或图形客户端。未进入 PL-031。

## 2027-01-01 动态插件 M2、M3 本地预览（PL-031～060）

- 仍基于 feat/plugins-and-mods 的 4d9588d3d0b26889c2440a0b19d3e19c4753b7a4 和未提交的 M1 工作树。保留既有网络、玩家、Mixin 和规划改动。中等思考等级子智能体分别实现挖掘接点、事件表、私有数据与保护示例、后台执行器、服务代理和实服夹具。WSL2、GNU 13.3、Ninja、Release、jemalloc、LLVM 18，独立增量镜像与回环临时服。未提交、未推送、未发布，无新增提交号。
- PL-031～038 在 mods/plugin_loader/bridge/mining、runtime/events、host/hub、host/game、src/network/server_main.cpp 和 src/world/entity/player_game_mode.cpp 接通玩家生命周期与按 World 绑定的挖掘回调。原生检查通过后、isBeehive 和掉落前允许单向否决，成功事件在实际移除与结算后发出，延迟挖完时单独纠正。直接包沿用 Session::playerAction 原有刷新和 ACK。接点使用 TUFF_PLUGIN_LOADER 条件编译，仍由 tuff_core 的命令 Mixin 注入加载器。构建混合示例时统一生成单元编译参数，原有苹果 Mixin 的 6 个返回点与保护示例的 isBeehive 锚点均命中。
- PL-039～046 SDK 1.1 增加事件、动作、配置与键值接口，runtime/storage 管理私有目录、临时文件和备份。examples/protection 和 examples/apple_reward 两个独立 C++ 库可直接在线装入。奖励在后续管理边界核查连接、实体、维度和代际，再走原生拾取、创造消耗及生存溢出路径。tests/mining.py 在无 Mod、加载器、Carpet + Servux + 加载器三种真实服务端通过，核对创造/生存、延迟、ABORT、重复 STOP、原生拒绝、方块与裂纹、磨损、统计、满背包、最后空位 63→64 及溢出捡回至 65、假人、错误配置不替换、保护区重启恢复。tests/event_trace.py 检查登录、断线、停服、前后事件与结果 ID、观察者不可领奖及五 Mod 共存，合并示例时两处成功挖掘合计 4 个苹果。旧 example.protect_diamond 单独调用 blockUpdate，叠加网络原逻辑会发两次同状态更新和一次 ACK，动态保护独立否决只发一次纠正。保留原示例。
- PL-047～055 runtime/worker 和 services 负责限额、回投、取消、排空与可撤销代理。host/instance、host/host 与 host/hub 处理注册、隔离、故障和诊断。tests/transactions.py 验证玩家任务在同 UUID 重连后丢弃，另测下界往返、旧句柄、线程和启动依赖。tests/required.py 验证缺少必需保护时无 LISTENING、反复否决、抛错后全服拦截、坏候选回滚、恢复、控制台解除与重启。运行时故障默认停用普通插件及硬依赖消费者。保护错误会保留宿主拒绝策略。仅进程内可信插件。
- PL-056～060 从 plugin-updates/<id> 准备同 ID 不同版本候选，独立实例和映像，候选不写私有数据，硬依赖集合变化、仍被依赖或仍有后台任务的替换均拒绝。管理边界完成切换，不覆盖磁盘原包。tests/ops.py 检查实际装载、饱和与跨插件进度、慢回调、抛错、隔离进程 SIGABRT、停用超时与重试、服务换版与旧代理、菱形依赖逆序清理。20 次队列插件启停对比，映像保持 2 个、106448 字节，进程 RSS 159800→159804 KiB，线程 47→47。坏候选和成功候选分别新增一个常驻映像。故意阻塞 80 ms 的命令测得 80.105 ms 回调，最长控制台响应 80.55 ms，故意拖延取消的管理边界最大 50.240 ms。均为单轮诊断，不是逐刻 MSPT 或延迟上界。实服脚本和其他构建可能同期执行。
- [安装和测试](../mods/plugin_loader/README.md)与[恢复和降级](../mods/plugin_loader/OPERATIONS.md)。独立 Mod 目标 plugin_loader_tests 通过，ninja -C b -j8、ctest --test-dir b --output-on-failure -j5 通过 204/204，用时 37.08 s。新版 Hello 实服启停 100 次、原 1.0 二进制另测 2 次。关闭加载器后重新编译，SHA256 与 M1 的 plain 二进制完全相同，nm 无插件符号且 inotify 无目录访问。恢复加载器后重编哈希仍为 2ea8bc924cd65735ef5fb273d5298ee780b6e8674d1b26d4364564a0c045858f。复核目录 F:/source/TUFF-PL-0101/m23。
- 范围限制：实服额外验证连续 12 个挖掘动作跨过必需保护换版，动作 3～5 由 1.0.0 否决、6～14 由 1.2.0 否决，方块与内容物保留。冻结 GT 27 内两次有效挖掘，加载器版增加 2 个苹果、叠加旧奖励 Mod 增加 4 个。未跑 Mojang Java 26.1 服务端差分、图形客户端、Windows DLL 或长时间生产服压力，未逐项注入系统断电、任意原生内存破坏、插件私建线程、所有回调中的无限循环。仅支持指定玩家挖掘链和苹果奖励。未进入 M4。

## 2027-01-01  动态 C++ 插件 M4 预览及 Bukkit 能力盘点

- 在 feat/plugins-and-mods 的 4d9588d3d0b26889c2440a0b19d3e19c4753b7a4 和既有未提交 M0–M3 等改动上继续。未提交、未推送。按 [M4 设计](../docs/plugin-roadmap.md) 对照 TUFF 26.1 的真实操作入口和 Spigot Javadoc 索引，未运行 Java/Paper 差分。
- mods/plugin_loader 的 sdk、bridge、host、runtime、examples、tests 和 build.cmake 增加 ABI 1.2、世界和实体句柄、四个领域子表、交互决策、只读后置、频道隔离、临时票和存档扩展。宿主改动覆盖 src/network 的 server_main、session、菜单及 src/world 的交互、实体、碰撞后的玩家位置提交、世界更新和存档入口。无加载器的通用实体解码也保留 tuff:plugin_data，避免子类校验误拒绝该字段，不放宽其他字段校验。
- WSL2 Linux x86-64，Release，GCC 13，Ninja，jemalloc。独立 plugin_loader_tests 通过，完整 CTest 204/204。协议 775 实服回归含 M4 交互、网络、服务器、三个存档阶段、Home、生命周期、100 次热启停、旧版 Hello、故障恢复和保护。五 Mod 组合下 event_trace、interaction、domains 通过。全程仅使用临时测试副本。
- [接口与限制](../docs/plugin-m4.md) 和 [事件清单](../docs/bukkit-events.csv) 分开标明已接入及未覆盖。未达 95% 目标，无 Java JAR、Windows DLL 或完整 GUI 支持，未复测无加载器性能，未将全部 PL-061 至 PL-086 标为验收完成。

## 2027-01-01  动态 C++ 插件 M4 玩法扩展，SDK 1.3

- 在 feat/plugins-and-mods 的 4d9588d3d0b26889c2440a0b19d3e19c4753b7a4 及已有未提交内容上继续，未提交、未推送。mods/plugin_loader 下更新 SDK、桥接、分发、宿主、测试与构建。动作修改按监听器暂存。加入虚拟菜单、方块物理、战斗与生成掉落、合成与生产、跨维及载具。核心变更涉及 src/network、src/world 及 include/tuff/simulation 的容器、红石和流体可选宿主接口。依据 26.1 现有模拟入口及同批 Spigot 类型索引，未做原版或 Paper 差分。
- WSL2 GCC 13 Release，加载器专用测试通过，CTest 204/204，单加载器 16 组集成脚本通过，单端五组最终专项与五 Mod 组合七组串行复测通过。关闭插件宏后 30 个编译单元语法检查通过。并发停服在 1.2 和 1.3 组合服都观察到未保存区块报错，未修改区块管理器。详见 [复测、条件与未解决项](../docs/plugin-1.3.md) 和 [部分事件映射](../docs/bukkit-events-1.3.csv)。

## 2027-01-02  停服区块持久化与动态插件 SDK 1.4

- feat/plugins-and-mods，基线 4d9588d3d0b26889c2440a0b19d3e19c4753b7a4 加既有工作区改动。未提交、未推送。只用临时存档。先修 src/world/level/chunk_manager/lifecycle.cpp 的停服卸载阶段光照重标脏，再处理 residency_persistence.cpp 的关箱事件等待。tests/world_chunk_manager_tests.cpp 验证光照持久化、箱盖事件、关服不加刻与重载。原版 26.1 已有模拟入口与 TUFF 自身存储生命周期为依据，未执行 Java/Paper 差分。
- mods/plugin_loader 的 sdk、host、bridge、runtime、examples、tests、build.cmake，src/network 的服务端和会话，src/world 的天气、实体和物品路径增加按坐标访问容器、Boss 血条、经验、治疗、复活、点火、投射物、天气、聊天及指令改写。修正点火解冻，订阅位图扩展至 65 种事件。
- WSL2 Linux x86-64，GCC 13 Release。最终完整 CTest 204/204，加载器专用测试通过，单加载器 21 组、五 Mod 12 组集成通过。最终停服并发 27 组通过，含 9 次容器重开核对。关闭加载器宏的 32 个编译单元语法检查通过。详见 [原始故障、测试条件和未覆盖路径](../docs/plugin-1.4.md) 和 [部分事件映射](../docs/bukkit-events-1.4.csv)。未验证 95% 目标。

## 2027-01-02 独立 Mod 仓库与主线合并

- 宿主以 e803252 为拆分基线。f5985e7 只保留 tools/mixin 的编译期加载器与 example.apple，迁出 253 个文件。Carpet、Servux 和其余六个示例见 [mods d2233b3](https://github.com/Tuff-MC/Tuff-Mods/tree/d2233b30a16c18a43e9a3f2e14fb4012d3add04f)，动态插件加载器、SDK、示例和文档见 [plugin-loader 4ed51a5](https://github.com/Tuff-MC/Tuff-Plugin-Loader/tree/4ed51a57b8d678c9a6b14ea75b14832206f1dfcb)。迁移时逐个比较非 Markdown 文件的 Git 对象。原有条件编译的宿主接入点保留。
- CMakeLists.txt 仅为显式选择的目录执行可选 configure.cmake 和 build.cmake。Carpet 的全局定义移到外部仓库。WSL2 / GCC 13 做无 Mod 配置检查，未引入外部源文件与扫描器。缺失清单、重复选择均在配置时拒绝。安装与信任边界见 docs/mod-development.md。
- 独立苹果示例 Release O2 构建，CTest 204/204，通过编译清单和规划器测试。tools/mixin/test_apple.py 双客户端临时世界两次通过。旧客户端没有报告着地，满背包挖泥土在 1.5 秒时失败。单独延至 4 秒或发送协议 775 的 33 号着地包都通过。保留 1.5 秒并补发着地包，依据 src/network/session.cpp 和 src/world/entity/player_game_mode.cpp 的空中挖掘倍率。未修改挖掘行为。
- 从远程重新克隆两个仓库。三个外部 Mod 在标准目录通过 Mixin 生成，苹果与 mods/examples/protect_diamond 另验 7 个注入位置。五 Mod Release O3 增量构建在隔离副本复用原有构建目录布局，额外将外部钻石块保护示例复制到旧示例路径。五项内嵌清单正确，动态库 SDK 独立测试和容器 TCP 测试通过。2aa4922 按 mods 的 carpet/fake_player.hpp 中 stop 与 attackTarget 保留的五次冷却，调整可选联机测试。两次实测假人挖钻石块失败、挖石头成功、回收一枚苹果。
- 组合构建中 Servux 编解码与任务、服务端清单、Mixin 规划器四项 CTest 和 Carpet 菜单、玩家、持久化三项单独测试通过。
- 本轮验证 Linux 生产入口及测试客户端。未做 Windows 构建、官方服务端差分或吞吐量复测。
