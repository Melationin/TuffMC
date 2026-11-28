// S-2：SpawnPlacements / isValidSpawn / mobsAt 判定层回归测试（P-01 ~ P-07）。
// 全部为确定性硬断言；唯一涉及随机的地方用「大样本必有一次命中」的统计断言，
// 不锁定随机序列（见 docs/spawn/mob_spawning_testing_plan.md 第 1 节三原则）。
#include "redstone/world/level/engine.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/light/snapshot.hpp"
#include "redstone/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace redstone;
using namespace redstone::worldgen;

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

const EntityType &typeOf(const char *name) {
  const EntityType *type = entityType(name);
  require(type != nullptr, std::string("missing entity type: ") + name);
  return *type;
}

// 与引擎 readNibbleLight 相同的索引：按 (y, z, x) 打包的 4096 格半字节数组。
std::size_t lightIndex(Pos pos) {
  return (static_cast<std::size_t>(pos.y & 15) << 8) |
         (static_cast<std::size_t>(pos.z & 15) << 4) |
         static_cast<std::size_t>(pos.x & 15);
}

// 可控的持久化光照夹具：按区块段累积，最后一次性写入 World（对应 Anvil 的
// sections[].BlockLight / SkyLight），不伪造任何合成亮度。
class LightMap {
public:
  void set(Pos pos, int blockLight, int skyLight) {
    Section &sec = sectionFor(pos.y >> 4);
    const std::size_t idx = lightIndex(pos);
    const std::uint8_t b = static_cast<std::uint8_t>(std::max(0, std::min(15, blockLight)));
    const std::uint8_t s = static_cast<std::uint8_t>(std::max(0, std::min(15, skyLight)));
    writeNibble(sec.block, idx, b);
    writeNibble(sec.sky, idx, s);
  }

  void apply(World &world, int chunkX, int chunkZ) {
    PersistedChunkLight persisted;
    persisted.isLightOn = true;
    for (auto &[sectionY, section] : sections_) {
      PersistedLightSection out;
      out.sectionY = sectionY;
      out.blockLight = section.block;
      out.skyLight = section.sky;
      persisted.sections.push_back(std::move(out));
    }
    world.setChunkPersistedLight(chunkX, chunkZ, std::move(persisted));
    sections_.clear();
  }

private:
  struct Section {
    std::array<std::uint8_t, 2048> block{};
    std::array<std::uint8_t, 2048> sky{};
  };
  static void writeNibble(std::array<std::uint8_t, 2048> &data, std::size_t idx,
                          std::uint8_t value) {
    std::uint8_t &byteVal = data[idx >> 1];
    if ((idx & 1u) != 0)
      byteVal = static_cast<std::uint8_t>((byteVal & 0x0fu) | (value << 4));
    else
      byteVal = static_cast<std::uint8_t>((byteVal & 0xf0u) | value);
  }
  Section &sectionFor(int sectionY) { return sections_[sectionY]; }
  std::map<int, Section> sections_;
};

// 铺一层石板作为地面（y = 63），并重建高度图。
void buildFloor(World &world, int chunkX, int chunkZ, int y, const Block &block) {
  world.loadChunk(chunkX, chunkZ);
  for (int x = chunkX * 16; x < chunkX * 16 + 16; ++x)
    for (int z = chunkZ * 16; z < chunkZ * 16 + 16; ++z)
      world.rawSetBlock(Pos{x, y, z}, block.defaultState());
  world.primeHeightmaps(chunkX, chunkZ);
}

bool checkRule(const char *typeId, World &world, Pos pos,
               EntitySpawnReason reason, const WorldgenRegistries *registries,
               Random &random) {
  const EntityType &type = typeOf(typeId);
  return SpawnPlacements::instance().checkSpawnRules(type, world, registries,
                                                     reason, pos, random);
}

void setUniformBiome(World &world, int chunkX, int chunkZ, int sectionY,
                     const char *biomeId) {
  auto biomes = std::make_shared<SectionBiomes>();
  biomes->palette = {std::string(biomeId)};
  biomes->indices.fill(0);
  world.setSectionBiomes(chunkX, sectionY, chunkZ, std::move(biomes));
}

// ===========================================================================
// P-01：4 种 PlacementType 正反例 + 世界边界
// ===========================================================================
void testP01PlacementTypes() {
  World world(-64, 320);
  buildFloor(world, 0, 0, 63, Blocks::STONE);
  const EntityType &zombie = typeOf("minecraft:zombie");
  const EntityType &cod = typeOf("minecraft:cod");
  const EntityType &strider = typeOf("minecraft:strider");
  const EntityType &fox = typeOf("minecraft:fox");

  // ON_GROUND：实心顶面通过。
  require(isSpawnPositionOk(world, Pos{4, 64, 4}, zombie), "P-01 solid top must allow");
  require(SpawnPlacements::instance().placementType(zombie) ==
              SpawnPlacementType::OnGround,
          "P-01 zombie placement type must be ON_GROUND");

  // 倒半砖（type=top）通过；下半砖（type=bottom）拒绝。
  world.rawSetBlock(Pos{5, 63, 5},
                    BlockState("minecraft:stone_slab").with("type", "top"));
  require(isSpawnPositionOk(world, Pos{5, 64, 5}, zombie),
          "P-01 top slab must allow");
  world.rawSetBlock(Pos{6, 63, 6},
                    BlockState("minecraft:stone_slab").with("type", "bottom"));
  require(!isSpawnPositionOk(world, Pos{6, 64, 6}, zombie),
          "P-01 bottom slab must reject");

  // 玻璃 / 基岩 / 屏障 / 活板门 / 脚手架一律拒绝。
  const std::array<const Block *, 5> neverBlocks = {
      &Blocks::GLASS, &Blocks::BEDROCK, &Blocks::BARRIER, &Blocks::OAK_TRAPDOOR,
      &Blocks::SCAFFOLDING};
  int x = 7;
  for (const Block *block : neverBlocks) {
    world.rawSetBlock(Pos{x, 63, 7}, block->defaultState());
    require(!isSpawnPositionOk(world, Pos{x, 64, 7}, zombie),
            std::string("P-01 never-spawn block must reject: ") + block->name());
    ++x;
  }
  // 铁活板门（26.1 与木质活板门同样 never）。
  world.rawSetBlock(Pos{12, 63, 7}, Blocks::IRON_TRAPDOOR.defaultState());
  require(!isSpawnPositionOk(world, Pos{12, 64, 7}, zombie),
          "P-01 iron trapdoor must reject");

  // 头顶非空拒绝。
  world.rawSetBlock(Pos{2, 65, 2}, Blocks::STONE.defaultState());
  require(!isSpawnPositionOk(world, Pos{2, 64, 2}, zombie),
          "P-01 non-empty head space must reject");

  // IN_WATER：水中 + 上方非红石导体。
  require(SpawnPlacements::instance().placementType(cod) ==
              SpawnPlacementType::InWater,
          "P-01 cod placement type must be IN_WATER");
  world.rawSetBlock(Pos{8, 63, 2}, Blocks::STONE.defaultState());
  world.rawSetBlock(Pos{8, 64, 2}, Blocks::WATER.defaultState());
  world.rawSetBlock(Pos{8, 65, 2}, Blocks::WATER.defaultState());
  require(isSpawnPositionOk(world, Pos{8, 64, 2}, cod),
          "P-01 water with open top must allow");
  world.rawSetBlock(Pos{8, 65, 2}, Blocks::STONE.defaultState());
  require(!isSpawnPositionOk(world, Pos{8, 64, 2}, cod),
          "P-01 water under a redstone conductor must reject");

  // IN_LAVA：岩浆中；同一位置的水对 strider 不成立。
  require(SpawnPlacements::instance().placementType(strider) ==
              SpawnPlacementType::InLava,
          "P-01 strider placement type must be IN_LAVA");
  world.rawSetBlock(Pos{9, 64, 3}, Blocks::LAVA.defaultState());
  require(isSpawnPositionOk(world, Pos{9, 64, 3}, strider),
          "P-01 lava must allow strider");
  world.rawSetBlock(Pos{9, 64, 4}, Blocks::WATER.defaultState());
  require(!isSpawnPositionOk(world, Pos{9, 64, 4}, strider),
          "P-01 water must not satisfy IN_LAVA");

  // NO_RESTRICTIONS：恒真（连实心方块内部也成立，与原版一致）。
  require(SpawnPlacements::instance().placementType(fox) ==
              SpawnPlacementType::NoRestrictions,
          "P-01 fox placement type must be NO_RESTRICTIONS");
  require(isSpawnPositionOk(world, Pos{3, 63, 3}, fox),
          "P-01 NO_RESTRICTIONS must allow inside a solid block");

  // 世界边界：默认边界 ±29999984（左闭右开），边界外拒刷。
  require(isWithinWorldBorder(Pos{29999983, 64, 0}), "P-01 inside east border");
  require(!isWithinWorldBorder(Pos{29999984, 64, 0}), "P-01 outside east border");
  require(isWithinWorldBorder(Pos{-29999984, 64, 0}), "P-01 inside west border");
  require(!isWithinWorldBorder(Pos{-29999985, 64, 0}), "P-01 outside west border");
  require(!isSpawnPositionOk(world, Pos{30000000, 64, 5}, zombie),
          "P-01 out of world border must reject ON_GROUND");
  require(!isSpawnPositionOk(world, Pos{30000000, 64, 5}, cod),
          "P-01 out of world border must reject IN_WATER");

  std::cout << "P-01 ok" << std::endl;
}

