# 轻量世界与共享 Tick 逻辑

共享模拟逻辑位于 `tuff_simulation_kernels`。自定义宿主可以直接链接这个 CMake 目标，使用自己的存储、时间和随机源。它依赖方块和物品数据、几何、流体及调度基础库，无需包含 `world.hpp` 或 `fixed_grid_world.hpp`。完整服务端的 `tuff_core` 和固定网格的 `tuff_simulation` 复用相同的内核对象文件。

## 选择构建范围

| 用途 | 配置 | 链接目标 |
| --- | --- | --- |
| 自定义存储，只编译共享算法及其依赖 | `TUFF_KERNELS_ONLY=ON` | `tuff_simulation_kernels` |
| 使用现成的连续数组网格 | `TUFF_SIMULATION_ONLY=ON` | `tuff_simulation` |
| 完整区块、存档及游戏服务 | 默认配置 | `tuff_core` |

前两种构建都不需要提取服务端资源。需要 C++20、CMake 3.24 及以上、线程库和 zlib。以下命令使用系统分配器，默认配置使用 jemalloc。

```sh
cmake -S . -B build-kernels -DTUFF_KERNELS_ONLY=ON -DBUILD_TESTING=ON -DTUFF_ALLOCATOR=system -DCMAKE_BUILD_TYPE=Release
cmake --build build-kernels --config Release --parallel
ctest --test-dir build-kernels -C Release --output-on-failure
```

只构建内核时运行 14 项测试。改用 `-DTUFF_SIMULATION_ONLY=ON` 并另设构建目录，会加入固定网格的 10 项测试。两个选项同时启用时，以 `TUFF_KERNELS_ONLY` 为准。

## 自定义宿主从哪里开始

[稀疏宿主示例](../tests/standalone_custom_host_test.cpp) 使用哈希表存储方块。可以先只接入需要的方块族，再逐项增加服务。下表中的接口都可以单独使用。

| 操作 | 共享入口 | 宿主提供 |
| --- | --- | --- |
| 方块碰撞与台阶 | `resolveEntityCollision` | 高度范围、状态 ID、碰撞形状，按需提供实体碰撞箱 |
| 普通矿车 | `minecart_sim::stepDefault` | 方块读取、矿车状态与移动、浸水查询、阻力及接触回调 |
| TNT、物品、下落方块 | `stepPrimedTnt`、`stepItemEntity`、`stepFallingBlock` | 对应的步进钩子，包含移动、落地或爆炸等副作用 |
| 流体 | `fluid_env_sim::registerLiquidBlocks`、`fluid_sim::fluidTickT` | 读写方块、安排计划刻、随机源。可选提供流体规则、掉落与事件回调 |
| 物品传输 | `sim::insertFromFace` | 单个 `ContainerInventory`、来源方向和物品栈。返回未放入的部分 |
| 跨容器漏斗 | `sim::tickInventoryHopper` | 容器位置查询、状态、冷却记录和变更通知 |
| 酿造 | `sim::tickBrewingStand` | 槽位、进度、燃料判定、状态写回、余物及事件回调 |
| 方块实体 | `sim::BlockEntityTicker<Level, Entity>`、`sim::tickBlockEntity` | 实体所有权、存活标记和位置可刻性。调度器仅持有弱引用 |
| 方块行为 | `BlockBehaviourTable<Level>`、`sim::BlockDispatch` | 按宿主类型注册回调。缺少行为时默认抛错，可显式登记无覆写方块 |

[小型物理宿主](../tests/standalone_simple_entities_test.cpp) 演示如何让实体状态独立于完整实体继承树。没有活塞的宿主可以直接使用静态支撑面查询。若遇到移动活塞，须提供实时形状或活塞数据，否则动态形状查询会抛错。两种宿主允许使用不同的随机序列。

