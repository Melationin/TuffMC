// 装饰、家居与功能方块家族：`WeatheringCopperDoor`（下半格同步氧化）、`Candle`、
// `Cake`、`CandleCake`、`Banner`、`WallBanner`、`ConcretePowder`、`Skull`、`WallSkull`、
// `Lantern`、`Torch`、`WallTorch`、`Ladder` 及床弹跳实体行为。

#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace tuff {
namespace {

constexpr std::array<Direction, 6> kJavaDirectionValues = {
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East,
};

constexpr std::array<std::string_view, 16> kRotation16Views = {
    "0", "1", "2",  "3",  "4",  "5",  "6",  "7",
    "8", "9", "10", "11", "12", "13", "14", "15",
};

std::string_view segmentedAngle16View(float degrees) noexcept {
  // Match Java RotationSegment.convertToSegment / Math.round(deg * 16 / 360) & 15.
  const int seg =
      static_cast<int>(std::floor(degrees * (16.0f / 360.0f) + 0.5f)) & 15;
  return kRotation16Views[static_cast<std::size_t>(seg)];
}

bool canSupportCenter(World &world, Pos supportPos, Direction face) {
  const BlockState support = world.getBlock(supportPos);
  return !world.hasBlockTag(support, "minecraft:unstable_bottom_center")
              .value_or(false) &&
         faceSturdy(world, supportPos, support, face, SupportType::Center);
}

template <class EntryT>
using BlockLookupMap = phmap::flat_hash_map<const Block *, const EntryT *>;

template <class EntryT>
BlockLookupMap<EntryT>
buildLookupByBlock(std::span<const EntryT> entries,
                   const Block *(*keyFn)(const EntryT &)) {
  BlockLookupMap<EntryT> map;
  map.reserve(entries.size());
  for (const auto &entry : entries)
    map.emplace(keyFn(entry), &entry);
  return map;
}

// ---- WeatheringCopperDoorBlock ----
struct CopperWeatheringEntry {
  const Block *block = nullptr;
  int age = 0;
  const Block *next = nullptr;
};

constexpr std::array<CopperWeatheringEntry, 60> kCopperWeatheringEntries = {{
    {&Blocks::COPPER_BLOCK, 0, &Blocks::EXPOSED_COPPER},
    {&Blocks::EXPOSED_COPPER, 1, &Blocks::WEATHERED_COPPER},
    {&Blocks::WEATHERED_COPPER, 2, &Blocks::OXIDIZED_COPPER},
    {&Blocks::OXIDIZED_COPPER, 3, nullptr},
    {&Blocks::CUT_COPPER, 0, &Blocks::EXPOSED_CUT_COPPER},
    {&Blocks::EXPOSED_CUT_COPPER, 1, &Blocks::WEATHERED_CUT_COPPER},
    {&Blocks::WEATHERED_CUT_COPPER, 2, &Blocks::OXIDIZED_CUT_COPPER},
    {&Blocks::OXIDIZED_CUT_COPPER, 3, nullptr},
    {&Blocks::CHISELED_COPPER, 0, &Blocks::EXPOSED_CHISELED_COPPER},
    {&Blocks::EXPOSED_CHISELED_COPPER, 1, &Blocks::WEATHERED_CHISELED_COPPER},
    {&Blocks::WEATHERED_CHISELED_COPPER, 2, &Blocks::OXIDIZED_CHISELED_COPPER},
    {&Blocks::OXIDIZED_CHISELED_COPPER, 3, nullptr},
    {&Blocks::CUT_COPPER_SLAB, 0, &Blocks::EXPOSED_CUT_COPPER_SLAB},
    {&Blocks::EXPOSED_CUT_COPPER_SLAB, 1, &Blocks::WEATHERED_CUT_COPPER_SLAB},
    {&Blocks::WEATHERED_CUT_COPPER_SLAB, 2, &Blocks::OXIDIZED_CUT_COPPER_SLAB},
    {&Blocks::OXIDIZED_CUT_COPPER_SLAB, 3, nullptr},
    {&Blocks::CUT_COPPER_STAIRS, 0, &Blocks::EXPOSED_CUT_COPPER_STAIRS},
    {&Blocks::EXPOSED_CUT_COPPER_STAIRS, 1,
     &Blocks::WEATHERED_CUT_COPPER_STAIRS},
    {&Blocks::WEATHERED_CUT_COPPER_STAIRS, 2,
     &Blocks::OXIDIZED_CUT_COPPER_STAIRS},
    {&Blocks::OXIDIZED_CUT_COPPER_STAIRS, 3, nullptr},
    {&Blocks::COPPER_DOOR, 0, &Blocks::EXPOSED_COPPER_DOOR},
    {&Blocks::EXPOSED_COPPER_DOOR, 1, &Blocks::WEATHERED_COPPER_DOOR},
    {&Blocks::WEATHERED_COPPER_DOOR, 2, &Blocks::OXIDIZED_COPPER_DOOR},
    {&Blocks::OXIDIZED_COPPER_DOOR, 3, nullptr},
    {&Blocks::COPPER_TRAPDOOR, 0, &Blocks::EXPOSED_COPPER_TRAPDOOR},
    {&Blocks::EXPOSED_COPPER_TRAPDOOR, 1, &Blocks::WEATHERED_COPPER_TRAPDOOR},
    {&Blocks::WEATHERED_COPPER_TRAPDOOR, 2, &Blocks::OXIDIZED_COPPER_TRAPDOOR},
    {&Blocks::OXIDIZED_COPPER_TRAPDOOR, 3, nullptr},
    {&Blocks::COPPER_BARS, 0, &Blocks::EXPOSED_COPPER_BARS},
    {&Blocks::EXPOSED_COPPER_BARS, 1, &Blocks::WEATHERED_COPPER_BARS},
    {&Blocks::WEATHERED_COPPER_BARS, 2, &Blocks::OXIDIZED_COPPER_BARS},
    {&Blocks::OXIDIZED_COPPER_BARS, 3, nullptr},
    {&Blocks::COPPER_GRATE, 0, &Blocks::EXPOSED_COPPER_GRATE},
    {&Blocks::EXPOSED_COPPER_GRATE, 1, &Blocks::WEATHERED_COPPER_GRATE},
    {&Blocks::WEATHERED_COPPER_GRATE, 2, &Blocks::OXIDIZED_COPPER_GRATE},
    {&Blocks::OXIDIZED_COPPER_GRATE, 3, nullptr},
    {&Blocks::COPPER_BULB, 0, &Blocks::EXPOSED_COPPER_BULB},
    {&Blocks::EXPOSED_COPPER_BULB, 1, &Blocks::WEATHERED_COPPER_BULB},
    {&Blocks::WEATHERED_COPPER_BULB, 2, &Blocks::OXIDIZED_COPPER_BULB},
    {&Blocks::OXIDIZED_COPPER_BULB, 3, nullptr},
    {&Blocks::COPPER_LANTERN, 0, &Blocks::EXPOSED_COPPER_LANTERN},
    {&Blocks::EXPOSED_COPPER_LANTERN, 1, &Blocks::WEATHERED_COPPER_LANTERN},
    {&Blocks::WEATHERED_COPPER_LANTERN, 2, &Blocks::OXIDIZED_COPPER_LANTERN},
    {&Blocks::OXIDIZED_COPPER_LANTERN, 3, nullptr},
    {&Blocks::COPPER_CHEST, 0, &Blocks::EXPOSED_COPPER_CHEST},
    {&Blocks::EXPOSED_COPPER_CHEST, 1, &Blocks::WEATHERED_COPPER_CHEST},
    {&Blocks::WEATHERED_COPPER_CHEST, 2, &Blocks::OXIDIZED_COPPER_CHEST},
    {&Blocks::OXIDIZED_COPPER_CHEST, 3, nullptr},
    {&Blocks::COPPER_GOLEM_STATUE, 0, &Blocks::EXPOSED_COPPER_GOLEM_STATUE},
    {&Blocks::EXPOSED_COPPER_GOLEM_STATUE, 1,
     &Blocks::WEATHERED_COPPER_GOLEM_STATUE},
    {&Blocks::WEATHERED_COPPER_GOLEM_STATUE, 2,
     &Blocks::OXIDIZED_COPPER_GOLEM_STATUE},
    {&Blocks::OXIDIZED_COPPER_GOLEM_STATUE, 3, nullptr},
    {&Blocks::LIGHTNING_ROD, 0, &Blocks::EXPOSED_LIGHTNING_ROD},
    {&Blocks::EXPOSED_LIGHTNING_ROD, 1, &Blocks::WEATHERED_LIGHTNING_ROD},
    {&Blocks::WEATHERED_LIGHTNING_ROD, 2, &Blocks::OXIDIZED_LIGHTNING_ROD},
    {&Blocks::OXIDIZED_LIGHTNING_ROD, 3, nullptr},
    {&Blocks::COPPER_CHAIN, 0, &Blocks::EXPOSED_COPPER_CHAIN},
    {&Blocks::EXPOSED_COPPER_CHAIN, 1, &Blocks::WEATHERED_COPPER_CHAIN},
    {&Blocks::WEATHERED_COPPER_CHAIN, 2, &Blocks::OXIDIZED_COPPER_CHAIN},
    {&Blocks::OXIDIZED_COPPER_CHAIN, 3, nullptr},
}};

const CopperWeatheringEntry *findCopperWeathering(const Block &block) {
  static const auto kMap = buildLookupByBlock<CopperWeatheringEntry>(
      std::span<const CopperWeatheringEntry>(kCopperWeatheringEntries),
      [](const CopperWeatheringEntry &e) { return e.block; });
  const auto it = kMap.find(&block);
  return it != kMap.end() ? it->second : nullptr;
}

BlockState copyStateProperties(const Block &targetBlock,
                               const BlockState &from) {
  BlockState out = targetBlock.defaultState();
  for (const auto &prop : from.block().stateDefinition().properties()) {
    if (out.hasProperty(prop.name()))
      out = out.with(prop.name(), from.getView(prop.name()));
  }
  return out;
}

RandomTickResult copperDoorRandomTick(RandomTickAccess &level, Pos pos,
                                      const BlockState &state, Random &random) {
  if (state.getView("half", "lower") != "lower")
    return RandomTickResult::Applied;

  const CopperWeatheringEntry *own = findCopperWeathering(state.block());
  if (!own || !own->next)
    return RandomTickResult::Applied;
  if (random.nextFloat() >= 0.05688889f)
    return RandomTickResult::Applied;

  int sameAgeCount = 0;
  int olderCount = 0;
  for (int dy = -4; dy <= 4; ++dy) {
    const int remY = 4 - (dy < 0 ? -dy : dy);
    for (int dz = -remY; dz <= remY; ++dz) {
      const int remZ = remY - (dz < 0 ? -dz : dz);
      for (int dx = -remZ; dx <= remZ; ++dx) {
        if (dx == 0 && dy == 0 && dz == 0)
          continue;
        const BlockState neighbor =
            level.getBlock(Pos{pos.x + dx, pos.y + dy, pos.z + dz});
        const CopperWeatheringEntry *neighborEntry =
            findCopperWeathering(neighbor.block());
        if (!neighborEntry)
          continue;
        if (neighborEntry->age < own->age)
          return RandomTickResult::Applied;
        if (neighborEntry->age > own->age)
          ++olderCount;
        else
          ++sameAgeCount;
      }
    }
  }

  const float ratio = static_cast<float>(olderCount + 1) /
                      static_cast<float>(olderCount + sameAgeCount + 1);
  const float modifier = (own->age == 0) ? 0.75f : 1.0f;
  if (random.nextFloat() < ratio * ratio * modifier)
    level.setBlockAndUpdate(pos, copyStateProperties(*own->next, state));
  return RandomTickResult::Applied;
}

// ---- Candle, Cake, CandleCake ----
struct CandleEntry {
  const Block *candle = nullptr;
  const Item *candleItem = nullptr;
  const Block *candleCake = nullptr;
};

constexpr std::array<CandleEntry, 17> kCandleEntries = {{
    {&Blocks::CANDLE, &Items::CANDLE, &Blocks::CANDLE_CAKE},
    {&Blocks::WHITE_CANDLE, &Items::WHITE_CANDLE, &Blocks::WHITE_CANDLE_CAKE},
    {&Blocks::ORANGE_CANDLE, &Items::ORANGE_CANDLE,
     &Blocks::ORANGE_CANDLE_CAKE},
    {&Blocks::MAGENTA_CANDLE, &Items::MAGENTA_CANDLE,
     &Blocks::MAGENTA_CANDLE_CAKE},
    {&Blocks::LIGHT_BLUE_CANDLE, &Items::LIGHT_BLUE_CANDLE,
     &Blocks::LIGHT_BLUE_CANDLE_CAKE},
    {&Blocks::YELLOW_CANDLE, &Items::YELLOW_CANDLE,
     &Blocks::YELLOW_CANDLE_CAKE},
    {&Blocks::LIME_CANDLE, &Items::LIME_CANDLE, &Blocks::LIME_CANDLE_CAKE},
    {&Blocks::PINK_CANDLE, &Items::PINK_CANDLE, &Blocks::PINK_CANDLE_CAKE},
    {&Blocks::GRAY_CANDLE, &Items::GRAY_CANDLE, &Blocks::GRAY_CANDLE_CAKE},
    {&Blocks::LIGHT_GRAY_CANDLE, &Items::LIGHT_GRAY_CANDLE,
     &Blocks::LIGHT_GRAY_CANDLE_CAKE},
    {&Blocks::CYAN_CANDLE, &Items::CYAN_CANDLE, &Blocks::CYAN_CANDLE_CAKE},
    {&Blocks::PURPLE_CANDLE, &Items::PURPLE_CANDLE,
     &Blocks::PURPLE_CANDLE_CAKE},
    {&Blocks::BLUE_CANDLE, &Items::BLUE_CANDLE, &Blocks::BLUE_CANDLE_CAKE},
    {&Blocks::BROWN_CANDLE, &Items::BROWN_CANDLE, &Blocks::BROWN_CANDLE_CAKE},
    {&Blocks::GREEN_CANDLE, &Items::GREEN_CANDLE, &Blocks::GREEN_CANDLE_CAKE},
    {&Blocks::RED_CANDLE, &Items::RED_CANDLE, &Blocks::RED_CANDLE_CAKE},
    {&Blocks::BLACK_CANDLE, &Items::BLACK_CANDLE, &Blocks::BLACK_CANDLE_CAKE},
}};

const CandleEntry *findCandleByItem(const Item *item) {
  if (!item)
    return nullptr;
  static const auto kByItem = [] {
    phmap::flat_hash_map<const Item *, const CandleEntry *> map;
    map.reserve(kCandleEntries.size());
    for (const auto &entry : kCandleEntries)
      map.emplace(entry.candleItem, &entry);
    return map;
  }();
  const auto it = kByItem.find(item);
  return it != kByItem.end() ? it->second : nullptr;
}

void extinguishCandleState(World &world, Pos pos, const BlockState &state,
                           Entity *sourceEntity) {
  world.setBlock(pos, state.with("lit", "false"), 11);
  world.playSound("minecraft:block.candle.extinguish", SoundSource::Blocks, pos,
                  1.0f, 1.0f);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(sourceEntity));
}