// ===========================================================================
// P-02：空位判定与危险方块
// ===========================================================================
void testP02EmptySpawnBlockAndDanger() {
  World world(-64, 320);
  buildFloor(world, 0, 0, 63, Blocks::STONE);
  const EntityType &zombie = typeOf("minecraft:zombie");
  const EntityType &blaze = typeOf("minecraft:blaze");
  const EntityType &fox = typeOf("minecraft:fox");
  const EntityType &polarBear = typeOf("minecraft:polar_bear");
  const EntityType &witherSkeleton = typeOf("minecraft:wither_skeleton");

  const auto emptyOk = [&](Pos pos, const EntityType &type) {
    const BlockState state = world.getBlock(pos);
    return isValidEmptySpawnBlock(world, pos, state, spawnFluidStateAt(world, pos),
                                  type);
  };

  // 满碰撞方块：直接拒绝（即使它是「合法地面」）。
  world.rawSetBlock(Pos{1, 64, 1}, Blocks::STONE.defaultState());
  require(!emptyOk(Pos{1, 64, 1}, zombie), "P-02 full collision must reject");
  // 空气：通过。
  require(emptyOk(Pos{2, 64, 1}, zombie), "P-02 air must pass");

  // 红石信号源：红石线 / 按钮。
  world.rawSetBlock(Pos{3, 64, 1}, Blocks::REDSTONE_WIRE.defaultState());
  require(!emptyOk(Pos{3, 64, 1}, zombie), "P-02 redstone wire must reject");
  world.rawSetBlock(Pos{4, 64, 1}, Blocks::STONE_BUTTON.defaultState());
  require(!emptyOk(Pos{4, 64, 1}, zombie), "P-02 button must reject");

  // 非空流体。
  world.rawSetBlock(Pos{5, 64, 1}, Blocks::WATER.defaultState());
  require(!emptyOk(Pos{5, 64, 1}, zombie), "P-02 water must reject");

  // 26.1 isSignalSource 的完整覆写列表里，下面三种不在既有红石辅助函数中：
  // 唱片机 / 避雷针 / 幽匿感测体同样必须拒刷。
  for (const Block *block : {&Blocks::JUKEBOX, &Blocks::LIGHTNING_ROD,
                             &Blocks::SCULK_SENSOR}) {
    world.rawSetBlock(Pos{10, 64, 1}, block->defaultState());
    require(!emptyOk(Pos{10, 64, 1}, zombie),
            std::string("P-02 signal source must reject: ") + block->name());
  }
  // 红石线：即使 wireShouldSignal 被调试开关关掉，26.1 的 isSignalSource 仍为 true。
  world.rawSetBlock(Pos{11, 64, 1}, Blocks::REDSTONE_WIRE.defaultState());
  world.setWireShouldSignal(false);
  require(!emptyOk(Pos{11, 64, 1}, zombie),
          "P-02 redstone wire is always a signal source for spawning");
  world.setWireShouldSignal(true);

  // PREVENT_MOB_SPAWNING_INSIDE：全部铁轨。
  world.rawSetBlock(Pos{6, 64, 1}, Blocks::RAIL.defaultState());
  require(!emptyOk(Pos{6, 64, 1}, zombie),
          "P-02 rail (prevent_mob_spawning_inside) must reject");

  // 火：普通怪拒绝，fireImmune 放行。
  world.rawSetBlock(Pos{7, 64, 1}, Blocks::FIRE.defaultState());
  require(entityTypeIsBlockDangerous(zombie, world.getBlock(Pos{7, 64, 1})),
          "P-02 fire is dangerous for non fire-immune");
  require(!entityTypeIsBlockDangerous(blaze, world.getBlock(Pos{7, 64, 1})),
          "P-02 fire is not dangerous for fire-immune");
  require(!emptyOk(Pos{7, 64, 1}, zombie), "P-02 fire must reject normal mobs");
  require(emptyOk(Pos{7, 64, 1}, blaze), "P-02 fire must allow fire-immune mobs");

  // 岩浆块：作为「脚下方块」时只对 fireImmune 有效（Blocks.MAGMA_BLOCK 覆盖）。
  world.rawSetBlock(Pos{8, 63, 1}, Blocks::MAGMA_BLOCK.defaultState());
  require(!stateIsValidSpawn(world.getBlock(Pos{8, 63, 1}), world, Pos{8, 63, 1}, zombie),
          "P-02 magma block must reject non fire-immune");
  require(stateIsValidSpawn(world.getBlock(Pos{8, 63, 1}), world, Pos{8, 63, 1}, blaze),
          "P-02 magma block must allow fire-immune");

  // 仙人掌 / 甜浆果 / 粉雪 / 凋灵玫瑰。
  const std::array<const Block *, 4> dangerous = {
      &Blocks::CACTUS, &Blocks::SWEET_BERRY_BUSH, &Blocks::POWDER_SNOW,
      &Blocks::WITHER_ROSE};
  for (const Block *block : dangerous) {
    const BlockState state = block->defaultState();
    require(entityTypeIsBlockDangerous(zombie, state),
            std::string("P-02 dangerous block must reject: ") + block->name());
  }
  // 免疫关系按 26.1 immuneTo 生效：fox 对甜浆果、polar_bear 对粉雪、
  // wither_skeleton 对凋灵玫瑰。
  require(!entityTypeIsBlockDangerous(fox, Blocks::SWEET_BERRY_BUSH.defaultState()),
          "P-02 fox is immune to sweet berry bush");
  require(!entityTypeIsBlockDangerous(polarBear, Blocks::POWDER_SNOW.defaultState()),
          "P-02 polar bear is immune to powder snow");
  require(!entityTypeIsBlockDangerous(witherSkeleton,
                                      Blocks::WITHER_ROSE.defaultState()),
          "P-02 wither skeleton is immune to wither rose");
  // 免疫错误不扩散：fox 对仙人掌仍应判定为危险。
  require(entityTypeIsBlockDangerous(fox, Blocks::CACTUS.defaultState()),
          "P-02 fox immunity must not cover cactus");

  // 点燃的营火属于 isBurningBlock；未点燃的营火不属于。
  world.rawSetBlock(Pos{9, 64, 1}, Blocks::CAMPFIRE.defaultState().with("lit", "true"));
  require(isBurningBlock(world.getBlock(Pos{9, 64, 1})),
          "P-02 lit campfire burns");
  world.rawSetBlock(Pos{9, 64, 1}, Blocks::CAMPFIRE.defaultState().with("lit", "false"));
  require(!isBurningBlock(world.getBlock(Pos{9, 64, 1})),
          "P-02 unlit campfire does not burn");

  std::cout << "P-02 ok" << std::endl;
}

