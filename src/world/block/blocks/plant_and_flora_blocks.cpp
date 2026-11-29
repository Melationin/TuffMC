// 陆生植物、树苗、菌类、菌岩、覆雪地表、垂悬苍白苔藓与缠根泥土实现。

#include "world/block/blocks/block_families_internal.hpp"
#include "redstone/core/shapes.hpp"
#include "redstone/world/block/bonemeal.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_stack.hpp"
#include "redstone/world/levelgen/feature.hpp"

#include <array>
#include <string>
#include <string_view>

namespace redstone {
namespace {

// ---------------------------------------------------------------------------
// updateShape / tick 回调
// ---------------------------------------------------------------------------
BlockState checkSupportTag(World &world, Pos p, const BlockState &state,
                           std::string_view tag) {
  const BlockState support = world.getBlock(p.relative(Direction::Down));
  return world.hasBlockTag(support, tag).value_or(false) ? state : airState();
}

BlockState dryVegetationUpdateShape(World &world, Pos p,
                                    const BlockState &state, Direction, Pos,
                                    const BlockState &) {
  return checkSupportTag(world, p, state, "minecraft:supports_dry_vegetation");
}

BlockState witherRoseUpdateShape(World &world, Pos p, const BlockState &state,
                                 Direction, Pos, const BlockState &) {
  return checkSupportTag(world, p, state, "minecraft:supports_wither_rose");
}

BlockState vegetationUpdateShape(World &world, Pos p, const BlockState &state,
                                 Direction, Pos, const BlockState &) {
  return checkSupportTag(world, p, state, "minecraft:supports_vegetation");
}

BlockState snowyUpdateShape(World &world, Pos, const BlockState &state,
                            Direction direction, Pos,
                            const BlockState &neighbor) {
  if (direction == Direction::Up) {
    const bool snowy =
        world.hasBlockTag(neighbor, "minecraft:snow").value_or(false);
    return state.with(PropertyKind::Snowy,
                      snowy ? std::uint8_t{1} : std::uint8_t{0});
  }
  return state;
}

// ---- HangingMossBlock.java:89 `tick`（pale_hanging_moss）----
// `MultifaceBlock.canAttachTo(level, Direction.UP, neighbourPos, above)` 的判定是
// `above.isFaceSturdy(level, neighbourPos, Direction.DOWN)`（上方方块的底面结实），
// 或上方仍是本方块。
bool hangingMossCanStayAtPosition(World &world, Pos pos) {
  const Pos neighbourPos = pos.relative(Direction::Up);
  const BlockState blockState = world.getBlock(neighbourPos);
  return faceSturdy(world, neighbourPos, blockState, Direction::Down) ||
         blockState.is(Blocks::PALE_HANGING_MOSS);
}

void hangingMossTick(World &world, Pos pos, const BlockState &, Random &) {
  if (!hangingMossCanStayAtPosition(world, pos))
    detail::destroyBlockWithFluidFallback(world, pos, true);
}

// ---------------------------------------------------------------------------
// randomTick 回调
// ---------------------------------------------------------------------------
RandomTickResult spreadingSnowyRandomTick(RandomTickAccess &level, Pos pos,
                                          const BlockState &state,
                                          Random &random) {
  const Pos above = pos.relative(Direction::Up);
  const auto survives = level.canSpreadGrassSurvive(state, above);
  if (!survives)
    return RandomTickResult::Unsupported;
  if (!*survives) {
    level.setBlockAndUpdate(pos, Blocks::DIRT.defaultState());
    return RandomTickResult::Applied;
  }
  const auto brightness = level.maxLocalRawBrightness(above);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9)
    return RandomTickResult::Applied;
  const BlockState spreadDefault = state.block().defaultState();
  for (int i = 0; i < 4; ++i) {
    const int dx = random.nextInt(3) - 1;
    const int dy = random.nextInt(5) - 3;
    const int dz = random.nextInt(3) - 1;
    const Pos target{pos.x + dx, pos.y + dy, pos.z + dz};
    if (!level.getBlock(target).is(Blocks::DIRT))
      continue;
    switch (level.canSpreadGrassTarget(spreadDefault,
                                       target.relative(Direction::Up))) {
    case RandomTickAccess::SpreadTargetResult::Unsupported:
      return RandomTickResult::Unsupported;
    case RandomTickAccess::SpreadTargetResult::CannotSpread:
      continue;
    case RandomTickAccess::SpreadTargetResult::SpreadSnowy:
      level.setBlockAndUpdate(target, spreadDefault.with("snowy", "true"));
      break;
    case RandomTickAccess::SpreadTargetResult::SpreadClear:
      level.setBlockAndUpdate(target, spreadDefault.with("snowy", "false"));
      break;
    }
  }
  return RandomTickResult::Applied;
}

RandomTickResult nyliumRandomTick(RandomTickAccess &level, Pos pos,
                                  const BlockState &state, Random &) {
  const auto blocked =
      level.lightBlockIntoUp(state, pos.relative(Direction::Up));
  if (!blocked)
    return RandomTickResult::Unsupported;
  if (*blocked >= 15)
    level.setBlockAndUpdate(pos, Blocks::NETHERRACK.defaultState());
  return RandomTickResult::Applied;
}

RandomTickResult mushroomRandomTick(RandomTickAccess &level, Pos pos,
                                    const BlockState &state, Random &random) {
  if (random.nextInt(25) != 0)
    return RandomTickResult::Applied;
  int remaining = 5;
  for (int z = -4; z <= 4; ++z)
    for (int y = -1; y <= 1; ++y)
      for (int x = -4; x <= 4; ++x)
        if (level.getBlock({pos.x + x, pos.y + y, pos.z + z}).sameBlock(state) &&
            --remaining <= 0)
          return RandomTickResult::Applied;
  const auto offset = [&](Pos base) {
    const int x = random.nextInt(3) - 1;
    const int y1 = random.nextInt(2);
    const int y2 = random.nextInt(2);
    const int z = random.nextInt(3) - 1;
    return Pos{base.x + x, base.y + y1 - y2, base.z + z};
  };
  auto candidate = offset(pos);
  for (int i = 0; i < 4; ++i) {
    if (level.getBlock(candidate).isAir()) {
      const auto survives = level.canMushroomSurvive(candidate, state);
      if (!survives)
        return RandomTickResult::Unsupported;
      if (*survives)
        pos = candidate;
    }
    candidate = offset(pos);
  }
  if (level.getBlock(candidate).isAir()) {
    const auto survives = level.canMushroomSurvive(candidate, state);
    if (!survives)
      return RandomTickResult::Unsupported;
    if (*survives)
      level.setBlock(candidate, state, 2);
  }
  return RandomTickResult::Applied;
}

RandomTickResult advanceTree(RandomTickAccess &level, Pos pos,
                             const BlockState &state, Random &random) {
  if (state.getView("stage") == "0") {
    level.setBlock(pos, state.with("stage", "1"), 260);
    return RandomTickResult::Applied;
  }
  const auto generated = level.growSaplingTree(pos, state, random);
  return generated ? RandomTickResult::Applied : RandomTickResult::Unsupported;
}

RandomTickResult saplingRandomTick(RandomTickAccess &level, Pos pos,
                                   const BlockState &state, Random &random) {
  const auto brightness =
      level.maxLocalRawBrightness(pos.relative(Direction::Up));
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9 || random.nextInt(7) != 0)
    return RandomTickResult::Applied;
  return advanceTree(level, pos, state, random);
}

