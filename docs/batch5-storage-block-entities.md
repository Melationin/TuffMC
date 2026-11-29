# Batch 5 — 纯存储型 BlockEntity 的业务逻辑

对照源码：`/home/zhddsj/cpp/net/minecraft/world/level/block/entity/*.java`（26.1）、
`.../block/*.java`、`world/item/{SignApplicator,DyeItem,GlowInkSacItem,InkSacItem}.java`、
`world/item/JukeboxSongs.java`、`world/ContainerHelper.java`、
`world/RandomizableContainer.java`、`world/inventory/AbstractContainerMenu.java`、
`world/level/block/SelectableSlotContainer.java`、`world/ticks/ContainerSingleItem.java`。

本文件只记录**本批次新增/修改**的边界与剩余 TODO；
`docs/block-functionality-plan.md` 仍是总体计划，`docs/batch4-block-entity-registry.md`
是骨架阶段的基线。

---

## D0 结论先行

| 项 | 结果 |
|---|---|
| 13 种「存储型」BE 从骨架变成真实结构体 | 是（`storage_entities.hpp` 476 行） |
| 打开 `AutoEnsureOnPlace` | 是（13 种全部打开） |
| `buildUpdateTag`（协议同步） | **一律不做**，保持 `nullptr`（见 D6） |
| `supported` 变更 | **零变更**（633 → 633，见 D8） |
| 修 `generator` 的 23 个漏项 | 是，且校验为原集合的**精确超集** |
| `bed` 的 `color` 键核实 | 原版**不写**该键，Batch 4 的登记有误，已改正 |
| 测试 | 99 → **100**（新增 `storage_block_entities`） |
| `ninja` / `ctest` | 0 error、0 新增 warning；**100/100 通过** |

---

## D1 新增文件与改动量

| 文件 | 行数 | 说明 |
|---|---|---|
| `include/redstone/world/block/entity/storage_entities.hpp` | +476 | 13 个结构体 + SignTextData + 世界访问器 + 绑定入口 |
| `src/world/block/entity/storage_entities.cpp` | +1976 | NBT 编解码、create、preRemove、analogOutput、tick、交互 |
| `src/world/block/entity/storage_entities_detail.hpp` | +109 | 描述表函数指针的**声明**（见 D2 的存在原因） |
| `tests/storage_block_entities_tests.cpp` | +1627 | 13 组断言测试 |
| `src/world/block/entity/block_entity.cpp` | +121 / −46 | 13 条 `makeSkeletonDesc` → `makeStorageDesc`；`bed` 键表改正；`isSkeletonType` 从 36 项减到 22 项 |
| `src/world/level/block_updates.cpp` | +23 / −3 | BE 创建改为无条件（见 D3） |
| `include/redstone/world/block/block.hpp` | +7 | 两个 `friend` 声明 |
| `src/world/block/interaction_behaviours.cpp` | +5 | 末尾调用 `bindStorageBlockInteractions` |
| `src/world/block/redstone/signal.cpp` | +10 / −6 | 末尾调用 `bindStorageAnalogOutput` |
| `scripts/generate_blocks_data.py` | +31 | 补 `SUPPORTED_BLOCKS` 的 23 个漏项 |
| `CMakeLists.txt` | +2 / −1 | 新源文件 + 新测试 |
| `src/generated/blocks_registry.inc` | 0 | **逐字节未变**（见 D8） |

---

## D2 每种类型的实现程度