// ===========================================================================
// P-03：光照规则（主世界 / 下界 / 末地）
// ===========================================================================
void testP03LightRules() {
  const EntityType &zombie = typeOf("minecraft:zombie");

  // 主世界（monsterSpawnLightTest = UniformInt(0,7)，blockLightLimit = 0）。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::STONE);
    const Pos pos{4, 64, 4};
    LightMap light;
    light.set(pos, 0, 0);
    light.apply(world, 0, 0);
    require(world.blockBrightness(pos) == std::optional<int>{0}, "P-03 block light 0");
    require(world.skyBrightness(pos) == std::optional<int>{0}, "P-03 sky light 0");
    Random random(12345);
    require(isDarkEnoughToSpawn(world, pos, random),
            "P-03 dark cell must be dark enough");
    require(checkMonsterSpawnRules(zombie, world, nullptr,
                                  EntitySpawnReason::Natural, pos, random),
            "P-03 dark cell must allow monsters");

    LightMap torch;
    torch.set(pos, 1, 0);
    torch.apply(world, 0, 0);
    require(world.blockBrightness(pos) == std::optional<int>{1}, "P-03 block light 1");
    for (int i = 0; i < 64; ++i) {
      require(!isDarkEnoughToSpawn(world, pos, random),
              "P-03 blockLight >= 1 must always reject in the overworld");
    }

    // 白天露天：天空光 15 -> 局部亮度 15 > sample(0..7) 恒拒。
    LightMap day;
    day.set(pos, 0, 15);
    day.apply(world, 0, 0);
    for (int i = 0; i < 64; ++i) {
      require(!isDarkEnoughToSpawn(world, pos, random),
              "P-03 open daylight must reject monsters");
    }

    // 雷暴：26.1 用 skyDarken=10 计算局部亮度（15-10=5），在 sample(0..7) 下可能通过。
    // 天气系统未实现，World::thundering 是显式状态位；这里断言「开启后必定出现通过」。
    world.setThundering(true);
    int allowed = 0;
    for (int i = 0; i < 400; ++i)
      allowed += isDarkEnoughToSpawn(world, pos, random) ? 1 : 0;
    require(allowed > 0, "P-03 thunder must sometimes allow monsters");
    world.setThundering(false);
    require(world.weather().thundering == false, "P-03 thundering flag resets");

    // 和平难度恒拒。
    world.setDifficulty(Difficulty::Peaceful);
    require(!checkMonsterSpawnRules(zombie, world, nullptr,
                                   EntitySpawnReason::Natural, pos, random),
            "P-03 PEACEFUL must reject monsters");
  }

  // 下界（ConstantInt(7) / limit 15）：方块光 7 通过、8 拒绝。
  {
    World nether(netherDimensionType());
    buildFloor(nether, 0, 0, 63, Blocks::NETHERRACK);
    const Pos pos{4, 64, 4};
    LightMap light;
    light.set(pos, 7, 0);
    light.apply(nether, 0, 0);
    Random random(999);
    require(nether.dimension().monsterSettings.monsterSpawnBlockLightLimit == 15,
            "P-03 nether block light limit");
    require(isDarkEnoughToSpawn(nether, pos, random),
            "P-03 nether blockLight 7 must pass");
    LightMap bright;
    bright.set(pos, 8, 0);
    bright.apply(nether, 0, 0);
    for (int i = 0; i < 64; ++i) {
      require(!isDarkEnoughToSpawn(nether, pos, random),
              "P-03 nether blockLight 8 must reject");
    }
  }

  // 末地（ConstantInt(15) / limit 0）：方块光 0 通过、1 拒绝。
  {
    World end(endDimensionType());
    buildFloor(end, 0, 0, 63, Blocks::END_STONE);
    const Pos pos{4, 64, 4};
    LightMap light;
    light.set(pos, 0, 0);
    light.apply(end, 0, 0);
    Random random(4242);
    require(end.dimension().monsterSettings.monsterSpawnBlockLightLimit == 0,
            "P-03 end block light limit");
    require(isDarkEnoughToSpawn(end, pos, random),
            "P-03 end blockLight 0 must pass");
    LightMap bright;
    bright.set(pos, 1, 0);
    bright.apply(end, 0, 0);
    for (int i = 0; i < 64; ++i) {
      require(!isDarkEnoughToSpawn(end, pos, random),
              "P-03 end blockLight 1 must reject");
    }
  }

  std::cout << "P-03 ok" << std::endl;
}