[计划刻与事件](../include/tuff/simulation/scheduled_dispatch.hpp) 在执行前重新读取当前位置。已经替换的方块、源与流动态不匹配的流体不会被执行。方块更新仍分别派发放置、移除、邻居变更、形状、间接形状、计划刻和事件。水、岩浆与气泡柱共用[同一组回调绑定](../include/tuff/simulation/blocks/liquid_callbacks.hpp)。其他方块族可按需接入各自的注册包。完整世界保留含玩家、物品使用、战利品和原生方块实体的绑定。

### 方块行为注册

完整方块和外部行为表共用 [BlockUpdateCallbacks 和 BlockSignalCallbacks](../include/tuff/simulation/block_callbacks.hpp)，分别提供七个更新回调和四个信号查询。原生计划刻携带 `Random &`，独立表允许宿主管理随机源。回调字段由公共基类提供，新代码应先默认构造记录，再按字段赋值。

- [红石核心绑定](../include/tuff/simulation/redstone_core_pack.hpp) 同时处理红石块、红石灯和观察者的更新及信号。[属性输出绑定](../include/tuff/simulation/redstone/state_output.hpp) 处理炼药锅、堆肥桶、蛋糕、蜂巢、重生锚、铜灯等比较器输出。空炼药锅仍有输出回调，返回值为零。
- 注册包用 `callbacksForRegistration(block, mode)` 取得待编辑副本。在 `AllowOverride` 下，仅覆盖本次赋值的槽位。直接调用 `registerBlock` 仍会替换整条记录。`Strict` 模式拒绝重复注册已实现的行为。
- 原生方块保留内嵌表，其他宿主可使用独立表。两者共用回调定义和分发规则。部分方块族仍各自选择回调，玩家交互、战利品等原生绑定需要完整游戏服务。

下列注册包可单独使用，默认采用 `Strict`。其中的回调绑定也用于原生方块。宿主决定何时派发事件、执行计划刻和推进方块实体。

| 入口 | 包含的行为 |
| --- | --- |
| [`piston_core::registerPistonPack`](../include/tuff/simulation/blocks/piston_callbacks.hpp) | 普通与黏性活塞的放置、邻居变化和方块事件，活塞头的形状、转发和移除。移动活塞登记为无覆写，动态形状和推进另行处理 |
| [`rail_core::registerRailPack`](../include/tuff/simulation/blocks/rail_callbacks.hpp) | 四类铁轨的放置、移除、邻居更新与计划刻，探测铁轨的弱信号与直接信号。矿车比较器输出由原生宿主补充 |
| [`redstone_sim::registerCircuitPack`](../include/tuff/simulation/redstone/circuit_callbacks.hpp) | 红石粉、两种红石火把、中继器和比较器，包含信号回调 |
| [`redstone_sim::registerControlPack`](../include/tuff/simulation/redstone/circuit_callbacks.hpp) | 拉杆、各类按钮和压力板、标靶、阳光探测器。玩家操作和实体进入检测仍由宿主触发 |

### 独立活塞宿主

[稀疏活塞测试](../tests/standalone_piston_test.cpp) 演示了用位置表直接存放 `piston_core::MovingPiston`。只接入活塞时不需要铁轨、容器、完整实体基类或专用的方块实体调度器。

1. 为宿主的行为表调用 `piston_core::registerPistonPack(table)`。宿主提供方块读写、红石信号、邻居与形状更新，保存 `blockEvent` 请求，并在自己的事件阶段用当前方块状态派发 `triggerEvent`。
2. 宿主通过 `emplacePistonEntity`、`pistonEntityAt`、`removePistonEntity` 管理移动记录，每次轮到该记录时调用 `piston_core::tickMovingPistonT(host, motion)`。完成回调允许立即擦除该记录。宿主需要保证实体推动期间引用有效，遍历容器时注意擦除导致的迭代器失效。提前移除时调用 `pistonPreRemoveSideEffectsT`。
3. 用 `movingPistonCollisionShapeT(host, pos)` 查询实时形状。宿主提供 `std::optional<Direction> pistonNoClip` 与 `entitiesIn(box)`。自有实体布局可特化 `PistonBodyTraits<E>` 读取包围盒、位置、速度和支撑状态，执行移动与同步。移动期间临时设置碰撞排除方向，在调用 `afterMove` 前恢复，移动抛异常时也会恢复。