| # | 类型 | NBT | 交互 | 掉落/移除 | 模拟输出 | 刻 | 程度 |
|---|---|---|---|---|---|---|---|
| 1 | `sign` / `hanging_sign` | 完整 | 涂蜡 / 染色 / 发光墨 / 墨囊 / 蜡封拒绝编辑 | 无（原版无覆写） | — | — | **完全实现**（编辑界面除外，见 D5） |
| 2 | `banner` | 完整 | — | 无（原版无覆写） | — | — | **完全实现**（无交互，原版如此） |
| 3 | `skull` | 完整 | — | 无（原版无覆写） | — | — | **完全实现**（`ResolvableProfile` 为原始 Tag，见 D5） |
| 4 | `bed` | **空实现**（原版无覆写） | 已有床交互（Batch 1） | 无 | — | — | **完全实现** |
| 5 | `campfire` | 完整 | 放食物：**TODO** | 完整（熄灭/拆除掉食物） | — | `cooldownTick` 完整；`cookTick` **TODO** | **部分**（阻塞：`campfire_cooking` 配方） |
| 6 | `beehive` | 完整 | 取蜜/剪蜜脾：**TODO** | 完整（无覆写） | 已有（`honey_level`，Batch 4 前） | — | **部分**（阻塞：Bee 实体） |
| 7 | `lectern` | 完整 | 放书 / 取书判定 / 翻页 | 完整（掉书） | 完整（`getRedstoneSignal`） | — | **完全实现**（菜单 UI 除外，见 D5） |
| 8 | `jukebox` | 完整 | 放唱片 / 取唱片 | 完整（`popOutTheItem`） | 完整（`getComparatorOutput`） | 完整（`JukeboxSongPlayer.tick`） | **完全实现**（音效除外，见 D6） |
| 9 | `decorated_pot` | 完整 | 放入物品（同类同组件叠加） | 完整（掉内容物） | 完整（`getRedstoneSignalFromContainer`） | — | **完全实现**（`sherds` 动态掉落已有） |
| 10 | `chiseled_bookshelf` | 完整 | 放书 / 取书 + 6 个 `slot_occupied` 属性 | 完整（掉 6 格书） | 完整（`lastInteractedSlot + 1`） | — | **完全实现**（菜单除外） |
| 11 | `shelf` | 完整 | 单格交换完整；通电整排交换 **TODO** | 完整（掉 3 格） | — | — | **部分**（阻塞：`BlockUseContext` 无背包句柄） |
| 12 | `brushable_block` | 完整 | 刷子：**TODO** | 完整（内容物销毁，非掉落） | — | — | **部分**（阻塞：`BrushItem.useOn`） |
| 13 | `copper_golem_statue` | **空实现**（原版无覆写） | 换姿态：已有（Batch 1） | — | 已有（`POSE+1`，Batch 1） | — | **完全实现**（雕像/唤醒需 CopperGolem 实体） |

---

## D3 `AutoEnsureOnPlace`：原版语义与对既有测试的影响

### 发现的原版语义

`LevelChunk.setBlockState`（26.1）第 344-356 行的方块实体创建**与 `flags` 无关**：

~~~java
if (!this.level.isClientSide() && (flags & 512) == 0) {
    state.onPlace(this.level, pos, oldState, movedByPiston);   // 512 只管 onPlace
}
if (state.hasBlockEntity()) {                                   // 无条件
    BlockEntity blockEntity = this.getBlockEntity(pos, EntityCreationType.CHECK);
    ...
    if (blockEntity == null) {
        blockEntity = ((EntityBlock)newBlock).newBlockEntity(pos, state);
        if (blockEntity != null) this.addAndRegisterBlockEntity(blockEntity);
    } else { blockEntity.setBlockState(state); this.updateBlockEntityTicker(blockEntity); }
}
~~~

Batch 4 的实现把 `ensureBlockEntity` 放在 `flags & 512` 的 `else` 分支里，
这与原版**不一致**：用任意 `flags` 放置告示牌都不会建 BE。

### 本批次的修正

`src/world/level/block_updates.cpp` 改为：

~~~cpp
if (!(flags & 512)) { ... onPlace ... }        // 512 语义保持原样
// 无条件（按 AutoEnsureOnPlace 门控 + 只在该位置没有同类型存活 BE 时创建）
const BlockEntityType stateBeType = blockEntityTypeForBlock(state);
if (blockEntityTypeDesc(stateBeType).autoEnsureOnPlace()) {
  bool alreadyPresent = /* 该位置是否已有同类型且未 removed 的 BE */;
  if (!alreadyPresent) ensureBlockEntity(p, state);
}
~~~

两个刻意的偏离点，都有理由：

