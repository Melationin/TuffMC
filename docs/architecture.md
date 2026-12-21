# TuffMC 架构总览

本文档描述 **TuffMC**（C++20，`namespace tuff`、`include/tuff/`）的当前代码组织、模块边界与核心运行机制。具体子系统细节见 [文档索引](README.md)，行为偏差与待完成项见 [兼容性边界](compatibility.md)。

---

## 1. 目标与分层防火墙

CMake 将项目划分为严格单向依赖的静态库与可执行目标：

```text
tuff_allocator  (OBJECT: jemalloc / system，由可执行目标链接)
tuff_block_data (方块注册表、状态、光学元数据与 NBT)
       ▲
tuff_scheduling + tuff_item_data (调度队列与物品注册表)
       ▲
tuff_simulation (共享 Tick 阶段、方块行为模板、碰撞与轻量世界)
       ▲
tuff_core       (模拟核心：方块、方块实体、流体、区块、光照、世界生成、实体/AI、物品/战利品、GameEvent、命令)
       ▲
tuff_protocol   (协议 775：StreamCodec、Packet 读写、Session、Outbox、菜单同步)
       ▲
tuff_server     (可执行文件：原生 TCP 服务端，可选 -DTUFF_BUILD_VANILLA_SERVER=ON)
tuff_cli        (可执行文件：离线回放与诊断工具)
tuff_client     (可执行文件：Windows 轻量调试客户端，可选 -DTUFF_BUILD_CLIENT=ON)
```

只运行固定范围模拟时，可单独构建 [轻量世界与共享 Tick 逻辑](simulation.md)。完整 `World` 和 `FixedGridWorld` 都调用 `sim::SimulationTickPhases`，各自提供存储、可刻范围及事件处理。

**核心不变量**：
- `tuff_core` **严禁** `#include "tuff/network/*"`；核心只通过 `WorldObservers`（`include/tuff/world/level/world_observers.hpp`）向网络层暴露可选观察回调。
- 网络断连、协议编解码错误或输出队列积压只会关闭对应连接，不得中断或改变核心刻更新顺序。

---

## 2. 零虚表核心对象模型

为压缩内存占用并消除热路径虚调用开销，Tuff 对高频静态/半静态对象采用零虚表设计（由 `static_assert(!std::is_polymorphic_v<...>)` 静态保证）：

- **`Block` 与 `BlockState`**（`include/tuff/world/block/block.hpp`）
  - 每个方块类型为进程级单例 `const Block`（`Blocks::STONE` 等，由 `scripts/generate_blocks_data.py` 从 26.1 官方导出生成）。
  - `BlockState` 仅占两个机器字（`const Block*` + 状态 ID），拷贝与类型比较（`state.is(Blocks::...)`）为 O(1) 指针/整数比较。
  - 方块行为拆分为按族注册的函数指针槽位（`BlockBehaviours`、`BlockEntityBehaviours`、`BlockInteractionBehaviours`、`BlockSignalBehaviours`、`BlockRandomTickFn`），按方块家族分散在 `src/world/block/blocks/*.cpp` 与 `src/world/block/redstone/*.cpp`。
- **`BlockEntity` 与 `BlockEntityTypeDesc`**（`include/tuff/world/block/entity/block_entity.hpp`）
  - 非多态基类 `BlockEntity` 携带 `BlockEntityType` 枚举标签与 `extraNbt`（无损保留未建模扩展字段）；`blockEntityCast<T>` 基于编译期 `matchesType()` 做零 RTTI 转型。
  - 静态描述表 `kTypeDescs` 按 `uint8_t(BlockEntityType)` O(1) 索引 `create` / `saveAdditional` / `loadAdditional` / `preRemoveSideEffects` / `analogOutput` / `tickServer` / `onLoaded` / `onAttach` / `onDetach` / `triggerEvent` 等钩子。
- **`Item` 与 `ItemStack`**（`include/tuff/world/item/item.hpp`、`item_stack.hpp`）
  - `ItemStack` 直接持有 `const Item*`（`sizeof(ItemStack) <= 32`），协议物品 ID 通过 `Registry::itemId(const Item*)` O(1) 查表。

---

## 3. 统一 Codec 层

- **`tuff::codec::NbtCodec<T>`**（`include/tuff/core/codec.hpp`）：统一的强类型 NBT 编解码接口，返回 `CodecResult<T>`（携带 `CodecErrorCode` 与错误路径信息），覆盖方块状态、物品堆叠、组件、实体、`VibrationData` / `VibrationInfo` / `VibrationSelector`、`SculkChargeCursor`、`WardenSpawnTracker` 等。
- **`tuff::net::StreamCodec<T>`**（`include/tuff/network/stream_codec.hpp`）：协议 775 字节流编解码抽象，与 `tuff_core` 解耦。

