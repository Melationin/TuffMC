// 骨粉辅助层实现：邻居蔓延搜索与水下骨粉。
//
// 对照关系：
//   `BonemealableBlock.hasSpreadableNeighbourPos` / `findSpreadableNeighbourPos`
//   `BoneMealItem.growWaterPlant`
#include "redstone/world/block/bonemeal.hpp"

#include "redstone/core/shapes.hpp"
#include "redstone/world/block/block_tags.hpp"
#include "redstone/world/fluid/fluid.hpp"
#include "redstone/world/level/portal.hpp"
#include "redstone/world/level/spawning/spawn_placement.hpp"
#include "redstone/world/levelgen/noise_router.hpp"
#include "redstone/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace redstone {
namespace {

// `Direction.Plane.HORIZONTAL` 的枚举顺序：north, east, south, west
//（即 26.1 `Direction` 中 `get2DDataValue()` 的 0..3）。
constexpr std::array<Direction, 4> kHorizontalPlane = {
    Direction::North, Direction::East, Direction::South, Direction::West};

bool isEmptyBlock(const World &world, Pos pos) {
  const BlockState s = world.getBlock(pos);
  return s.isAir() || s.block().isLiquid();
}

// `BlockTags.WALL_CORALS` 的 26.1 成员
//（`assets/block26_1/block_tag_sources.tsv` 的 `minecraft:wall_corals`，共 5 项）。
const Block *const kWallCorals[] = {
    &Blocks::TUBE_CORAL_WALL_FAN,   &Blocks::BRAIN_CORAL_WALL_FAN,
    &Blocks::BUBBLE_CORAL_WALL_FAN, &Blocks::FIRE_CORAL_WALL_FAN,
    &Blocks::HORN_CORAL_WALL_FAN,
};

// `BlockTags.UNDERWATER_BONEMEALS` = `seagrass + #corals + #wall_corals`
//（`block_tag_sources.inc:227` 的展开结果，共 11 项）。
const Block *const kUnderwaterBonemeals[] = {
    &Blocks::SEAGRASS,
    &Blocks::TUBE_CORAL,
    &Blocks::BRAIN_CORAL,
    &Blocks::BUBBLE_CORAL,
    &Blocks::FIRE_CORAL,
    &Blocks::HORN_CORAL,
    &Blocks::TUBE_CORAL_WALL_FAN,
    &Blocks::BRAIN_CORAL_WALL_FAN,
    &Blocks::BUBBLE_CORAL_WALL_FAN,
    &Blocks::FIRE_CORAL_WALL_FAN,
    &Blocks::HORN_CORAL_WALL_FAN,
};

template <std::size_t N>
const Block *pickUniform(const Block *const (&pool)[N], Random &random) {
  // `Util.getRandom(T[] array, RandomSource random)` -> `array[random.nextInt(len)]`
  return pool[static_cast<std::size_t>(random.nextInt(static_cast<int>(N)))];
}

bool isWallCoralBlock(const Block &block) {
  for (const Block *b : kWallCorals) {
    if (&block == b)
      return true;
  }
  return false;
}

// `Level.getBiome(pos).is(TagKey<Biome>)` 的方块坐标版本。
bool biomeHasTag(const World &world, Pos pos, std::string_view tag) {
  if (world.spawnRegistries == nullptr)
    return false;
  const auto *mask = world.spawnRegistries->findBiomeTagMask(tag);
  if (mask == nullptr)
    return false;
  const std::uint16_t biomeId =
      world.spawnRegistries->findBiomeId(world.getBiome(pos));
  if (biomeId == worldgen::WorldgenRegistries::kInvalidBiomeId)
    return false;
  return worldgen::WorldgenRegistries::biomeMatchesMask(biomeId, *mask);
}

} // namespace

bool hasSpreadableNeighbourPos(const World &world, Pos pos,
                               const BlockState &toPlace) {
  // `canSurvive` 在本引擎里是非 const 成员（需要 `World&` 读取邻居）。
  // 原版对应的是只读 `LevelReader`；这里的 `const_cast` 不会让被调方写入世界。
  World &mutableWorld = const_cast<World &>(world);
  for (Direction d : kHorizontalPlane) {
    const Pos neighbour = pos.relative(d);
    if (isEmptyBlock(world, neighbour) &&
        toPlace.block().canSurvive(mutableWorld, neighbour, toPlace)) {
      return true;
    }
  }
  return false;
}

