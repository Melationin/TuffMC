# 轻量世界与共享 Tick 逻辑

在固定范围内跑红石、活塞、容器或作物实验时，可以直接链接 `tuff_simulation`。它提供连续存储的 `FixedGridWorld<X, Z>`，无需创建 `World`、区块管理器或在线服务端。完整服务端仍使用 `tuff_core` 的 `World`，其中的区块票、存档、光照传播、生物 AI 和网络观察器不能直接换成固定网格。

## 独立构建

在仓库根目录运行以下命令。此模式只配置模拟库及其依赖，开启测试后会构建 18 个独立测试。无需提取服务端资源，仍需 C++20、CMake 3.24 及以上、线程库和 zlib。示例选择系统分配器，默认配置使用 jemalloc。

```sh
cmake -S . -B build-sim -DTUFF_SIMULATION_ONLY=ON -DBUILD_TESTING=ON -DTUFF_ALLOCATOR=system -DCMAKE_BUILD_TYPE=Release
cmake --build build-sim --config Release --parallel
ctest --test-dir build-sim -C Release --output-on-failure
```

## 让作物参与随机刻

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

## 自定义世界能复用哪些部分

- [simulation_tick.hpp](../include/tuff/simulation/simulation_tick.hpp) 统一方块计划刻、流体计划刻、区块处理、广播、方块事件、实体和方块实体的顺序。两种计划刻各有 65,536 项预算。宿主负责时间推进、可刻性、异常时恢复标志，以及冻结时的实体筛选。事件完成后清除 `handlingTick`。
- [block_entity_tick_pass.hpp](../include/tuff/simulation/block_entity_tick_pass.hpp) 按注册顺序合并待处理条目。遍历和末尾观察器中新注册的条目下一刻才执行。清理时先移除失效引用，再释放槽位，包括当刻注册后立即移除的槽位。宿主仍负责决定哪些方块实体可以运行。
- [minecart_motion.hpp](../include/tuff/simulation/minecart_motion.hpp) 提供默认矿车的轨道定位、斜坡、制动、加速、脱轨和朝向计算。限速在沿轨移动前查询，阻力在移动后按新的浸水状况计算。固定网格只模拟普通空车。乘客、特殊矿车、实验性矿车行为和实体间推挤仍由完整世界处理。
- [collision_kernel.hpp](../include/tuff/simulation/collision_kernel.hpp) 通过 `BlockCollisionReader` 读取状态 ID 和碰撞形状。网格的占位检查与实体移动都能看到移动活塞当前进度对应的形状，并遵守活塞推挤时的临时穿透方向。
- [explosion_kernel.hpp](../include/tuff/simulation/explosion_kernel.hpp) 提供 1,352 条射线的方向、威力、步进和方块与流体抗性，含水台阶和海带中的水都参与计算。[explosion_exposure.hpp](../include/tuff/simulation/explosion_exposure.hpp) 先收集爆炸范围内的实体，再从包围盒采样点逐格检查到爆心的遮挡，计算伤害与击退。宿主负责形状查询、缓存、方块破坏和实体回调。
- [entity_damage.hpp](../include/tuff/simulation/entity_damage.hpp) 处理载具伤害累积、物品抗性和容器内容物散落。网格中，TNT 可以炸毁普通矿车和掉落物。新生成的物品不再参与同一次爆炸。下界之星默认免疫爆炸伤害，仍会被击退。
- [random_tick_access.hpp](../include/tuff/simulation/random_tick_access.hpp) 可单独包含，提供 `RandomTickAccess` 和草方块蔓延判定。宿主也可以直接实例化 [作物模板](../include/tuff/simulation/blocks/crop_random_tick.hpp)。完整的 `BlockState::randomTick` 注册分发仍依赖 `tuff_core`。

## 网格中的掉落物

`grid.rules.entityDrops` 默认为 `true`，控制普通矿车被毁和下落方块超时或落地失败时的掉落。下落方块还须允许 `dropItem`。这些掉落物带 10 刻拾取延迟，潜影盒或收纳袋物品被炸毁时散出的内容物没有此延迟。两类物品均由宿主生成，初速度使用 [simple_entity_kernels.hpp](../include/tuff/simulation/simple_entity_kernels.hpp) 的同一公式，随机数序列可以不同。

网格尚未接入完整方块战利品表、按装备变化的碰撞形状、生物伤害来源和完整游戏事件。下落方块尚未处理混凝土粉末遇水硬化、传送门和方块实体数据恢复。

## 验证范围

独立测试覆盖无完整世界的链接和实际行为。`standalone_fixed_grid_world` 检查流体深度、方块实体注册顺序、移动活塞和实体掉落，`standalone_plant_flora` 检查 15 种植物的随机刻。完整构建中的 `fixed_grid_differential` 对照两种 C++ 世界，包括地毯完全遮挡和台阶部分遮挡时的击退。上述测试不能替代真实 Java 26.1 服务端差分。