---

## 4. `World::tick` 阶段流水线

`World::tick()` 严格对齐 26.1 `ServerLevel.tick` 的阶段边界，绝不把不同类型的更新合并成单一泛化刷新：

1. **推进 `gameTime` 与共享时钟**（多维度由 `ServerWorldSet` 驱动单次时钟推进）。
2. **方块计划刻**（`LevelTicks` / `LevelChunkTicks`，每刻预算上限 65,536，按 `triggerTick` / `priority` / `subTickOrder` 收集后统一执行）。
3. **流体计划刻**（独立 `LevelTicks` 容器，共享 `nextSubTickCount`，按精确 `Fluid` 身份派发）。
4. **区块源刻**（随机刻、加载票过期与异步区块任务泵、`WorldGenScheduler` 完成安装与 `LightService` 发布接收）。
5. **方块事件（`BlockEvent`）**（按首次入队顺序去重，执行中允许追加；经 `Block::triggerEvent` → `BlockEntityTypeDesc::triggerEvent` 派发至活塞、音符盒、箱子、潜影盒、饰纹陶罐、钟、末影箱、刷怪笼、末地折跃门；成功事件立即通知观察者）。
6. **实体刻**（按注册顺序推进，刻内新增延后一刻，未达 `EntityTicking` 区块暂停；涵盖简单实体、投射物、载具、生物 AI 与玩家）。
7. **方块实体刻**（移动活塞、容器休眠/活跃刻、通用方块实体刻如幽匿振动系统、`SculkSpreader`、钟、唱片机、营火等）。
8. **实体管理与清理**（延迟移除、空间分区同步与周期内存压缩）。

---

## 5. `GameEvent` 与幽匿振动管线

- **注册与空间派发**（`include/tuff/world/level/gameevent/game_event.hpp`）：60 项 26.1 官方事件、5 个标签、按 `16×16×16` 区段索引的 `GameEventDispatcher`；支持 `Unspecified` 与 `ByDistance` 稳定排序、嵌套重入计数 `processingDepth` 安全延迟增删及卸载区块自动清理。
- **振动系统**（`include/tuff/world/level/gameevent/vibration_system.hpp`）：1 tick 候选筛选（近距优先、同距高频优先）、6 方向 `1e-5f` 偏移 3D DDA 羊毛遮挡检测、潜行/旁观/羊毛与物品减震过滤、旅行时间 `floor(distance)` 与 3×3 邻近区块可刻门槛。
- **幽匿方块与实体**（`include/tuff/world/block/entity/sculk_entities.hpp`、`src/world/block/blocks/sculk_blocks.cpp`）：通过 `BlockEntityTypeDesc::onAttach` / `onDetach` 自动管理监听器生命周期，覆盖 `SculkSensor`（含紫水晶 `#minecraft:vibration_resonators` 共振）、`CalibratedSculkSensor`、`SculkShrieker`（含 `ServerPlayer::wardenSpawnTracker` 与 40 格黑暗效果）与 `SculkCatalyst`（`ByDistance` 消耗死亡经验并驱动 `SculkSpreader`）。

---

## 6. 并发与后台服务

- **`LightService`**（`include/tuff/world/light/service.hpp`）：每个维度独立后台线程串行执行光照传播，通过 `shared_ptr<const BaseChunk>` 或主线程安全区段直读访问几何，结果经无锁 SPSC 队列发布为只读 `LightChunkSnapshot`，并由区块代次（epoch）拦截过时提交。
- **`WorldGenScheduler` & `WorldChunkManager`**（`include/tuff/world/levelgen/worldgen_scheduler.hpp`、`include/tuff/world/level/world_chunk_manager.hpp`）：后台线程池按 26.1 `ChunkStatus` 依赖推进生成阶段，专用 I/O 线程负责 Anvil `.mca` 异步读写，主线程不阻塞磁盘 I/O。

---

## 7. 内存与分配策略

- 默认链接 `jemalloc`（经 `include/tuff/core/allocator.hpp` 与 `-DTUFF_ALLOCATOR=jemalloc|system` 切换）。
- 区块区段按 palette 最小位宽动态压缩（单值 0-bit / 8-bit / 16-bit），空区段零分配；计划刻使用紧凑 32 B `QueuedTick` / 16 B `TickKey`，热点查找使用开放寻址哈希表（见 [hash-tables.md](hash-tables.md)）。
