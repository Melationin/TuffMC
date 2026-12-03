// `CropBlock`、`BeetrootBlock`、`TorchflowerCropBlock`、`PitcherCropBlock`、
// `StemBlock`、`SweetBerryBushBlock`、`CocoaBlock`、`NetherWartBlock`、
// `FarmlandBlock`、`DirtPathBlock` 行为与随机刻实现。

#include "world/block/blocks/block_families_internal.hpp"

#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace tuff {
namespace {

// ---------------------------------------------------------------------------
// tick 回调
// ---------------------------------------------------------------------------
void farmlandTick(World &world, Pos pos, const BlockState &, Random &) {
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  const bool maintain =
      world.hasBlockTag(aboveState, "minecraft:maintains_farmland")
          .value_or(false);
  if (!blocksMotion(aboveState) || maintain)
    return;
  const BlockState newState = Blocks::DIRT.defaultState();
  world.setBlock(pos, newState, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(newState));
}

void dirtPathTick(World &world, Pos pos, const BlockState &, Random &) {
  const BlockState newState = Blocks::DIRT.defaultState();
  world.setBlock(pos, newState, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(newState));
}

// ---------------------------------------------------------------------------
// randomTick 回调
// ---------------------------------------------------------------------------
RandomTickResult cocoaRandomTick(RandomTickAccess &level, Pos pos,
                                 const BlockState &state, Random &random) {
  if (random.nextInt(5) != 0)
    return RandomTickResult::Applied;
  const int age = detail::parseIntView(state.getView("age"), 2);
  if (age < 2)
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 2);
  return RandomTickResult::Applied;
}

RandomTickResult sweetBerryBushRandomTick(RandomTickAccess &level, Pos pos,
                                          const BlockState &state,
                                          Random &random) {
  const int age = detail::parseIntView(state.getView("age"), 3);
  if (age >= 3 || random.nextInt(5) != 0)
    return RandomTickResult::Applied;
  const auto brightness =
      level.maxLocalRawBrightness(pos.relative(Direction::Up));
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness >= 9) {
    const BlockState grown = state.with("age", detail::intDigitView(age + 1));
    level.setBlock(pos, grown, 2);
    level.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(grown));
  }
  return RandomTickResult::Applied;
}

RandomTickResult netherWartRandomTick(RandomTickAccess &level, Pos pos,
                                      const BlockState &state, Random &random) {
  const int age = detail::parseIntView(state.getView("age"), 3);
  if (age < 3 && random.nextInt(10) == 0)
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 2);
  return RandomTickResult::Applied;
}

bool farmlandIsNearWater(RandomTickAccess &level, Pos pos) {
  for (int x = pos.x - 4; x <= pos.x + 4; ++x) {
    for (int y = pos.y; y <= pos.y + 1; ++y) {
      for (int z = pos.z - 4; z <= pos.z + 4; ++z) {
        const auto water = level.isWaterFluid({x, y, z});
        if (water && *water)
          return true;
      }
    }
  }
  return false;
}

RandomTickResult farmlandRandomTick(RandomTickAccess &level, Pos pos,
                                    const BlockState &state, Random &) {
  const int moisture = detail::parseIntView(state.getView("moisture"), 0);
  if (farmlandIsNearWater(level, pos)) {
    if (moisture < 7)
      level.setBlock(pos, state.with("moisture", "7"), 2);
    return RandomTickResult::Applied;
  }
  const auto raining = level.isRainingAt(pos.relative(Direction::Up));
  if (!raining)
    return RandomTickResult::Unsupported;
  if (*raining) {
    if (moisture < 7)
      level.setBlock(pos, state.with("moisture", "7"), 2);
    return RandomTickResult::Applied;
  }
  if (moisture > 0) {
    level.setBlock(pos, state.with("moisture", detail::intDigitView(moisture - 1)),
                   2);
  } else {
    const auto maintains = level.hasBlockTag(
        level.getBlock(pos.relative(Direction::Up)),
        "minecraft:maintains_farmland");
    if (!maintains || !*maintains) {
      const BlockState newState = Blocks::DIRT.defaultState();
      level.setBlockAndUpdate(pos, newState);
      level.gameEvent(GameEventId::BlockChange, pos,
                      GameEventContext::of(newState));
    }
  }
  return RandomTickResult::Applied;
}