bool tryDirectCandleIgnite(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->empty())
    return false;
  const bool isFlint = ctx.heldItem->is(Items::FLINT_AND_STEEL);
  const bool isFireCharge = ctx.heldItem->is(Items::FIRE_CHARGE);
  if (!isFlint && !isFireCharge)
    return false;
  // Session interaction provides setHotbarSlot so Item::useOn handles tool
  // durability/Unbreaking and item consumption via flameUseOn.
  if (ctx.setHotbarSlot)
    return false;
  if (litOf(state) ||
      (state.block().isWaterloggedHost() && waterloggedOf(state))) {
    return false;
  }
  world.setBlock(pos, state.with("lit", "true"), 11);
  world.playSound(isFlint ? "minecraft:item.flintandsteel.use"
                          : "minecraft:item.firecharge.use",
                  SoundSource::Blocks, pos, 1.0f, 1.0f);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity));
  if (isFireCharge && ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

bool candleCanBeReplaced(const BlockState &state,
                         const BlockPlaceContext &ctx) {
  return !ctx.sneaking && ctx.heldItem != nullptr &&
         !ctx.heldItem->empty() &&
         ctx.heldItem->id() == state.block().name() &&
         detail::parseIntProp(state, "candles", 1) < 4;
}

std::optional<BlockState>
candleGetStateForPlacement(World &world, const Block &block,
                           const BlockPlaceContext &ctx) {
  const BlockState existing = world.getBlock(ctx.targetPos);
  if (existing.is(block)) {
    const int count = detail::parseIntProp(existing, "candles", 1);
    const int next = count < 4 ? count + 1 : 1;
    return existing.with("candles", detail::intDigitView(next));
  }
  const bool wet = fluidStateOf(existing).is(Fluids::water());
  return block.defaultState().with("waterlogged", wet ? "true" : "false");
}

bool candleCanSurvive(World &world, Pos pos, const BlockState &) {
  return canSupportCenter(world, pos.relative(Direction::Down), Direction::Up);
}

BlockState candleUpdateShape(World &world, Pos pos, const BlockState &state,
                             Direction, Pos, const BlockState &) {
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, Fluids::water(), 5);
  return state;
}

