// `BaseFireBlock` / `FireBlock` / `SoulFireBlock` 行为实现与 O(1) 可燃性查找表。

#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/portal.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {
namespace {

struct FireFlammabilityEntry {
  const Block *block;
  FireOdds odds;
};

constexpr std::array<FireFlammabilityEntry, 207> kFireFlammabilityEntries{{
    {&Blocks::OAK_PLANKS, {5, 20}},
    {&Blocks::SPRUCE_PLANKS, {5, 20}},
    {&Blocks::BIRCH_PLANKS, {5, 20}},
    {&Blocks::JUNGLE_PLANKS, {5, 20}},
    {&Blocks::ACACIA_PLANKS, {5, 20}},
    {&Blocks::CHERRY_PLANKS, {5, 20}},
    {&Blocks::DARK_OAK_PLANKS, {5, 20}},
    {&Blocks::PALE_OAK_PLANKS, {5, 20}},
    {&Blocks::MANGROVE_PLANKS, {5, 20}},
    {&Blocks::BAMBOO_PLANKS, {5, 20}},
    {&Blocks::BAMBOO_MOSAIC, {5, 20}},
    {&Blocks::OAK_SLAB, {5, 20}},
    {&Blocks::SPRUCE_SLAB, {5, 20}},
    {&Blocks::BIRCH_SLAB, {5, 20}},
    {&Blocks::JUNGLE_SLAB, {5, 20}},
    {&Blocks::ACACIA_SLAB, {5, 20}},
    {&Blocks::CHERRY_SLAB, {5, 20}},
    {&Blocks::DARK_OAK_SLAB, {5, 20}},
    {&Blocks::PALE_OAK_SLAB, {5, 20}},
    {&Blocks::MANGROVE_SLAB, {5, 20}},
    {&Blocks::BAMBOO_SLAB, {5, 20}},
    {&Blocks::BAMBOO_MOSAIC_SLAB, {5, 20}},
    {&Blocks::OAK_FENCE_GATE, {5, 20}},
    {&Blocks::SPRUCE_FENCE_GATE, {5, 20}},
    {&Blocks::BIRCH_FENCE_GATE, {5, 20}},
    {&Blocks::JUNGLE_FENCE_GATE, {5, 20}},
    {&Blocks::ACACIA_FENCE_GATE, {5, 20}},
    {&Blocks::CHERRY_FENCE_GATE, {5, 20}},
    {&Blocks::DARK_OAK_FENCE_GATE, {5, 20}},
    {&Blocks::PALE_OAK_FENCE_GATE, {5, 20}},
    {&Blocks::MANGROVE_FENCE_GATE, {5, 20}},
    {&Blocks::BAMBOO_FENCE_GATE, {5, 20}},
    {&Blocks::OAK_FENCE, {5, 20}},
    {&Blocks::SPRUCE_FENCE, {5, 20}},
    {&Blocks::BIRCH_FENCE, {5, 20}},
    {&Blocks::JUNGLE_FENCE, {5, 20}},
    {&Blocks::ACACIA_FENCE, {5, 20}},
    {&Blocks::CHERRY_FENCE, {5, 20}},
    {&Blocks::DARK_OAK_FENCE, {5, 20}},
    {&Blocks::PALE_OAK_FENCE, {5, 20}},
    {&Blocks::MANGROVE_FENCE, {5, 20}},
    {&Blocks::BAMBOO_FENCE, {5, 20}},
    {&Blocks::OAK_STAIRS, {5, 20}},
    {&Blocks::BIRCH_STAIRS, {5, 20}},
    {&Blocks::SPRUCE_STAIRS, {5, 20}},
    {&Blocks::JUNGLE_STAIRS, {5, 20}},
    {&Blocks::ACACIA_STAIRS, {5, 20}},
    {&Blocks::CHERRY_STAIRS, {5, 20}},
    {&Blocks::DARK_OAK_STAIRS, {5, 20}},
    {&Blocks::PALE_OAK_STAIRS, {5, 20}},
    {&Blocks::MANGROVE_STAIRS, {5, 20}},
    {&Blocks::BAMBOO_STAIRS, {5, 20}},
    {&Blocks::BAMBOO_MOSAIC_STAIRS, {5, 20}},
    {&Blocks::OAK_LOG, {5, 5}},
    {&Blocks::SPRUCE_LOG, {5, 5}},
    {&Blocks::BIRCH_LOG, {5, 5}},
    {&Blocks::JUNGLE_LOG, {5, 5}},
    {&Blocks::ACACIA_LOG, {5, 5}},
    {&Blocks::CHERRY_LOG, {5, 5}},
    {&Blocks::PALE_OAK_LOG, {5, 5}},
    {&Blocks::DARK_OAK_LOG, {5, 5}},
    {&Blocks::MANGROVE_LOG, {5, 5}},
    {&Blocks::BAMBOO_BLOCK, {5, 5}},
    {&Blocks::STRIPPED_OAK_LOG, {5, 5}},
    {&Blocks::STRIPPED_SPRUCE_LOG, {5, 5}},
    {&Blocks::STRIPPED_BIRCH_LOG, {5, 5}},
    {&Blocks::STRIPPED_JUNGLE_LOG, {5, 5}},
    {&Blocks::STRIPPED_ACACIA_LOG, {5, 5}},
    {&Blocks::STRIPPED_CHERRY_LOG, {5, 5}},
    {&Blocks::STRIPPED_DARK_OAK_LOG, {5, 5}},
    {&Blocks::STRIPPED_PALE_OAK_LOG, {5, 5}},
    {&Blocks::STRIPPED_MANGROVE_LOG, {5, 5}},
    {&Blocks::STRIPPED_BAMBOO_BLOCK, {5, 5}},
    {&Blocks::STRIPPED_OAK_WOOD, {5, 5}},
    {&Blocks::STRIPPED_SPRUCE_WOOD, {5, 5}},
    {&Blocks::STRIPPED_BIRCH_WOOD, {5, 5}},
    {&Blocks::STRIPPED_JUNGLE_WOOD, {5, 5}},
    {&Blocks::STRIPPED_ACACIA_WOOD, {5, 5}},
    {&Blocks::STRIPPED_CHERRY_WOOD, {5, 5}},
    {&Blocks::STRIPPED_DARK_OAK_WOOD, {5, 5}},
    {&Blocks::STRIPPED_PALE_OAK_WOOD, {5, 5}},
    {&Blocks::STRIPPED_MANGROVE_WOOD, {5, 5}},
    {&Blocks::OAK_WOOD, {5, 5}},
    {&Blocks::SPRUCE_WOOD, {5, 5}},
    {&Blocks::BIRCH_WOOD, {5, 5}},
    {&Blocks::JUNGLE_WOOD, {5, 5}},
    {&Blocks::ACACIA_WOOD, {5, 5}},
    {&Blocks::CHERRY_WOOD, {5, 5}},
    {&Blocks::PALE_OAK_WOOD, {5, 5}},
    {&Blocks::DARK_OAK_WOOD, {5, 5}},
    {&Blocks::MANGROVE_WOOD, {5, 5}},
    {&Blocks::MANGROVE_ROOTS, {5, 20}},
    {&Blocks::OAK_LEAVES, {30, 60}},
    {&Blocks::SPRUCE_LEAVES, {30, 60}},
    {&Blocks::BIRCH_LEAVES, {30, 60}},
    {&Blocks::JUNGLE_LEAVES, {30, 60}},
    {&Blocks::ACACIA_LEAVES, {30, 60}},
    {&Blocks::CHERRY_LEAVES, {30, 60}},
    {&Blocks::DARK_OAK_LEAVES, {30, 60}},
    {&Blocks::PALE_OAK_LEAVES, {30, 60}},
    {&Blocks::MANGROVE_LEAVES, {30, 60}},
    {&Blocks::BOOKSHELF, {30, 20}},
    {&Blocks::TNT, {15, 100}},
    {&Blocks::SHORT_GRASS, {60, 100}},
    {&Blocks::FERN, {60, 100}},
    {&Blocks::DEAD_BUSH, {60, 100}},
    {&Blocks::SHORT_DRY_GRASS, {60, 100}},
    {&Blocks::TALL_DRY_GRASS, {60, 100}},
    {&Blocks::SUNFLOWER, {60, 100}},
    {&Blocks::LILAC, {60, 100}},
    {&Blocks::ROSE_BUSH, {60, 100}},
    {&Blocks::PEONY, {60, 100}},
    {&Blocks::TALL_GRASS, {60, 100}},
    {&Blocks::LARGE_FERN, {60, 100}},
    {&Blocks::DANDELION, {60, 100}},
    {&Blocks::GOLDEN_DANDELION, {60, 100}},
    {&Blocks::POPPY, {60, 100}},
    {&Blocks::OPEN_EYEBLOSSOM, {60, 100}},
    {&Blocks::CLOSED_EYEBLOSSOM, {60, 100}},
    {&Blocks::BLUE_ORCHID, {60, 100}},
    {&Blocks::ALLIUM, {60, 100}},
    {&Blocks::AZURE_BLUET, {60, 100}},
    {&Blocks::RED_TULIP, {60, 100}},
    {&Blocks::ORANGE_TULIP, {60, 100}},
    {&Blocks::WHITE_TULIP, {60, 100}},
    {&Blocks::PINK_TULIP, {60, 100}},
    {&Blocks::OXEYE_DAISY, {60, 100}},
    {&Blocks::CORNFLOWER, {60, 100}},
    {&Blocks::LILY_OF_THE_VALLEY, {60, 100}},
    {&Blocks::TORCHFLOWER, {60, 100}},
    {&Blocks::PITCHER_PLANT, {60, 100}},
    {&Blocks::WITHER_ROSE, {60, 100}},
    {&Blocks::PINK_PETALS, {60, 100}},
    {&Blocks::WILDFLOWERS, {60, 100}},
    {&Blocks::LEAF_LITTER, {60, 100}},
    {&Blocks::CACTUS_FLOWER, {60, 100}},
    {&Blocks::WHITE_WOOL, {30, 60}},
    {&Blocks::ORANGE_WOOL, {30, 60}},
    {&Blocks::MAGENTA_WOOL, {30, 60}},
    {&Blocks::LIGHT_BLUE_WOOL, {30, 60}},
    {&Blocks::YELLOW_WOOL, {30, 60}},
    {&Blocks::LIME_WOOL, {30, 60}},
    {&Blocks::PINK_WOOL, {30, 60}},
    {&Blocks::GRAY_WOOL, {30, 60}},
    {&Blocks::LIGHT_GRAY_WOOL, {30, 60}},
    {&Blocks::CYAN_WOOL, {30, 60}},
    {&Blocks::PURPLE_WOOL, {30, 60}},
    {&Blocks::BLUE_WOOL, {30, 60}},
    {&Blocks::BROWN_WOOL, {30, 60}},
    {&Blocks::GREEN_WOOL, {30, 60}},
    {&Blocks::RED_WOOL, {30, 60}},
    {&Blocks::BLACK_WOOL, {30, 60}},
    {&Blocks::VINE, {15, 100}},
    {&Blocks::COAL_BLOCK, {5, 5}},
    {&Blocks::HAY_BLOCK, {60, 20}},
    {&Blocks::TARGET, {15, 20}},
    {&Blocks::WHITE_CARPET, {60, 20}},
    {&Blocks::ORANGE_CARPET, {60, 20}},
    {&Blocks::MAGENTA_CARPET, {60, 20}},
    {&Blocks::LIGHT_BLUE_CARPET, {60, 20}},
    {&Blocks::YELLOW_CARPET, {60, 20}},
    {&Blocks::LIME_CARPET, {60, 20}},
    {&Blocks::PINK_CARPET, {60, 20}},
    {&Blocks::GRAY_CARPET, {60, 20}},
    {&Blocks::LIGHT_GRAY_CARPET, {60, 20}},
    {&Blocks::CYAN_CARPET, {60, 20}},
    {&Blocks::PURPLE_CARPET, {60, 20}},
    {&Blocks::BLUE_CARPET, {60, 20}},
    {&Blocks::BROWN_CARPET, {60, 20}},
    {&Blocks::GREEN_CARPET, {60, 20}},
    {&Blocks::RED_CARPET, {60, 20}},
    {&Blocks::BLACK_CARPET, {60, 20}},
    {&Blocks::PALE_MOSS_BLOCK, {5, 100}},
    {&Blocks::PALE_MOSS_CARPET, {5, 100}},
    {&Blocks::PALE_HANGING_MOSS, {5, 100}},
    {&Blocks::DRIED_KELP_BLOCK, {30, 60}},
    {&Blocks::BAMBOO, {60, 60}},
    {&Blocks::SCAFFOLDING, {60, 60}},
    {&Blocks::LECTERN, {30, 20}},
    {&Blocks::COMPOSTER, {5, 20}},
    {&Blocks::SWEET_BERRY_BUSH, {60, 100}},
    {&Blocks::BEEHIVE, {5, 20}},
    {&Blocks::BEE_NEST, {30, 20}},
    {&Blocks::AZALEA_LEAVES, {30, 60}},
    {&Blocks::FLOWERING_AZALEA_LEAVES, {30, 60}},
    {&Blocks::CAVE_VINES, {15, 60}},
    {&Blocks::CAVE_VINES_PLANT, {15, 60}},
    {&Blocks::SPORE_BLOSSOM, {60, 100}},
    {&Blocks::AZALEA, {30, 60}},
    {&Blocks::FLOWERING_AZALEA, {30, 60}},
    {&Blocks::BIG_DRIPLEAF, {60, 100}},
    {&Blocks::BIG_DRIPLEAF_STEM, {60, 100}},
    {&Blocks::SMALL_DRIPLEAF, {60, 100}},
    {&Blocks::HANGING_ROOTS, {30, 60}},
    {&Blocks::GLOW_LICHEN, {15, 100}},
    {&Blocks::FIREFLY_BUSH, {60, 100}},
    {&Blocks::BUSH, {60, 100}},
    {&Blocks::ACACIA_SHELF, {30, 20}},
    {&Blocks::BAMBOO_SHELF, {30, 20}},
    {&Blocks::BIRCH_SHELF, {30, 20}},
    {&Blocks::CHERRY_SHELF, {30, 20}},
    {&Blocks::DARK_OAK_SHELF, {30, 20}},
    {&Blocks::JUNGLE_SHELF, {30, 20}},
    {&Blocks::MANGROVE_SHELF, {30, 20}},
    {&Blocks::OAK_SHELF, {30, 20}},
    {&Blocks::PALE_OAK_SHELF, {30, 20}},
    {&Blocks::SPRUCE_SHELF, {30, 20}},
}};

bool fireCanBurn(const BlockState &state) {
  return fireFlammability(state).ignite > 0;
}

int parseFireAge(const BlockState &state) {
  return std::clamp(detail::parseIntProp(state, "age", 0), 0, 15);
}

bool fireIsValidLocation(World &world, Pos p) {
  for (Direction d : detail::kAllDirections) {
    if (fireFlammability(world.getBlock(p.relative(d))).ignite > 0)
      return true;
  }
  return false;
}

bool fireCanSurvive(World &world, Pos p) {
  const Pos below = p.relative(Direction::Down);
  const BlockState belowState = world.getBlock(below);
  if (faceSturdy(world, below, belowState, Direction::Up, SupportType::Full))
    return true;
  return fireIsValidLocation(world, p);
}

bool fireIsNearRain(const World &world, Pos pos) {
  return world.isRainingAt(pos) ||
         world.isRainingAt(pos.relative(Direction::West)) ||
         world.isRainingAt(pos.relative(Direction::East)) ||
         world.isRainingAt(pos.relative(Direction::North)) ||
         world.isRainingAt(pos.relative(Direction::South));
}

int fireIgniteOddsAt(const World &world, Pos pos) {
  if (!world.getBlock(pos).isAir())
    return 0;
  int odds = 0;
  for (Direction d : detail::kAllDirections) {
    odds = std::max(fireFlammability(world.getBlock(pos.relative(d))).ignite,
                    odds);
  }
  return odds;
}

void fireCheckBurnOut(World &world, Pos pos, int chance, int age) {
  const int odds = fireFlammability(world.getBlock(pos)).burn;
  if (chance > 0 && world.random.nextInt(chance) < odds) {
    const BlockState oldState = world.getBlock(pos);
    if (world.random.nextInt(age + 10) < 5 && !world.isRainingAt(pos)) {
      const int newAge = std::min(age + world.random.nextInt(5) / 4, 15);
      world.setBlock(pos, fireStateWithAge(world, pos, newAge), 3);
    } else {
      world.removeBlock(pos, false);
    }
    if (oldState.is(Blocks::TNT) && world.rules.tntExplodes) {
      // Matches FireBlock.checkBurnOut -> TntBlock.prime (FireBlock.java:238-240,
      // TntBlock.java:84-98): spawn primed TNT, play sound, and emit source-less
      // PRIME_FUSE without overwriting any replacement fire block at `pos`.
      const Vec3 spawnPos{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5};
      world.spawnPrimedTnt(spawnPos, 80);
      world.playSound("minecraft:entity.tnt.primed", SoundSource::Blocks,
                      spawnPos, 1.0f, 1.0f);
      world.gameEvent(GameEventId::PrimeFuse, pos);
    }
  }
}

bool soulFireCanSurvive(World &world, Pos p) {
  const BlockState belowState = world.getBlock(p.relative(Direction::Down));
  return world.hasBlockTag(belowState, "minecraft:soul_fire_base_blocks")
      .value_or(false);
}

void fireOnPlace(World &world, Pos p, const BlockState &state,
                 const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state)) {
    if (isInPortalDimension(world)) {
      if (auto shape =
              PortalShape::findEmptyPortalShape(world, p, PortalAxis::X);
          shape.has_value()) {
        shape->createPortalBlocks(world);
        return;
      }
    }
    const bool survives = state.is(Blocks::SOUL_FIRE)
                              ? soulFireCanSurvive(world, p)
                              : fireCanSurvive(world, p);
    if (!survives)
      world.removeBlock(p, false);
  }
  if (state.is(Blocks::FIRE)) {
    world.scheduleTick(p, state.block(), 30 + world.random.nextInt(10));
  }
}