区界、可刻性、掉落、游戏事件和完成通知由 `PistonWorldTraits<W>` 适配。默认不限制世界边界，加载检查仍由宿主提供。测试宿主仅记录邻居通知，未模拟完整更新传播。

### 方块实体生命周期

[生命周期函数](../include/tuff/simulation/block_entity_lifecycle.hpp) 接受宿主提供的类型描述、实体句柄和位置表。[最小宿主测试](../tests/standalone_lifecycle_test.cpp) 演示了两种实体类型和独立的 Tick 队列。

- 加载时先调用 `onLoaded`，随后发布实体、注册 Tick 并调用 `onAttach`。正常放置还会发出变更通知。同类型替换保留可重新绑定的专用 Tick 槽位。已移除实体的通用 Tick 会失效。
- 显式移除先从位置表移除，再调用 `onDetach` 并注销 Tick。方块替换先注销 Tick，再执行原方块移除副作用。批量卸载分两遍，所有实体都已标记移除并完成 Tick 注销后才开始调用 `onDetach`。
- 宿主决定哪些实体需要自动创建、何时能读取方块、如何分配和清理 Tick 槽位。完整服务端的类型描述、存档、菜单和特定方块实体回调仍在原生层。
- `World::ensureBlockEntity` 复用已定位的区块。原生工厂只接收位置和方块状态，按该位置构造实体。创建后仍通过 `sim::installBlockEntity` 完成放置。直接调用 `World::setBlockEntity` 时仍按实体位置查找区块。

### 跨容器传输

[容器宿主示例](../tests/standalone_transfers_test.cpp) 通过 `sim::tickInventoryHopper(host, state, hopper, now)` 推进一刻。默认[适配器](../include/tuff/simulation/containers/inventory_transfers.hpp) 使用 `isLoaded`、`getBlock`、`containerAt`、`containerSharedAt` 和 `setContainerChanged`。容器记录持有 `ContainerInventory`、坐标、移除标记及漏斗状态。需要重置烧炼进度等副作用时，宿主可以提供 `setContainerSlotInternal`。

内核先推送，再重新查找上方容器并吸取。支持双箱顺序、按面筛选、空漏斗接收时的 7 或 8 刻冷却、自定义长冷却及失败回滚。接收方在变更通知中被移除后，已经完成的传输仍会通知来源，随后停止扫描。宿主应在回调期间保留实体的有效句柄。单槽操作与按面插入也可单独调用。

吸取时按原顺序读取来源槽，遇到空槽直接继续。只有非空槽才进入按面检查和提取流程。插入时各目标槽依次修改同一份局部剩余栈，每次成功写入仍单独触发变更通知。单槽接口 `tryMoveInItemT` 继续按值返回余量。

容器专用入口只处理已解析的方块容器。需要堆肥桶、地面物品或实体容器时，使用 `hopperPushItemsTickT` 并提供对应宿主能力。完整服务端还负责战利品解包和休眠监听器。酿造内核使用内置的 26.1 配方与药水数据，燃料标签由宿主决定。完整游戏中的药水效果应用仍依赖生物和游戏服务。

向容器载具插入时按槽位顺序处理。先遇到兼容的未满栈就补足，先遇到空槽就放入剩余物品。漏斗矿车可通过依次腾出槽位、逐颗送入金粒，为五个槽各预留一颗金粒，从而拒收腐肉。此规则也适用于漏斗向箱子矿车、运输船送入物品。玩家背包拾取另有自己的合并规则。

### 完整世界中的合成器配方缓存

合成器查询当前世界的配方表。每个模拟线程为最近使用的配方表保留 10 个输入，命中后移到最前。键包含裁剪掉空白外圈后的宽高、各格物品及有效组件，保留内部空格，忽略堆叠数量。配方表加载或追加时更新版本。