bool candleUseItemOn(World &world, Pos pos, const BlockState &state,
                     const BlockUseContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->empty()) {
    if (auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity);
        player && !player->mayBuild) {
      return false;
    }
    if (litOf(state)) {
      extinguishCandleState(world, pos, state, ctx.sourceEntity);
      return true;
    }
    return false;
  }
  return tryDirectCandleIgnite(world, pos, state, ctx);
}

bool candleUseWithoutItem(World &world, Pos pos, const BlockState &state,
                          const BlockUseContext &ctx) {
  if (ctx.heldItem && !ctx.heldItem->empty())
    return false;
  if (auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity);
      player && !player->mayBuild) {
    return false;
  }
  if (litOf(state)) {
    extinguishCandleState(world, pos, state, ctx.sourceEntity);
    return true;
  }
  return false;
}

bool cakeEat(World &world, Pos pos, const BlockState &state,
             const BlockUseContext &ctx) {
  if (auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity)) {
    if (!player->creative && !player->foodData.needsFood())
      return false;
    // CakeBlock: foodData.eat(2, 0.1F) -> nutrition=2, saturation=2*0.1*2=0.4f.
    player->foodData.add(2, 0.4f);
  }
  const int bites = detail::parseIntProp(state, "bites", 0);
  world.gameEvent(GameEventId::Eat, pos, GameEventContext::of(ctx.sourceEntity));
  if (bites < 6) {
    world.setBlock(pos, state.with("bites", detail::intDigitView(bites + 1)),
                   3);
  } else {
    world.removeBlock(pos, false);
    world.gameEvent(GameEventId::BlockDestroy, pos,
                    GameEventContext::of(ctx.sourceEntity));
  }
  return true;
}

