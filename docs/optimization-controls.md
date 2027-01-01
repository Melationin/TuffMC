# 优化控制宏

TUFF 用 `TUFF_OPT_*` 控制可选的模拟优化。通过同名 CMake 选项选择实现，重新编译后生效。服务端配置、游戏规则和存档都不记录这些开关。

## 开关一览

| CMake 选项 / C++ 宏 | 默认值 | 作用范围 | 关闭后的路径 |
| --- | --- | --- | --- |
| `TUFF_OPT_ITEM_MERGE_INDEX` | `OFF` | 完整世界的掉落物合并 | 按区段的掉落物位图遍历候选 |

## 编译与确认

在仓库根目录按 [编译说明](../README.md#编译)准备依赖。新构建默认关闭掉落物合并索引。已有构建目录会保留缓存值，升级后可显式传入 `OFF` 关闭索引。

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUFF_OPT_ITEM_MERGE_INDEX=OFF
cmake --build build --target tuff_server -j 6
```

要启用索引，显式传入 `ON`。省略选项会沿用该目录上次缓存的值。

```bash
cmake -S . -B build -DTUFF_OPT_ITEM_MERGE_INDEX=ON
cmake --build build --target tuff_server -j 6
```

用 `cmake -N -L build` 查看缓存中的选项。完整世界构建还可查看 `build/generated/tuff/optimization_controls.hpp`，其中 `1` 表示开启，`0` 表示关闭。对比性能时可用两个构建目录分别保留产物，保持其他编译参数、存档和负载一致。

## TUFF_OPT_ITEM_MERGE_INDEX

开启后，完整世界在一个区段内有至少 11 个掉落物实体时，于首次合并查询建立索引。索引按物品类型和堆叠数量筛选候选，适合大量同种、超过半组的掉落物聚集在一起的场景。代价是额外的区段内存，以及物品变化、移入和移出时的维护工作。详见[实体与合并规则](entities.md#1-刻顺序与实体生命周期)。

关闭后不编译这套索引及其维护逻辑。掉落物仍会合并，容量早拒绝、组件和所有者检查、候选顺序、部分转移规则均保留。此开关不影响漏斗本身的搜索，也不改变轻量世界或独立模拟内核。

可在两种配置下运行 `entity` 回归，验证候选筛选和最终合并结果。

```bash
cmake -S . -B build -DTUFF_BUILD_TESTS=ON
cmake --build build --target entity_tests -j 6
ctest --test-dir build -R '^entity$' --output-on-failure
```

## 新增优化控制宏

1. 在 [CMakeLists.txt](../CMakeLists.txt) 的优化选项区声明 `option(TUFF_OPT_...)`，写明用途和默认值。
2. 在[配置头模板](../cmake/optimization_controls.hpp.in)中添加同名 `#cmakedefine01`。代码包含 `tuff/optimization_controls.hpp`，用 `#if TUFF_OPT_...` 判断。关闭时宏仍有定义，`#ifdef` 无法区分两种状态。
3. 在上表登记开关，说明收益、成本和关闭路径。为两种构建保留相同的行为回归，并测试开关确实改变了执行路径。

涉及公共类型布局时，使用同一构建目录生成的头文件和库。通过 CMake 链接 `tuff_core` 会继承对应的头文件路径。不要在单个源文件中覆盖宏值。
