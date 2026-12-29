# TUFF Carpet 与 Fabric Carpet 26.1 的差异

[编译、运行和测试](../mods/carpet/README.md) · [假人操作](../mods/carpet/player.md) · [上游基准](https://github.com/gnembon/fabric-carpet/tree/763c0b6273b0cb20018122b549305dfdabbef777/src/main/java/carpet)

## 进服后先试什么

```mcfunction
/carpet
/carpet language zh_cn
/carpet list TNT
/log
/log tps
/log mobcaps
/log packets
```

用聊天里的分类、规则名和值切换视图。按住 Tab 看订阅的页脚，执行 `/log clear` 清除。语言设置由全服共享。要跨重启保存请在可写世界使用 `/carpet setDefault language zh_cn`。界面提供 en_us、zh_cn、zh_tw、fr_fr、es_ar、pt_br，缺词时回退英语。部分命令输出仍为英语。[翻译来源与许可](../mods/carpet/lang/LICENSE)为上游 Fabric Carpet 的 MIT 授权资源。

## 命令与差异

依据上游 CarpetServer.registerCarpetCommands，除设置入口外，专用服的十个非脚本命令均有入口。下表列出能用的路径。集成服的 perf、开发测试命令、Scarpet 和 TIS Addition 不在本表内。

| 命令 | 现在能做什么 | 使用时注意 |
| --- | --- | --- |
| `/carpet` | 分类、搜索、选项、悬停说明、改值和持久化。权限变化同步命令树 | 只提供 TUFF 注册的规则和真实版本号 |
| `/player` | 假人移动、转向、定时操作、骑乘、菜单、交易、持久背包。支持四种模式 | 无真人替身、正版皮肤和真实账号资料查询。冒险和旁观受 TUFF 核心限制 |
| `/log` | 点击订阅。tps、mobcaps、counter、packets 每 20 GT 更新 TAB 页脚。tnt、explosions、fallingBlocks、projectiles、pathfinding 输出事件 | packets 统计 Session 收发包。mobcaps 按当前实体估算。投掷物只接入 ThrowableItemProjectile。慢寻路输出文字。轨迹至多 4096 点，单玩家每刻超过 512 行提示截断 |
| `/counter red` | 按颜色、物品、游戏时间或真实时间统计，点击 [X] 重置 | 开启 hopperCounters 后朝向羊毛的漏斗会消耗物品，所有玩家均可重置 |
| `/draw sphere ~ ~8 ~ 3 glass` | 实际放置方块，支持 sphere、ball、diamond、pyramid、cone、cylinder、cuboid 和 replace | 按估计范围检查 maxBlockModifications，大型空心形状可能提前被拒绝 |
| `/track villager breeding` | 显示床、食物、年龄。主手绿宝石查看归属床，床查看附近床位，腐肉消耗村民食物。iron_golem_spawning 显示恐慌、傀儡记忆和生成条件 | 会覆盖村民自定义名，追踪繁殖时拦截交易。用 `/track villager clear` 停止，无法找回原名 |
| `/spawn` | mobcaps、entities、tracking。用自然生成计数差统计刷怪 | 尚无完整的模拟刷怪、速率控制和逐轮统计 |
| `/profile` | health、entities、report。服务端总耗时和五类阶段计时 | 按类型统计实体数量，尚无逐类型 CPU 时间 |
| `/info block` | 状态、硬度、光照和红石，支持 grep | 受限正则和属性子集 |
| `/distance` | from 和 to 两点测量 | 未逐项验证所有格式和舍入 |
| `/perimeterinfo` | 扫描已加载列的水中及地面空间 | 估算值，未实现逐物种判定 |

## 规则覆盖

按上游 CarpetSettings.java 启用的 83 项扣除 6 个脚本设置，剩下 77 项。[TUFF 注册表](../mods/carpet/settings.cpp)有 60 项。这里计规则名，不代表分支或效果等价。原有 40 项见 [Mod 手册](../mods/carpet/README.md)及[生存规则](../mods/carpet/gameplay.md)。本批新增如下。

| 范围 | 新增设置与作用 |
| --- | --- |
| 操作 | language 切换菜单语言，commandDraw 和 commandTrackAI 控制命令权限 |
| 联机 | superSecretSetting 抑制握手后的规则增量同步。pingPlayerListLimit 控制列表样本数。creativePlayersLoadChunks 控制创造玩家和假人提供的区块票 |
| 装置 | rotatorBlock 支持发射器使用仙人掌旋转方块。sculkSensorRange 改普通幽匿感测体的监听半径，校频型仍为 16。liquidDamageDisabled 限制流体冲毁方块，保留容纳流体的方块路径 |
| 爆炸 | xpFromExplosions 允许爆炸破坏方块掉经验。mergeTNT 合并运动后落地静止、位置和引信相同的 TNT，按数量引爆。未验证复杂连锁或跨存档保留合并计数 |
| 生成 | huskSpawningInTemples、piglinsSpawningInBastions、shulkerSpawningInEndCities 接入结构刷怪表。summonNaturalLightning 让召唤闪电有机会生成骷髅马陷阱。依赖世界结构信息和生成条件 |
| 客户端 | fogOff、structureBlockOutlineDistance、creativeFlySpeed、creativeFlyDrag、smoothClientAnimations 只提供设置和协议同步。原版客户端不会因此改变渲染或飞行，最后一项涉及集成服 |

**尚未注册的 17 项**按用途列出。个别底层行为可能由 TUFF 本身提供，不能通过同名 Carpet 开关切换。

- 交互与玩家有 allowSpawningOfflinePlayers、antiCheatDisabled、creativeNoClip、persistentParrots、placementRotationFix。
- 红石与方块有 chainStone、fastRedstoneDust、movableBlockEntities、renewableCoral、updateSuppressionBlock。
- 模拟与管理有 cleanLogs、lagFreeSpawning、optimizedTNT、perfPermissionLevel、simulationDistance、tntRandomRange、viewDistance。

## 协议与复核

[网络实现](../mods/carpet/protocol.cpp)通过 `carpet:hello` 交换 69 和 420 字段。客户端回应后接收 Rules 全量及后续变更。clientCommand 以登录玩家的身份执行，输出使用 TUFF 的纯文本回退，部分翻译和返回码可能不同。版本来自本地 Mod 元信息。客户端可能提示与上游版本不同。

[独立测试](../mods/carpet/tests/)覆盖菜单、握手、规则变更、状态查询、日志、假人及多项模拟断言。协议测试使用真实 TUFF 服务端和协议 775 测试客户端。它不检查图形界面、原版 Carpet 客户端渲染或所有规则的实服差分。假人重启恢复测试另外运行。引擎回归由 CTest 单独负责。