缓存仅保存候选配方下标或普通配方失配标记。命中时仍按实际物品重新合成、计算剩余物并执行地图后处理。修复配方每次检查数量，可能依赖地图数据的扩展配方绕过缓存。玩家合成和轻量网格的匹配入口保持独立。

### 完整世界中的漏斗休眠

`World` 将漏斗的执行状态与监听关系分开管理。首次在红石锁定下休眠的漏斗仅监听自身位置。解锁后再次空转休眠时，才补齐输入、输出和必要的物品区段监听。已经建立的关系在单独切换 `enabled` 时保留，解锁后可重新启用物品区段通知。库存监听通知保留接收物品时跳过当前刻的冷却保护。漏斗自身方块状态刷新仍按原时序激活执行器。

相邻的合成器、投掷器或发射器仅切换触发或合成状态时，只要朝向和容器实例未变，世界就保留输入、输出和物品区段监听，仍发送唤醒通知。改向、移动活塞写入、替换容器或改变上方吸取条件时，原监听失效。临时卸载区块会解除跨区块依赖，重新加载时也会唤醒卸载期间再次入睡的漏斗。上述关系仅在运行时维护，轻量宿主可以自行安排唤醒与调度。回归用例见 [testHopperPowerRetainsSleepLinks](../tests/audit_fixes_be_tests.cpp)。

## 固定网格示例

`FixedGridWorld<X, Z>` 适合固定范围的红石、活塞、容器或作物实验。区块票、存档、光照传播、生物 AI 和网络观察器仍属于完整服务端。

### 让作物参与随机刻

```cpp
#include "tuff/simulation/blocks/crop_random_tick.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/plant_flora_pack.hpp"

int main() {
  using namespace tuff;
  FixedGridWorld<32, 32> grid(0, 16);
  plant_sim::registerPlantFloraPack(grid.behaviours());
  grid.finalizeBehaviours();
  grid.setDefaultRawBrightness(15);
  grid.rawSetBlock({7, 10, 12}, Blocks::FARMLAND.defaultState().with("moisture", "7"));
  grid.rawSetBlock({7, 11, 12}, Blocks::WHEAT.defaultState());

  sim::SectionRandomTicks probes{.speed = 3, .state = 0};
  for (int i = 0; i < 200; ++i)
    grid.tickWithRandomTicks(probes, plant_sim::CropRandomTicks{});
  return grid.gameTime() == 200 ? 0 : 1;
}
```

每次 `tickWithRandomTicks` 推进一整刻。普通 `tick()` 跳过随机刻，不会扫描区段。调用方跨刻保存 `probes`，用 `speed` 指定每个相交的 16³ 区段每刻抽样次数，非正值关闭抽样。区段对齐世界坐标，越界抽样直接丢弃。固定网格抽取所有相交区段，完整世界保留加载票和稀疏区段过滤。两者共用位置计算公式，允许不同的随机数流和抽样结果。

自定义回调签名为 `void(Grid &, Pos, const BlockState &)`，在每次命中非空气格时调用。回调读取的是本次抽样时的状态，可以修改世界。内置 `CropRandomTicks` 仅处理小麦、胡萝卜、马铃薯、甜菜、火把花作物、可可果和下界疣。它不会改变耕地湿度，也不会运行流体或其他方块的随机刻。作物需要亮度时，网格使用显式设置的统一亮度。未设置会抛出 `std::logic_error`，本刻已发生的变化不会回滚。

### 扩展到甘蔗、竹子和藤蔓

包含 `tuff/simulation/blocks/plant_random_tick.hpp`，将示例中的 `CropRandomTicks{}` 换成 `PlantRandomTicks{}`，就能在同一轮抽样中额外处理甘蔗、仙人掌、竹子、竹笋、海带、洞穴藤蔓、垂泪藤和缠怨藤。竹子与竹笋生长也需要显式亮度。植物通过正常的方块更新生成新段，原有藤蔓尖端会随之转成茎段。普通藤蔓、紫颂花分枝和树苗生成尚未接入。