1. **按 `AutoEnsureOnPlace` 门控**，而不是对全部 201 个带 BE 的方块无条件创建。
   `Unknown` 与 Batch 9/10 尚未实现的类型不应该产生空壳对象。
2. **「已存在同类型 BE 就跳过」**。既有容器族在自己的 `onPlace` 里已经建过 BE
   （`chestOnPlace` / `furnaceOnPlace` / `hopperOnPlace` ...）。如果无条件走
   `ensureBlockEntity` 的「已存在」分支，会再次触发 `onBlockStateUpdated`
   （漏斗会重新注册 ticker），那会动到 `docs/update-order-audit.md` 记录的更新顺序。
   因此只在**没有**同类型 BE 时才创建。

### 对 `safesave_order_parity` / `storage` 的影响：**零**

- `safesave_order_probe` 只用 `smooth_stone` / `note_block` / `observer` /
  `moving_piston` 这些**不带方块实体**的方块，`AutoEnsureOnPlace` 分支根本不会进入。
- `storage_tests` 的夹具（箱子 / 漏斗 / 比较器 / 活塞）都是 Batch 4 之前就有
  `AutoEnsureOnPlace` 的类型，新代码走「已存在 → 跳过」路径，行为逐字节不变。
- 实测：`ctest -R 'safesave|storage'` → **3/3 通过**。

会额外标脏吗？**会，但只在真正放置「存储型」方块时**——这正是原版
`addAndRegisterBlockEntity` → `markUnsaved()` 的行为。既有测试没有改动断言。

---

## D4 `bed` 的 `color` 键：Batch 4 登记有误，已改正

逐行读 `BedBlockEntity.java`（全文 28 行）：

~~~java
public class BedBlockEntity extends BlockEntity {
    private final DyeColor color;                       // 非持久成员
    public BedBlockEntity(BlockPos p, BlockState s) {
        this(p, s, ((BedBlock) s.getBlock()).getColor());   // 由方块类型推导
    }
    public ClientboundBlockEntityDataPacket getUpdatePacket() { ... }
    public DyeColor getColor() { return this.color; }
}
~~~

**没有 `saveAdditional`，也没有 `loadAdditional`**。因此原版 NBT 里不存在 `color` 键。

Batch 4 把它登记成 `knownNbtFields = {"color"}` 的实际后果是：外部写入的 `color`
既不进 `extraNbt`、也没有任何成员消费——**静默吞掉一个字段**。

本批次改为 `constexpr std::array<std::string_view, 0> kBedNbtFields{};`。
行为变化：外部 `color` 现在走 `extraNbt` 并无损回写（`tests/block_entity_registry_tests.cpp`
的 `testKnownFieldsRoundTripLosslessly` 有断言）。

颜色的读取改为 `BedBlockEntity::getColor()`，由 `cachedState` 的方块名推导
（`red_bed` → `red`），与原版 `BedBlock.getColor()` 一致，不引入第二真值源。

---

## D5 明确留 TODO 的地方（含阻塞点）

### 1. `campfire` 的 `cookTick` / `placeFood`

需要 `RecipeType.CAMPFIRE_COOKING`：`CampfireCookingRecipe.cookingTime()` 与
`assemble(input)`。当前 `RecipeKind` 枚举里**没有** `CampfireCooking`，
`src/world/item/recipe.cpp:524` 的 `campfire_cooking` 仍落在 deferred 分支。

⚠️ `src/world/item/recipe.cpp` 的 JSON 解析属于本批次**红线**（不得改动），
因此没有在本批次补 `CampfireCooking`。已在代码里写 `// TODO`。

已实现的部分（全部有断言）：
- `Items` / `CookingTimes` / `CookingTotalTimes` 的 NBT 往返；
- `cooldownTick`（`Mth.clamp(progress - 2, 0, cookingTime)`）；
- 熄灭/拆除时掉落 4 格食物。

`placeFood` 的交互**返回 false**（不伪造"任何食物都能烤"的近似判定）。

### 2. `beehive` 的 `angerNearbyBees` / 取蜜 / 剪蜜脾

