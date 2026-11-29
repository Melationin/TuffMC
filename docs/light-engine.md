# 26.1 光照数据、传播与协议（L-1/L-2a/L-2b/L-3）

## 当前边界

L-1 已实现天空光/方块光的数据层、官方方块光学元数据、主线程到单写者后台线程的快照交接和代际失效。L-2a 在同一 worker 上实现真实方块光传播；L-2b 根据每列天空入口实现满光向下、侧向衰减、共享面遮挡、跨 section/chunk、负高度和无天空光配置。L-3 已把同一加载代、完整已发布快照接入协议 775 的初始区块包和后续 `light_update`。`blockLightComplete`、`skyLightComplete`、完整 `propagationComplete` 与 `protocolReady` 是不同条件；未知光学状态不会伪装成可发送光照。

`World::enableLighting()` 仍是显式的 World 级入口；native `redstone_vanilla_server` 在导入或构造固定世界后启用。核心 tick 不等待 worker，也不在方块写入时扫描区段。Anvil 的 `SkyLight`/`BlockLight`/`isLightOn` 读写已在托管路径与只读导入路径上实现，见下文「Anvil 光照持久化与当前边界」；尚未覆盖的只有整图夹具与真实客户端/原版逐 tick 差分。

区块自身的 16 位 block-state palette 仍是追加式实现：当前 4096 格容量不会越界，但长期反复改写同一区段可能把已经不再被任何格引用的历史状态保留到 palette。T-4/W-2 接入完整区块生命周期和持久化前必须增加空闲项复用或压缩；不能把“当前支持方块集合暂时构造不到 4097 次变更”当作完整 26.1 契约。

## 光层数据

`include/redstone/light.hpp`：

- `LightLayerSnapshot` 区分 `Missing`、`Uniform`、`Mixed`；mixed 使用恰好 2048 bytes 的 nibble 数组。
- 索引严格为 `y << 8 | z << 4 | x`；偶数索引在低半字节，奇数索引在高半字节。
- `LightLayer::Block=0`、`LightLayer::Sky=1`，一个 `LightSectionSnapshot` 同时保存两层，两层不共享数据。光学输入的 `cells` 为空表示整个 16³ section 都使用 `palette[0]`；只有非均匀 palette 才保存 4096 个索引。
- 光 section 范围由 `minBlockSectionY - 1` 起，数量为 `blockSectionCount + 2`；输入由 `LightService` 校验连续且完整。
- 发布单元是 `std::shared_ptr<const LightChunkSnapshot>`。后续改动复制受影响的 section，旧读者持有的 chunk/section 保持不变。

## 方块光学元数据

`Block` 注册时为每个 schema variant 准备 `BlockLightProperties`，运行热路径只按状态直接读取，不再查字符串或扫描碰撞形状。字段独立保存：

- `emission`
- `dampening`
- `canOcclude`
- `useShapeForLightOcclusion`
- `propagatesSkylightDown`
- 六个方向的官方面矩形 mask；只有 `useShapeForLightOcclusion` 状态引用预构建 mask，和碰撞形状完全分开。

数据来自未修改官方 26.1 `server.jar`（SHA-1 `3872a7f07a1a595e651aef8b058dfc2bb3772f46`）的离线 Java 探针，不覆盖 `assets/protocol775`：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File validation/vanilla26_1/run_light_metadata.ps1
python validation/light_metadata/generate_cpp.py `
  --tsv assets/light26_1/block_light.tsv --out src/light_metadata.inc
powershell -NoProfile -ExecutionPolicy Bypass -File validation/vanilla26_1/run_light_occlusion.ps1
python validation/light_metadata/generate_light_occlusion.py `
  --tsv assets/light26_1/block_light_faces.tsv --out src/light_occlusion.inc