## 轻量实体与骑乘关系

[独立骑乘示例](../tests/standalone_entity_riding_test.cpp) 使用栈上实体和弱引用实体分别验证骑乘树。三个组件可以按需组合。

| 组件 | 共享的行为 | 宿主提供的能力 |
| --- | --- | --- |
| [EntityBody](../include/tuff/simulation/entity_body.hpp) | 位置、朝向、速度、碰撞标志、运动版本、环境状态和一次性移除 | 实体 ID、所有权、包围盒、位置更新与移除通知 |
| [tickEntityBase](../include/tuff/simulation/entity_base_tick.hpp) | 骑乘冷却、细雪和眼部浸水历史、火焰伤害时机、熔岩中的摔落距离衰减 | 环境查询、流体、游泳、伤害、越界处理及同步标志 |
| [RidingLinks](../include/tuff/simulation/entity_riding.hpp) | 双向挂接、环检测、玩家优先、根载具、间接乘客、逆序弹出和下车冷却 | 座位规则、姿势、上下车事件、拴绳、空间索引失效通知和安全下车位置 |

宿主可以让 `Body` 继承 `sim::EntityBody` 和 `sim::RidingLinks<Body>`。默认链接是非拥有指针，实体地址必须稳定，销毁前须调用 `unRide()`，并保证回调涉及的对象在调用结束前存活。完整实体使用 `sim::RidingLinks<Entity, std::weak_ptr<Entity>>`，双方都需要有效的共享所有者。失效的弱引用不会占用默认座位。

通过 `mountVehicle` 和 `detachVehicle` 维护双向链接，变更回调看到的是已经同步的两端。强制上车可跳过冷却和座位数检查，仍要通过宿主的硬性限制与成环检查。下车时乘客获得 60 刻冷却。实体移除时先标记，再在 `discardOnce` 回调里解除骑乘并通知宿主。

各世界自行选择实体刻的调度方式。`sim::rideTick` 将速度清零，调用乘客自身的 tick，再向此时的载具查询座位。乘客在 tick 中换车或下车时，旧载具不会覆盖其新位置。完整世界的方块、传送门、网络、存档和派生实体行为仍通过原生 `Entity` 接入。本次没有给固定网格增加载客玩法。

跨维传送由完整世界处理。目标维度的 [WorldChunkManager](../src/world/level/chunk_manager/lifecycle.cpp) 在模拟线程上记录传送门搜索时已成功加载、且没有下界传送门 POI 的区块列，最多记录 4096 列，达到上限后清空重建。这样即使临时加载票到期，下一批实体也无需再次为这些列申请加载票。重新装入区块或更新 POI 会使对应记录失效。缺失、超时和加载失败的列仍可重试。常规地形读取与建门照常加载，每次传送仍会检查当前的门、边界和落点。

区块生成仍在后台运行。[WorldGenScheduler](../src/world/levelgen/worldgen_scheduler.cpp) 保留每条需求和取消命令及其顺序。只在空队列收到第一条命令且没有工作线程正在处理控制队列时发送通知。处理中的线程退出前会再次检查待办标记。

## 共享算法与宿主职责