需要 Bee 实体（`net/minecraft/world/entity/animal/bee/Bee.java`）。
`assets/protocol775/entities.tsv` 里有 `minecraft:bee`（协议 id 11），
但本引擎尚未建模蜜蜂实体与 `BeeReleaseStatus` 状态机。

已实现：`bees`（Occupant 列表）+ `flower_pos`（IntArray[3]）的完整往返。
`honey_level` 的模拟输出早在 Batch 4 之前就已接好（`signal.cpp` 的
`propAnalogOutput<HoneyLevel>`），与本批次无关。

### 3. `shelf` 的 `swapHotbar`（通电整排交换）

需要 `Player.getInventory().getSelectedSlot()` 与 3 格 + 热键栏的整排轮换。
`BlockUseContext` 没有背包句柄（只有 `openContainer` / `sleepInBed` 两个回调）。

当前行为：通电时 `useItemOn` 返回 `true`（表示"方块处理了这次交互"，与原版
`CONSUME / SUCCESS` 分支的存在性一致），但**不改任何内容物**，并写了 `// TODO`。

未通电的单格交换是**完整实现**的（含 `getMaxStackSize() == 1` 的截断与
旧物品散落）。

### 4. `brushable_block` 的刷子交互

需要 `BrushItem.useOn` 的行为与 `BrushableBlockEntity.brush(...)` 的三个 transient
字段（`brushCount` / `brushCountResetsAtTick` / `coolDownEndsAtTick`），
以及 `level.scheduleTick(pos, block, 2)` 的重置刻。

`src/world/item/item_use.cpp:1903` 里 `BrushItem` 仍是 TODO，两条路径都未就绪，
因此 `useItemOn` 显式返回 `false`。

已实现：`item` / `hit_direction` / 战利品表三键的完整往返；
拆除时内容物**销毁**（原版 `BrushableBlockEntity` 既不是 `Container` 也没有覆写
`preRemoveSideEffects`，因此未刷出的物品不掉落——这是正确的原版语义，
不是"漏实现"）。

### 5. 告示牌编辑界面

`ClientboundOpenSignEditorPacket` 与 `ServerboundSignUpdatePacket` 两个网络包
尚未实现。`useWithoutItem` 已把**判定**做完整（蜡封拒绝、`hasEditableText` 检查），
但不伪造"编辑界面已打开"。

### 6. 讲台菜单

`LecternMenu`（`DATA_PAGE` 容器数据 + `SLOT_BOOK`）与
`ClientboundOpenScreenPacket` 尚未实现。`setPage` / `getRedstoneSignal` 已完整，
翻页目前只能由脚本/测试驱动。

### 7. `skull` 的 `ResolvableProfile`

按原始 `nbt::Tag` 保存（`profile` 既可能是 `{name:...}`/`{id:...}`/`{properties:[...]}`
复合标签，也可能是资源位置字符串），`getOwnerProfile()` 返回原始 Tag。
强类型化需要 `GameProfile` 与皮肤属性表，属于实体/网络层的工作。

### 8. `copper_golem_statue` 的 `createStatue` / `removeStatue`

需要 CopperGolem 实体。BE 本身**没有**持久字段（姿态在 `POSE` 方块属性里），
这部分已完全正确。

---

## D6 `buildUpdateTag`（协议同步）：本轮一律不做

13 种类型的描述符 `buildUpdateTag` 全部保持 `nullptr`。依据：

- `encodeBlockEntityUpdatePacket`（`wire.cpp`）与 `World::snapshotChunk` 的协议段
  都对 `nullptr` 直接跳过，因此**不会**向客户端发送任何 `block_entity_data` 包。
- 除网络广播外没有任何代码依赖这些 BE 的同步标签。
- `tests/storage_block_entities_tests.cpp` 的 `testAutoEnsureOnPlace` 对
  「13 种描述符的 `buildUpdateTag == nullptr`」做显式断言，防止后人悄悄打开。

音效（`levelEvent` / `playSound`）同样是 Batch 11 的范围，代码里对应的位置都有
`// TODO` 标明具体是哪个 `SoundEvent`。

---