// ===========================================================================
// P-04：动物与水生规则
// ===========================================================================
void testP04AnimalAndWaterRules() {
  World world(-64, 320);
  buildFloor(world, 0, 0, 63, Blocks::GRASS_BLOCK);
  Random random(20240601);

  // Animal：脚下方块在 animals_spawnable_on 标签、rawBrightness > 8。
  const Pos animalPos{4, 64, 4};
  {
    LightMap light;
    light.set(animalPos, 0, 8);
    light.apply(world, 0, 0);
    require(world.maxLocalRawBrightness(animalPos, 0) == 8, "P-04 brightness 8");
    require(!checkRule("minecraft:cow", world, animalPos, EntitySpawnReason::Natural,
                       nullptr, random),
            "P-04 rawBrightness 8 must reject animals");
    LightMap light9;
    light9.set(animalPos, 0, 9);
    light9.apply(world, 0, 0);
    require(checkRule("minecraft:cow", world, animalPos,
                      EntitySpawnReason::Natural, nullptr, random),
            "P-04 rawBrightness 9 must allow animals");
    // 脚下不是 animals_spawnable_on：即使亮度足够也拒绝。
    world.rawSetBlock(Pos{6, 63, 6}, Blocks::STONE.defaultState());
    LightMap light9b;
    light9b.set(Pos{6, 64, 6}, 0, 9);
    light9b.apply(world, 0, 0);
    require(!checkRule("minecraft:cow", world, Pos{6, 64, 6},
                       EntitySpawnReason::Natural, nullptr, random),
            "P-04 stone is not animals_spawnable_on");
  }

  // MushroomCow：mooshrooms_spawnable_on（菌丝体）。
  world.rawSetBlock(Pos{7, 63, 7}, Blocks::MYCELIUM.defaultState());
  LightMap mooshroomLight;
  mooshroomLight.set(Pos{7, 64, 7}, 0, 9);
  mooshroomLight.apply(world, 0, 0);
  require(checkRule("minecraft:mooshroom", world, Pos{7, 64, 7},
                    EntitySpawnReason::Natural, nullptr, random),
          "P-04 mooshroom on mycelium with light 9");
  LightMap mooshroomDark;
  mooshroomDark.set(Pos{7, 64, 7}, 0, 8);
  mooshroomDark.apply(world, 0, 0);
  require(!checkRule("minecraft:mooshroom", world, Pos{7, 64, 7},
                     EntitySpawnReason::Natural, nullptr, random),
          "P-04 mooshroom rejects rawBrightness 8");

  // WaterAnimal：seaLevel-13 .. seaLevel，要求脚下水且上方是 water 方块。
  require(world.seaLevel == 63, "P-04 default sea level");
  for (int y = 45; y <= 66; ++y)
    world.rawSetBlock(Pos{2, y, 2}, Blocks::WATER.defaultState());
  require(checkRule("minecraft:cod", world, Pos{2, 50, 2},
                    EntitySpawnReason::Natural, nullptr, random),
          "P-04 cod at seaLevel-13 passes");
  require(!checkRule("minecraft:cod", world, Pos{2, 49, 2},
                     EntitySpawnReason::Natural, nullptr, random),
          "P-04 cod below seaLevel-13 rejects");
  require(checkRule("minecraft:cod", world, Pos{2, 63, 2},
                    EntitySpawnReason::Natural, nullptr, random),
          "P-04 cod at seaLevel passes");
  require(!checkRule("minecraft:cod", world, Pos{2, 64, 2},
                     EntitySpawnReason::Natural, nullptr, random),
          "P-04 cod above seaLevel rejects");

  // Axolotl：脚下 axolotls_spawnable_on（黏土）。
  world.rawSetBlock(Pos{3, 63, 3}, Blocks::CLAY.defaultState());
  world.rawSetBlock(Pos{3, 64, 3}, Blocks::WATER.defaultState());
  world.rawSetBlock(Pos{3, 65, 3}, Blocks::WATER.defaultState());
  require(checkRule("minecraft:axolotl", world, Pos{3, 64, 3},
                    EntitySpawnReason::Natural, nullptr, random),
          "P-04 axolotl on clay passes");
  world.rawSetBlock(Pos{4, 63, 3}, Blocks::SAND.defaultState());
  world.rawSetBlock(Pos{4, 64, 3}, Blocks::WATER.defaultState());
  world.rawSetBlock(Pos{4, 65, 3}, Blocks::WATER.defaultState());
  require(!checkRule("minecraft:axolotl", world, Pos{4, 64, 3},
                     EntitySpawnReason::Natural, nullptr, random),
          "P-04 axolotl on sand rejects");

  // GlowSquid：y <= seaLevel-33 且 rawBrightness == 0 且方块本身是水。
  for (int y = 28; y <= 34; ++y)
    world.rawSetBlock(Pos{5, y, 5}, Blocks::WATER.defaultState());
  LightMap darkWater;
  darkWater.set(Pos{5, 30, 5}, 0, 0);
  darkWater.set(Pos{5, 31, 5}, 0, 0);
  darkWater.apply(world, 0, 0);
  require(checkRule("minecraft:glow_squid", world, Pos{5, 30, 5},
                    EntitySpawnReason::Natural, nullptr, random),
          "P-04 glow squid at seaLevel-33 passes");
  require(!checkRule("minecraft:glow_squid", world, Pos{5, 31, 5},
                     EntitySpawnReason::Natural, nullptr, random),
          "P-04 glow squid above seaLevel-33 rejects");
  LightMap litWater;
  litWater.set(Pos{5, 30, 5}, 1, 0);
  litWater.apply(world, 0, 0);
  require(!checkRule("minecraft:glow_squid", world, Pos{5, 30, 5},
                     EntitySpawnReason::Natural, nullptr, random),
          "P-04 glow squid requires rawBrightness 0");

  // Guardian：水 + 水下看不到天空（sky 0）→ 必定通过；无下方水则拒绝。
  for (int y = 58; y <= 62; ++y)
    world.rawSetBlock(Pos{6, y, 5}, Blocks::WATER.defaultState());
  LightMap guardianDark;
  guardianDark.set(Pos{6, 60, 5}, 0, 0);
  guardianDark.apply(world, 0, 0);
  require(checkRule("minecraft:guardian", world, Pos{6, 60, 5},
                    EntitySpawnReason::Natural, nullptr, random),
          "P-04 guardian in dark water passes");
  world.rawSetBlock(Pos{6, 59, 5}, Blocks::STONE.defaultState());
  require(!checkRule("minecraft:guardian", world, Pos{6, 60, 5},
                     EntitySpawnReason::Natural, nullptr, random),
          "P-04 guardian requires water below");

  // Drowned：无下方水且非刷怪笼 -> 恒拒；REINFORCEMENT 在满足怪物光照时通过。
  for (int y = 58; y <= 62; ++y)
    world.rawSetBlock(Pos{7, y, 5}, Blocks::WATER.defaultState());
  LightMap drownedDark;
  drownedDark.set(Pos{7, 60, 5}, 0, 0);
  drownedDark.apply(world, 0, 0);
  require(checkRule("minecraft:drowned", world, Pos{7, 60, 5},
                    EntitySpawnReason::Reinforcement, nullptr, random),
          "P-04 drowned reinforcement passes in dark water");
  world.rawSetBlock(Pos{7, 59, 5}, Blocks::STONE.defaultState());
  require(!checkRule("minecraft:drowned", world, Pos{7, 60, 5},
                     EntitySpawnReason::Natural, nullptr, random),
          "P-04 drowned without water below rejects");

  std::cout << "P-04 ok" << std::endl;
}