float cropGrowthSpeed(RandomTickAccess &level, Pos pos, const Block &crop) {
  float speed = 1.0f;
  const Pos below = pos.relative(Direction::Down);
  for (int xx = -1; xx <= 1; ++xx) {
    for (int zz = -1; zz <= 1; ++zz) {
      float blockSpeed = 0.0f;
      const BlockState s =
          level.getBlock({below.x + xx, below.y, below.z + zz});
      const auto grows = level.hasBlockTag(s, "minecraft:grows_crops");
      if (grows && *grows) {
        blockSpeed = 1.0f;
        if (detail::parseIntView(s.getView("moisture"), 0) > 0)
          blockSpeed = 3.0f;
      }
      if (xx != 0 || zz != 0)
        blockSpeed /= 4.0f;
      speed += blockSpeed;
    }
  }
  const Pos north = pos.relative(Direction::North);
  const Pos south = pos.relative(Direction::South);
  const Pos west = pos.relative(Direction::West);
  const Pos east = pos.relative(Direction::East);
  const bool horiz =
      level.getBlock(west).is(crop) || level.getBlock(east).is(crop);
  const bool vert =
      level.getBlock(north).is(crop) || level.getBlock(south).is(crop);
  if (horiz && vert) {
    speed /= 2.0f;
  } else {
    const bool diag =
        level.getBlock(west.relative(Direction::North)).is(crop) ||
        level.getBlock(east.relative(Direction::North)).is(crop) ||
        level.getBlock(east.relative(Direction::South)).is(crop) ||
        level.getBlock(west.relative(Direction::South)).is(crop);
    if (diag)
      speed /= 2.0f;
  }
  return speed;
}

RandomTickResult cropRandomTick(RandomTickAccess &level, Pos pos,
                                const BlockState &state, Random &random,
                                int maxAge, bool threeTickMod,
                                const Block *torchflowerDone = nullptr) {
  if (threeTickMod && random.nextInt(3) == 0)
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(pos);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9)
    return RandomTickResult::Applied;
  const int age = detail::parseIntView(state.getView("age"), maxAge);
  if (age >= maxAge)
    return RandomTickResult::Applied;
  const float speed = cropGrowthSpeed(level, pos, state.block());
  if (random.nextInt(static_cast<int>(25.0f / speed) + 1) == 0) {
    const int nextAge = age + 1;
    const BlockState nextState =
        (torchflowerDone && nextAge == maxAge)
            ? torchflowerDone->defaultState()
            : state.with("age", detail::intDigitView(nextAge));
    level.setBlock(pos, nextState, 2);
  }
  return RandomTickResult::Applied;
}

RandomTickResult pitcherCropRandomTick(RandomTickAccess &level, Pos pos,
                                       const BlockState &state,
                                       Random &random) {
  const float speed = cropGrowthSpeed(level, pos, Blocks::PITCHER_CROP);
  if (random.nextInt(static_cast<int>(25.0f / speed) + 1) != 0)
    return RandomTickResult::Applied;
  const int age = detail::parseIntView(state.getView("age"), 4);
  if (age >= 4)
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(pos);
  if (!brightness)
    return RandomTickResult::Unsupported;
  const int updatedAge = std::min(age + 1, 4);
  const Pos above = pos.relative(Direction::Up);
  const BlockState aboveState = level.getBlock(above);
  const bool canGrow =
      *brightness >= 8 && level.isInsideBuildHeight(above.y) &&
      (updatedAge < 3 || aboveState.isAir() ||
       aboveState.is(Blocks::PITCHER_CROP));
  if (canGrow) {
    const BlockState newLower =
        state.with("age", detail::intDigitView(updatedAge));
    level.setBlock(pos, newLower, 2);
    if (updatedAge >= 3)
      level.setBlock(above, newLower.with("half", "upper"), 3);
  }
  return RandomTickResult::Applied;
}