## D7 新增的 `getAnalogOutputSignal`（4 个）

`signal.cpp:231` 的 TODO 里点名的 5 个方块中，本批次补了 4 个：

| 方块 | 原版依据 | 公式 | 断言 |
|---|---|---|---|
| `lectern` | `LecternBlock.getAnalogOutputSignal` → `LecternBlockEntity.getRedstoneSignal` | `floor(page / (pageCount-1) * 14) + (hasBook ? 1 : 0)`；无书短路为 0 | 1 / 8 / 15 |
| `jukebox` | `JukeboxBlockEntity.getComparatorOutput` | 歌曲注册表项的 `comparator_output`（**不看播放进度**） | 0 / 2 |
| `chiseled_bookshelf` | `ChiseledBookShelfBlockEntity.getLastInteractedSlot` | `lastInteractedSlot + 1` | 0 / 1 / 6 |
| `decorated_pot` | `AbstractContainerMenu.getRedstoneSignalFromContainer` | `Mth.lerpDiscrete(count/maxStack, 0, 15)` | 0 / 8 / 15 |

**没有重复** Batch 1 已做的 furnace 族 / 铜傀儡雕像 / 蜡烛蛋糕（`git diff` 里
这三处一行未动）。

仍**无槽位**：`crafter`（Batch 9）。

---

## D8 `supported` 变更：零变更 + generator 的 23 个漏项修补

### 问题

`scripts/generate_blocks_data.py` 的 `SUPPORTED_BLOCKS` 只有 300 项，
而 `src/generated/blocks_registry.inc` 里有 633 个方块 `supported = true`。
差集恰好 23 个，全部是更早批次里**手工**标记、但从未写进 generator 的：

~~~
furnace / smoker / blast_furnace / brewing_stand / enchanting_table / frosted_ice
+ shulker_box 与 16 个颜色变体（共 17 个）
~~~

重跑 generator 会让这 23 个退回 `supported = false`。而
`terrain_codec.cpp::parseBlockStates` 对 `supported = false` 的调色板项直接
判定整段 "unsupported block state" 并拒绝**整个区块**——已经存盘、含这些方块的
区块会变得无法读取。

### 修补

把这 23 个加进 `SUPPORTED_BLOCKS`（`scripts/generate_blocks_data.py` +31 行，
含注释说明为什么必须在集合里）。

### 超集校验（可复现）

~~~python
# 1) 记录改动前 inc 里的 supported=true 集合
before = {name for line in inc if BlockMetadata{...}[3] == 'true'}

# 2) 跑 generator
python3 scripts/generate_blocks_data.py

# 3) 再读一次，比较
lost   = before - after     # 必须为空
gained = after - before     # 允许非空
~~~

实测结果：

~~~
before supported=true: 633
after  supported=true: 633
LOST (must be empty): 0
gained: 0
SUPERSET CHECK: PASS
~~~

**`src/generated/blocks_registry.inc` 逐字节未变**（`git status` 里没有该文件）。

### 为什么本批次**没有**把新做的方块加进 `SUPPORTED_BLOCKS`

`supported = true` 的语义是「这个方块的**全部**行为已实现」。本批次的 13 种里：

- `sign` / `banner` / `skull` / `bed` / `lectern` / `jukebox` / `decorated_pot` /
  `chiseled_bookshelf` / `copper_golem_statue` 的方块级行为（`canSurvive` /
  `updateShape` / `getStateForPlacement` / 音效 / 协议同步）**并非全部**完成
  ——例如告示牌的 `canSurvive`、`bed` 的 `updateShape` 都在 Batch 7/8。
- `campfire` / `beehive` / `shelf` / `brushable_block` 有明确的 TODO。

把 `supported` 从 `false` 翻成 `true` 会让 `terrain_codec` 接受这些方块的调色板项，
从而**声称**它们的方块级行为已完整——那正是任务书禁止的"用简化实现冒充完成"。
因此**本批次零 supported 变更**，只做 generator 的超集修补（不翻转任何一位）。

---

## D9 与原版的两处**有意**偏差（都不是简化）