RandomTickResult mangrovePropaguleRandomTick(RandomTickAccess &level, Pos pos,
                                             const BlockState &state,
                                             Random &random) {
  if (state.getView("hanging") != "true") {
    if (random.nextInt(7) == 0)
      return advanceTree(level, pos, state, random);
    return RandomTickResult::Applied;
  }
  const int age = detail::parseIntView(state.getView("age"), 4);
  if (age < 4)
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 2);
  return RandomTickResult::Applied;
}

// ---------------------------------------------------------------------------
// BonemealableBlock 回调
// ---------------------------------------------------------------------------
bool saplingIsValidBonemealTarget(const World &world, Pos pos,
                                  const BlockState &state) {
  const int minHeight =
      worldgen::saplingTreeMinimumHeight(world, state).value_or(0);
  return detail::isInsideWorldY(world, pos.y + minHeight);
}

bool saplingIsBonemealSuccess(World &world, Random &, Pos, const BlockState &) {
  return world.random.nextFloat() < 0.45f;
}

bool saplingBonemeal(World &world, Pos pos, const BlockState &state) {
  if (state.getView("stage") == "0") {
    world.setBlock(pos, state.with("stage", "1"), 260);
  } else {
    (void)worldgen::growSaplingTreeInWorld(world, pos, state, world.random);
  }
  return true;
}

