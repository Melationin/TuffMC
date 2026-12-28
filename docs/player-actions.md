# 真人和假人的玩家操作

普通客户端通过协议 775 发送动作，Carpet 假人通过 `/player` 生成动作。两条路径都使用 `ServerPlayer` 的实体、物品栏和世界状态。假人继承 `ServerPlayer`，没有网络连接。核心操作放在 `tuff_core`，不引用网络头文件。

| 入口 | 职责 |
| --- | --- |
| [Session](../src/network/session_world_interaction.cpp) | 解码、序号确认、传送与已发送区块检查、背包镜像、界面和纠正包 |
| [FakePlayer](../mods/carpet/fake_player.hpp) | 射线选择、按键调度、换目标与松手、保持区块票 |
| [ServerPlayerGameMode](../src/world/entity/player_game_mode.cpp) | 挖掘阶段、权限与掉落、耐久、物品使用与释放、换手、丢弃、实体交互、容器开关 |
| [PlayerBlockInteraction](../src/world/entity/player_block_interaction.cpp) | 点击位置、方块与物品的优先级、床、放置、方块实体数据及碰撞 |
| [玩家菜单](../include/tuff/world/entity/player_menu.hpp) | 普通储物槽的快速转移、合堆顺序与容量。具体菜单提供槽位读写、放置条件和上限 |

一次操作创建一个短期 [ServerPlayerGameMode](../include/tuff/world/entity/player_game_mode.hpp)。不要跨刻保存对象、玩家裸指针或回调。挖掘进度保存在各自的 `BlockBreakingState`。假人长按时累积破坏进度，生成开始、结束或中止动作，最终破坏仍通过共享的 `tryDestroyBlock`。保护和奖励 Mod 应挂在这个函数上。协议层的临时测试会话可能没有玩家实体，使用 `playerEntity()` 前要检查空指针。

普通容器通过 `PlayerContainer` 弱引用打开时的方块实体，大箱子分别记录两半。替换容器后不能继续操作旧菜单，关闭只更新原容器。专用服为命令生成的假人提供非 OP 出生点保护回调。独立嵌入时如需同样策略，宿主须设置 `command::Context::spawnProtected`。

## 使用和限制

参见[假人命令](../mods/carpet/player.md)。瞄准方块后用 `/player Helper attack continuous` 持续挖掘，用 `/player Helper stop` 中止。瞄准普通箱子或漏斗矿车后用 `/player Helper use` 打开，等世界执行动作后用 `/player Helper quickMove 0` 取出第一格。

- 真人还需要连接计时、蓄力状态同步、进度、地图、告示牌和专用菜单。假人使用实体刻，不模拟网络延迟、窗口状态号或客户端可见区块。两者的目标选择和输入时刻可能不同。
- 假人只提供普通储物操作，没有交易、拖拽、马具、末影箱或完整工作站界面。熔炉、酿造台的特殊槽位暂不支持假人快速转移。普通转移保留 TUFF 的跨槽填充方式。特殊槽位限制和超常堆叠没有逐一验证原版等价性。
- 沿用已有放置支持范围。不能从共享入口推断所有特殊物品、放置边界和每个载具都与原版一致。

## 复测

先按 [Carpet 编译说明](../mods/carpet/README.md) 构建仅包含 Carpet 的版本并执行全套 CTest。定向测试可用以下命令。

```bash
ctest --test-dir build-carpet -R '^carpet_(player|server|wire)$' --output-on-failure
```

[玩家回归](../mods/carpet/player_tests.cpp)覆盖采掘中断、单次掉落和耐久、冒险模式、出生点保护、带组件放置、碰撞、床、箱子替换、快速转移和漏斗矿车移除等路径。

另建组合服以验证两个挖掘 Mod。按 [Mod 开发指南](mod-development.md)准备依赖及游戏资源，在仓库根目录运行。把最后一行的文件路径换成已接受 EULA 的测试配置。

```bash
bash mods/carpet/configure.sh build-actions \
  '-DTUFF_MIXIN_MODS=mods/carpet;tools/mixin/examples/apple;tools/mixin/examples/protect_diamond' \
  '-DTUFF_MIXIN_SOURCES=src/commands/command.cpp;src/world/block/entity/containers.cpp;src/world/entity/item/primed_tnt.cpp;src/world/entity/item/experience_orb.cpp;src/world/entity/explosion.cpp;src/world/block/blocks/mechanism_and_misc_blocks.cpp;src/world/entity/player_game_mode.cpp'
cmake --build build-actions --target tuff_server -j5
./build-actions/tuff_server --list-mods
python3 -B tools/mixin/test_apple.py --protect-diamond --carpet \
  --server build-actions/tuff_server --assets assets --eula /path/to/eula.txt
```

[联测脚本](../tools/mixin/test_apple.py)在 Linux 临时目录启动本机离线服，核对运行二进制，连接两个协议客户端。真人与假人分别尝试破坏钻石块、石头，检查方块状态和苹果数量。背包满时，创造模式会消耗溢出物，生存模式则验证带所有者的苹果只能由本人回收。脚本退出时停服。这是 TUFF 实服测试，没有运行 Java 26.1 或 Fabric Carpet 做逐刻差分。
