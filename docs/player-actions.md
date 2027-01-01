# 真人和假人的玩家操作

普通客户端通过协议 775 发送动作，Carpet 假人通过 `/player` 生成动作。两条路径都使用 `ServerPlayer` 的实体、物品栏和世界状态。假人继承 `ServerPlayer`，没有网络连接。核心操作放在 `tuff_core`，不引用网络头文件。

| 入口 | 职责 |
| --- | --- |
| [Session](../src/network/session_world_interaction.cpp) | 解码、序号确认、传送与已发送区块检查、背包变更通知、界面和纠正包 |
| [FakePlayer](https://github.com/Tuff-MC/Tuff-Mods/blob/main/carpet/fake_player.hpp) | 射线选择、按键调度、换目标与松手、保持区块票 |
| [ServerPlayerGameMode](../src/world/entity/player_game_mode.cpp) | 挖掘阶段、权限与掉落、耐久、物品使用与释放、换手、丢弃、实体交互、容器开关 |
| [PlayerBlockInteraction](../src/world/entity/player_block_interaction.cpp) | 点击位置、方块与物品的优先级、床、放置、方块实体数据及碰撞 |
| [玩家菜单](../include/tuff/world/entity/player_menu.hpp) | 普通储物槽的快速转移、合堆顺序与容量。具体菜单提供槽位读写、放置条件和上限 |

## 玩家状态和更新顺序

[玩家继承链](../include/tuff/world/entity/player.hpp) 为 `LivingEntity → Avatar → Player → ServerPlayer`。Avatar 管理模型、主手偏好和姿态尺寸，Player 管理背包、手持槽、装备、饥饿与通用动作。ServerPlayer 负责服务端行为，Carpet 假人继承 ServerPlayer。

- 每个实体通过 `gameModeController(world)` 取得自己的 [ServerPlayerGameMode](../include/tuff/world/entity/player_game_mode.hpp)。对象按需创建，保存挖掘目标、开始刻、裂纹阶段和延迟破坏状态。跨世界时清除旧目标和回调，下一次访问绑定新世界。不要跨玩家或世界生命周期保存引用。
- `ServerPlayer::tick` 推进已有控制器，`Player::tick` 调用 `LivingEntity::tick`，后者通过 `Player::aiStep` 执行玩家移动和拾取。真人的客户端移动包由连接校验，假人的输入由动作包调度。两者共享 `tryDestroyBlock`，保护和奖励 Mod 可以挂在此处。
- 真实玩家和本地菜单直接使用同一个 41 槽背包。Mod 应调用 `setInventoryItem`、`setItemSlot`、`setSelectedSlot`，保证装备视图和属性同步。直接改写数组不会自动发包。会话保留传送确认、移动校验、上次上报位置等协议状态。协议测试允许不创建实体，调用 `playerEntity()` 后要判空。
- 统计、进度和配方书存放在 [PlayerProgression](../include/tuff/world/entity/player_progression.hpp)。首次绑定可接收登录前加载的状态，跨维和原地重生沿用同一份。若宿主更换玩家实例，需要在绑定之前显式传递原玩家的 progression。SessionProgression 负责监听事件和同步客户端。没有配置进度服务的玩家可以没有 progression。

普通容器通过 `PlayerContainer` 弱引用打开时的方块实体，大箱子分别记录两半。替换容器后不能继续操作旧菜单，关闭只更新原容器。专用服为命令生成的假人提供非 OP 出生点保护回调。独立嵌入时如需同样策略，宿主须设置 `command::Context::spawnProtected`。

## 菜单和背包

Fabric Carpet v26.1 的 [EntityPlayerMPFake](https://github.com/gnembon/fabric-carpet/blob/763c0b6273b0cb20018122b549305dfdabbef777/src/main/java/carpet/patches/EntityPlayerMPFake.java#L103) 继承 ServerPlayer，走玩家登录和数据加载路径。[FakeClientConnection](https://github.com/gnembon/fabric-carpet/blob/763c0b6273b0cb20018122b549305dfdabbef777/src/main/java/carpet/patches/FakeClientConnection.java#L30) 忽略发送。TUFF 复用玩家和服务端菜单规则，另外提供命令控制，避免为假人分配连接。

- [PlayerMenuState](../include/tuff/world/entity/player_menu_state.hpp) 保存打开的容器、光标、输入槽、结果槽、拖拽和交易状态。Player 和 [MenuController](../src/network/container_menu/menu_controller.cpp) 共享同一实例。窗口编号和协议同步留在适配层。真人由 Session 解码输入并同步客户端。专用服通过 `command::Context::createLocalMenu` 提供 [LocalPlayerMenu](../include/tuff/world/entity/local_player_menu.hpp)，假人直接调用同一控制器。只链接核心且未提供工厂的宿主仍可操作普通储物容器。
- [假人存档](https://github.com/Tuff-MC/Tuff-Mods/blob/main/carpet/player_persistence.cpp) 独立于真人身份，以世界目录和小写名字为键，按 gzip NBT 写入并保留上个不同版本。世界保存时读取快照，假人移除时关闭菜单并保存。启动后同名生成时恢复物品和经验，不恢复在线状态、位置或定时操作。物品文件和区块文件之间没有跨文件事务保证。

在 Linux 通过以下脚本用临时世界检查工作台、持有光标物品时保存、重启、交易和同名恢复。使用已接受 EULA 的本地文件。脚本核对 `/proc` 中实际执行的服务端，不连接外部服务器。

```bash
python3 -B mods/carpet/tests/test_menu_restart.py --server build-carpet/tuff_server --assets assets --eula /path/to/eula.txt
```

## 使用和限制

参见[假人命令](https://github.com/Tuff-MC/Tuff-Mods/blob/main/carpet/player.md)。瞄准方块后用 `/player Helper attack continuous` 持续挖掘，用 `/player Helper stop` 中止。瞄准普通箱子或漏斗矿车后用 `/player Helper use` 打开，等世界执行动作后用 `/player Helper quickMove 0` 取出第一格。

- 真人还需要连接计时、蓄力状态同步、进度、地图、告示牌和界面同步。假人使用实体刻，不模拟网络延迟、窗口状态号或客户端可见区块。两者的目标选择和输入时刻可能不同。
- TUFF 专用服的假人和真人共享工作站、末影箱、交易和容器操作。假人通过命令读写菜单，没有客户端窗口或配方书自动填充。特殊槽位限制、超常堆叠和配方未逐一验证原版等价性。
- 沿用已有放置支持范围。不能从共享入口推断所有特殊物品、放置边界和每个载具都与原版一致。

## 复测

先按 [Carpet 编译说明](https://github.com/Tuff-MC/Tuff-Mods/blob/main/carpet/README.md) 配置仅包含 Carpet 的版本。单独运行 Mod 的测试，包含假人操作、菜单、背包及服务端协议检查。

```bash
cmake --build build-carpet --target carpet_check -j5
```

[玩家回归](https://github.com/Tuff-MC/Tuff-Mods/blob/main/carpet/tests/player_tests.cpp)覆盖采掘中断、单次掉落和耐久、冒险模式、出生点保护、带组件放置、碰撞、床、箱子替换、快速转移和漏斗矿车移除等路径。

另建组合服以验证两个挖掘 Mod。按 [Mod 开发指南](mod-development.md)准备依赖及游戏资源，在仓库根目录运行。把最后一行的文件路径换成已接受 EULA 的测试配置。

```bash
bash mods/carpet/configure.sh build-actions \
  '-DTUFF_MIXIN_MODS=mods/carpet;tools/mixin/examples/apple;mods/examples/protect_diamond' \
  '-DTUFF_MIXIN_SOURCES=src/commands/command.cpp;src/world/block/entity/containers.cpp;src/world/entity/item/primed_tnt.cpp;src/world/entity/item/experience_orb.cpp;src/world/entity/explosion.cpp;src/world/block/blocks/mechanism_and_misc_blocks.cpp;src/world/entity/player_game_mode.cpp'
cmake --build build-actions --target tuff_server -j5
./build-actions/tuff_server --list-mods
python3 -B tools/mixin/test_apple.py --protect-diamond --carpet \
  --server build-actions/tuff_server --assets assets --eula /path/to/eula.txt
```

[联测脚本](../tools/mixin/test_apple.py)在 Linux 临时目录启动本机离线服，核对运行二进制，连接两个协议客户端。真人与假人分别尝试破坏钻石块、石头，检查方块状态和苹果数量。背包满时，创造模式会消耗溢出物，生存模式则验证带所有者的苹果只能由本人回收。脚本退出时停服。这是 TUFF 实服测试，没有运行 Java 26.1 或 Fabric Carpet 做逐刻差分。