bool mangrovePropaguleBonemeal(World &world, Pos pos, const BlockState &state) {
  if (state.getView("hanging") == "true") {
    const int age = detail::parseIntProp(state, "age", 4);
    if (age >= 4)
      return false;
    world.setBlock(pos, state.with("age", std::to_string(age + 1)), 2);
    return true;
  }
  return saplingBonemeal(world, pos, state);
}

bool azaleaIsValidBonemealTarget(const World &world, Pos pos,
                                 const BlockState &state) {
  const int minHeight =
      worldgen::saplingTreeMinimumHeight(world, state).value_or(0);
  return detail::isInsideWorldY(world, pos.y + minHeight + 2) &&
         fluidStateOf(world.getBlock(pos.relative(Direction::Up))).isEmpty();
}

bool azaleaIsBonemealSuccess(World &world, Random &, Pos, const BlockState &) {
  return world.random.nextFloat() < 0.45f;
}

bool azaleaBonemeal(World &world, Pos pos, const BlockState &state) {
  (void)worldgen::growSaplingTreeInWorld(world, pos, state, world.random);
  return true;
}

bool tallGrassIsValidBonemealTarget(const World &world, Pos pos,
                                    const BlockState &state) {
  const BlockState grown = state.is(Blocks::FERN)
                               ? Blocks::LARGE_FERN.defaultState()
                               : Blocks::TALL_GRASS.defaultState();
  return grown.block().canSurvive(const_cast<World &>(world), pos, grown) &&
         world.getBlock(pos.relative(Direction::Up)).isAir() &&
         detail::isInsideWorldY(world, pos.y + 1);
}

bool tallGrassBonemeal(World &world, Pos pos, const BlockState &state) {
  const BlockState grown = state.is(Blocks::FERN)
                               ? Blocks::LARGE_FERN.defaultState()
                               : Blocks::TALL_GRASS.defaultState();
  world.setBlock(pos, grown.with("half", "lower"), 3);
  world.setBlock(pos.relative(Direction::Up), grown.with("half", "upper"), 3);
  return true;
}

bool tallFlowerBonemeal(World &world, Pos pos, const BlockState &state) {
  const Item *item = itemForBlock(state.block());
  if (!item)
    return false;
  world.spawnItem(pos, itemStack(*item, 1));
  return true;
}

bool flowerBedBonemeal(World &world, Pos pos, const BlockState &state) {
  const int amount = detail::parseIntProp(state, "flower_amount", 1);
  if (amount < 4) {
    world.setBlock(pos, state.with("flower_amount", std::to_string(amount + 1)),
                   2);
    return true;
  }
  const Item *item = itemForBlock(state.block());
  if (!item)
    return false;
  world.spawnItem(pos, itemStack(*item, 1));
  return true;
}

bool bushSpreadIsValidBonemealTarget(const World &world, Pos pos,
                                     const BlockState &state) {
  return hasSpreadableNeighbourPos(world, pos, state);
}

bool bushSpreadBonemeal(World &world, Pos pos, const BlockState &state) {
  const auto target = findSpreadableNeighbourPos(world, pos, state);
  if (!target)
    return false;
  world.setBlock(*target, state.block().defaultState(), 3);
  return true;
}

bool shortDryGrassIsValidBonemealTarget(const World &world, Pos pos,
                                        const BlockState &) {
  return world.getBlock(pos.relative(Direction::Up)).isAir() &&
         detail::isInsideWorldY(world, pos.y + 1);
}

bool shortDryGrassBonemeal(World &world, Pos pos, const BlockState &) {
  world.setBlock(pos, Blocks::TALL_DRY_GRASS.defaultState(), 3);
  return true;
}

bool tallDryGrassIsValidBonemealTarget(const World &world, Pos pos,
                                       const BlockState &) {
  return hasSpreadableNeighbourPos(world, pos,
                                   Blocks::SHORT_DRY_GRASS.defaultState()) &&
         world.getBlock(pos.relative(Direction::Up)).isAir() &&
         detail::isInsideWorldY(world, pos.y + 1);
}