### 1. 非法 `front_text` / `patterns` 的形状

原版 `SignText.LINES_CODEC` 用 `Util.fixedSize(input, 4)` 强制恰好 4 行；
不满足时整个 Codec 失败，`BlockEntity.loadStatic` 捕获异常并**丢弃该方块实体**。

本实现选择**不丢数据**：形状不合法的子标签整棵存进 `rawFallback` / `rawPatterns`，
写盘时原样回写。理由：本项目的一贯契约是「未建模字段原样保留」
（`docs/batch4-block-entity-registry.md` 的 D2），丢弃会导致存档往返丢内容。

`tests/terrain_codec_tests.cpp` 与 `tests/world_chunk_manager_tests.cpp` 的夹具
恰好是 2 行 `messages`，因此这两个测试现在断言「原样保留」而不是「被修补成 4 行」。

### 2. `SignTextData` 的默认状态

原版 `new SignText()` 就是「4 行 `CommonComponents.EMPTY` + black + 不发光」，
所以 `SignBlockEntity` 构造后 `frontText`/`backText` **已经存在**（只是空的）。
本实现的 `SignTextData` 默认构造即 `reset()`（`present = true`），与原版一致
（不是 `present = false` 的"缺失"状态）。

`signLoad` 在缺键时也显式赋默认值（对应 `orElseGet(SignText::new)`）。

---

## D10 实现细节：几个容易踩错的原版语义

1. **`jukebox` 的 `songActive` 是独立状态**。`JukeboxSongPlayer.song` 只在
   `setTheItem`/`play` 或 `loadAdditional` 的 `setSongWithoutPlaying` 成功时被设置。
   仅仅"槽里有唱片"**不**等于"正在播放"。`ticks_since_song_started` 也只在
   `song != null` 时写盘。`tests/storage_block_entities_tests.cpp` 对
   「键存在但已播完 → 载入后不播放」有断言。

2. **`getComparatorOutput()` 不看播放进度**。原版 `getComparatorOutput` 是
   `JukeboxSong.fromStack(item).map(JukeboxSong::comparatorOutput).orElse(0)`，
   只要唱片在槽里就输出该值。已在代码注释里标明这不是简化。

3. **`DecoratedPotBlockEntity` 没有任何 `preRemoveSideEffects` 覆写**，它靠
   `ContainerSingleItem extends Container` 走 `BlockEntity` 基类的默认实现
   （`if (this instanceof Container) Containers.dropContents(...)`）。

4. **`ChiseledBookShelfBlockEntity` 实现的是 `ListBackedContainer`**，没有战利品表。
   `updateState` 只在 `interactedSlot >= 0 && < 6` 时才写方块状态。

5. **`CampfireBlockEntity` 的 `cooldownTick` 上界是 `cookingTime[slot]`**，
   不是进度初值。`Mth.clamp(progress - 2, 0, cookingTime)` —— 当 `cookingTime`
   比 `progress` 小时会把进度**压低**到 `cookingTime`。

6. **`ItemStack.isSameItemSameComponents` 只比物品与组件，不比数量**。
   `decorated_pot` 的「同类可叠加」判定必须用它，用 `operator==` 会让第 2 个物品
   永远放不进去。

---

## D11 测试

新增 `tests/storage_block_entities_tests.cpp`（13 组断言）：

