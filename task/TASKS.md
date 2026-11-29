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