RandomTickResult stemRandomTick(RandomTickAccess &level, Pos pos,
                                const BlockState &state, Random &random,
                                const Block &fruit, const Block &attachedStem,
                                std::string_view fruitSupportTag) {
  const auto brightness = level.maxLocalRawBrightness(pos);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9)
    return RandomTickResult::Applied;
  const float speed = cropGrowthSpeed(level, pos, state.block());
  if (random.nextInt(static_cast<int>(25.0f / speed) + 1) != 0)
    return RandomTickResult::Applied;
  const int age = detail::parseIntView(state.getView("age"), 0);
  if (age < 7) {
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 2);
    return RandomTickResult::Applied;
  }
  const Direction dir =
      detail::kHorizontalDirections[static_cast<std::size_t>(random.nextInt(4))];
  const Pos rel = pos.relative(dir);
  const BlockState below = level.getBlock(rel.relative(Direction::Down));
  const auto canSupport = level.hasBlockTag(below, fruitSupportTag);
  if (level.getBlock(rel).isAir() && canSupport && *canSupport) {
    level.setBlockAndUpdate(rel, fruit.defaultState());
    level.setBlockAndUpdate(
        pos, attachedStem.defaultState().with("facing", directionName(dir)));
  }
  return RandomTickResult::Applied;
}

// ---------------------------------------------------------------------------
// BonemealableBlock 回调
// ---------------------------------------------------------------------------
template <int MaxAge>
bool cropIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  return age >= 0 && age < MaxAge;
}

template <int MaxAge>
bool cropBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0 || age >= MaxAge)
    return false;
  const int bonus = MaxAge == 7 ? (2 + world.random.nextInt(4)) : 1;
  const int nextAge = std::min(MaxAge, age + bonus);
  world.setBlock(pos, state.with("age", std::to_string(nextAge)), 3);
  return true;
}

bool stemIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  return detail::parseIntProp(state, "age", -1) != 7;
}

// `StemBlock.performBonemeal`（`StemBlock.java:124-132`）：到达 7 时的即时
// `randomTick` 仍留 TODO（当前 `performBonemeal` 签名不含 `RandomTickAccess`）。
bool stemBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0 || age >= 7)
    return false;
  const int nextAge = std::min(7, age + 2 + world.random.nextInt(4));
  world.setBlock(pos, state.with("age", std::to_string(nextAge)), 2);
  return true;
}

bool sweetBerryBushIsValidBonemealTarget(const World &world, Pos pos,
                                         const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  return age >= 0 && age < 3 &&
         world.getBlock(pos.relative(Direction::Up)).isAir() &&
         detail::isInsideWorldY(world, pos.y + 1);
}

bool sweetBerryBushBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0)
    return false;
  world.setBlock(pos, state.with("age", std::to_string(std::min(3, age + 1))),
                 2);
  return true;
}

bool cocoaIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  return age >= 0 && age < 2;
}

bool cocoaBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0)
    return false;
  world.setBlock(pos, state.with("age", std::to_string(age + 1)), 2);
  return true;
}

// 对应 `SweetBerryBushBlock.useItemOn` + `useWithoutItem`（`SweetBerryBushBlock.java:100-128`）：
// 当 `age < 3` 且手持骨粉时让位给物品使用（`PASS` -> 返回 `false`）；否则在 `age > 1`
// 时从 `minecraft:harvest/sweet_berry_bush` 掉落甜浆果，播放采摘音效，重置 `age = 1` 并派发 `BlockChange`。
bool sweetBerryBushUseWithoutItem(World &world, Pos pos, const BlockState &state,
                                  const BlockUseContext &ctx) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0)
    return false;
  if (age < 3 && ctx.heldItem && !ctx.heldItem->empty() &&
      ctx.heldItem->is(Items::BONE_MEAL)) {
    return false;
  }
  if (age <= 1)
    return false;
  if (const LootTable *table =
          world.lootTables().find("minecraft:harvest/sweet_berry_bush")) {
    LootParams params;
    params.world = &world;
    params.origin = Vec3{static_cast<double>(pos.x) + 0.5,
                         static_cast<double>(pos.y) + 0.5,
                         static_cast<double>(pos.z) + 0.5};
    params.blockState = state;
    params.thisEntity = ctx.sourceEntity;
    for (const ItemStack &drop : table->getRandomItems(params)) {
      if (!drop.empty())
        world.spawnItem(pos, drop);
    }
  }
  world.playSound("minecraft:block.sweet_berry_bush.pick_berries",
                  SoundSource::Blocks, pos, 1.0f,
                  0.8f + world.random.nextFloat() * 0.4f);
  const BlockState harvested = state.with("age", "1");
  world.setBlock(pos, harvested, 2);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, harvested));
  return true;
}

} // namespace