std::optional<Pos> findSpreadableNeighbourPos(World &world, Pos pos,
                                              const BlockState &toPlace) {
  std::array<Direction, 4> order = kHorizontalPlane;
  // `Direction.Plane.HORIZONTAL.shuffledCopy(random)` 经 `Util.shuffledCopy` 是
  // 标准 Fisher-Yates：自末尾向前取 `random.nextInt(i + 1)`。
  for (int i = static_cast<int>(order.size()) - 1; i > 0; --i) {
    const int j = world.random.nextInt(i + 1);
    std::swap(order[static_cast<std::size_t>(i)],
              order[static_cast<std::size_t>(j)]);
  }
  for (Direction d : order) {
    const Pos neighbour = pos.relative(d);
    if (isEmptyBlock(world, neighbour) &&
        toPlace.block().canSurvive(world, neighbour, toPlace)) {
      return neighbour;
    }
  }
  return std::nullopt;
}

bool growWaterPlant(World &world, Pos pos,
                    std::optional<Direction> clickedFace) {
  // `BoneMealItem.java:84`：目标必须**是**水方块（`is(Blocks.WATER)`，不含含水方块），
  // 且流体状态满格（`getFluidState(pos).isFull()`）。
  if (!world.getBlock(pos).is(Blocks::WATER))
    return false;
  if (!fluidStateOf(world.getBlock(pos)).isFull())
    return false;

  // `BoneMealItem.java:91`
  for (int j = 0; j < 128; ++j) {
    Pos testPos = pos;
    BlockState stateToGrow = Blocks::SEAGRASS.defaultState();
    bool skipAttempt = false;

    // `BoneMealItem.java:95-100`
    for (int i = 0; i < j / 16; ++i) {
      const int dx = world.random.nextInt(3) - 1;
      const int dy = (world.random.nextInt(3) - 1) * world.random.nextInt(3) / 2;
      const int dz = world.random.nextInt(3) - 1;
      testPos = Pos{testPos.x + dx, testPos.y + dy, testPos.z + dz};
      if (isCollisionShapeFullBlock(world, testPos, world.getBlock(testPos))) {
        skipAttempt = true;
        break;
      }
    }
    if (skipAttempt)
      continue;

    // `BoneMealItem.java:102-118`
    if (biomeHasTag(world, testPos,
                    "minecraft:produces_corals_from_bonemeal")) {
      if (j == 0 && clickedFace.has_value() &&
          isHorizontalDirection(*clickedFace)) {
        stateToGrow = pickUniform(kWallCorals, world.random)->defaultState();
        if (stateToGrow.hasProperty("facing")) {
          stateToGrow = stateToGrow.with("facing", directionName(*clickedFace));
        }
      } else if (world.random.nextInt(4) == 0) {
        stateToGrow =
            pickUniform(kUnderwaterBonemeals, world.random)->defaultState();
      }
    }

    // `BoneMealItem.java:120-124`：只对「属于 wall_corals 且带 facing」的状态
    // 做朝向修正（26.1 全部 5 种墙扇都满足）。
    if (isWallCoralBlock(stateToGrow.block()) &&
        stateToGrow.hasProperty("facing")) {
      for (int d = 0;
           !stateToGrow.block().canSurvive(world, testPos, stateToGrow) && d < 4;
           ++d) {
        const Direction dir = kHorizontalPlane[static_cast<std::size_t>(
            world.random.nextInt(4))];
        stateToGrow = stateToGrow.with("facing", directionName(dir));
      }
    }

    // `BoneMealItem.java:126-135`
    if (stateToGrow.block().canSurvive(world, testPos, stateToGrow)) {
      const BlockState testState = world.getBlock(testPos);
      if (testState.is(Blocks::WATER) && fluidStateOf(testState).isFull()) {
        world.setBlock(testPos, stateToGrow, 3);
      } else if (testState.is(Blocks::SEAGRASS) &&
                 Blocks::SEAGRASS.isValidBonemealTarget(world, testPos,
                                                       testState) &&
                 world.random.nextInt(10) == 0) {
        (void)Blocks::SEAGRASS.performBonemeal(world, testPos, testState);
      }
    }
  }
  return true;
}

} // namespace redstone