```

资产包含当前注册名单的 68 个方块、2,366 个官方状态，manifest 位于 `assets/light26_1/manifest.json`。TSV SHA-256 为 `d2e60ad07a59b1ec0a1f2550c3127ee5f937a2f3b85183f9db145522bb8fac49`。C++ schema 中不存在的官方组合不会伪造；没有官方记录的 extension/后注册状态显式返回 `supported=false`。`light_metadata_asset` CTest 会核对 manifest、唯一键、行数和生成表是否陈旧。

`hasDifferentLightProperties` 与 `LightEngine.java:42-49` 一致：同一状态返回 false；emission 或 dampening 变化、任一状态使用 shape-for-light-occlusion 时返回 true。`canOcclude` 是独立元数据，不额外加入这个 Java 判定。未知元数据保守返回 true。空 section 的 false/true 转换由 `hasDifferentSectionLightProperties` 单独处理。

`block_light_faces.tsv` 由同一官方 JAR 导出 44 个 `useShapeForLightOcclusion` 状态的六方向面矩形，归并为 20 个唯一 mask；没有从碰撞形状推导，也没有按方块名猜测。传播使用 `Shapes.faceShapeOccludes` 的并集覆盖判据：分别取源状态在传播方向、目标状态在反方向的面形状，二者必须覆盖完整 16×16 面才阻断。缺失光学状态的区块不会产生 `blockLightComplete=true`。

## 后台交接

`LightService` 是每个启用世界自己的单写者 executor：

1. 主线程构造完全拥有的 `LightChunkInput`：区块坐标、连续光 section、per-section palette/cell 索引、双层光值和 `BlockLightProperties`。不传 `World`、内部 palette 或可变注册表指针。全空 section 和上下 padding 复用世界内同一组不可变输入；均匀非空 section 只保存一个 palette 值。
2. 普通方块写入提交一条完全拥有的 `LightCellUpdate`：chunk key、加载代、section/格坐标、新 `BlockLightProperties` 和 section 空态。worker 不借活 `World::Chunk`、`Section` 或 palette 指针，也不在传播线程重读方块。单生产者的固定环只负责低开销交接；环满时当次记录在服务互斥锁下按提交序号合并到 pending，旧环记录随后 drain 也不能覆盖较新的值。因此合法更新不会因容量或通知时序丢失。加载、section-empty、cell 和 unload 继续按区块合并；`Stats::rejected` 只记录关闭后的提交、非法输入或旧加载代。
3. worker 每次从 pending map 最多取 `min(batchSize, maxQueuedCommands)` 个区块，执行 PRE_UPDATE 类操作。方块光和天空光各自拥有 check/decrease/increase 队列并依次完全排空。天空光先按 `ChunkSkyLightSources` 的垂直相邻面判据维护每列入口，再直接填充入口以上为 15，只从入口边界和相邻低入口的侧向边入队。天空数据保持稀疏：未存储 section 不是普通 0 层，查询取最近上方已存层的底平面；只有偏离该派生值或相邻非空区段需要时才分配。顶部 padding 可由入口向下传光，底部 padding 可由相邻非空区段实际存储，超出光照 section 范围才读取为 0。未加载水平邻区块按 Java 读取屏障阻止传播。
4. 加载区块时扫描真实方块光源和天空入口；加载/卸载后从相邻已加载区块的边界格重新发起两层 increase/decrease，使跨 chunk 两侧收敛。普通方块变更只更新受影响天空列并检查对应格，不扫描整块或全区块。
5. worker 对受影响 section 分配真正可变的工作副本，仅在完整处理完成后转换为 `shared_ptr<const LightSectionSnapshot>` 发布。未变化 section 继续复用不可变快照。worker 入睡前发布等待序号；producer 在可见数据之后推进该序号并只在实际休眠时通知，通知早于 wait 或晚于状态检查都不会留下无人唤醒的队列。
6. 一个 worker revision 的全部脏区块作为一个不可分割批次交给主线程；`World` 线程调用非阻塞 `drainPublished()` 后才更新 latest 并触发 callback，因此读者看不到同一批次的一半。未 drain 的同区块旧结果被新批次替换，内存和 `pendingPublications` 不会随同一区块的写入代数增长。callback 不运行在 worker。生命周期 epoch 标识加载代；revision 是单写者按完成批次递增的发布序号，独立于无序 pending 批次携带的输入请求号。同代结果在完整批次后可见，卸载/重载后的旧代一律拒绝。

零拷贝晋升与几何重定基：`ChunkHolder::promoteProtoToWorld` 用 `BlockSection::share()` 把生成期区段共享给 World 区块（区段内容不变），因此安装不需要重算光照。`World::installGeneratedProtoChunk` 在 `LightService` 已登记该区块时调用 `rebindChunkGeometry()`：worker 保留已发布的方块光/天空光层、协议基准与天空光列源，只把直读源从 ProtoChunk 句柄切到 ChunkMap 直读并释放句柄（`Stats::rebindings`）；`directWorld` 不可用或区块未登记时才退回 `reloadChunkLight()` 整块重提交。句柄被 `markInvalidated()` 后、重定基命令生效前，读段回退到 ChunkMap 直读；ChunkMap 读区段与晋升持有同一把 holder 锁，因此该窗口不会读到空几何。50×50 `--light --install` 基准中 2500 次安装从“每次整块重算”变为 2500 次重定基：端到端 80.2 s → 10.7–14.0 s（maxopt / 通用构建），光照 worker CPU 78.7 s → 9.4–10.2 s，结束 RSS 5.4 GB → 0.81–0.83 GB（同机、同命令）。

默认每次最多取 1000 个区块（另受 pending 容量配置约束）。每区块 pending 状态只保留最新 load、按 section 合并的 cell delta 和每 section 最新空态；已 drain 的发布结果也按区块合并，不随写入代数无限增长。unload 会立即对读者失效，并作为有序 tombstone 保留到 worker 清除旧内部代；若其后立即 reload，worker 先清除旧代再安装完整新快照。worker 错误保存在 `workerError()`。`close()` 停止接收新命令、排空 pending 并 join。`World::~World` 与 `disableLighting()` 会先关闭 worker。

`World::loadChunk`、`unloadChunk` 和成功生效的 `setBlock` 在 opt-in 时分别提交不可变初始快照、代际失效和自有光学 cell 变更。每个 World chunk 的加载代随首次加载和同坐标 reload 推进；旧代 cell 与旧代完整快照都在 worker 安装前被拒绝。两层传播都只在 worker 内进行；主线程不等待，也不读取活区块进行传播。挂钩位于既有方块状态写入之后、原更新回调之前，保持现有更新、tick 和广播顺序。`rawSetBlock` 是导入/测试的原始写入，不产生逐格光照任务；`importWorld` 完成 raw block 写入后调用 `refreshLightSnapshots()`，用当前权威区块状态替换导入前排队快照。

天空存储资格按本批权威的 3×3×3 非空状态更新。已发布但本批没有重算资格的目标区块仍保留其真实 raw 层作为跨边缘写目标；本批涉及的区段以新状态覆盖旧资格，被删除的层不会从旧快照复活。

## 协议光照

`ClientboundLevelChunkWithLightPacket` 和后续 `ClientboundLightUpdatePacket` 都只读取 `LightChunkSnapshot`，不读取活 `World`。worker 发布 ready 快照时计算相对上一个 ready 快照的 `changedSections`，以 `deltaBaseRevision` 标出基准，并合并尚未 drain 的同代后续修改；中途 drain 的 incomplete 快照不推进该基准。Session 正常只读取这份不可变增量清单；若最终会话的上一发送 revision 仍不等于基准，则只为该 chunk 回退到当前快照的全量光照，不逐 tick 扫全部区块。网络写线程随后读取不可变快照并打包每层 2048 bytes 的 nibble。非均匀值与均匀非零值发送 data mask 和数据，显式存储的均匀零发送 empty mask；raw `Missing` 对应原版 `getDataLayerData == null`，首包和增量都不设 data/empty mask，不能伪造成零层。这样 `Missing`、存储 0、存储 15/mixed 不混用，上下额外 section 也按 `minLightSectionY + index` 编码；缺层的客户端状态由普通 section 生命周期移除，而不是光照层清除。

- 初包在 `level_chunk_with_light` 的区块、高度图、section 和方块实体之后写四个 bitset、天空数据列表、方块数据列表。快照坐标、高度范围、生命周期或 `protocolReady` 不符时拒绝编码。
- 增量由 worker 计算并累积实际改变的区段索引，主线程不比较整段、不扫描 per-session 全区块；编码仍在 writer 中进行，不复制整区块或全量 nibble。普通方块变化仍在同一 chunk broadcast 阶段批量读取，成功方块事件仍立即发送。
- `World::tick` 在普通方块广播之前 drain 完整光照批次，因此 `light_update` 保持先于该阶段的方块变化包。初始区块未发布时，Session 只记住待发送区块，不等待 worker；玩家位置延后到区块包已排队之后，避免客户端先进入无区块状态。
- 每个已发送区块持有一个加载代 validity token。玩家离开视野或 World 显式 unload 都会立即使已排队但尚未编码的旧动态光照失败；World load/unload 通过独立主线程 observer 通知每个 Session，不依赖玩家坐标变化。`light_update` 拒绝跨 chunk 坐标或生命周期比较，协议错误只关闭对应连接，不会抛穿 `World::tick`。首包不单独取消，确保 `chunk_batch_start`、有效区块、`chunk_batch_finished(count)` 在 FIFO 中一致；显式 unload 的 `forget_level_chunk` 排在该批之后，同视野 reload 会等待新 epoch 的 ready 首包。
- 无天空光世界不生成虚构满光。输入 raw sky layer 若缺席则不发送 sky data；Java 风格的显式均匀零则只发送 empty mask。`protocolReady` 只在该世界两层求解、已发布快照和光学元数据均完成时为 true。
- 未知光学状态或未完成传播继续保守地保持 `protocolReady=false`。这类区块不会发送伪光照，也不会阻塞主线程；初包和玩家位置保持待发，直到后续完整快照出现。

## 高度图

同一地基同时实现 26.1 `Heightmap` 数据。六种 `Heightmap.Types` 的 id、序列化键和 Usage 独立定义；final chunk 按 `ChunkStatus.FINAL_HEIGHTMAPS` 创建 `OCEAN_FLOOR`、`WORLD_SURFACE`、`MOTION_BLOCKING`、`MOTION_BLOCKING_NO_LEAVES` 四张 live map。世界生成阶段的 `*_WG` 类型可由类构造，但当前没有生成阶段，也不放入 final chunk。

- 每列使用 `ceil(log2(worldHeight + 1))` 位，默认世界高度 384 时为 9 bits、256 列、37 个 `uint64_t`，与 `SimpleBitStorage` 的 little-endian 字段布局一致。
- `primeHeightmaps` 先清空四张表，再从最高 section 顶向 minY 扫描，因此重复 prime 或二次导入会把已变空的列恢复到 `minY-1`。
- `LevelChunk.setBlockState` 的四表判定语义保持为 `MOTION_BLOCKING`、`MOTION_BLOCKING_NO_LEAVES`、`OCEAN_FLOOR`、`WORLD_SURFACE`。共用早退取四张 `firstAvailable` 的最小值，保证低 `OCEAN_FLOOR` 不会被高水面挡住；深写在同一列只做一次状态谓词计算。删除顶层时四张待重扫表共享一次列扫描，各表仍独立选择首个命中。
- 16 对齐世界直接复用 `World::setBlock` 已定位的 `Chunk`：从 `y-1` 起每降到一个光 section 时只取一次 `const Section&`，`hasOnlyAir()` 跳过整段，非空段只沿目标列以 256 为步长调用 `Section::get`，不经过 `World::getBlock`。非 16 对齐 `minY` 继续使用原有逐格路径，所以现有模拟布局、谓词和结果不变。诊断开关可记录扫描次数、访问/跳过 section 和直接读取格数，默认关闭。
- `World::primeHeightmaps()` 在 `importWorld` 的 raw block 写入完成后重建；正常 `setBlock` 通过一次区块定位实时更新，`rawSetBlock` 不自动更新。

高度图允许非 16 对齐的既有 `minY` 模拟输入；只有需要 `y >> 4` section 键的光照入口会显式拒绝这种世界，禁用光照的模拟契约不变。

当前没有注册 `LeavesBlock`，因此 no-leaves 类型对已注册状态使用同一 motion-blocking 谓词；未知导入方块不伪造 leaves 身份。协议仍沿用既有区块编码高度图，尚未切换到这份 live map。

## Anvil 光照持久化与当前边界

L-4c 对照 26.1 `SerializableChunkData` 接入了 Anvil `BlockLight`、`SkyLight` 与 `isLightOn` 的读写与生命周期管理：

- 解码阶段读取 chunk 根节点的 `isLightOn` 与各 section 的 `BlockLight` / `SkyLight`（含上下边界纯光照段 `minBlockSectionY - 1` 与 `maxBlockSectionY + 1`，按 2048 bytes 校验）。`isLightOn=1` 的已照明区块在 `World` / `WorldChunkManager` 载入后复用持久化光层、补建 `skyColumnSources` 并仅沿与已加载邻区共享的边界 `seedOutgoing` 补光；未载入邻区计入 `LightService::Stats::unloadedNeighborSkips` 并在 `LightService::chunkStatus(cx, cz)` 的 `unloadedNeighborMask` 暴露，不阻塞主线程等待磁盘或同步补算。
- 写回阶段依据 `WorldChunkManager` 对齐最新同代已发布方块/天空光快照，按原版规则只写非全零的 2048-byte `BlockLight` / `SkyLight` 与 `isLightOn=true`；后台保存积压或不完整光照不阻塞在线 `scheduleSave` / 自动保存，`WorldChunkManager::close()` 显式等待光照队列收敛后再落盘。`isLightOn=false`（或旧代失效回写）会清除过时 `BlockLight` / `SkyLight` 标签。
- 已覆盖：C++ 单元测试与真实 26.1 `TerrainWorldCycleFixtureProbe` 区域夹具读写循环，并用官方 `server-26.1.jar` (`RegionFile` + `NbtIo` + `DataLayer`) 回读验证 C++ 写出的 `isLightOn=true`、`BlockLight` 与 `SkyLight`。官方整图 `interop-world`（超平坦）因包含未支持方块（`minecraft:dirt`），`terrain_codec` 当前仍按 `DecodeStatus::Unsupported` 拒绝。

当前 L-4c 复核（Release + `jemalloc`，五组 × 1000 tick 交错对照）下，`redstone_tick_benchmark` 主线程 `loop_thread_ms` 中位增幅为 **+8.36%**（`<10%`），平均刻墙钟 `mean_ms` 中位增幅为 **+15.09%**（关光 `2.889 ms` vs 开光 `3.325 ms`，`over50=0`）。未在真实 Minecraft 客户端运行完整端到端游戏，也未在逐 tick 维度运行原版 26.1 全服性能差分，因此不声称原版等价。

## 聚焦验证

```powershell
cmake --build build-f7-nmake --target light_tests heightmap_tests
.\build-f7-nmake\light_tests.exe .\assets\light26_1
.\build-f7-nmake\heightmap_tests.exe
python validation\light_metadata\check.py --tsv assets\light26_1\block_light.tsv `
  --names assets\light26_1\block_names.txt --manifest assets\light26_1\manifest.json `
  --source src\light_metadata.inc --faces assets\light26_1/block_light_faces.tsv `
  --faces-source src/light_occlusion.inc
```

