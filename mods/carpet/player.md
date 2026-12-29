# TUFF Carpet 假人命令

用 `/player <名字> <动作>` 控制本 Mod 生成的假人。名字限 1 至 16 个英文字母、数字或下划线，忽略大小写，跨维度检查在线重名。真人不能作为控制目标。假人参与世界刻、碰撞、物品拾取和区块加载。

## 快速使用

在执行者附近生成假人，瞄准指定位置，每 20 游戏刻使用一次。请将目标改成实际拉杆位置。

```mcfunction
/player Helper spawn at ~2 ~ ~ facing 0 0
/player Helper look at ~2 ~1.5 ~3
/player Helper use interval 20
```

停止动作并移除假人。可写存档中，下次用同名假人即可取回背包。

```mcfunction
/player Helper stop
/player Helper kill
```

`kill` 会关闭菜单并释放玩家票。要把东西留在地面，可以在移除前执行 `/player Helper dropStack all`。

## 权限

`/carpet commandPlayer ops` 为默认设置。可改为 `true`、`false` 或最低权限等级 `0` 至 `4`。规则影响后续命令，禁用命令不会取消已运行的动作。指定游戏模式另需至少 2 级权限。假人自身权限为 0。

**建议保留 ops。** 开放命令后，获准者能控制已有假人，包括其他人的创造模式假人，可以使用物品、战斗、加载区块和丢弃库存。没有所有权隔离。专用服务端将假人视作非 OP，按当前 OP 列表、出生维度和保护半径检查挖掘与右键操作。假人没有客户端可见区块列表。避免使用真人将登录的名字。

## 生成与定位

以下各行省略前缀 `/player Helper`。方括号表示可选部分。

```text
spawn
spawn in survival|creative|adventure|spectator
spawn at X Y Z [facing YAW PITCH [in DIMENSION [in survival|creative|adventure|spectator]]]
look north|south|east|west|up|down
look A B
look at X Y Z
turn left|right|back
turn A B
```

- 省略坐标或朝向时沿用命令源。默认继承玩家的游戏模式。冒险模式使用核心的建造限制，旁观模式强制飞行、无碰撞，定时动作计时但不执行。无玩家的命令源达到 2 级时默认创造，否则默认生存。非受管世界要求区块已加载。
- 例如 `/player Helper spawn at 4.5 64 4.5 facing 90 0 in minecraft:overworld in survival`。位置须在世界边界和建筑高度内。
- `look at` 从假人眼睛瞄准指定位置。`look` 设置角度，`turn` 叠加角度，相对参数 `~` 先按命令源解析。正俯仰角朝下。
- 注意 Carpet v26.1 的参数次序。生成时 facing 用偏航、俯仰。数字 `look A B` 和 `turn A B` 先按偏航、俯仰解析，再按上游 `Vec2.x/y` 传入，实际用 B 作偏航、A 作俯仰。例如 `look 0 90` 朝西，`turn 0 -90` 左转。

## 移动和骑乘

| 动作 | 效果 |
| --- | --- |
| `move forward`、`move backward`、`move left`、`move right` | 设置前后或左右输入，两个轴可组合 |
| `move` | 清除移动输入、潜行和冲刺，保留其他动作 |
| `sneak`、`unsneak`、`sprint`、`unsprint` | 潜行减速，与冲刺互斥 |
| `mount` | 在包围盒水平扩展 3 格、垂直扩展 1 格内选最近的可骑矿车、普通船或马类，马类调用实体交互 |
| `mount anything` | 放宽实体类型，仍排除玩家和当前载具，受核心骑乘限制 |
| `dismount` | 下车 |
| `stop` | 清除移动和定时动作，中止挖掘并松开使用中的物品。保留已打开的菜单与破坏方块后的冷却。不会消除惯性或自动下车 |

## 定时动作和背包

`jump`、`attack`、`use`、`drop`、`dropStack`、`swapHands` 都支持以下后缀。同类动作互相替换。

| 后缀 | 执行时间 |
| --- | --- |
| 省略或 `once` | 下个可执行的游戏刻尝试一次 |
| `continuous` | 持续按住。连续使用成功后间隔 3 刻再次尝试 |
| `interval N` | 每 N 游戏刻尝试一次，首次在第 N 刻，N 至少为 1 |

- 同刻顺序为 `use`、`attack`、`jump`、`drop`、`dropStack`、`swapHands`。右键成功或处于持续使用冷却时暂停攻击倒计时。当刻右键尝试失败且攻击成功会同刻再尝试一次右键。
- `once` 当刻执行后即松开。`interval 1` 每刻先松开再按，较长间隔在等待刻松开。连续右键成功的节奏为第 1、5、9… 刻。创造破坏后需等待 5 次瞄准方块的攻击尝试，`stop` 不清零。
- `jump once` 落地时起跳，空中且不在攀爬时尝试鞘翅滑翔。重复跳跃通过生物移动逻辑处理液体与连跳间隔。
- 持续挖方块用 `attack continuous`，换目标或执行 `stop` 会清除旧进度。生存模式按工具和方块计算破坏速度、掉落与耐久。创造模式可用 `attack once`。
- 重复攻击实体用 `attack interval 12` 等。按 Carpet 26.1 的逻辑，`attack continuous` 对准实体时重置攻击蓄力，不会逐刻挥击。
- `hotbar 1` 至 `hotbar 9` 选择快捷栏。`swapHands` 交换主副手。
- `drop` 从主手丢一件，`dropStack` 从主手丢整堆。追加 `mainhand`、`offhand`、`all` 或 `0` 至 `40` 会立即执行，不附加定时后缀。槽位 0 至 8 是快捷栏，9 至 35 是背包，36 至 39 是脚到头的装备，40 是副手。`drop all` 每个非空槽只丢一件。
- `use` 按视线选择目标，先尝试主手，再尝试副手。可拨拉杆、使用打火石、向悦灵交物、投雪球、用水桶装满炼药锅和放置普通方块。进食或蓄弓用 `use continuous`，蓄弓后用 `stop` 放箭。命令成功表示已安排动作，结果取决于距离、遮挡、物品、冷却和目标状态。

