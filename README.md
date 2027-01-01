# TUFF

TUFF 是一款面向 Minecraft Java 版 26.1 的高性能逻辑模拟器，也可作为原版向服务端运行。

## 编译

Linux / WSL 需要 C++20 编译器、CMake 3.24+、Ninja、zlib 和 jemalloc 开发包。首次配置服务端时 CMake 会下载并校验 Standalone Asio 1.36.0，离线构建可指定 `-DTUFF_ASIO_INCLUDE_DIR=/path/to/asio/include`。

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUFF_BUILD_TOOLS=ON
cmake --build build --target tuff_cli tuff_server -j 6
```

## 使用

```bash
./build/tuff_cli --demo --ticks 8 --dump  # 离线模拟 8 刻，逐刻输出 JSON
```

开服前请按[服务端指南](docs/guide.md#可选的服务端)提取 26.1 资源并配置 EULA，然后运行 `./build/tuff_server --nogui`。

[使用、设计目标与限制](docs/guide.md) · [优化控制宏](docs/optimization-controls.md) · [Mod 开发指南](docs/mod-development.md) · [Carpet 与 Servux](https://github.com/Tuff-MC/Tuff-Mods) · [插件加载器与 SDK](https://github.com/Tuff-MC/Tuff-Plugin-Loader) · [性能基准与 Fabric + Lithium 对比](docs/benchmark.md)