// ===========================================================================
// P-05：Bat 与 Slime
// ===========================================================================
void testP05BatAndSlime(const std::filesystem::path &worldgenDir) {
  const WorldgenRegistries registries =
      WorldgenRegistries::loadFromDirectory(worldgenDir);
  Random random(777);

  // Bat：必须在地表（WORLD_SURFACE 高度）以下，且脚下方块在 bats_spawnable_on 标签。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::STONE);
    const int surface = world.height(HeightmapType::WorldSurface, 4, 4);
    require(surface == 63, "P-05 WORLD_SURFACE height");
    require(!checkRule("minecraft:bat", world, Pos{4, 63, 4},
                       EntitySpawnReason::Natural, &registries, random),
            "P-05 bat at surface rejects");
    require(!checkRule("minecraft:bat", world, Pos{4, 64, 4},
                       EntitySpawnReason::Natural, &registries, random),
            "P-05 bat above surface rejects");
    // 地表以下需要脚下是 bats_spawnable_on（石头/深板岩等）。
    world.rawSetBlock(Pos{4, 61, 4}, Blocks::STONE.defaultState());
    // 地表以下：maxLocalRawBrightness 为 0（无光照数据），亮度检查必过；nextInt(2) 分支
    // 需要大样本才能命中一次（不锁随机序列）。
    int allowed = 0;
    for (int i = 0; i < 200; ++i)
      allowed += checkRule("minecraft:bat", world, Pos{4, 62, 4},
                           EntitySpawnReason::Natural, &registries, random)
                     ? 1
                     : 0;
    require(allowed > 0, "P-05 bat below surface must sometimes pass");
    // 地表下但脚下不是 bats_spawnable_on：恒拒。
    world.rawSetBlock(Pos{5, 61, 5}, Blocks::GRASS_BLOCK.defaultState());
    for (int i = 0; i < 200; ++i)
      require(!checkRule("minecraft:bat", world, Pos{5, 62, 5},
                         EntitySpawnReason::Natural, &registries, random),
              "P-05 bat requires bats_spawnable_on");
  }

  // Slime：史莱姆区块 y < 40；沼泽 50 < y < 70 的月相概率分支。
  {
    World world(-64, 320);
    world.setSeed(1234);
    world.setDifficulty(Difficulty::Normal);
    int slimeChunkX = 0, slimeChunkZ = 0;
    int normalChunkX = 0, normalChunkZ = 0;
    bool foundSlime = false, foundNormal = false;
    for (int cx = 0; cx < 32 && (!foundSlime || !foundNormal); ++cx) {
      for (int cz = 0; cz < 32 && (!foundSlime || !foundNormal); ++cz) {
        if (isSlimeChunk(static_cast<std::int64_t>(world.seed), cx, cz)) {
          if (!foundSlime) {
            slimeChunkX = cx;
            slimeChunkZ = cz;
            foundSlime = true;
          }
        } else if (!foundNormal) {
          normalChunkX = cx;
          normalChunkZ = cz;
          foundNormal = true;
        }
      }
    }
    require(foundSlime && foundNormal, "P-05 need both slime and normal chunks");

    buildFloor(world, slimeChunkX, slimeChunkZ, 35, Blocks::STONE);
    const Pos slimePos{slimeChunkX * 16 + 4, 36, slimeChunkZ * 16 + 4};
    int allowed = 0;
    for (int i = 0; i < 400; ++i)
      allowed += checkRule("minecraft:slime", world, slimePos,
                           EntitySpawnReason::Natural, &registries, random)
                     ? 1
                     : 0;
    require(allowed > 0, "P-05 slime in a slime chunk below y=40 must sometimes pass");
    // y >= 40：同一史莱姆区块恒拒。
    for (int i = 0; i < 400; ++i)
      require(!checkRule("minecraft:slime", world, Pos{slimePos.x, 40, slimePos.z},
                         EntitySpawnReason::Natural, &registries, random),
              "P-05 slime at y=40 rejects");
    // 非史莱姆区块：y < 40 同样恒拒。
    buildFloor(world, normalChunkX, normalChunkZ, 35, Blocks::STONE);
    for (int i = 0; i < 400; ++i)
      require(!checkRule("minecraft:slime",
                         world, Pos{normalChunkX * 16 + 4, 36, normalChunkZ * 16 + 4},
                         EntitySpawnReason::Natural, &registries, random),
              "P-05 slime outside slime chunks rejects");

    // 沼泽：50 < y < 70，surfaceSlimeSpawnChance = 1.0（满月）时恒过；
    // 边界 y=50 / y=70 不满足开区间。
    buildFloor(world, 0, 0, 59, Blocks::STONE);
    // World::setSectionBiomes 的 sectionY 参数是绝对区段坐标（blockY >> 4）：
    // y 48..63 -> 3，y 64..79 -> 4。
    for (int sectionY = 3; sectionY <= 4; ++sectionY)
      setUniformBiome(world, 0, 0, sectionY, "minecraft:swamp");
    require(world.getBiome(Pos{4, 60, 4}) == "minecraft:swamp",
            "P-05 swamp biome fixture");
    world.surfaceSlimeSpawnChance = 1.0f;
    int swampAllowed = 0;
    for (int i = 0; i < 64; ++i)
      swampAllowed += checkRule("minecraft:slime", world, Pos{4, 60, 4},
                                EntitySpawnReason::Natural, &registries, random)
                           ? 1
                           : 0;
    require(swampAllowed == 64, "P-05 swamp slime always passes at y=60");
    for (int i = 0; i < 64; ++i) {
      require(!checkRule("minecraft:slime", world, Pos{4, 50, 4},
                         EntitySpawnReason::Natural, &registries, random),
              "P-05 swamp slime rejects y=50");
      require(!checkRule("minecraft:slime", world, Pos{4, 70, 4},
                         EntitySpawnReason::Natural, &registries, random),
              "P-05 swamp slime rejects y=70");
    }
    // 概率为 0（新月）时不再通过。
    world.surfaceSlimeSpawnChance = 0.0f;
    for (int i = 0; i < 64; ++i)
      require(!checkRule("minecraft:slime", world, Pos{4, 60, 4},
                         EntitySpawnReason::Natural, &registries, random),
              "P-05 swamp slime rejects when the moon phase chance is 0");
  }

  std::cout << "P-05 ok" << std::endl;
}