## 操作菜单

让假人瞄准目标，执行 `/player Helper use`，至少等一个游戏刻再查 `/player Helper menu`。返回值包含当前菜单、槽数、光标和非空槽位。工作站会列出可选项或费用，交易界面会列出报价和已使用次数。没有打开外部菜单时显示个人背包。这里的编号从 0 开始，和 `drop` 的物品栏编号不同。

| 菜单 | 槽位 |
| --- | --- |
| 个人背包 | 0 合成结果，1–4 合成格，5–8 装备，9–35 背包，36–44 快捷栏，45 副手 |
| 工作台 | 0 合成结果，1–9 合成格，10–36 背包，37–45 快捷栏 |
| 单箱 | 0–26 箱内，27–53 背包，54–62 快捷栏 |
| 村民交易 | 0、1 支付，2 结果，3–29 背包，30–38 快捷栏 |

以下动作都接在 `/player Helper` 后面。

| 动作 | 用途 |
| --- | --- |
| `click N` 或 `click N left`、`click N right` | 左键或右键操作槽 N。`-999` 表示窗口外，手持物可能被丢出 |
| `quickMove N` | Shift 点击，例如从箱中取物、向熔炉转移物品或连续取出合成结果 |
| `click N swap 1`、`click N offhand` | 与快捷栏 1–9 或副手交换 |
| `click N throw`、`throwStack`、`collect`、`clone` | 丢一件、丢整组、双击收集或创造模式复制。每个选项都跟在 `click N` 后 |
| `click N drag M` | 左拖分配依次用 `-999 drag 0`、每个目标槽 `N drag 1`、`-999 drag 2`。右拖用 4、5、6，创造填充用 8、9、10 |
| `selectTrade I` | 选择从 0 编号的报价，尝试用背包物品填入支付槽。取出结果才成交 |
| `button I` | 切石机、织布机、附魔台按菜单选项编号操作。讲台 1 上一页、2 下一页、3 取书，100 加页码跳页 |
| `rename [名字]` | 设置铁砧名称，省略时清空输入 |
| `crafter N enable` 或 `crafter N disable` | 切换合成器 0–8 的格子 |
| `beacon 主效果 [副效果]` | 按效果注册表数字 ID 确认信标选择 |
| `close` | 只关闭界面，处理光标和暂存输入。要同时停止定时动作请另执行 `stop` |

例如，假人已打开村民菜单，先检查第一个报价和库存，再完成一次交易。

```mcfunction
/player Helper menu
/player Helper selectTrade 0
/player Helper click 2
/player Helper menu
/player Helper close
```

把 `click 2` 换成 `quickMove 2` 可按支付槽余量、库存和背包空间连续交易。切换目标、超距或容器失效后请重新打开。

## 持久背包

可写世界将物品、组件、装备、副手、选中槽、末影箱、经验和附魔种子写入 `<世界>/carpet/fake_players/player-<小写名字>.dat`，与真人数据隔离。自动保存不会关闭菜单。临时输入和光标物品会一并记录，结果预览和外部容器库存不会重复保存。重新生成时收回暂存物品，不会重新打开旧菜单。死亡时按 `keepInventory` 处理背包。

服务器重启后需要手动 `spawn`。只读模式不会写回，没有存档目录时也不会落盘。主文件异常时检查服务器报错和 `.dat_old` 备份，避免用空背包覆盖。请限制 `commandPlayer` 权限，有权控制假人的人也能操作其历史库存。

## 实现范围

[共享玩家操作](../../docs/player-actions.md)沿用 TUFF 的服务端菜单逻辑。假人通过命令操作菜单，没有可观看的客户端窗口。菜单命令为 TUFF 扩展。尚无配方书自动填充、真人替身、皮肤或完整跨维度传送。没有逐种验证所有物品、配方与载具。

名字补全提供 Steve、Alex 和命令源所在维度的在线玩家。当前补全接口未传多维度上下文，执行命令仍可跨维度查找。上游 `shadow` 与真人控制未接入。保留本地名字、权限、区块、世界边界和骑乘保护。射线长度按创造 5 格、其他 4.5 格，实际交互及伤害仍受 TUFF 核心检查。没有逐项对齐物品展示框、挥手动画、特殊载具或失败命令返回值。

行为参考 [Carpet v26.1 PlayerCommand](https://github.com/gnembon/fabric-carpet/blob/v26.1/src/main/java/carpet/commands/PlayerCommand.java) 和 [EntityPlayerActionPack](https://github.com/gnembon/fabric-carpet/blob/v26.1/src/main/java/carpet/helpers/EntityPlayerActionPack.java)。[定向测试](tests/player_tests.cpp) 直接安装命令并推进 TUFF 世界刻，未做 Fabric Carpet 实服差分。