- [simulation_tick.hpp](../include/tuff/simulation/simulation_tick.hpp) 统一方块计划刻、流体计划刻、区块处理、广播、方块事件、实体和方块实体的顺序。两种计划刻各有 65,536 项预算。宿主负责时间推进、可刻性、异常时恢复标志，以及冻结时的实体筛选。事件完成后清除 `handlingTick`。
- [block_entity_tick_pass.hpp](../include/tuff/simulation/block_entity_tick_pass.hpp) 按注册顺序合并待处理条目。遍历和末尾观察器中新注册的条目下一刻才执行。清理时先移除失效引用，再释放槽位，包括当刻注册后立即移除的槽位。宿主仍负责决定哪些方块实体可以运行。
- [minecart_motion.hpp](../include/tuff/simulation/minecart_motion.hpp) 提供默认矿车的轨道定位、斜坡、制动、加速、脱轨和朝向计算。限速在沿轨移动前查询，阻力在移动后按新的浸水状况计算。固定网格只模拟普通空车。普通矿车相互推挤共用朝向和冲量算法，乘客、特殊矿车和实验性矿车行为仍由完整世界处理。
- [collision_kernel.hpp](../include/tuff/simulation/collision_kernel.hpp) 通过 `BlockCollisionReader` 读取状态 ID 和碰撞形状。网格的占位检查与实体移动都能看到移动活塞当前进度对应的形状，并遵守活塞推挤时的临时穿透方向。
- 完整 `World` 将越出方块边界的静态碰撞形状和移动活塞分别计入所在区块段。检查扫掠范围时包含相邻区块段，逐段判断是否要读取外圈。两轴外圈只检查移动活塞，三轴角点在读取状态前跳过。轻量宿主无需维护这两个计数。
- 完整世界中的普通实体移动只收集一次扫掠范围内的方块碰撞盒。每个轴都先处理实体、世界边界，再用同一组方块候选裁剪，按 Y 轴和水平分量绝对值从大到小的顺序移动，水平分量相等时 X 优先。尝试上台阶时按新的范围重新收集。三个方向的扫掠长度各加一后相乘超过 4096 时，保留逐轴遍历，避免长距离斜向移动分配过大的候选列表。
- [entity_motion.hpp](../include/tuff/simulation/entity_motion.hpp) 的 `sim::moveEntity` 接收宿主实体记录、位移、活塞标志和回调。它依次处理无物理移动、活塞限位、减速、碰撞、位置与接地更新、摔落、撞轴速度归零、落地效果和水平速度倍率。宿主负责提供碰撞查询、支撑方块、伤害、声音与事件，也负责同步空间索引和安排实体刻。
- [entity_tracking.hpp](../include/tuff/simulation/entity_tracking.hpp) 的 `sim::syncEntitySection` 接收空间索引、实体、原区段桶和新旧区段键。实体提供 `position` 与 `boundingBox()`。同区段内同步包围盒和推挤使用的水平坐标，跨区段时解绑旧槽位并在目标区段末尾重新绑定。返回 `true` 表示建立了新绑定。区块可见性、计数、实体刻名单和区段变化通知由宿主管理。
- [entity_queries.hpp](../include/tuff/simulation/entity_queries.hpp) 直接使用 `EntitySectionStorageOf<E, Traits>`。只读收集用 `sim::entitiesIn`，筛选函数不能修改索引。需要在遍历时移除实体，可用 `visitEntitiesInFlags` 或 `visitEntitiesOfTypes`，回调返回 `false` 会终止整个查询。多类型查询按区段和槽位顺序返回，重复指定类型不会重复访问同一槽位。进入区段后追加的槽位不参加本次区段遍历，尚未进入的区段按访问时的状态读取。若回调把实体移到稍后访问的区段，该实体可能再次命中。
- 实体碰撞的候选集包括硬碰撞体，宿主可额外选入可推挤实体，并提供谓词排除自身或其他不参与碰撞的实体。`collectEntityCollisions` 收集扫掠需要的贴面候选，`hasEntityCollision` 只在重叠超过容差时命中并提前结束。
- [entity_push.hpp](../include/tuff/simulation/entity_push.hpp) 的 `sim::pushLivingEntities` 只依赖标准库。宿主提供 `search(visit)`，对每个可见、活动、与查询范围相交的其他实体调用一次 `visit(other)`。内核筛选可推挤的邻居，更新普通目标的水平速度和运动版本，返回源实体需要施加的合计冲量。宿主提供攀爬、队伍、特殊碰撞、随机数和伤害回调。
- 搜索加速由世界选择和维护。完整 `World` 使用区段桶中的包围盒数组、水平坐标和位图跳过无关实体，移动及尺寸变化后需刷新缓存。[独立推挤测试](../tests/standalone_entity_push_test.cpp) 直接扫描实体列表，按位置判断相交，无需区段桶、槽位或包围盒缓存。上面的空间索引、跟踪和查询工具均可选。
- 拥挤上限为正且候选数达到上限时，先调用一次 `nextInt(4)`。结果为零且非乘客数量也达到上限时，调用 `hurt(6.0f)`，随后重读源实体的位置和骑乘状态再推挤。禁用拥挤伤害且无队伍限制时，有物理且未骑乘的源实体可直接边搜索边推挤。
- 筛选和特殊推挤回调须保证搜索过程有效。宿主须保证候选对象在本次调用期间存活，包括伤害回调内移除的对象。前 32 个候选保存在栈上，额外空间由宿主提供的向量复用。伤害回调可以再次发起推挤查询。
- [explosion_kernel.hpp](../include/tuff/simulation/explosion_kernel.hpp) 提供 1,352 条射线的方向、威力、步进和方块与流体抗性，含水台阶和海带中的水都参与计算。[explosion_exposure.hpp](../include/tuff/simulation/explosion_exposure.hpp) 先收集爆炸范围内的实体，再从包围盒采样点逐格检查到爆心的遮挡，计算伤害与击退。宿主负责形状查询、缓存、方块破坏和实体回调。
- [entity_damage.hpp](../include/tuff/simulation/entity_damage.hpp) 处理载具伤害累积、物品抗性和容器内容物散落。网格中，TNT 可以炸毁普通矿车和掉落物。新生成的物品不再参与同一次爆炸。下界之星默认免疫爆炸伤害，仍会被击退。
- [random_tick_access.hpp](../include/tuff/simulation/random_tick_access.hpp) 可单独包含，提供 `RandomTickAccess` 和草方块蔓延判定。宿主也可以直接实例化 [作物模板](../include/tuff/simulation/blocks/crop_random_tick.hpp)。完整的 `BlockState::randomTick` 注册分发仍依赖 `tuff_core`。