bool cakeCanSurvive(World &world, Pos pos, const BlockState &) {
  return blocksMotion(world.getBlock(pos.relative(Direction::Down)));
}

BlockState cakeUpdateShape(World &world, Pos pos, const BlockState &state,
                           Direction dir, Pos, const BlockState &) {
  if (dir == Direction::Down && !cakeCanSurvive(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

bool cakeUseItemOn(World &world, Pos pos, const BlockState &state,
                   const BlockUseContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->empty() ||
      detail::parseIntProp(state, "bites", 0) != 0) {
    return false;
  }
  const CandleEntry *entry = findCandleByItem(ctx.heldItem->item());
  if (!entry)
    return false;
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  world.playSound("minecraft:block.cake.add_candle", SoundSource::Blocks, pos,
                  1.0f, 1.0f);
  world.setBlock(pos, entry->candleCake->defaultState(), 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity));
  return true;
}

bool cakeUseWithoutItem(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  return cakeEat(world, pos, state, ctx);
}

bool candleCakeCanSurvive(World &world, Pos pos, const BlockState &) {
  return blocksMotion(world.getBlock(pos.relative(Direction::Down)));
}

BlockState candleCakeUpdateShape(World &world, Pos pos, const BlockState &state,
                                 Direction dir, Pos, const BlockState &) {
  if (dir == Direction::Down && !candleCakeCanSurvive(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

bool candleCakeUseItemOn(World &world, Pos pos, const BlockState &state,
                         const BlockUseContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->empty()) {
    if (ctx.hitY > 0.5 && litOf(state)) {
      extinguishCandleState(world, pos, state, ctx.sourceEntity);
      return true;
    }
    return false;
  }
  return tryDirectCandleIgnite(world, pos, state, ctx);
}

bool candleCakeUseWithoutItem(World &world, Pos pos, const BlockState &state,
                              const BlockUseContext &ctx) {
  if (ctx.heldItem && !ctx.heldItem->empty() &&
      (ctx.heldItem->is(Items::FLINT_AND_STEEL) ||
       ctx.heldItem->is(Items::FIRE_CHARGE))) {
    return false;
  }
  if (cakeEat(world, pos, Blocks::CAKE.defaultState(), ctx)) {
    world.dropBlockLoot(pos, state);
    return true;
  }
  return false;
}

// ---- BannerBlock & WallBannerBlock ----
struct StandingWallPair {
  const Block *standing = nullptr;
  const Block *wall = nullptr;
};

constexpr std::array<StandingWallPair, 16> kBannerPairs = {{
    {&Blocks::WHITE_BANNER, &Blocks::WHITE_WALL_BANNER},
    {&Blocks::ORANGE_BANNER, &Blocks::ORANGE_WALL_BANNER},
    {&Blocks::MAGENTA_BANNER, &Blocks::MAGENTA_WALL_BANNER},
    {&Blocks::LIGHT_BLUE_BANNER, &Blocks::LIGHT_BLUE_WALL_BANNER},
    {&Blocks::YELLOW_BANNER, &Blocks::YELLOW_WALL_BANNER},
    {&Blocks::LIME_BANNER, &Blocks::LIME_WALL_BANNER},
    {&Blocks::PINK_BANNER, &Blocks::PINK_WALL_BANNER},
    {&Blocks::GRAY_BANNER, &Blocks::GRAY_WALL_BANNER},
    {&Blocks::LIGHT_GRAY_BANNER, &Blocks::LIGHT_GRAY_WALL_BANNER},
    {&Blocks::CYAN_BANNER, &Blocks::CYAN_WALL_BANNER},
    {&Blocks::PURPLE_BANNER, &Blocks::PURPLE_WALL_BANNER},
    {&Blocks::BLUE_BANNER, &Blocks::BLUE_WALL_BANNER},
    {&Blocks::BROWN_BANNER, &Blocks::BROWN_WALL_BANNER},
    {&Blocks::GREEN_BANNER, &Blocks::GREEN_WALL_BANNER},
    {&Blocks::RED_BANNER, &Blocks::RED_WALL_BANNER},
    {&Blocks::BLACK_BANNER, &Blocks::BLACK_WALL_BANNER},
}};

const StandingWallPair *findBannerByStanding(const Block &block) {
  static const auto kMap = buildLookupByBlock<StandingWallPair>(
      std::span<const StandingWallPair>(kBannerPairs),
      [](const StandingWallPair &e) { return e.standing; });
  const auto it = kMap.find(&block);
  return it != kMap.end() ? it->second : nullptr;
}

bool bannerCanSurvive(World &world, Pos pos, const BlockState &) {
  return blocksMotion(world.getBlock(pos.relative(Direction::Down)));
}

BlockState bannerUpdateShape(World &world, Pos pos, const BlockState &state,
                             Direction dir, Pos, const BlockState &) {
  if (dir == Direction::Down && !bannerCanSurvive(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

bool wallBannerCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction facing = directionOf(state, Direction::North);
  return blocksMotion(world.getBlock(pos.relative(opposite(facing))));
}

BlockState wallBannerUpdateShape(World &world, Pos pos, const BlockState &state,
                                 Direction dir, Pos, const BlockState &) {
  const Direction facing = directionOf(state, Direction::North);
  if (dir == opposite(facing) && !wallBannerCanSurvive(world, pos, state)) {
    return Blocks::AIR.defaultState();
  }
  return state;
}

std::optional<BlockState>
wallBannerGetStateForPlacement(World &world, const Block &block,
                               const BlockPlaceContext &ctx) {
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (!tuff::isHorizontalDirection(d))
      continue;
    const BlockState candidate =
        block.defaultState().with("facing", directionName(opposite(d)));
    if (wallBannerCanSurvive(world, ctx.targetPos, candidate))
      return candidate;
  }
  return std::nullopt;
}

std::optional<BlockState>
standingBannerGetStateForPlacement(World &world, const Block &block,
                                   const BlockPlaceContext &ctx) {
  const StandingWallPair *pair = findBannerByStanding(block);
  const std::optional<BlockState> wallState =
      pair ? wallBannerGetStateForPlacement(world, *pair->wall, ctx)
           : std::nullopt;
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Up)
      continue;
    if (d == Direction::Down) {
      const BlockState standing = block.defaultState().with(
          "rotation", segmentedAngle16View(ctx.playerYaw + 180.0f));
      if (bannerCanSurvive(world, ctx.targetPos, standing))
        return standing;
    } else if (wallState.has_value()) {
      return wallState;
    }
  }
  return std::nullopt;
}

// ---- ConcretePowderBlock ----
struct ConcretePowderPair {
  const Block *powder = nullptr;
  const Block *concrete = nullptr;
};

constexpr std::array<ConcretePowderPair, 16> kConcretePowderPairs = {{
    {&Blocks::WHITE_CONCRETE_POWDER, &Blocks::WHITE_CONCRETE},
    {&Blocks::ORANGE_CONCRETE_POWDER, &Blocks::ORANGE_CONCRETE},
    {&Blocks::MAGENTA_CONCRETE_POWDER, &Blocks::MAGENTA_CONCRETE},
    {&Blocks::LIGHT_BLUE_CONCRETE_POWDER, &Blocks::LIGHT_BLUE_CONCRETE},
    {&Blocks::YELLOW_CONCRETE_POWDER, &Blocks::YELLOW_CONCRETE},
    {&Blocks::LIME_CONCRETE_POWDER, &Blocks::LIME_CONCRETE},
    {&Blocks::PINK_CONCRETE_POWDER, &Blocks::PINK_CONCRETE},
    {&Blocks::GRAY_CONCRETE_POWDER, &Blocks::GRAY_CONCRETE},
    {&Blocks::LIGHT_GRAY_CONCRETE_POWDER, &Blocks::LIGHT_GRAY_CONCRETE},
    {&Blocks::CYAN_CONCRETE_POWDER, &Blocks::CYAN_CONCRETE},
    {&Blocks::PURPLE_CONCRETE_POWDER, &Blocks::PURPLE_CONCRETE},
    {&Blocks::BLUE_CONCRETE_POWDER, &Blocks::BLUE_CONCRETE},
    {&Blocks::BROWN_CONCRETE_POWDER, &Blocks::BROWN_CONCRETE},
    {&Blocks::GREEN_CONCRETE_POWDER, &Blocks::GREEN_CONCRETE},
    {&Blocks::RED_CONCRETE_POWDER, &Blocks::RED_CONCRETE},
    {&Blocks::BLACK_CONCRETE_POWDER, &Blocks::BLACK_CONCRETE},
}};

const Block *findConcreteForPowder(const Block &powder) {
  static const auto kMap = buildLookupByBlock<ConcretePowderPair>(
      std::span<const ConcretePowderPair>(kConcretePowderPairs),
      [](const ConcretePowderPair &e) { return e.powder; });
  const auto it = kMap.find(&powder);
  return it != kMap.end() ? it->second->concrete : nullptr;
}

bool canSolidifyFluid(const BlockState &state) {
  return fluidHasTag(fluidStateOf(state).getType(), FluidTag::Water);
}

bool concreteTouchesLiquid(World &world, Pos pos) {
  Pos testPos = pos;
  for (Direction direction : kJavaDirectionValues) {
    BlockState blockState = world.getBlock(testPos);
    if (direction != Direction::Down || canSolidifyFluid(blockState)) {
      testPos = pos.relative(direction);
      blockState = world.getBlock(testPos);
      if (canSolidifyFluid(blockState) &&
          !faceSturdy(world, testPos, blockState, opposite(direction))) {
        return true;
      }
    }
  }
  return false;
}

std::optional<BlockState>
concretePowderGetStateForPlacement(World &world, const Block &block,
                                   const BlockPlaceContext &ctx) {
  const BlockState replaced = world.getBlock(ctx.targetPos);
  if (canSolidifyFluid(replaced) || concreteTouchesLiquid(world, ctx.targetPos)) {
    if (const Block *concrete = findConcreteForPowder(block))
      return concrete->defaultState();
  }
  return block.defaultState();
}

BlockState concretePowderUpdateShape(World &world, Pos pos,
                                     const BlockState &state, Direction dir,
                                     Pos neighborPos,
                                     const BlockState &neighborState) {
  if (concreteTouchesLiquid(world, pos)) {
    if (const Block *concrete = findConcreteForPowder(state.block()))
      return concrete->defaultState();
  }
  return detail::fallingBlockUpdateShape(world, pos, state, dir, neighborPos,
                                         neighborState);
}

// ---- SkullBlock & WallSkullBlock ----
constexpr std::array<StandingWallPair, 7> kSkullPairs = {{
    {&Blocks::SKELETON_SKULL, &Blocks::SKELETON_WALL_SKULL},
    {&Blocks::WITHER_SKELETON_SKULL, &Blocks::WITHER_SKELETON_WALL_SKULL},
    {&Blocks::PLAYER_HEAD, &Blocks::PLAYER_WALL_HEAD},
    {&Blocks::ZOMBIE_HEAD, &Blocks::ZOMBIE_WALL_HEAD},
    {&Blocks::CREEPER_HEAD, &Blocks::CREEPER_WALL_HEAD},
    {&Blocks::DRAGON_HEAD, &Blocks::DRAGON_WALL_HEAD},
    {&Blocks::PIGLIN_HEAD, &Blocks::PIGLIN_WALL_HEAD},
}};

const StandingWallPair *findSkullByStanding(const Block &block) {
  static const auto kMap = buildLookupByBlock<StandingWallPair>(
      std::span<const StandingWallPair>(kSkullPairs),
      [](const StandingWallPair &e) { return e.standing; });
  const auto it = kMap.find(&block);
  return it != kMap.end() ? it->second : nullptr;
}

void skullNeighborChanged(World &world, Pos pos, const BlockState &state,
                          const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(pos);
  if (signal != poweredOf(state)) {
    world.setBlock(
        pos,
        state.with(PropertyKind::Powered,
                   signal ? std::uint8_t{1} : std::uint8_t{0}),
        2);
  }
}

std::optional<BlockState>
wallSkullGetStateForPlacement(World &world, const Block &block,
                              const BlockPlaceContext &ctx) {
  const bool powered = world.hasNeighborSignal(ctx.targetPos);
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (!tuff::isHorizontalDirection(d))
      continue;
    const BlockState support = world.getBlock(ctx.targetPos.relative(d));
    if (!support.block().canBeReplaced(support, ctx)) {
      return block.defaultState()
          .with("facing", directionName(opposite(d)))
          .with(PropertyKind::Powered,
                powered ? std::uint8_t{1} : std::uint8_t{0});
    }
  }
  return std::nullopt;
}

std::optional<BlockState>
standingSkullGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  const StandingWallPair *pair = findSkullByStanding(block);
  const std::optional<BlockState> wallState =
      pair ? wallSkullGetStateForPlacement(world, *pair->wall, ctx)
           : std::nullopt;
  const bool powered = world.hasNeighborSignal(ctx.targetPos);
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Up)
      continue;
    if (d == Direction::Down) {
      return block.defaultState()
          .with(PropertyKind::Powered,
                powered ? std::uint8_t{1} : std::uint8_t{0})
          .with("rotation", segmentedAngle16View(ctx.playerYaw));
    }
    if (wallState.has_value())
      return wallState;
  }
  return std::nullopt;
}

