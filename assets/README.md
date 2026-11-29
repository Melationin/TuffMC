# TuffMC Vanilla 26.1 Assets

**TuffMC does not redistribute Mojang's copyrighted vanilla game assets.**

Before running `tuff_server`, world generation, loot/recipe tests, or the full CTest suite, extract the required Minecraft Java Edition **26.1** assets from your own official Mojang `server.jar` (and optionally the official 26.1 client JAR if building `tuff_client`):

```bash
python3 scripts/extract_assets.py --server-jar /path/to/minecraft_server_26.1.jar
```

With optional debug-client block textures:

```bash
python3 scripts/extract_assets.py \
  --server-jar /path/to/minecraft_server_26.1.jar \
  --client-jar /path/to/26.1.jar
```

Requirements:
- Python 3.10+
- JDK 25+ (auto-detected via `--java-home`, `JAVA_HOME`, `PATH`, or Zulu/Java install dirs on Windows/WSL) for running the read-only protocol/block/light registry probes.
- Run `python3 scripts/extract_assets.py --help` for partial extraction (`--only loot,recipe,worldgen,...`) and custom output paths.
