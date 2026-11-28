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
- commit: PENDING_HASH
