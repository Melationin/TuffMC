# TUFF C++ 插件 SDK 1.4 预览

[构建与在线安装](../mods/plugin_loader/README.md) · [1.3 事件编辑规则](plugin-1.3.md) · [Bukkit 事件映射](bukkit-events-1.4.csv)

本轮在 `feat/plugins-and-mods` 的 `4d9588d3d0b26889c2440a0b19d3e19c4753b7a4` 及原有本地改动上开发。仅使用临时测试服和测试存档。覆盖 WSL2 下的 Linux x86-64、GCC 13、Release、jemalloc 和协议 775。

## 停服与存档

两类故障都曾返回 `UNSAVED_CHUNK`。比较日志中 dirty 和 saved 字段有助于区分原因。

| 现场 | 原因与处理 |
|---|---|
| 已写回 83，随后变成 84 | 诊断版记录到光照完成通知和相同版本号。卸载部分区块时继续处理邻区光照，会把拆除中的世界重新标脏。[close](../src/world/level/chunk_manager/lifecycle.cpp) 保留最终保存前的光照收敛和保存等待，进入最终逐出阶段后仅排空存储控制器。 |
| dirty 和 saved 都是 166 | 测试玩家打开大箱子时直接停服。断线关箱留下瞬时方块事件，普通卸载会等下一游戏刻，停服时没有下一刻。[evictLoaded](../src/world/level/chunk_manager/residency_persistence.cpp) 在关闭期间允许清理瞬时队列，仍检查未写回数据、运行中的世界刻、生成引用和实体持久化障碍。 |

未额外推进游戏刻。方块计划刻与流体计划刻仍需正常保存。没有把 I/O 失败、不可序列化实体或尚未保存的版本改判为成功。正常运行期间仍按原来的规则重试卸载。

[区块管理器测试](../tests/world_chunk_manager_tests.cpp) 强制在卸载间插入真实光照工作线程的延迟结果，检查跨边界双向亮度在磁盘 NBT 中均为 14。新增箱盖事件用例检查关服没有多走一刻，重开存储后箱子仍在。真实双客户端用例关闭时仍开着大箱子，第二个服务端进程重新读取相同世界，检查双箱首尾槽、漏斗和木桶中的 17 件带自定义数据的石头。

## 开发者接口

使用 `find_package(TuffPlugin 1.4 CONFIG REQUIRED)` 和清单 `abi_major = 1`、`min_abi_minor = 4`。保留旧结构前缀，向两个子表尾部追加 8 个函数。新增 9 个事件，编号 57–65。内部订阅位图按事件数扩展，支持跨 64 位边界。独立 C++ 插件仍动态加载。

| 能力 | 接口和限制 |
|---|---|
| `inventory.container@1` | [container_view / container_read / container_replace](../mods/plugin_loader/sdk/include/tuff_plugin/inventory.h) 可直接操作已加载的普通箱、陷阱箱、木桶和漏斗，不要求玩家开菜单。双箱从任一半访问时，右半槽位 0–26，左半 27–53。快照只用于当前刻，校验两半实体身份和修改版本。修改后重新取快照。不会为了读取而生成战利品，暂不支持未生成战利品的容器。 |
| `server.boss@1` | [boss_create / boss_update / boss_visible / boss_delete](../mods/plugin_loader/sdk/include/tuff_plugin/server.h) 管理临时 Boss 血条。默认隐藏，按连接设置可见性，按差异发送标题、进度、样式和属性。不同插件和不同启用代次的句柄隔离，停用后移除。重连后需要再次指定可见性。 |
| `server.xp@1` | `set_xp` 同步玩家等级、当前进度及总经验。三个值由调用者提供，进度范围为 [0,1)，不自动换算。 |
| `actions.vital@1` | [TP_HEAL / TP_RESURRECT / TP_COMBUST](../mods/plugin_loader/sdk/include/tuff_plugin/entity.h) 分别决定治疗、消耗不死图腾和点火延长。治疗量和按属性缩放后的燃烧刻数可以编辑。取消图腾后继续死亡，取消点火不会免除独立火焰伤害。 |
| `actions.projectile@1` | [TP_SHOOT_BOW / TP_PROJECTILE_LAUNCH / TP_PROJECTILE_HIT](../mods/plugin_loader/bridge/projectile.hpp) 支持否决。多重射击逐发决定，至少一发成功才清除弩的装填。否决命中时箭和三叉戟反弹，其他投射物移除。未提供速度改写，未覆盖生物自主发射、方块发射器和鞘翅附着烟花的发射入口。 |
| `actions.text@1` | [TP_CHAT / TP_COMMAND](../src/network/session_gameplay_and_peers.cpp) 开放 `TP_EDIT_TEXT`。修改后的消息走现有无签名广播，指令仍使用原玩家身份和权限。拒绝空串、非法 UTF-8 和控制字符。补丁最多 4096 字节，聊天另限 256 个 UTF-16 代码单元。 |
| `actions.weather@1` | [TP_THUNDER / TP_RAIN_TOGGLE / TP_LIGHTNING](../src/world/level/weather.cpp) 可取消自然天气目标切换和自然雷击。前两项 value 为目标开关，flags 位 0 表示强制晴天倒计时。雷击坐标为最终选中位置，位 0 表示避雷针，位 1 表示陷阱马。决策在生成马和闪电前进行。直接设置天气与指令召唤闪电未接入这些前置事件。原 TP_WEATHER 仍观察雨量跨过阈值。 |