官方方块光差分需要工作区已有且 SHA-1 校验通过的隔离服务端：

```powershell
python validation\vanilla26_1\run_block_light_validation.py --promote-golden
python validation\vanilla26_1\block_light_differential_test.py `
  --probe build-f7-nmake\block_light_probe.exe `
  --golden validation\vanilla26_1\block-light-golden.json
```

runner 使用独立世界和 loopback 端口。每个阶段对四个受影响 chunk 调用 `ThreadedLevelLightEngine.waitForPendingTasks` 发出 POST_UPDATE fence；所有 future 完成后，agent 把取样任务排回服务端主线程读取 `LightLayer.BLOCK` 或 `LightLayer.SKY`，tick 本身不等待。天空夹具还同时记录指定 section 的 raw layer 是否缺席。它不使用固定睡眠或伪造亮度。原始 server log、fence 记录、候选、命令和 manifest 保存在唯一运行目录。

`light` 还覆盖天空入口、露天满光、整块屋顶、侧漏衰减、开顶/复盖、同代权威刷新、加载顺序、负 y、顶部水层衰减、底部已分配光、稀疏缺层派生、删除最后锚块后的 raw 层释放、跨缺层下缘补光/撤光、无天空光配置和双层互不串扰；`heightmap` 覆盖六类元数据、四张 live map、bit storage、最小阈值反例、反向重扫、重复 prime、二次导入和 World/import 接线；`light_metadata_asset` 检查官方 TSV、面掩码、manifest 与两份生成 C++ 表一致；`block_light_differential` 比较官方五阶段 225 个方块光观察，`sky_light_differential` 比较官方九阶段 243 个天空光值及 72 个 raw-layer 缺席标记。

`light_protocol` 严格解帧初包、动态更新、显式零层、raw Missing 留空、未发布延后、动态旧包取消、首包批次计数一致、重载和仅由光照更新触发的有界积压断开；它将 `REDSTONE_PLAY_FIXTURE` 指向的文件交给官方 26.1 PLAY codec 验证。协议数值 ID 只来自 `assets/protocol775`。该验证证明线格式和不可变快照交接，不证明真实客户端渲染，也不替代 L-4 的性能/生命周期验收。
