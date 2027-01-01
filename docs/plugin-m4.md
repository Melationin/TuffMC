# TUFF C++ 插件 1.2 预览

在 [插件加载器 Mod](../mods/plugin_loader/README.md) 内提供四张可发现的函数表。插件用安装后的 SDK 编译成独立动态库。Linux x86-64 通过了下述验证，Windows DLL 和 Java 插件 JAR 尚不支持。

## 如何衡量 Bukkit 能力

目标是让常见 Bukkit 插件能用 TUFF C++ SDK 重写。要把某项算作等价，需要核对输入与输出、事件顺序、可取消性、状态、副作用、权限、异常路径、重载和持久化。仅有同名回调、只读通知、能够执行某条游戏指令或通过单个示例都不足以判为等价。

本次依据 Spigot 发布的 [Bukkit 类型索引](https://hub.spigotmc.org/javadocs/bukkit/type-search-index.js) 和 [成员索引](https://hub.spigotmc.org/javadocs/bukkit/member-search-index.js) 建立盘点基线。该在线索引会变动，并未锁定 Minecraft 26.1。筛选 `org.bukkit.event.*` 下以 Event 结尾的类型，包含抽象基类与弃用类型。在 [283 行事件清单](bukkit-events.csv) 中，47 个有可供核对的部分对应入口，236 个尚未映射。任何一行都没有宣称完全等价。

| 事件领域 | 可对照入口涉及的类型 | 索引中类型 |
|---|---:|---:|
| 玩家 | 22 | 74 |
| 实体 | 13 | 79 |
| 方块 | 4 | 47 |
| 背包 | 5 | 24 |
| 世界 | 2 | 19 |
| 天气 | 1 | 4 |
| 服务器、载具、袭击、悬挂实体、附魔 | 0 | 36 |

成员索引还列出 8,728 个含括号的条目，包括构造函数和重载。它们需要按功能归并并逐项验证。当前不能用事件类型比、函数个数或者示例通过率推算 95% 的整体能力。

```bash
python3 -B mods/plugin_loader/tests/bukkit_surface.py /tmp/tuff-bukkit
```

首次运行下载两份索引，之后优先使用目录内已有文件，输出 events.csv 和 members.csv。此次类型索引 SHA256 为 `6a4c3f476d7d06761be5b105e2434f431f012e1cc51b7158058941bf89690380`，成员索引 SHA256 为 `9c617d41bb33630f0b3f6a6428fed6619901e7d5287d7c7c2e75cff3e2ae73dd`。

## 入口与使用边界

清单声明 `abi_major = 1` 和 `min_abi_minor = 2`，按需在 requires 列出能力。引入 [plugin.hpp](../mods/plugin_loader/sdk/include/tuff_plugin/plugin.hpp) 和所用领域头文件。所有函数首参数传入 `api().context`。主线程执行，旧代际、错误线程和无效阶段返回错误。事件回调和领域访问器遍历期间不能重入写世界。需要变更时在激活后的命令或同步任务里重新取快照并校验。异步作业只能带自有副本。

| 领域 | 函数 | 可用能力与边界 |
|---|---:|---|
| [玩家与服务器](../mods/plugin_loader/sdk/include/tuff_plugin/server.h) | 27 | 在线查找、踢出、模式、经验、饥饿、样式文本、标题、音效、粒子、Tab、会话权限、冷却显示和消息通道。主记分板支持 dummy 目标、展示位、分数、队伍与成员，尚无独立的每玩家记分板。 |
| [物品与菜单](../mods/plugin_loader/sdk/include/tuff_plugin/inventory.h) | 7 | 物品组件、等价比较、带版本的菜单快照、读槽和单槽比较后替换。支持已打开的双箱、末影箱、矿车等。结果槽、光标、临时合成输入等限制写入，不能凭空创建任意虚拟 GUI。无法无损往返的组件明确拒绝。 |
| [实体](../mods/plugin_loader/sdk/include/tuff_plugin/entity.h) | 19 | 按运行时 ID、UUID、区域或半径查询，召唤、移除、速度、属性、着火、伤害、治疗、持续药效和传送。玩家传送仅同维度且目标需已加载。骑乘树、即时药效写入和所有传送来源尚未覆盖。 |
| [世界](../mods/plugin_loader/sdk/include/tuff_plugin/world.h) | 19 | 枚举已有世界、时间天气、区块驻留与票、光照、群系、高度、解析和读写方块、分批编辑及方块实体数据。读取不主动加载。批次按单区块连续前缀提交，每次最多 256 格，可部分成功。每插件最多 8 张临时票，全服 64 张，超时最多 600 刻，停用释放。 |

`server->dispatch` 提供原生命令执行，传入在线玩家按其权限执行，全零句柄代表服务器权限。不要拼接外部输入。返回指令结果值，不转发聊天回复，不能当作本地控制台执行插件管理。可用范围受 TUFF 当前命令实现限制。

持久数据按插件 ID 隔离。玩家和通用实体在 NBT 的 `tuff:plugin_data` 保存，方块实体使用 `tuff:plugin/<id>`。每插件每对象最多 4096 字节，空值删除。物品使用 custom_data 内的插件键，空值和删除分别处理。玩家、猪和箱子已做实服重启检查。所有实体类型、原版打开后的保留情况、活塞搬运、合成与死亡掉落的完整继承规则尚未验证。

## 监听事件

使用 `listen(kind, callback, priority, flags)`，回调接收 `const TpEvent &`。事件字段按 [abi.h](../mods/plugin_loader/sdk/include/tuff_plugin/abi.h) 定义。通过 `readonly` 判断是否允许否决。对可写的前置事件返回 `TP_DENIED` 可阻止本次动作。后置和 MONITOR 只读，不能取消。取消不保证收到后置。双格操作会为每格分别分配 action。新事件的 action 与旧挖掘事件分开编号，不能跨启动保存。旧事件按 kind 区分阶段。

| 事件 | 触发与字段 |
|---|---|
| TP_INTERACT、TP_PLACE、TP_BUCKET | 玩家使用方块、物品、放置和桶。text 为相关物品或方块，data 可携带旧方块名，value 为数量。flags 位见 [interaction.hpp](../mods/plugin_loader/bridge/interaction.hpp)。门、床、双格植物在写入前校验两格。 |
| TP_MENU_CLICK、TP_MENU_CLOSE、TP_CREATIVE_SLOT | 点击前 x/y/z 为窗口、槽号和按钮，flags 为输入类型，value 为客户端版本。拒绝后清除拖拽并发权威内容。后置表示已交给原生菜单，可能没有物品变化。关闭和交易选择仅观察客户端请求。 |
| TP_HAND_DROP、TP_SWAP_HANDS、TP_PICKUP、TP_DROP | 手持丢弃和换手可否决。玩家拾取后 value 为接收数，flags 为余数。部分生物有独立拾取接点。普通掉落通知发生在提交后，不能用于拦截所有掉落。 |
| TP_SPAWN、TP_REMOVE、TP_DAMAGE、TP_DEATH、TP_TELEPORT | 注册和解绑是只读通知，不能假定为自然生成或死亡。伤害前 value 为输入，生物后置为图腾和死亡判定前的生命损失。传送涵盖插件、部分 AI、珍珠与传送门请求，传送门请求获准不表示已完成跨维度。 |
| TP_CHAT、TP_COMMAND、TP_PAYLOAD | 聊天与玩家命令可拒绝。入站 play 频道按插件 ID 前缀过滤，text 为频道，data 为二进制，允许零字节。每在线槽每秒最多 64 次，包体最多 32767 字节。尚无标准版本协商。 |
| TP_MOVE、TP_HELD_SLOT、TP_INTERACT_ENTITY、TP_ATTACK | 位置包、切换热栏、实体交互和攻击可拦截。移动用 destination，交互对象的运行时 ID 在 value，手与辅助操作在 flags。纯旋转、车辆移动等路径不同。 |
| TP_SWING、TP_RESPAWN、TP_SNEAK、TP_SPRINT、TP_FLIGHT、TP_TRADE_SELECT | 挥手、重生、潜行、冲刺、飞行、交易选择等只读观察。 |
| TP_CHUNK_LOAD、TP_CHUNK_UNLOAD、TP_BLOCK_CHANGE、TP_EXPLOSION、TP_WEATHER | 区块坐标在 x/z。方块通知提供新旧方块名和更新标志。爆炸提供中心、半径和方块数。天气通知对应降雨状态。均为局部只读路径，不能修改爆炸清单或阻止区块卸载。 |

## 可执行示例和复测

[Home](../mods/plugin_loader/examples/home/home.cpp) 保存玩家坐标与朝向，重启后从玩家数据恢复。不加载远处区块，不检查落点是否安全。只在临时测试服上使用。可用 `plugin load demo.home` 加载，玩家运行 `/sethome` 和 `/home`。安装与变量设置见[构建手册](../mods/plugin_loader/README.md)。[Protection](../mods/plugin_loader/examples/protection/protection.cpp) 也监听放置和桶事件。必需保护插件的故障封锁机制仍以挖掘为限。

```bash
cmake --build build-plugin --target tuff_server plugin_loader_tests -j8
for test in interaction network_actions domains; do
  python3 -B "$mod/tests/$test.py" --server "$server" --eula "$eula" || exit 1
done
g++ -std=c++20 -shared -fPIC -fvisibility=hidden -I"$mod/sdk/include" "$mod/tests/server_fixture.cpp" -o "$out/server_probe.so"
python3 -B "$mod/tests/server.py" --server "$server" --eula "$eula" --plugin "$out/server_probe.so" --loader build-plugin/plugin_server_loader
python3 -B "$mod/tests/home.py" --server "$server" --eula "$eula" --plugin "$out/home"
```

- 实服走 `tuff_server --nogui`、协议 775、两个离线客户端，均使用临时目录。交互测试核对主副手、两格放置和桶的预测纠正。网络测试核对聊天、命令、移动、热栏、换手、丢弃、二进制消息以及七类点击的纠正包。七类点击使用同一个窗口，不代表所有菜单组合。
- 跨域测试三次启动同一临时世界，覆盖插件身份、命令权限、区块票申请和释放、批量变更、实体查询与伤害、记分板、重启和删除。Home 验证非 OP 的实际传送包。服务端测试核对目标客户端、展示、音效、消息及断线原因。
- 核心断言覆盖拾取、伤害、图腾、死亡、珍珠和传送。背包专项使用真实 Session 和菜单，单独替代宿主访问校验以检查双箱、比较器和漏斗唤醒。它不等同于动态库实服测试。
- 本轮未对照真实 Bukkit/Paper 服务器逐项差分。下一批优先补自定义 GUI、红石与流体及活塞事件、生成与爆炸可修改阶段、跨维度玩家与载具、合成和交易、插件频道协商。PL-061 至 PL-086 仍按[原验收清单](plugin-roadmap.md)分别验收。