BlockState fireUpdateShape(World &world, Pos p, const BlockState &state,
                           Direction, Pos, const BlockState &) {
  return fireCanSurvive(world, p)
             ? fireStateWithAge(world, p, parseFireAge(state))
             : airState();
}

void fireTick(World &world, Pos pos, const BlockState &initialState, Random &) {
  world.scheduleTick(pos, initialState.block(), 30 + world.random.nextInt(10));
  if (!world.anyPlayerCloseEnoughForFireSpread(pos))
    return;
  if (!fireCanSurvive(world, pos))
    world.removeBlock(pos, false);

  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  const bool infiniBurn =
      world.hasBlockTag(belowState, world.dimension().infiniburn)
          .value_or(false);
  const int age = parseFireAge(initialState);
  if (!infiniBurn && world.isRaining() && fireIsNearRain(world, pos) &&
      world.random.nextFloat() < 0.2f + static_cast<float>(age) * 0.03f) {
    world.removeBlock(pos, false);
    return;
  }

  const int newAge = std::min(15, age + world.random.nextInt(3) / 2);
  if (age != newAge) {
    world.setBlock(pos, initialState.with("age", std::to_string(newAge)), 260);
  }

  if (!infiniBurn) {
    if (!fireIsValidLocation(world, pos)) {
      const Pos below = pos.relative(Direction::Down);
      if (!faceSturdy(world, below, world.getBlock(below), Direction::Up,
                      SupportType::Full) ||
          age > 3) {
        world.removeBlock(pos, false);
      }
      return;
    }
    if (age == 15 && world.random.nextInt(4) == 0 &&
        fireFlammability(world.getBlock(pos.relative(Direction::Down)))
                .ignite <= 0) {
      world.removeBlock(pos, false);
      return;
    }
  }

  const bool increasedBurnout = EnvironmentAttributes::increasedFireBurnout(
      world.dimension(), world.getBiome(pos));
  const int extra = increasedBurnout ? -50 : 0;
  fireCheckBurnOut(world, pos.relative(Direction::East), 300 + extra, age);
  fireCheckBurnOut(world, pos.relative(Direction::West), 300 + extra, age);
  fireCheckBurnOut(world, pos.relative(Direction::Down), 250 + extra, age);
  fireCheckBurnOut(world, pos.relative(Direction::Up), 250 + extra, age);
  fireCheckBurnOut(world, pos.relative(Direction::North), 300 + extra, age);
  fireCheckBurnOut(world, pos.relative(Direction::South), 300 + extra, age);

  const int diffId = static_cast<int>(world.difficulty);
  const bool raining = world.isRaining();
  for (int xx = -1; xx <= 1; ++xx) {
    for (int zz = -1; zz <= 1; ++zz) {
      for (int yy = -1; yy <= 4; ++yy) {
        if (xx == 0 && yy == 0 && zz == 0)
          continue;
        int rate = 100;
        if (yy > 1)
          rate += (yy - 1) * 100;
        const Pos testPos{pos.x + xx, pos.y + yy, pos.z + zz};
        const int igniteOdds = fireIgniteOddsAt(world, testPos);
        if (igniteOdds > 0) {
          int odds = (igniteOdds + 40 + diffId * 7) / (age + 30);
          if (increasedBurnout)
            odds /= 2;
          if (odds > 0 && world.random.nextInt(rate) <= odds &&
              (!raining || !fireIsNearRain(world, testPos))) {
            const int spreadAge =
                std::min(15, age + world.random.nextInt(5) / 4);
            world.setBlock(testPos, fireStateWithAge(world, testPos, spreadAge),
                           3);
          }
        }
      }
    }
  }
}

