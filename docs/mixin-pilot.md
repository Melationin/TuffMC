# Mixin 源码变换与生产编译链初验

基线 `feat/plugins-and-mods` 的 `60b2ada974af05f583120da86e1ec58c783028f8`。本次只验证 [ItemEntity::mergeWithNeighbours](../src/world/entity/item/item_entity.cpp#L299) 中对 `EntitySectionManager::visitItemMergeCandidates` 的完整 void 调用。**可以继续采用独立 Clang 分析、生成 C++、交还原编译器的路线。** 现有构建没有引入 LLVM 依赖，工具没有接入正常构建或修改引擎。

| 验证 | Linux x86-64，WSL2 Ubuntu 24.04 | Windows x86-64，MinGW |
| --- | --- | --- |
| 选择与复验 | LibTooling 18.1.3，GCC 13 的 libstdc++ | 同一个 WSL 工具，目标 `x86_64-w64-windows-gnu`，使用 Windows 的 MinGW sysroot、GCC 15.2 标准库与该目标生成头 |
| 生成结果 | LF 源字节区间 `[11713,11930)`，新调用起点 12356 | CRLF 输入区间 `[12015,12236)`，新起点 12658。去掉 CR 后与 Linux 结果逐字节一致 |
| 本机编译 | GCC 13.3、mold、jemalloc，链接并运行 `tuff_server --nogui` | 原生 Clang 19.1.7 以 GNU 目标对变换前后做语法检查，MinGW GCC 15.2、`-Wa,-mbig-obj`、system 分配器配置，编译实际 `tuff_core` 对象 |
| 验收边界 | 带探针全量构建和 CTest **200/200**，E6 真服各一轮 | 两份生成源码编出的对象相同，符号含计数器。未链接或运行 Windows 整服，未验证 MSVC STL |

两端均使用 CMake、Ninja、C++20、Release `-O3 -DNDEBUG`、高度 384、`TUFF_OPT_ITEM_MERGE_INDEX=ON`、Unity OFF。分析时复制 CMake 文本前置头到无相邻 `.gch` 的路径，保留强制包含顺序。实际编译时 GCC `-H` 均打印 `! .../cmake_pch.hxx.gch`，复编对象与 Ninja 对象一致。Windows 使用 MinGW 头文件，无需屏蔽 STL 版本检查。此前 Clang 19 与微软 STL 14.51 的问题仍存在。

## 变换做了什么

- [wrap.cpp](../tools/mixin-pilot/wrap.cpp) 固定目标和两层处理器。按主文件中的定义、规范声明 USR 和 void 返回类型定位。该调用外有 `ExprWithCleanups`，仅剥开这一层，限定方法体顶层语句，避免跨入实参 lambda、其他函数或局部类。
- 对完整语句连同分号使用 `tooling::Replacements`，保留原语句字节和私有访问上下文。双层同步 lambda 只调用一次下一层。生成后重建 AST，按源码拼写确认仅有一个目标调用，复核偏移和被调声明 USR。计数器记录 A 进入、B 进入、原语句前、B 返回、A 返回，按线程退出时输出。
- [probe.py](../tools/mixin-pilot/probe.py) 从 Linux 编译数据库精确选择一个对象，使用合成的内存输入做负例。删除调用、复制为两处、移入 lambda、将接收者换成宏、再次变换生成文件，**5/5 均失败且没有生成源码输出**。整组通过才替换构建目录里的结果。Windows 参数单独从该平台配置整理，脚本目前仅接受本次 Linux 命令形态。
- 这是固定点实验。没有通用选择器、清单加载、跨 Mod 冲突处理或正式增量依赖。只检查调用边界和成员名的宏位置，未排除实参内部所有宏。未证明所有实参绑定、异常、临时对象析构、源位置或其他编译配置等价。未实测 TNT 和破坏方块的注入。

## 运行结果

用独立副本复用 TickLab E6。同一空白存档和数据包，视距及模拟距离均为 3，开启光照。核对实际进程可执行文件哈希，各执行一次 `tick sprint 825`，前后时钟差均为 826 GT。

| 指标 | 未注入 TUFF | 双层包装 |
| --- | ---: | ---: |
| 进程内五个计数点 | 无探针 | 各 40,960，乱序 0，最终阶段 0 |
| 末态实体 / 总件数 | 2,048 / 129,024 | 2,048 / 129,024 |
| 末态位置及年龄 | (8.5,64,8.5)，826 | 相同 |
| Y 速度 0、−0.04、−0.08、−0.12 | 各 512 | 各 512 |
| 服务端文件字节数 | 34,956,824 | 34,957,552 |

逐条解析两份实体区域文件，UUID 各自唯一，去掉随机 UUID 后其余 NBT 字段及顺序全部相同。[静止合并周期](../include/tuff/simulation/simple_entity_kernels.hpp#L236)为 40 GT，20 轮 × 2,048 与计数相符。这是整轮查询入口数，未统计内部候选访问次数。另跑 `entity_tests` 五个计数点各 109 次，乱序 0。E6 仅做正确性冒烟，640 GT 窗口各一次分别观测 0.53022 和 0.65399 MSPT，不能据此估算包装开销。

仅在私有挂载命名空间中将生成文件映射到原逻辑路径。卸下映射并强制重编对应对象、重链服务端后与原二进制 `cmp` 相同。**单纯切换挂载可能让 Ninja 复用较新的旧对象**，正式接入应让源映射成为显式构建依赖或隔离构建目录。

| SHA-256 | 值 |
| --- | --- |
| 原文件，LF | `2e16da9a96d5c3f10484c029e7fe7e111d15c22653a0775e6d93b79b5e586d2d` |
| 生成文件，Linux | `85dedf9c33bfa4960e1845752bb634e55c682546ee55f3c2166288b29052ce72` |
| 生成文件，MinGW 目标 | `deb6b01228dc8e7805b1b3e096d5194f56728aeabd74f167250f3ce5b5907620` |
| Linux 原始及还原后 | `8a8ac04038f3e8897f73605e3c6daf406fa308f334e1c83bb0d0a51d57e7d229` |
| Linux 双层包装 | `0a85ec4fe687174027edeafc06085954b85a9f41e047cc3a4864d5b00086a4f3` |
| MinGW 目标文件 | `60004d1ad790ed72e36917ef293fe1626bce871c383957a44bb4cd43e7b04498` |

## 复现 Linux 单点变换

在有 26.1 资源的独立源码副本中运行。需要 Ubuntu 24.04 对应的 LLVM 和 Clang 18.1.3 开发头、共享库、资源头，另需 GCC、Ninja 和 TUFF 依赖。仅该实验工具依赖 Clang。以下按系统安装路径举例，私有解包可将 `lib` 改为解包目录下的 `usr/lib`。

```bash
set -eu
lib=/usr/lib
export LD_LIBRARY_PATH="$lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
b="$PWD/build-mixin-pilot"
cmake -S . -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DTUFF_UNITY_BUILD=OFF \
  -DTUFF_OPT_ITEM_MERGE_INDEX=ON -DTUFF_ALLOCATOR=jemalloc \
  -DTUFF_BUILD_VANILLA_SERVER=ON -DTUFF_BUILD_TESTS=ON
g++ -std=c++20 -O0 -isystem "$lib/llvm-18/include" tools/mixin-pilot/wrap.cpp \
  -L"$lib/x86_64-linux-gnu" -l:libclang-cpp.so.18.1 -l:libLLVM.so.18.1 -o "$b/wrap"
python3 tools/mixin-pilot/probe.py "$b" "$b/wrap" "$lib/llvm-18/lib/clang/18" --negative
```

产物写入 `build-mixin-pilot/mixin-pilot/item_entity.cpp`。脚本不替换源文件，也不会自动启用变换。下面的可选复核要求支持用户挂载命名空间、使用全新构建目录，且已具备完整测试资源。仅在子进程内映射，结束后不可从此目录直接增量构建无探针版本。

```bash
unshare --user --map-root-user --mount -- bash -ec '
  mount --bind "$1/mixin-pilot/item_entity.cpp" "$PWD/src/world/entity/item/item_entity.cpp"
  ninja -C "$1" -j6 all
  (cd "$1" && ./entity_tests)
  ctest --test-dir "$1" -j5 --output-on-failure
' _ "$b"
```