// ---- LanternBlock & WeatheringLanternBlock ----
bool lanternCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction attachDir = (state.getView("hanging", "false") == "true")
                                  ? Direction::Up
                                  : Direction::Down;
  return canSupportCenter(world, pos.relative(attachDir), opposite(attachDir));
}

BlockState lanternUpdateShape(World &world, Pos pos, const BlockState &state,
                              Direction dir, Pos, const BlockState &) {
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, Fluids::water(), 5);
  const Direction attachDir = (state.getView("hanging", "false") == "true")
                                  ? Direction::Up
                                  : Direction::Down;
  if (dir == attachDir && !lanternCanSurvive(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

std::optional<BlockState>
lanternGetStateForPlacement(World &world, const Block &block,
                            const BlockPlaceContext &ctx) {
  const bool wet = fluidStateOf(world.getBlock(ctx.targetPos)).is(Fluids::water());
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d != Direction::Up && d != Direction::Down)
      continue;
    const BlockState candidate =
        block.defaultState().with("hanging", d == Direction::Up ? "true" : "false");
    if (lanternCanSurvive(world, ctx.targetPos, candidate)) {
      return candidate.with(PropertyKind::Waterlogged,
                            wet ? std::uint8_t{1} : std::uint8_t{0});
    }
  }
  return std::nullopt;
}

