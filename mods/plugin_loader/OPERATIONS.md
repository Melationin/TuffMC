# 挖掘保护与插件运维

先按[构建手册](README.md)得到带 `tuff.plugin_loader` 的 Linux 服务端、SDK 和独立编译的插件。以下路径均相对于本次启动的服务器目录，命令在本地控制台输入。测试时请新建独立服目录，先在回环地址验证。

## 试用保护和奖励

将各安装目录整体复制到同一文件系统的临时目录，完成后重命名。顺序执行管理命令，等每条的 `PLUGIN OK` 再进入下一步。

```text
plugins/
  demo.protection/
    plugin.toml
    protection.so
  demo.apple_reward/
    plugin.toml
    apple_reward.so
```

```text
plugin load demo.protection
protect minecraft:overworld 0 60 0 2 65 2
plugin load demo.apple_reward
plugin doctor
```

在主世界放好石头。用真人挖掘范围内的 (1,64,1)，方块应保留。挖掘范围外的 (3,64,1)，成功后背包应增加一个苹果。若用原有 `example.apple` 编译期 Mod，两个奖励会叠加。为免出生保护影响判断，请选择原生允许挖掘的位置。

- [保护插件](examples/protection/README.md)按维度和包含两端的长方体保存范围，支持多次追加。只保护玩家挖掘，覆盖即时、延迟完成与 Carpet 假人。放置、活塞、爆炸、命令写入等不经过此事件。
- 管理权限和绕过分开。OP 默认可以登记区域。绕过需显式 `plugin permission <小写UUID> demo.protection.bypass allow`，还需配置允许。用 `clear` 撤回授予。未识别的操作者和没有在线连接的假人不具备绕过权。
- [奖励插件](examples/apple_reward/apple_reward.cpp)只奖励实际完成挖掘的在线真人，可以单独装入。在下一管理边界校验代际、连接、实体和维度，再调用原有拾取路径。生存模式溢出部分掉在玩家处并指定拾取者。创造模式沿用原有库存语义，消耗放不下的部分。结果事件分别报告实际插入、掉落件数和状态。

## 必需保护与恢复

1. 先用普通方式建立区域，验证保护后在服目录创建 `plugins.required`，单独一行写 `demo.protection`。可以同时在 `plugins.enabled` 列出普通插件。下次启动会先验证必需插件已注册可否决的挖掘监听，再开放网络。首次配置时要检查区域数据，空区域不会自动保护整张地图。
2. 缺失库、硬依赖不满足、ABI 错误、无可用否决监听等会阻止启动。检查控制台错误链，恢复可信插件及其依赖再启动。运行中必需插件报错后宿主会拒绝**所有维度的玩家挖掘**。直接停用会被拒绝。
3. 用 `plugin doctor` 查看 `blocked`。优先从独立目录替换为已验证的版本。必须临时取消强制保护时，控制台输入 `plugin release demo.protection`，这会写审计日志，解除本进程的强制策略和故障拦截。原监听仍可否决，确需停用再执行 `plugin disable demo.protection`。磁盘名单保持原样。
4. 修改 `plugin-data/demo.protection/config.toml` 后执行 `plugin reload-config demo.protection`。类型或格式无效时沿用上次有效值。数据文件 `data.db` 使用临时写入、替换与上一份备份。恢复前停服并备份整个私有目录。出现备份恢复警告时逐一复核最近新增的区域。遇到未知格式时使用兼容的版本，不要清空数据库。

## 切换版本和降级

保持 `plugins/<id>/` 的已知可用版本不变，将新版本放到 `plugin-updates/<id>/`。必须保持相同 ID、不同三段版本号，清单与库一致。宿主拒绝改变硬依赖集合、仍有硬依赖消费者、仍有后台任务、存在命令冲突、不能安全准备的候选。需要调整依赖图时安排停服更新。

```text
plugin info demo.protection
plugin replace demo.protection
plugin doctor
```

文件准备在后台进行。主线程复核、映射独立库，并在一个管理边界内提交。失败时旧命令、监听和服务继续使用原代际。成功后旧代理失效，消费者可重新发现服务。候选只能读取原私有数据，无法通过宿主 API 执行不可逆迁移。

**在线切换不会改写下次启动的版本。** 验证成功后，在维护窗口停服，备份包与数据并将所选版本放入 `plugins/<id>/`。在线降级可在候选目录放回另一个兼容版本后再次执行 `replace`。切换不会撤销已执行的世界操作，也不会回滚自行写入的外部文件。映像累计达到 256 个或 512 MiB 后需要重启。已执行库构造函数的失败候选也可能占用额度。

## 回调与故障诊断

- 用 [ABI 头](sdk/include/tuff_plugin/abi.h) 和 `tp::Plugin::api()` 访问扩展函数表。事件版本为 1。玩家完成数据初始化后发 `TP_JOIN`，离线清理时发 `TP_LEAVE`。监听器按优先级、插件启用次序、插件内注册次序执行。监听列表取快照，回调内撤销在下一次分发可见。
- 可写的 `TP_BREAK_BEFORE` 和 [M4 动作前置事件](../../docs/plugin-m4.md) 接受 `TP_DENIED`，后续回调不能取消否决。可选 `TP_SKIP_CANCELLED`。最后的 `TP_MONITOR` 只读，不能派发奖励。实际移除后才发 `TP_BREAK_AFTER`。事件字符串仅当次有效，不要保存指针。奖励请求限成功回调内，每个动作与代际一次，仅支持 1 至 64 个苹果。监听分发最多嵌套 8 层。
- 后台任务使用 `submit`，限制为两个工作线程，每代际 16 项、全服 128 项，输入和输出各最多 64 KiB。不得在后台调用游戏 API。回投按提交者代际检查，源自玩家命令和事件的任务还核对连接和实体代际。每次主线程最多派发 32 项完成通知。任务必须轮询取消标志。超过 50 ms 仍未退出的任务会被隔离，保留实例和映像直到任务归还，期间不能重新启用。
- `provide` 在启用阶段暂存服务。`find` 按名称与精确版本取代理，`call` 校验所属代际和调用链。服务撤销向仍在运行的消费者发 `TP_SERVICE_LOST`，其 `action` 为失效代理号。硬依赖按逆序退出，普通运行故障会在管理边界撤销故障实例及硬依赖它的实例。
- `plugin doctor` 输出单行 JSON。查看每个插件的 `generation`、`pending`、`quarantined`、`listeners`、`commands`、`tasks` 和 `services`。耗时单位为微秒，`slow` 统计至少 5 ms 的回调，按插件 ID 跨代际累计。`max_boundary_us` 记录有管理请求或故障待处理的边界最大时长，不能用作单刻峰值。失败详情查控制台及 `plugin status <编号>`，最近 128 个结果可查。
- 原生库拥有进程权限。耗时回调会阻塞主线程，内存破坏、崩溃和死循环不能由 SDK 隔离。生产部署应另设进程监督、备份和重启策略。诊断工具不会强制卸载映像。