// ===========================================================================
// P-06：下界与末地生物
// ===========================================================================
void testP06NetherAndEndRules(const std::filesystem::path &worldgenDir) {
  const WorldgenRegistries registries =
      WorldgenRegistries::loadFromDirectory(worldgenDir);
  Random random(31337);

  // Ghast：1/20 概率 + 非和平；簇上限 1（Mob.getMaxSpawnClusterSize 覆写）。
  {
    World nether(netherDimensionType());
    buildFloor(nether, 0, 0, 63, Blocks::NETHERRACK);
    require(spawnClusterSize(typeOf("minecraft:ghast")) == 1,
            "P-06 ghast max spawn cluster size is 1");
    require(spawnClusterSize(typeOf("minecraft:zombie")) == 4,
            "P-06 default max spawn cluster size is 4");
    int allowed = 0;
    for (int i = 0; i < 400; ++i)
      allowed += checkRule("minecraft:ghast", nether, Pos{4, 64, 4},
                           EntitySpawnReason::Natural, &registries, random)
                     ? 1
                     : 0;
    require(allowed > 0, "P-06 ghast must sometimes pass");
    require(allowed < 400, "P-06 ghast is gated by nextInt(20) == 0");
    nether.setDifficulty(Difficulty::Peaceful);
    for (int i = 0; i < 200; ++i)
      require(!checkRule("minecraft:ghast", nether, Pos{4, 64, 4},
                         EntitySpawnReason::Natural, &registries, random),
              "P-06 ghast rejects PEACEFUL");
  }

  // Strider：岩浆表面（向下连续岩浆之上必须是空气）。
  {
    World nether(netherDimensionType());
    buildFloor(nether, 0, 0, 60, Blocks::NETHERRACK);
    for (int y = 61; y <= 63; ++y)
      nether.rawSetBlock(Pos{4, y, 4}, Blocks::LAVA.defaultState());
    require(checkRule("minecraft:strider", nether, Pos{4, 63, 4},
                      EntitySpawnReason::Natural, &registries, random),
            "P-06 strider passes on a lava surface");
    nether.rawSetBlock(Pos{4, 64, 4}, Blocks::STONE.defaultState());
    require(!checkRule("minecraft:strider", nether, Pos{4, 63, 4},
                       EntitySpawnReason::Natural, &registries, random),
            "P-06 strider rejects when the lava surface is covered");
  }

  // Piglin / Hoglin / ZombifiedPiglin：脚下方块为下界疣块时拒刷。
  {
    World nether(netherDimensionType());
    buildFloor(nether, 0, 0, 63, Blocks::NETHERRACK);
    require(checkRule("minecraft:piglin", nether, Pos{4, 64, 4},
                      EntitySpawnReason::Natural, &registries, random),
            "P-06 piglin passes on netherrack");
    require(checkRule("minecraft:hoglin", nether, Pos{4, 64, 4},
                      EntitySpawnReason::Natural, &registries, random),
            "P-06 hoglin passes on netherrack");
    require(checkRule("minecraft:zombified_piglin", nether, Pos{4, 64, 4},
                      EntitySpawnReason::Natural, &registries, random),
            "P-06 zombified piglin passes on netherrack");
    nether.rawSetBlock(Pos{4, 63, 4}, Blocks::NETHER_WART_BLOCK.defaultState());
    require(!checkRule("minecraft:piglin", nether, Pos{4, 64, 4},
                       EntitySpawnReason::Natural, &registries, random),
            "P-06 piglin rejects nether wart block");
    require(!checkRule("minecraft:hoglin", nether, Pos{4, 64, 4},
                       EntitySpawnReason::Natural, &registries, random),
            "P-06 hoglin rejects nether wart block");
    require(!checkRule("minecraft:zombified_piglin", nether, Pos{4, 64, 4},
                       EntitySpawnReason::Natural, &registries, random),
            "P-06 zombified piglin rejects nether wart block");
    nether.setDifficulty(Difficulty::Peaceful);
    require(!checkRule("minecraft:zombified_piglin", nether, Pos{4, 64, 4},
                       EntitySpawnReason::Natural, &registries, random),
            "P-06 zombified piglin rejects PEACEFUL");
  }

  // Enderman：普通 Monster 光照规则。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::END_STONE);
    const Pos pos{4, 64, 4};
    LightMap dark;
    dark.set(pos, 0, 0);
    dark.apply(world, 0, 0);
    require(checkRule("minecraft:enderman", world, pos,
                      EntitySpawnReason::Natural, &registries, random),
            "P-06 enderman passes in the dark");
    LightMap lit;
    lit.set(pos, 1, 0);
    lit.apply(world, 0, 0);
    for (int i = 0; i < 32; ++i)
      require(!checkRule("minecraft:enderman", world, pos,
                         EntitySpawnReason::Natural, &registries, random),
              "P-06 enderman rejects block light in the overworld");
  }

  // Endermite：ON_GROUND + checkAnyLightMonsterSpawnRules + 5 格内无生存玩家（刷怪笼除外）。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::END_STONE);
    const Pos pos{4, 64, 4};
    LightMap lit;
    lit.set(pos, 15, 15);
    lit.apply(world, 0, 0);
    require(SpawnPlacements::instance().placementType(
                typeOf("minecraft:endermite")) == SpawnPlacementType::OnGround,
            "P-06 endermite placement type is ON_GROUND");
    require(checkRule("minecraft:endermite", world, pos,
                      EntitySpawnReason::Natural, &registries, random),
            "P-06 endermite allows any light when no survival player nearby");

    auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 6.5},
                                                 "Survival");
    player->creative = false;
    player->spectator = false;
    world.addEntity(player);
    require(!checkRule("minecraft:endermite", world, pos,
                       EntitySpawnReason::Natural, &registries, random),
            "P-06 endermite rejects natural spawn within 5 blocks of survival player");
    require(checkRule("minecraft:endermite", world, pos,
                      EntitySpawnReason::Spawner, &registries, random),
            "P-06 endermite spawner bypasses nearby player check");
    player->creative = true;
    require(checkRule("minecraft:endermite", world, pos,
                      EntitySpawnReason::Natural, &registries, random),
            "P-06 endermite ignores creative player");
    world.setDifficulty(Difficulty::Peaceful);
    require(!checkRule("minecraft:endermite", world, pos,
                       EntitySpawnReason::Natural, &registries, random),
            "P-06 endermite rejects PEACEFUL");
  }

  // Shulker：NO_RESTRICTIONS + Mob::checkMobSpawnRules。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::PURPUR_BLOCK);
    const Pos pos{4, 64, 4};
    require(SpawnPlacements::instance().placementType(
                typeOf("minecraft:shulker")) ==
                SpawnPlacementType::NoRestrictions,
            "P-06 shulker placement type is NO_RESTRICTIONS");
    require(checkRule("minecraft:shulker", world, pos,
                      EntitySpawnReason::Natural, &registries, random),
            "P-06 shulker passes on valid surface");
    world.rawSetBlock(Pos{4, 63, 4}, Blocks::BARRIER.defaultState());
    require(!checkRule("minecraft:shulker", world, pos,
                       EntitySpawnReason::Natural, &registries, random),
            "P-06 shulker rejects never-spawn block");
  }

  std::cout << "P-06 ok" << std::endl;
}

// ===========================================================================
// P-07：mobsAt 结构覆盖优先级
// ===========================================================================
worldgen::StructureStart makeStart(std::string structureId, int chunkX, int chunkZ,
                                   int minX, int minY, int minZ, int maxX,
                                   int maxY, int maxZ) {
  worldgen::StructureStart start;
  start.structureId = std::move(structureId);
  start.chunkPos = ChunkTicketPos{chunkX, chunkZ};
  worldgen::StructurePiece piece;
  piece.boundingBox = worldgen::BoundingBox{minX, minY, minZ, maxX, maxY, maxZ};
  start.pieces.push_back(piece);
  return start;
}

// 把结构起点与结构引用注入到已加载区块（相当于 StructureManager 的
// setStartForStructure / addReferenceForStructure 的真实写入路径）。
void injectStructure(World &world, int startChunkX, int startChunkZ,
                     const worldgen::StructureStart &start, int refChunkX,
                     int refChunkZ) {
  WorldChunk *startChunk = world.chunkMap().findWorldChunk(startChunkX, startChunkZ);
  require(startChunk != nullptr, "P-07 start chunk must be loaded");
  require(worldgen::setStructureStart(*startChunk, start),
          "P-07 setStructureStart must accept a valid start");
  WorldChunk *refChunk = world.chunkMap().findWorldChunk(refChunkX, refChunkZ);
  require(refChunk != nullptr, "P-07 reference chunk must be loaded");
  worldgen::addStructureReference(*refChunk, start.structureId,
                                 ChunkTicketPos{startChunkX, startChunkZ});
}