// ---- TorchBlock & WallTorchBlock ----
constexpr std::array<StandingWallPair, 3> kTorchPairs = {{
    {&Blocks::TORCH, &Blocks::WALL_TORCH},
    {&Blocks::SOUL_TORCH, &Blocks::SOUL_WALL_TORCH},
    {&Blocks::COPPER_TORCH, &Blocks::COPPER_WALL_TORCH},
}};

const StandingWallPair *findTorchByStanding(const Block &block) {
  static const auto kMap = buildLookupByBlock<StandingWallPair>(
      std::span<const StandingWallPair>(kTorchPairs),
      [](const StandingWallPair &e) { return e.standing; });
  const auto it = kMap.find(&block);
  return it != kMap.end() ? it->second : nullptr;
}

bool torchCanSurvive(World &world, Pos pos, const BlockState &) {
  return canSupportCenter(world, pos.relative(Direction::Down), Direction::Up);
}

BlockState torchUpdateShape(World &world, Pos pos, const BlockState &state,
                            Direction dir, Pos, const BlockState &) {
  if (dir == Direction::Down && !torchCanSurvive(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

bool wallTorchCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction facing = directionOf(state, Direction::North);
  const Pos supportPos = pos.relative(opposite(facing));
  return faceSturdy(world, supportPos, world.getBlock(supportPos), facing);
}

BlockState wallTorchUpdateShape(World &world, Pos pos, const BlockState &state,
                                Direction dir, Pos, const BlockState &) {
  const Direction facing = directionOf(state, Direction::North);
  if (dir == opposite(facing) && !wallTorchCanSurvive(world, pos, state)) {
    return Blocks::AIR.defaultState();
  }
  return state;
}

std::optional<BlockState>
wallTorchGetStateForPlacement(World &world, const Block &block,
                              const BlockPlaceContext &ctx) {
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (!tuff::isHorizontalDirection(d))
      continue;
    const BlockState candidate =
        block.defaultState().with("facing", directionName(opposite(d)));
    if (wallTorchCanSurvive(world, ctx.targetPos, candidate))
      return candidate;
  }
  return std::nullopt;
}

std::optional<BlockState>
standingTorchGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  const StandingWallPair *pair = findTorchByStanding(block);
  const std::optional<BlockState> wallState =
      pair ? wallTorchGetStateForPlacement(world, *pair->wall, ctx)
           : std::nullopt;
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Up)
      continue;
    if (d == Direction::Down) {
      const BlockState standing = block.defaultState();
      if (torchCanSurvive(world, ctx.targetPos, standing))
        return standing;
    } else if (wallState.has_value()) {
      return wallState;
    }
  }
  return std::nullopt;
}