## 网格中的掉落物

`grid.rules.entityDrops` 默认为 `true`，控制普通矿车被毁和下落方块超时或落地失败时的掉落。下落方块还须允许 `dropItem`。这些掉落物带 10 刻拾取延迟，潜影盒或收纳袋物品被炸毁时散出的内容物没有此延迟。两类物品均由宿主生成，初速度使用 [simple_entity_kernels.hpp](../include/tuff/simulation/simple_entity_kernels.hpp) 的同一公式，随机数序列可以不同。

网格尚未接入完整方块战利品表、按装备变化的碰撞形状、生物伤害来源和完整游戏事件。下落方块支持混凝土粉末遇水硬化，包括高速穿过水源。替换、存活及射线命中查询由宿主提供，网格尚未处理传送门和方块实体数据恢复。

## 验证范围

`standalone_simple_entities` 使用独立的实体类型和稀疏存储，验证移动回调顺序、碰撞、矿车、TNT、掉落物与下落方块。`standalone_entity_spatial` 覆盖查询中增删实体、停用槽位、跨位图字的多类型筛选和碰撞边界。爆炸测试检查整块遮挡、物品抗性，以及爆炸时新生成的物品不会被同一次爆炸命中。`standalone_custom_host` 验证流体更新、方块回调、方块实体调度、酿造与按面插入。

仅内核构建仍会包含方块和物品注册表。部分兼容回调的参数保留了 `World&`，编译时只需前置声明，执行自定义宿主的模拟无需创建 `World`。要检查是否引入了实现依赖，可以在独立源码副本中移除两种世界实现后，按上面的命令重新构建并运行测试。

`standalone_fixed_grid_world` 检查流体深度、方块实体注册顺序、移动活塞和实体掉落，`standalone_plant_flora` 检查 15 种植物的随机刻。完整构建中的 `fixed_grid_differential` 对照两种 C++ 世界，包括地毯完全遮挡和台阶部分遮挡时的击退。上述测试不能替代真实 Java 26.1 服务端差分。