BlockState soulFireUpdateShape(World &world, Pos p, const BlockState &state,
                               Direction, Pos, const BlockState &) {
  return soulFireCanSurvive(world, p) ? state : airState();
}

} // namespace

FireOdds fireFlammability(const BlockState &state) {
  if (state.hasProperty("waterlogged") &&
      state.getView("waterlogged") == "true") {
    return {};
  }
  // 首次运行期调用时才按 Block::index() 构建 O(1) 稠密表，避免静态初始化次序问题。
  static const std::vector<FireOdds> kByBlockIndex = [] {
    std::size_t maxIdx = 0;
    for (const auto &entry : kFireFlammabilityEntries)
      maxIdx = std::max<std::size_t>(maxIdx, entry.block->index());
    std::vector<FireOdds> table(maxIdx + 1);
    for (const auto &entry : kFireFlammabilityEntries)
      table[entry.block->index()] = entry.odds;
    return table;
  }();
  const std::size_t idx = state.block().index();
  return idx < kByBlockIndex.size() ? kByBlockIndex[idx] : FireOdds{};
}

BlockState baseFireStateForPlacement(const RandomTickAccess &level, Pos pos) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = level.getBlock(belowPos);
  const auto soulBase =
      level.hasBlockTag(belowState, "minecraft:soul_fire_base_blocks");
  if (soulBase && *soulBase)
    return Blocks::SOUL_FIRE.defaultState();
  if (!fireCanBurn(belowState) &&
      !level.isFaceSturdy(belowPos, belowState, Direction::Up)) {
    BlockState result = Blocks::FIRE.defaultState();
    for (Direction dir : detail::kAllDirections) {
      const std::string_view prop = detail::facePropertyName(dir);
      if (!prop.empty()) {
        const bool burn = fireCanBurn(level.getBlock(pos.relative(dir)));
        result = result.with(prop, burn ? "true" : "false");
      }
    }
    return result;
  }
  return Blocks::FIRE.defaultState();
}

namespace detail {

void bindFireBlockBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr std::array<BlockBehavioursEntry, 2> kEntries{{
      {&Blocks::FIRE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &fireOnPlace;
         beh.updateShape = &fireUpdateShape;
         beh.tick = &fireTick;
       }},
      {&Blocks::SOUL_FIRE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &fireOnPlace;
         beh.updateShape = &soulFireUpdateShape;
       }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

} // namespace detail
} // namespace tuff