void testP07MobsAt(const std::filesystem::path &worldgenDir) {
  const WorldgenRegistries registries =
      WorldgenRegistries::loadFromDirectory(worldgenDir);

  // WeightedList 抽样语义：总权重 0 == 空表。
  {
    WeightedSpawnList zero(std::vector<MobSpawnerData>{{"minecraft:pig", 1, 1, 0}});
    require(zero.isEmpty(), "P-07 zero total weight is an empty list");
    require(zero.totalWeight() == 0, "P-07 zero total weight");
    Random random(5);
    require(!zero.getRandom(random).has_value(),
            "P-07 empty list samples nullopt");
    WeightedSpawnList list(
        std::vector<MobSpawnerData>{{"minecraft:pig", 1, 1, 1},
                                    {"minecraft:cow", 1, 2, 3}});
    require(list.totalWeight() == 4, "P-07 total weight");
    require(list.contains(MobSpawnerData{"minecraft:cow", 1, 2, 3}),
            "P-07 contains compares every field");
    require(!list.contains(MobSpawnerData{"minecraft:cow", 1, 3, 3}),
            "P-07 contains rejects a different count");
    int pigs = 0, cows = 0;
    for (int i = 0; i < 1000; ++i) {
      const auto sample = list.getRandom(random);
      require(sample.has_value(), "P-07 weighted sample");
      if (sample->entityType == "minecraft:pig")
        ++pigs;
      else if (sample->entityType == "minecraft:cow")
        ++cows;
      else
        require(false, "P-07 sample must come from the list");
    }
    require(pigs > 150 && pigs < 400, "P-07 weight 1/4 ratio");
    require(cows > 600 && cows < 850, "P-07 weight 3/4 ratio");
  }

  // 下界要塞：nether_bricks + fortress 有效包围盒 -> FORTRESS_ENEMIES 硬编码表。
  {
    World nether(netherDimensionType());
    buildFloor(nether, 0, 0, 63, Blocks::NETHERRACK);
    nether.rawSetBlock(Pos{4, 63, 4}, Blocks::NETHER_BRICKS.defaultState());
    const Pos pos{4, 64, 4};
    require(!isInNetherFortressBounds(nether, pos, MobCategory::Monster),
            "P-07 no structure -> not in fortress bounds");
    injectStructure(nether, 0, 0,
                    makeStart("minecraft:fortress", 0, 0, 0, 60, 0, 15, 80, 15),
                    0, 0);
    require(isInNetherFortressBounds(nether, pos, MobCategory::Monster),
            "P-07 nether bricks inside a fortress are fortress bounds");
    require(!isInNetherFortressBounds(nether, pos, MobCategory::Creature),
            "P-07 fortress special case is MONSTER only");

    const WeightedSpawnList fortress =
        mobsAt(nether, registries, MobCategory::Monster, pos, "minecraft:nether_wastes");
    require(fortress.totalWeight() == 28, "P-07 FORTRESS_ENEMIES total weight");
    require(fortress.contains(MobSpawnerData{"minecraft:zombified_piglin", 4, 4, 5}),
            "P-07 FORTRESS_ENEMIES zombified piglin 4..4");
    require(fortress.contains(MobSpawnerData{"minecraft:blaze", 2, 3, 10}),
            "P-07 FORTRESS_ENEMIES blaze 2..3");

    // 无 nether_bricks：走数据包里的 fortress spawn_overrides（piece 包围盒）。
    nether.rawSetBlock(Pos{4, 63, 4}, Blocks::NETHERRACK.defaultState());
    const WeightedSpawnList override =
        mobsAt(nether, registries, MobCategory::Monster, pos, "minecraft:nether_wastes");
    const StructureSpawnSettings *fortressSettings =
        registries.findStructureSpawnSettings("minecraft:fortress");
    require(fortressSettings != nullptr, "P-07 fortress spawn settings");
    const StructureSpawnOverride *fortressOverride =
        fortressSettings->overrideFor(MobCategory::Monster);
    require(fortressOverride != nullptr, "P-07 fortress monster override");
    require(override.entries().size() == fortressOverride->spawns.size(),
            "P-07 fortress override uses the data pack table");
    for (const MobSpawnerData &entry : fortressOverride->spawns)
      require(override.contains(entry), "P-07 fortress override entries match");
    require(override.totalWeight() == 28, "P-07 fortress override weight");
    // 26.1 的 fortress spawn_overrides 与 FORTRESS_ENEMIES 的数量/权重恰好一致，
    // 因此要塞特判只能通过 isInNetherFortressBounds 的行为区分（见上面的断言）。

    // 26.1 的 fortress spawn_overrides 与 FORTRESS_ENEMIES 的权重恰好相同，
    // 因此用「两段 piece 的并集包围盒」区分两条路径：
    //   * 要塞特判走 getStructureAt 的 full 包围盒 -> 命中；
    //   * 通用覆盖走 piece 包围盒 -> 不命中，回退 nether_wastes 群系表（没有 blaze）。
    World split(netherDimensionType());
    buildFloor(split, 0, 0, 63, Blocks::NETHERRACK);
    split.rawSetBlock(Pos{5, 63, 5}, Blocks::NETHER_BRICKS.defaultState());
    worldgen::StructureStart splitStart;
    splitStart.structureId = "minecraft:fortress";
    splitStart.chunkPos = ChunkTicketPos{0, 0};
    worldgen::StructurePiece leftPiece;
    leftPiece.boundingBox = worldgen::BoundingBox{0, 60, 0, 2, 80, 2};
    worldgen::StructurePiece rightPiece;
    rightPiece.boundingBox = worldgen::BoundingBox{10, 60, 10, 12, 80, 12};
    splitStart.pieces.push_back(leftPiece);
    splitStart.pieces.push_back(rightPiece);
    injectStructure(split, 0, 0, splitStart, 0, 0);
    const Pos between{5, 64, 5};
    // 该点只在并集包围盒内，不在任何 piece 内。
    require(!structureWithPieceAt(split, between, "minecraft:fortress").has_value(),
            "P-07 split start: no piece contains the point");
    require(structureAt(split, between, "minecraft:fortress").has_value(),
            "P-07 split start: the union box contains the point");
    const WeightedSpawnList fortressByFullBox =
        mobsAt(split, registries, MobCategory::Monster, between,
               "minecraft:nether_wastes");
    require(fortressByFullBox.contains(
                MobSpawnerData{"minecraft:blaze", 2, 3, 10}),
            "P-07 nether bricks + union box use FORTRESS_ENEMIES");
    require(!fortressByFullBox.contains(
                MobSpawnerData{"minecraft:ghast", 4, 4, 50}),
            "P-07 fortress special case must not fall back to the biome table");
    // 去掉下界砖后，通用 piece 覆盖不命中 -> 回退 nether_wastes（含 ghast，无 blaze）。
    split.rawSetBlock(Pos{5, 63, 5}, Blocks::NETHERRACK.defaultState());
    const WeightedSpawnList netherFallback =
        mobsAt(split, registries, MobCategory::Monster, between,
               "minecraft:nether_wastes");
    require(netherFallback.contains(MobSpawnerData{"minecraft:ghast", 4, 4, 50}),
            "P-07 without nether bricks the biome table is used");
    require(!netherFallback.contains(MobSpawnerData{"minecraft:blaze", 2, 3, 10}),
            "P-07 nether_wastes has no blaze");
  }

  // 女巫小屋：piece 覆盖 -> witch / cat。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::GRASS_BLOCK);
    const Pos pos{4, 64, 4};
    // 未注入结构前：回退到沼泽群系表（不含女巫/猫）。
    const WeightedSpawnList swampCreature =
        mobsAt(world, registries, MobCategory::Creature, pos, "minecraft:swamp");
    require(swampCreature.contains(MobSpawnerData{"minecraft:sheep", 4, 4, 12}),
            "P-07 swamp biome fallback contains sheep");
    require(!swampCreature.contains(MobSpawnerData{"minecraft:cat", 1, 1, 1}),
            "P-07 swamp biome fallback has no cat");
    injectStructure(world, 0, 0,
                    makeStart("minecraft:swamp_hut", 0, 0, 0, 60, 0, 15, 80, 15),
                    0, 0);
    // 26.1 swamp_hut 的覆盖是 piece 包围盒：creature -> cat，monster -> witch。
    const WeightedSpawnList hutCreature =
        mobsAt(world, registries, MobCategory::Creature, pos, "minecraft:swamp");
    require(hutCreature.contains(MobSpawnerData{"minecraft:cat", 1, 1, 1}),
            "P-07 swamp hut contains cat");
    require(hutCreature.totalWeight() == 1, "P-07 swamp hut creature weight");
    const WeightedSpawnList hutMonster =
        mobsAt(world, registries, MobCategory::Monster, pos, "minecraft:swamp");
    require(hutMonster.contains(MobSpawnerData{"minecraft:witch", 1, 1, 1}),
            "P-07 swamp hut contains witch");
    require(hutMonster.totalWeight() == 1, "P-07 swamp hut monster weight");
  }

  // 海底神殿：full 包围盒 -> guardian；axolotls 为空表（显式禁刷）。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::STONE);
    const Pos pos{4, 64, 4};
    injectStructure(world, 0, 0,
                    makeStart("minecraft:monument", 0, 0, 0, 40, 0, 15, 80, 15), 0,
                    0);
    const WeightedSpawnList guardian =
        mobsAt(world, registries, MobCategory::Monster, pos, "minecraft:ocean");
    require(guardian.contains(MobSpawnerData{"minecraft:guardian", 2, 4, 1}),
            "P-07 monument guardian override");
    require(mobsAt(world, registries, MobCategory::Axolotls, pos, "minecraft:ocean")
                .isEmpty(),
            "P-07 monument disables axolotls (empty override)");
    // full 包围盒之外的坐标不受覆盖影响。
    require(!mobsAt(world, registries, MobCategory::Monster, Pos{4, 30, 4},
                    "minecraft:ocean")
                 .contains(MobSpawnerData{"minecraft:guardian", 2, 4, 1}),
            "P-07 monument full box only");
  }

  // 古城 / 试炼密室：8 类显式空表 -> 全部禁刷。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::DEEPSLATE);
    const Pos pos{4, 64, 4};
    injectStructure(world, 0, 0,
                    makeStart("minecraft:ancient_city", 0, 0, 0, 20, 0, 15, 80, 15),
                    0, 0);
    for (MobCategory category : kMobCategories) {
      require(mobsAt(world, registries, category, pos, "minecraft:deep_dark")
                  .isEmpty(),
              "P-07 ancient city disables every category");
    }
    World trial(-64, 320);
    buildFloor(trial, 0, 0, 63, Blocks::DEEPSLATE);
    injectStructure(trial, 0, 0,
                    makeStart("minecraft:trial_chambers", 0, 0, 0, 20, 0, 15, 80,
                              15),
                    0, 0);
    require(mobsAt(trial, registries, MobCategory::Monster, pos,
                   "minecraft:deep_dark")
                .isEmpty(),
            "P-07 trial chambers disable monsters");
  }

  // 无结构覆盖：回退群系表。
  {
    World world(-64, 320);
    buildFloor(world, 0, 0, 63, Blocks::GRASS_BLOCK);
    const Pos pos{4, 64, 4};
    const WeightedSpawnList plains =
        mobsAt(world, registries, MobCategory::Monster, pos, "minecraft:plains");
    require(!plains.isEmpty(), "P-07 plains monster table is not empty");
    require(plains.contains(MobSpawnerData{"minecraft:zombie", 4, 4, 90}),
            "P-07 plains fallback contains zombie");
    const WeightedSpawnList creature =
        mobsAt(world, registries, MobCategory::Creature, pos, "minecraft:plains");
    require(creature.contains(MobSpawnerData{"minecraft:sheep", 4, 4, 12}),
            "P-07 plains creature fallback contains sheep");
    // biome 参数为空时使用 World::getBiome(pos)（默认 plains）。
    const WeightedSpawnList byWorld = mobsAt(world, registries, MobCategory::Monster,
                                             pos, std::string_view{});
    require(byWorld.totalWeight() == plains.totalWeight(),
            "P-07 empty biome uses World::getBiome");
  }

  std::cout << "P-07 ok" << std::endl;
}