// ---- LadderBlock ----
bool ladderCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction facing = directionOf(state, Direction::North);
  const Pos supportPos = pos.relative(opposite(facing));
  return faceSturdy(world, supportPos, world.getBlock(supportPos), facing);
}

BlockState ladderUpdateShape(World &world, Pos pos, const BlockState &state,
                             Direction dir, Pos, const BlockState &) {
  const Direction facing = directionOf(state, Direction::North);
  if (dir == opposite(facing) && !ladderCanSurvive(world, pos, state)) {
    return Blocks::AIR.defaultState();
  }
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, Fluids::water(), 5);
  return state;
}

std::optional<BlockState>
ladderGetStateForPlacement(World &world, const Block &block,
                           const BlockPlaceContext &ctx) {
  if (!ctx.replacingClickedOnBlock) {
    const Pos behindPos = ctx.targetPos.relative(opposite(ctx.clickedFace));
    const BlockState behindState = world.getBlock(behindPos);
    if (behindState.is(block) &&
        directionOf(behindState, Direction::North) == ctx.clickedFace) {
      return std::nullopt;
    }
  }
  const bool wet =
      fluidStateOf(world.getBlock(ctx.targetPos)).is(Fluids::water());
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (!tuff::isHorizontalDirection(d))
      continue;
    const BlockState candidate =
        block.defaultState().with("facing", directionName(opposite(d)));
    if (ladderCanSurvive(world, ctx.targetPos, candidate)) {
      return candidate.with(PropertyKind::Waterlogged,
                            wet ? std::uint8_t{1} : std::uint8_t{0});
    }
  }
  return std::nullopt;
}