namespace detail {

void bindCropAndStemBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr std::array<BlockBehavioursEntry, 2> kEntries{{
      {&Blocks::FARMLAND,
       [](Block &, BlockBehaviours &beh) { beh.tick = &farmlandTick; }},
      {&Blocks::DIRT_PATH,
       [](Block &, BlockBehaviours &beh) { beh.tick = &dirtPathTick; }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

void bindCropAndStemRandomTick(Block &block, BlockBehaviours &b) {
  static constexpr std::array<BlockBehavioursEntry, 12> kEntries{{
      {&Blocks::COCOA,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &cocoaRandomTick;
       }},
      {&Blocks::SWEET_BERRY_BUSH,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &sweetBerryBushRandomTick;
       }},
      {&Blocks::NETHER_WART,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &netherWartRandomTick;
       }},
      {&Blocks::FARMLAND,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &farmlandRandomTick;
       }},
      {&Blocks::WHEAT,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 7, false);
         };
       }},
      {&Blocks::CARROTS,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 7, false);
         };
       }},
      {&Blocks::POTATOES,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 7, false);
         };
       }},
      {&Blocks::BEETROOTS,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 3, true);
         };
       }},
      {&Blocks::TORCHFLOWER_CROP,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 2, true, &Blocks::TORCHFLOWER);
         };
       }},
      {&Blocks::PITCHER_CROP,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &pitcherCropRandomTick;
       }},
      {&Blocks::MELON_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return stemRandomTick(l, p, s, r, Blocks::MELON,
                                 Blocks::ATTACHED_MELON_STEM,
                                 "minecraft:supports_melon_stem_fruit");
         };
       }},
      {&Blocks::PUMPKIN_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return stemRandomTick(l, p, s, r, Blocks::PUMPKIN,
                                 Blocks::ATTACHED_PUMPKIN_STEM,
                                 "minecraft:supports_pumpkin_stem_fruit");
         };
       }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

void bindCropAndStemInteractions(Block &block, BlockInteractionBehaviours &i) {
  static constexpr BlockInteractionBinderFn kBindCrop7 =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &cropIsValidBonemealTarget<7>;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &cropBonemeal<7>;
      };
  static constexpr BlockInteractionBinderFn kBindStem =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &stemIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &stemBonemeal;
      };
  static constexpr std::array<BlockInteractionEntry, 8> kEntries{{
      {&Blocks::WHEAT, kBindCrop7},
      {&Blocks::CARROTS, kBindCrop7},
      {&Blocks::POTATOES, kBindCrop7},
      {&Blocks::BEETROOTS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &cropIsValidBonemealTarget<3>;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &cropBonemeal<3>;
       }},
      {&Blocks::PUMPKIN_STEM, kBindStem},
      {&Blocks::MELON_STEM, kBindStem},
      {&Blocks::SWEET_BERRY_BUSH,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &sweetBerryBushUseWithoutItem;
         ib.isValidBonemealTarget = &sweetBerryBushIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &sweetBerryBushBonemeal;
       }},
      {&Blocks::COCOA,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &cocoaIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &cocoaBonemeal;
       }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockInteractionEntry>(kEntries));
  (void)bindFromMap(kMap, block, i);
}

} // namespace detail
} // namespace tuff
