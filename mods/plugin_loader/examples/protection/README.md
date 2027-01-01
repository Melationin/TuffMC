# demo.protection

使用已安装的 TuffPlugin 1.1 SDK 单独编译。在本目录运行以下命令，将最后一条命令的安装路径换成独立的暂存目录，完成后将整个包放到服务器的 `plugins/demo.protection/`。

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/sdk -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix /path/to/staging/demo.protection
```

本地控制台加载 `plugin load demo.protection` 后，控制台或默认具备 OP 权限的玩家可执行以下命令。游戏内加斜杠。

```text
protect minecraft:overworld 0 60 0 2 65 2
```

每次命令追加一个长方体，两个角均包含在内，坐标可倒序，省略命名空间时使用 `minecraft`。命令节点为 `demo.protection.manage`。保存成功后立即生效，重复区域不会重复添加。插件只比较维度标识，不检查维度是否已载入。各区域共用一个上限 65536 字节的 `regions.v1` 值。该示例不提供删除命令。

首次正常启用后，服务器目录下的 `plugin-data/demo.protection/config.toml` 默认包含以下字段。

```toml
schema = 1
allow_bypass = true
```

`allow_bypass` 是布尔值。只有该值为真且宿主明确授予 `demo.protection.bypass` 时才能绕过，OP 身份本身没有绕过权。设为假可禁止所有绕过。显式重读失败时继续使用上次有效配置。配置采用扁平 TOML 子集，字段类型由插件首次提供的默认值声明。

区域保存在同目录的 `data.db`。覆盖已有数据时，上一份有效快照保存为 `data.db.bak`。若主文件丢失或截断，加载器可从该备份恢复并告警，此时应复核最近添加的保护范围。未知版本会拒绝加载。不要在运行中编辑数据文件。

仅处理宿主发布的玩家破坏前事件。爆炸、活塞、流体、放置和命令写入不在保护范围内。需要禁止停用或故障后继续拦截时，应另行使用宿主的必需保护策略。