constexpr std::array<const Block *, 10> kLanternBlocks = {
    &Blocks::LANTERN,
    &Blocks::SOUL_LANTERN,
    &Blocks::COPPER_LANTERN,
    &Blocks::EXPOSED_COPPER_LANTERN,
    &Blocks::WEATHERED_COPPER_LANTERN,
    &Blocks::OXIDIZED_COPPER_LANTERN,
    &Blocks::WAXED_COPPER_LANTERN,
    &Blocks::WAXED_EXPOSED_COPPER_LANTERN,
    &Blocks::WAXED_WEATHERED_COPPER_LANTERN,
    &Blocks::WAXED_OXIDIZED_COPPER_LANTERN,
};

bool isLanternBlock(const Block &block) {
  for (const Block *b : kLanternBlocks) {
    if (&block == b)
      return true;
  }
  return false;
}

} // namespace

namespace detail {

void bindDecorAndFurnitureBehaviours(Block &block, BlockBehaviours &b) {
  if (block.isCandleCake()) {
    b.updateShape = &candleCakeUpdateShape;
  } else if (block.isCandle()) {
    b.updateShape = &candleUpdateShape;
  } else if (&block == &Blocks::CAKE) {
    b.updateShape = &cakeUpdateShape;
  } else if (block.isBanner()) {
    if (findBannerByStanding(block))
      b.updateShape = &bannerUpdateShape;
    else
      b.updateShape = &wallBannerUpdateShape;
  } else if (findConcreteForPowder(block) != nullptr) {
    b.updateShape = &concretePowderUpdateShape;
  } else if (block.isSkull()) {
    b.neighborChanged = &skullNeighborChanged;
  } else if (isLanternBlock(block)) {
    b.updateShape = &lanternUpdateShape;
  } else if (findTorchByStanding(block) != nullptr) {
    b.updateShape = &torchUpdateShape;
  } else if (&block == &Blocks::WALL_TORCH ||
             &block == &Blocks::SOUL_WALL_TORCH ||
             &block == &Blocks::COPPER_WALL_TORCH) {
    b.updateShape = &wallTorchUpdateShape;
  } else if (&block == &Blocks::LADDER) {
    b.updateShape = &ladderUpdateShape;
  }
}

void bindDecorAndFurnitureRandomTick(Block &block, BlockBehaviours &b) {
  if (&block == &Blocks::COPPER_DOOR ||
      &block == &Blocks::EXPOSED_COPPER_DOOR ||
      &block == &Blocks::WEATHERED_COPPER_DOOR) {
    b.randomTick = &copperDoorRandomTick;
  }
}

void bindDecorAndFurnitureInteractions(Block &block,
                                       BlockInteractionBehaviours &i) {
  if (block.isCandleCake()) {
    i.canSurvive = &candleCakeCanSurvive;
    i.useItemOn = &candleCakeUseItemOn;
    i.useWithoutItem = &candleCakeUseWithoutItem;
  } else if (block.isCandle()) {
    i.canBeReplaced = &candleCanBeReplaced;
    i.getStateForPlacement = &candleGetStateForPlacement;
    i.canSurvive = &candleCanSurvive;
    i.useItemOn = &candleUseItemOn;
    i.useWithoutItem = &candleUseWithoutItem;
  } else if (&block == &Blocks::CAKE) {
    i.canSurvive = &cakeCanSurvive;
    i.useItemOn = &cakeUseItemOn;
    i.useWithoutItem = &cakeUseWithoutItem;
  } else if (block.isBanner()) {
    if (findBannerByStanding(block)) {
      i.getStateForPlacement = &standingBannerGetStateForPlacement;
      i.canSurvive = &bannerCanSurvive;
    } else {
      i.getStateForPlacement = &wallBannerGetStateForPlacement;
      i.canSurvive = &wallBannerCanSurvive;
    }
  } else if (findConcreteForPowder(block) != nullptr) {
    i.getStateForPlacement = &concretePowderGetStateForPlacement;
  } else if (block.isSkull()) {
    if (findSkullByStanding(block))
      i.getStateForPlacement = &standingSkullGetStateForPlacement;
    else
      i.getStateForPlacement = &wallSkullGetStateForPlacement;
  } else if (isLanternBlock(block)) {
    i.getStateForPlacement = &lanternGetStateForPlacement;
    i.canSurvive = &lanternCanSurvive;
  } else if (findTorchByStanding(block) != nullptr) {
    i.getStateForPlacement = &standingTorchGetStateForPlacement;
    i.canSurvive = &torchCanSurvive;
  } else if (&block == &Blocks::WALL_TORCH ||
             &block == &Blocks::SOUL_WALL_TORCH ||
             &block == &Blocks::COPPER_WALL_TORCH) {
    i.getStateForPlacement = &wallTorchGetStateForPlacement;
    i.canSurvive = &wallTorchCanSurvive;
  } else if (&block == &Blocks::LADDER) {
    i.getStateForPlacement = &ladderGetStateForPlacement;
    i.canSurvive = &ladderCanSurvive;
  }
}

void bindDecorAndFurnitureEntityBehaviours(Block &block,
                                           BlockEntityBehaviours &e) {
  if (block.isBed()) {
    e.updateEntityMovementAfterFallOn = [](World &, Entity &ent) {
      if (ent.isShiftKeyDown() || ent.isDiscrete()) {
        ent.deltaMovement.y = 0.0;
      } else if (ent.deltaMovement.y < 0.0) {
        const double factor =
            (dynamic_cast<const LivingEntity *>(&ent) != nullptr) ? 1.0 : 0.8;
        ent.deltaMovement.y =
            -ent.deltaMovement.y * static_cast<double>(0.66f) * factor;
      }
    };
  }
}

} // namespace detail
} // namespace tuff
