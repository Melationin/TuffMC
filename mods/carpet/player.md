# TUFF Carpet 假人命令

用 `/player <名字> <动作>` 控制本 Mod 生成的假人。名字限 1 至 16 个英文字母、数字或下划线，忽略大小写，跨维度检查在线重名。真人不能作为控制目标。假人参与世界刻、碰撞、物品拾取和区块加载。

## 快速使用

在执行者附近生成假人，瞄准指定位置，每 20 游戏刻使用一次。请将目标改成实际拉杆位置。

```mcfunction
/player Helper spawn at ~2 ~ ~ facing 0 0
/player Helper look at ~2 ~1.5 ~3
/player Helper use interval 20
```

完成后停止动作、扔出库存、移除假人。

```mcfunction
/player Helper stop
/player Helper dropStack all
/player Helper kill
```

**移除前先取走物品。** `kill` 直接移除并释放玩家票。假人没有持久玩家存档，移除或重启后不会保留库存。

## 权限

`/carpet commandPlayer ops` 为默认设置。可改为 `true`、`false` 或最低权限等级 `0` 至 `4`。规则影响后续命令，禁用命令不会取消已运行的动作。指定游戏模式另需至少 2 级权限。假人自身权限为 0。

**建议保留 ops。** 开放命令后，获准者能控制已有假人，包括其他人的创造模式假人，可以使用物品、战斗、加载区块和丢弃库存。没有所有权隔离。专用服务端将假人视作非 OP，按当前 OP 列表、出生维度和保护半径检查挖掘与右键操作。假人没有客户端可见区块列表。避免使用真人将登录的名字。

## 生成与定位

以下各行省略前缀 `/player Helper`。方括号表示可选部分。

```text
spawn
spawn in survival|creative
spawn at X Y Z [facing YAW PITCH [in DIMENSION [in survival|creative]]]
look north|south|east|west|up|down
look YAW PITCH
look at X Y Z
turn left|right|back
turn YAW PITCH
```

- 省略坐标或朝向时沿用命令源。默认继承玩家的创造或生存状态。无玩家的命令源达到 2 级时默认创造，否则默认生存。非受管世界要求区块已加载。
- 例如 `/player Helper spawn at 4.5 64 4.5 facing 90 0 in minecraft:overworld in survival`。位置须在世界边界和建筑高度内。
- `look at` 从假人眼睛瞄准指定位置。`look` 设置角度，`turn` 叠加角度，相对参数 `~` 先按命令源解析。正俯仰角朝下。

## 移动和骑乘

| 动作 | 效果 |
| --- | --- |
| `move forward`、`move backward`、`move left`、`move right` | 设置前后或左右输入，两个轴可组合 |
| `move` | 清除移动输入、潜行和冲刺，保留其他动作 |
| `sneak`、`unsneak`、`sprint`、`unsprint` | 潜行减速，与冲刺互斥 |
| `mount` | 在包围盒水平扩展 3 格、垂直扩展 1 格内选最近的可骑矿车、普通船或马类，马类调用实体交互 |
| `mount anything` | 放宽实体类型，仍排除玩家和当前载具，受核心骑乘限制 |
| `dismount` | 下车 |
| `stop` | 清除移动和定时动作，中止挖掘，关闭容器并松开使用中的物品。不会消除惯性或自动下车 |

## 定时动作和背包

`jump`、`attack`、`use`、`drop`、`dropStack`、`swapHands` 都支持以下后缀。同类动作互相替换。

| 后缀 | 执行时间 |
| --- | --- |
| 省略或 `once` | 下个可执行的游戏刻尝试一次 |
| `continuous` | 持续按住。连续使用成功后间隔 3 刻再次尝试 |
| `interval N` | 每 N 游戏刻尝试一次，首次在第 N 刻，N 至少为 1 |

- 持续挖方块用 `attack continuous`，换目标或执行 `stop` 会清除旧进度。生存模式按工具和方块计算破坏速度、掉落与耐久。创造模式可用 `attack once`。
- 重复攻击实体用 `attack interval 12` 等。按 Carpet 26.1 的逻辑，`attack continuous` 对准实体时重置攻击蓄力，不会逐刻挥击。
- `hotbar 1` 至 `hotbar 9` 选择快捷栏。`swapHands` 交换主副手。
- `drop` 从主手丢一件，`dropStack` 从主手丢整堆。追加 `mainhand`、`offhand`、`all` 或 `0` 至 `40` 会立即执行，不附加定时后缀。槽位 0 至 8 是快捷栏，9 至 35 是背包，36 至 39 是脚到头的装备，40 是副手。`drop all` 每个非空槽只丢一件。
- `use` 按视线选择目标，先尝试主手，再尝试副手。可拨拉杆、使用打火石、向悦灵交物、投雪球、用水桶装满炼药锅和放置普通方块。进食或蓄弓用 `use continuous`，蓄弓后用 `stop` 放箭。命令成功表示已安排动作，结果取决于距离、遮挡、物品、冷却和目标状态。

## 容器

瞄准箱子或漏斗矿车后执行下列命令。每条命令分开发送，等 `use` 在世界刻中执行后再转移。

```mcfunction
/player Helper use
/player Helper quickMove 0
/player Helper stop
```

`quickMove` 是 TUFF 扩展，效果类似 Shift 点击。菜单从 0 编号，先是容器的 N 格，再是背包 27 格和快捷栏 9 格。例如单箱的快捷栏是 54 至 62。没有打开容器、原容器被替换、目标超距或无法转移时，命令失败。

## 覆盖边界

[共享玩家操作](../../docs/player-actions.md)覆盖挖掘、放置、床、物品与实体交互和普通储物菜单。尚未提供真人替身、身份认证、皮肤、完整跨维度传送或客户端界面。假人没有光标拖拽、交易、马具或工作站结果槽操作，暂不支持熔炉与酿造台的快速转移。没有逐种验证所有物品和载具。

行为参考 [Carpet v26.1 PlayerCommand](https://github.com/gnembon/fabric-carpet/blob/v26.1/src/main/java/carpet/commands/PlayerCommand.java) 和 [EntityPlayerActionPack](https://github.com/gnembon/fabric-carpet/blob/v26.1/src/main/java/carpet/helpers/EntityPlayerActionPack.java)。[定向测试](player_tests.cpp) 直接安装命令并推进 TUFF 世界刻，未做 Fabric Carpet 实服差分。