投射物发射事件的 text 是投射物类型，data 是使用物品，value 是速度大小，destination 是速度向量。发射成功后才有注册的 UUID。命中事件的 data 是目标类型，destination 是接触坐标，flags 是实体运行时 ID，方块目标为 0。已经执行的方块接触和独立到期逻辑无法回滚。

## 复核

按加载器说明编译，测试命令从仓库根目录执行。变量 `ACCEPTED_EULA` 指向测试人已经接受条款的 eula.txt，脚本只复制该文件。

```bash
cmake --build build-plugin --target tuff_server plugin_loader_tests -j6
cmake --build build-plugin -j6
ctest --test-dir build-plugin --output-on-failure -j6
for case in containers boss vital projectile network_actions interaction; do
  python3 -B "mods/plugin_loader/tests/$case.py" \
    --server build-plugin/tuff_server --eula "$ACCEPTED_EULA" || exit 1
done
```

- 1.3 旧产物和仅修复光照的版本同时跑 9 轮。旧产物 1/9 次退出失败，该次有 6 块未保存。每轮另启两份修复版，18/18 正常退出。光照回归先在旧代码上失败，修复后连续通过 5 次。
- 第二个问题由新增的容器 TCP 测试发现并复现。修复后再做 9 轮并行测试，每轮各跑一次单加载器服交互、五 Mod 服交互和一次双进程容器重启。共 27/27 个脚本通过，涉及 36 次正常停服。两种交互服的 18 份停服日志均记录 complete=1、unsaved=0。
- 早期并发测试中一次液体操作在停服前就射向邻格。最终测试将射线起点设在液面上方，避免玩家直接站在岩浆里，仍检查相同的目标格、取消、容器物品和事件。该轮失败没有计入正常停服。以上为可复核场景，不代表任意负载下的故障概率。
- 完整 CTest 204/204。首次测试发现短于现有燃烧时间的点火也必须解冻，已恢复此语义并添加监听器回归。独立加载器测试含 C11/C++20 布局、事件 64 和 65、自然天气和点火。关闭加载器宏的 32 个编译单元通过语法检查，未单独链接无 Mod 服务端。
- 单加载器 21 组集成脚本通过，含 1.2 与 1.3 的旧 Hello 动态库。加载器、Carpet、Servux、苹果及钻石保护五 Mod 组合 12 组通过。真实 TCP 覆盖双箱及漏斗、Boss 血条差量包与停用、经验、治疗、图腾、点火、雪球命中、弓弩耗材和文本改写。自然天气只做核心测试，投射物各子类没有逐一做 TCP 差分。
- 沿用 [同一份 Spigot 类型索引](plugin-m4.md)，69/283 个事件类型有部分对应入口，1.3 为 61 个。未映射 214 个。本轮未做 Java/Paper 差分或性能评估，不支持直接加载 Java 插件，未验证 Bukkit 95% 能力目标。