bool tallDryGrassBonemeal(World &world, Pos pos, const BlockState &) {
  const auto target = findSpreadableNeighbourPos(
      world, pos, Blocks::SHORT_DRY_GRASS.defaultState());
  if (!target)
    return false;
  world.setBlock(*target, Blocks::SHORT_DRY_GRASS.defaultState(), 3);
  return true;
}

bool rootedDirtIsValidBonemealTarget(const World &world, Pos pos,
                                     const BlockState &) {
  return world.getBlock(pos.relative(Direction::Down)).isAir() &&
         detail::isInsideWorldY(world, pos.y - 1);
}

bool rootedDirtBonemeal(World &world, Pos pos, const BlockState &) {
  world.setBlock(pos.relative(Direction::Down),
                 Blocks::HANGING_ROOTS.defaultState(), 3);
  return true;
}

Pos hangingMossTip(const World &world, Pos pos) {
  Pos cur = pos;
  for (int i = 0; i < 384; ++i) {
    const Pos next = cur.relative(Direction::Down);
    if (!detail::isInsideWorldY(world, next.y))
      return cur;
    if (!world.getBlock(next).is(Blocks::PALE_HANGING_MOSS))
      return cur;
    cur = next;
  }
  return cur;
}

bool hangingMossIsValidBonemealTarget(const World &world, Pos pos,
                                      const BlockState &) {
  const Pos growPos = hangingMossTip(world, pos).relative(Direction::Down);
  return world.getBlock(growPos).isAir() &&
         detail::isInsideWorldY(world, growPos.y);
}

bool hangingMossBonemeal(World &world, Pos pos, const BlockState &state) {
  const Pos tipPos = hangingMossTip(world, pos).relative(Direction::Down);
  if (!world.getBlock(tipPos).isAir())
    return false;
  world.setBlock(tipPos, state.with("tip", "true"), 3);
  return true;
}

bool mushroomIsValidBonemealTarget(const World &world, Pos pos,
                                   const BlockState &state) {
  const int foliageRadius = state.is(Blocks::RED_MUSHROOM) ? 2 : 3;
  return detail::isInsideWorldY(world, pos.y + 4 + foliageRadius);
}

bool mushroomIsBonemealSuccess(World &world, Random &, Pos,
                               const BlockState &) {
  return world.random.nextFloat() < 0.4f;
}

bool netherFungusIsValidBonemealTarget(const World &world, Pos pos,
                                       const BlockState &state) {
  const Block &required = state.is(Blocks::CRIMSON_FUNGUS)
                              ? Blocks::CRIMSON_NYLIUM
                              : Blocks::WARPED_NYLIUM;
  return world.getBlock(pos.relative(Direction::Down)).is(required) &&
         detail::isInsideWorldY(world, pos.y + 1);
}

bool netherFungusIsBonemealSuccess(World &world, Random &, Pos,
                                   const BlockState &) {
  return world.random.nextFloat() < 0.4f;
}

bool aboveAirAndInsideBuildHeight(const World &world, Pos pos,
                                  const BlockState &) {
  const Pos above = pos.relative(Direction::Up);
  return world.getBlock(above).isAir() &&
         detail::isInsideWorldY(world, above.y);
}

bool featurePlacerIsValidBonemealTarget(const World &world, Pos pos,
                                        const BlockState &) {
  return world.getBlock(pos.relative(Direction::Up)).isAir();
}

bool netherrackIsValidBonemealTarget(const World &world, Pos pos,
                                     const BlockState &) {
  if (!lightPropertiesOf(world.getBlock(pos.relative(Direction::Up)))
           .propagatesSkylightDown) {
    return false;
  }
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        if (blockHasTag(world.getBlock({pos.x + dx, pos.y + dy, pos.z + dz}),
                        "minecraft:nylium")
                .value_or(false)) {
          return true;
        }
      }
    }
  }
  return false;
}