| 组 | 覆盖 |
|---|---|
| `testSignTextRoundTrip` | 默认状态、完整往返、复合标签 Component、非法 4 行保留、HangingSign |
| `testSignInteraction` | 空面拒绝涂敷、蜜脾涂蜡、蜡封后拒绝、染料/发光墨/墨/同色拒绝、蜡封拒绝编辑 |
| `testBannerSkullBedRoundTrip` | patterns 空不写键、有效图层、非法形状保留、skull 三键、bed 无 color |
| `testCampfireBehaviour` | NBT 三键、空 Items、cooldownTick 四种状态、掉落、`flags & 256` 不落 |
| `testBeehiveRoundTrip` | 空 bees 仍写、Occupant 嵌套、flower_pos IntArray[3] |
| `testLecternBehaviour` | 空/有书往返、pageCount、getRedstoneSignal 三档、setPage clamp、Page 载入 clamp、放书、掉落 |
| `testJukeboxBehaviour` | 空两键不写、有歌往返、已播完不恢复、tickSong 边界、放/取唱片、掉落 |
| `testDecoratedPotBehaviour` | 空三键不写、sherds 折叠、单面截断、item、战利品表优先、模拟输出、放入叠加、掉落 |
| `testChiseledBookshelfBehaviour` | 空往返、6 格、空洞、放/取书 + 槽位属性、模拟输出、掉落 |
| `testShelfBehaviour` | 空往返、3 格、单格交换、通电 TODO 路径不改内容、掉落 |
| `testBrushableBehaviour` | 空往返、item + hit_direction、战利品表优先、拆除销毁、刷子返回 false |
| `testCopperGolemStatueBehaviour` | 无自有字段、姿态模拟输出 |
| `testAutoEnsureOnPlace` | 15 个方块放置即建 BE、类型正确、同状态重写复用、13 种描述符的 flags 断言 |

既有测试的改动（**只改「类型身份」与「Batch 4 遗留的骨架假设」，不改数据断言**）：

| 文件 | 改动 | 数据断言是否变化 |
|---|---|---|
| `tests/block_behaviours_tests.cpp` | `testAnalogOutputStillUnmodelled` 的 4 个方块改为已接线；新增 `testAnalogOutputBatch5StorageTypes`（逐公式断言）；只留 `crafter` 一条反向断言 | 否（新断言更强） |
| `tests/block_entity_registry_tests.cpp` | sign/banner/bed 三段改为强类型断言；新增 bed `color` 走 extraNbt 的断言 | 数据内容不变（`is_waxed=1`、messages 内容仍在） |
| `tests/containers_tests.cpp` | 两处 sign 改强类型 | 否 |
| `tests/terrain_codec_tests.cpp` | sign 改为断言「非法 2 行 front_text 原样保留」 | 否（2 行仍在） |
| `tests/world_chunk_manager_tests.cpp` | 两处 sign 改强类型 | 否（`Keep Me` 仍在） |

---

## D12 验证

- `ninja -C build`：0 error；本次改动未引入新 warning
  （已清除 `compoundTag`/`listTag` 两个 `-Wunused-function`）。
- `ctest --test-dir build --output-on-failure -j8`：**100/100 通过**
  （原 99 + 新增 `storage_block_entities`）。
- `ctest -R 'safesave|storage'`：3/3 通过。
- generator 超集校验：`LOST = 0`，`blocks_registry.inc` 逐字节未变。

---

## D13 明确没做的事

1. **协议同步（`buildUpdateTag`）一个都没做**——13 种全部保持 `nullptr`。
2. **音效 / 粒子（`levelEvent`）一个都没做**——Batch 11。
3. **`GameEvent`（`BLOCK_CHANGE` / `JUKEBOX_PLAY` / `JUKEBOX_STOP_PLAY` 等）**
   ——Batch 6。
4. **`campfire` 的烹饪循环与放食物**——阻塞：`CampfireCookingRecipe` 未建模，
   且 `recipe.cpp` 的 JSON 解析是本批次红线。
5. **`beehive` 的取蜜/剪蜜脾/`angerNearbyBees`**——阻塞：Bee 实体。
6. **`shelf` 通电时的整排交换**——阻塞：`BlockUseContext` 无背包句柄。
7. **`brushable_block` 的刷子交互**——阻塞：`BrushItem.useOn` 与 transient 刷子状态。
8. **告示牌编辑界面、讲台菜单、雕纹书架菜单**——阻塞：网络层界面包。
9. **`ResolvableProfile` 强类型化**——阻塞：`GameProfile` / 皮肤属性表。
10. **没有把任何新方块加进 `SUPPORTED_BLOCKS`**——理由见 D8 末尾。
11. **没有运行真实 26.1 服务端差分测试**：本批次结论属于「源码逐行对照 +
    C++ CTest 回归」，不能声称与原版运行时等价。