// ===========================================================================
// 注册表一致性：谓词表与受支持生物白名单严格一致，未注册类型走原版默认
// ===========================================================================
void testRegistryCoversWhitelist() {
  const SpawnPlacements &placements = SpawnPlacements::instance();
  require(placements.entries().size() == supportedMobTypeIds().size(),
          "SpawnPlacements entries must match supportedMobTypeIds whitelist");
  for (std::string_view typeId : supportedMobTypeIds()) {
    const EntityType *type = entityType(std::string(typeId));
    require(type != nullptr, std::string("unregistered type: ") + std::string(typeId));
    const SpawnPlacementEntry *entry = placements.find(*type);
    require(entry != nullptr,
            std::string("missing SpawnPlacements entry: ") + std::string(typeId));
    require(entry->rule != nullptr,
            std::string("missing spawn rule: ") + std::string(typeId));
    require(!entry->placeholder,
            std::string("placeholder rule is not acceptable: ") +
                std::string(typeId));
  }
  // 未注册类型：NO_RESTRICTIONS / MOTION_BLOCKING_NO_LEAVES / 规则恒真。
  const EntityType &item = typeOf("minecraft:item");
  require(placements.find(item) == nullptr, "item entity must not be registered");
  require(placements.placementType(item) == SpawnPlacementType::NoRestrictions,
          "unregistered type defaults to NO_RESTRICTIONS");
  require(spawnHeightmapType(item) == HeightmapType::MotionBlockingNoLeaves,
          "unregistered type defaults to MOTION_BLOCKING_NO_LEAVES");
  World world(-64, 320);
  Random random(1);
  require(placements.checkSpawnRules(item, world, nullptr,
                                     EntitySpawnReason::Natural, Pos{0, 64, 0},
                                     random),
          "unregistered type spawn rules default to true");
  // Ocelot / Parrot 的 heightmap 是 MOTION_BLOCKING（含树叶），其余是 NO_LEAVES。
  require(spawnHeightmapType(typeOf("minecraft:ocelot")) ==
              HeightmapType::MotionBlocking,
          "ocelot heightmap is MOTION_BLOCKING");
  require(spawnHeightmapType(typeOf("minecraft:parrot")) ==
              HeightmapType::MotionBlocking,
          "parrot heightmap is MOTION_BLOCKING");
  require(spawnHeightmapType(typeOf("minecraft:zombie")) ==
              HeightmapType::MotionBlockingNoLeaves,
          "zombie heightmap is MOTION_BLOCKING_NO_LEAVES");
  std::cout << "registry whitelist ok (" << placements.entries().size()
            << " entries)" << std::endl;
}

} // namespace

int main(int argc, char **argv) {
  try {
    const std::filesystem::path worldgenDir =
        argc > 1 ? std::filesystem::path(argv[1])
                 : std::filesystem::path("assets/worldgen26_1");
    testRegistryCoversWhitelist();
    testP01PlacementTypes();
    testP02EmptySpawnBlockAndDanger();
    testP03LightRules();
    testP04AnimalAndWaterRules();
    testP05BatAndSlime(worldgenDir);
    testP06NetherAndEndRules(worldgenDir);
    testP07MobsAt(worldgenDir);
    std::cout << "mob_spawning_placement: all tests passed" << std::endl;
  } catch (const std::exception &error) {
    std::cerr << "mob_spawning_placement FAILED: " << error.what() << std::endl;
    return 1;
  }
  return 0;
}