bool netherrackBonemeal(World &world, Pos pos, const BlockState &) {
  bool foundRed = false;
  bool foundBlue = false;
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        const BlockState s =
            world.getBlock({pos.x + dx, pos.y + dy, pos.z + dz});
        if (s.is(Blocks::WARPED_NYLIUM))
          foundBlue = true;
        if (s.is(Blocks::CRIMSON_NYLIUM))
          foundRed = true;
        if (foundBlue && foundRed)
          break;
      }
      if (foundBlue && foundRed)
        break;
    }
    if (foundBlue && foundRed)
      break;
  }
  if (foundBlue && foundRed) {
    world.setBlock(pos,
                   (world.random.nextInt() < 0)
                       ? Blocks::WARPED_NYLIUM.defaultState()
                       : Blocks::CRIMSON_NYLIUM.defaultState(),
                   3);
  } else if (foundBlue) {
    world.setBlock(pos, Blocks::WARPED_NYLIUM.defaultState(), 3);
  } else if (foundRed) {
    world.setBlock(pos, Blocks::CRIMSON_NYLIUM.defaultState(), 3);
  }
  return true;
}

} // namespace

namespace detail {

void bindPlantAndFloraBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr BlockBehavioursBinderFn kBindDry =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &dryVegetationUpdateShape;
      };
  static constexpr BlockBehavioursBinderFn kBindVeg =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &vegetationUpdateShape;
      };
  static constexpr std::array<BlockBehavioursEntry, 8> kEntries{{
      {&Blocks::DEAD_BUSH, kBindDry},
      {&Blocks::SHORT_DRY_GRASS, kBindDry},
      {&Blocks::TALL_DRY_GRASS, kBindDry},
      {&Blocks::WITHER_ROSE,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &witherRoseUpdateShape;
       }},
      {&Blocks::SHORT_GRASS, kBindVeg},
      {&Blocks::FERN, kBindVeg},
      {&Blocks::BUSH, kBindVeg},
      {&Blocks::PALE_HANGING_MOSS,
       [](Block &, BlockBehaviours &beh) { beh.tick = &hangingMossTick; }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  if (!bindFromMap(kMap, block, b)) {
    if (block.isFlower())
      b.updateShape = &vegetationUpdateShape;
    else if (block.isSnowy())
      b.updateShape = &snowyUpdateShape;
  }
}

void bindPlantAndFloraRandomTick(Block &block, BlockBehaviours &b) {
  static constexpr BlockBehavioursBinderFn kBindMushroom =
      [](Block &, BlockBehaviours &beh) {
        beh.randomTick = &mushroomRandomTick;
      };
  static constexpr BlockBehavioursBinderFn kBindSapling =
      [](Block &, BlockBehaviours &beh) {
        beh.randomTick = &saplingRandomTick;
      };
  static constexpr BlockBehavioursBinderFn kBindSnowy =
      [](Block &, BlockBehaviours &beh) {
        beh.randomTick = &spreadingSnowyRandomTick;
      };
  static constexpr BlockBehavioursBinderFn kBindNylium =
      [](Block &, BlockBehaviours &beh) {
        beh.randomTick = &nyliumRandomTick;
      };
  static constexpr std::array<BlockBehavioursEntry, 15> kEntries{{
      {&Blocks::BROWN_MUSHROOM, kBindMushroom},
      {&Blocks::RED_MUSHROOM, kBindMushroom},
      {&Blocks::OAK_SAPLING, kBindSapling},
      {&Blocks::SPRUCE_SAPLING, kBindSapling},
      {&Blocks::BIRCH_SAPLING, kBindSapling},
      {&Blocks::JUNGLE_SAPLING, kBindSapling},
      {&Blocks::ACACIA_SAPLING, kBindSapling},
      {&Blocks::CHERRY_SAPLING, kBindSapling},
      {&Blocks::DARK_OAK_SAPLING, kBindSapling},
      {&Blocks::PALE_OAK_SAPLING, kBindSapling},
      {&Blocks::MANGROVE_PROPAGULE,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &mangrovePropaguleRandomTick;
       }},
      {&Blocks::GRASS_BLOCK, kBindSnowy},
      {&Blocks::MYCELIUM, kBindSnowy},
      {&Blocks::CRIMSON_NYLIUM, kBindNylium},
      {&Blocks::WARPED_NYLIUM, kBindNylium},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

void bindPlantAndFloraInteractions(Block &block,
                                   BlockInteractionBehaviours &i) {
  static constexpr BlockInteractionBinderFn kBindAzalea =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &azaleaIsValidBonemealTarget;
        ib.isBonemealSuccess = &azaleaIsBonemealSuccess;
        ib.performBonemeal = &azaleaBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindTallGrass =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &tallGrassIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &tallGrassBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindTallFlower =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &alwaysValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &tallFlowerBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindFlowerBed =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &alwaysValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &flowerBedBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindBush =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &bushSpreadIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &bushSpreadBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindMushroom =
      [](Block &, BlockInteractionBehaviours &ib) {
        // TODO(Batch 2)：performBonemeal 需放置 huge_mushroom Feature（WorldGenRegion 阻塞）。
        ib.isValidBonemealTarget = &mushroomIsValidBonemealTarget;
        ib.isBonemealSuccess = &mushroomIsBonemealSuccess;
      };
  static constexpr BlockInteractionBinderFn kBindFungus =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &netherFungusIsValidBonemealTarget;
        ib.isBonemealSuccess = &netherFungusIsBonemealSuccess;
      };
  static constexpr BlockInteractionBinderFn kBindAboveAir =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &aboveAirAndInsideBuildHeight;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
      };
  static constexpr BlockInteractionBinderFn kBindFeaturePlacer =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &featurePlacerIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
      };

  static constexpr std::array<BlockInteractionEntry, 30> kEntries{{
      {&Blocks::MANGROVE_PROPAGULE,
       [](Block &, BlockInteractionBehaviours &ib) {
         // `MangrovePropaguleBlock` 只覆写 `performBonemeal`，判定沿用 `SaplingBlock`。
         ib.isValidBonemealTarget = &saplingIsValidBonemealTarget;
         ib.isBonemealSuccess = &saplingIsBonemealSuccess;
         ib.performBonemeal = &mangrovePropaguleBonemeal;
       }},
      {&Blocks::AZALEA, kBindAzalea},
      {&Blocks::FLOWERING_AZALEA, kBindAzalea},
      {&Blocks::SHORT_GRASS, kBindTallGrass},
      {&Blocks::FERN, kBindTallGrass},
      {&Blocks::SUNFLOWER, kBindTallFlower},
      {&Blocks::LILAC, kBindTallFlower},
      {&Blocks::ROSE_BUSH, kBindTallFlower},
      {&Blocks::PEONY, kBindTallFlower},
      {&Blocks::PITCHER_PLANT, kBindTallFlower},
      {&Blocks::PINK_PETALS, kBindFlowerBed},
      {&Blocks::WILDFLOWERS, kBindFlowerBed},
      {&Blocks::BUSH, kBindBush},
      {&Blocks::FIREFLY_BUSH, kBindBush},
      {&Blocks::SHORT_DRY_GRASS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &shortDryGrassIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &shortDryGrassBonemeal;
       }},
      {&Blocks::TALL_DRY_GRASS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &tallDryGrassIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &tallDryGrassBonemeal;
       }},
      {&Blocks::ROOTED_DIRT,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &rootedDirtIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &rootedDirtBonemeal;
       }},
      {&Blocks::PALE_HANGING_MOSS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &hangingMossIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &hangingMossBonemeal;
       }},
      {&Blocks::NETHERRACK,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &netherrackIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &netherrackBonemeal;
       }},
      {&Blocks::RED_MUSHROOM, kBindMushroom},
      {&Blocks::BROWN_MUSHROOM, kBindMushroom},
      {&Blocks::CRIMSON_FUNGUS, kBindFungus},
      {&Blocks::WARPED_FUNGUS, kBindFungus},
      {&Blocks::CRIMSON_NYLIUM, kBindAboveAir},
      {&Blocks::WARPED_NYLIUM, kBindAboveAir},
      {&Blocks::GRASS_BLOCK,
       [](Block &b, BlockInteractionBehaviours &ib) {
         kBindAboveAir(b, ib);
         ib.getStateForPlacement = &neighborShapeInitGetStateForPlacement;
       }},
      {&Blocks::MYCELIUM,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &neighborShapeInitGetStateForPlacement;
       }},
      {&Blocks::PODZOL,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &neighborShapeInitGetStateForPlacement;
       }},
      {&Blocks::MOSS_BLOCK, kBindFeaturePlacer},
      {&Blocks::PALE_MOSS_BLOCK, kBindFeaturePlacer},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockInteractionEntry>(kEntries));
  if (!bindFromMap(kMap, block, i) && block.isSapling()) {
    i.isValidBonemealTarget = &saplingIsValidBonemealTarget;
    i.isBonemealSuccess = &saplingIsBonemealSuccess;
    i.performBonemeal = &saplingBonemeal;
  }
}

} // namespace detail
} // namespace redstone
