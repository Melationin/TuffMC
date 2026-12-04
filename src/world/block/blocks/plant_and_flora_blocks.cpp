// 陆生植物、树苗、菌类、菌岩、覆雪地表、垂悬苍白苔藓与缠根泥土实现。

#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/bonemeal.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/levelgen/feature.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace tuff {
namespace {

// ---------------------------------------------------------------------------
// FlowerPotBlock (39: empty pot + 38 potted_*)
// ---------------------------------------------------------------------------
struct FlowerPotEntry {
  const Block *pottedBlock;
  const Block *plantBlock;
  const Item *plantItem;
};

constexpr std::array<FlowerPotEntry, 38> kFlowerPotEntries{{
    {&Blocks::POTTED_TORCHFLOWER, &Blocks::TORCHFLOWER, &Items::TORCHFLOWER},
    {&Blocks::POTTED_OAK_SAPLING, &Blocks::OAK_SAPLING, &Items::OAK_SAPLING},
    {&Blocks::POTTED_SPRUCE_SAPLING, &Blocks::SPRUCE_SAPLING,
     &Items::SPRUCE_SAPLING},
    {&Blocks::POTTED_BIRCH_SAPLING, &Blocks::BIRCH_SAPLING,
     &Items::BIRCH_SAPLING},
    {&Blocks::POTTED_JUNGLE_SAPLING, &Blocks::JUNGLE_SAPLING,
     &Items::JUNGLE_SAPLING},
    {&Blocks::POTTED_ACACIA_SAPLING, &Blocks::ACACIA_SAPLING,
     &Items::ACACIA_SAPLING},
    {&Blocks::POTTED_CHERRY_SAPLING, &Blocks::CHERRY_SAPLING,
     &Items::CHERRY_SAPLING},
    {&Blocks::POTTED_DARK_OAK_SAPLING, &Blocks::DARK_OAK_SAPLING,
     &Items::DARK_OAK_SAPLING},
    {&Blocks::POTTED_PALE_OAK_SAPLING, &Blocks::PALE_OAK_SAPLING,
     &Items::PALE_OAK_SAPLING},
    {&Blocks::POTTED_MANGROVE_PROPAGULE, &Blocks::MANGROVE_PROPAGULE,
     &Items::MANGROVE_PROPAGULE},
    {&Blocks::POTTED_FERN, &Blocks::FERN, &Items::FERN},
    {&Blocks::POTTED_DANDELION, &Blocks::DANDELION, &Items::DANDELION},
    {&Blocks::POTTED_GOLDEN_DANDELION, &Blocks::GOLDEN_DANDELION,
     &Items::GOLDEN_DANDELION},
    {&Blocks::POTTED_POPPY, &Blocks::POPPY, &Items::POPPY},
    {&Blocks::POTTED_BLUE_ORCHID, &Blocks::BLUE_ORCHID, &Items::BLUE_ORCHID},
    {&Blocks::POTTED_ALLIUM, &Blocks::ALLIUM, &Items::ALLIUM},
    {&Blocks::POTTED_AZURE_BLUET, &Blocks::AZURE_BLUET, &Items::AZURE_BLUET},
    {&Blocks::POTTED_RED_TULIP, &Blocks::RED_TULIP, &Items::RED_TULIP},
    {&Blocks::POTTED_ORANGE_TULIP, &Blocks::ORANGE_TULIP, &Items::ORANGE_TULIP},
    {&Blocks::POTTED_WHITE_TULIP, &Blocks::WHITE_TULIP, &Items::WHITE_TULIP},
    {&Blocks::POTTED_PINK_TULIP, &Blocks::PINK_TULIP, &Items::PINK_TULIP},
    {&Blocks::POTTED_OXEYE_DAISY, &Blocks::OXEYE_DAISY, &Items::OXEYE_DAISY},
    {&Blocks::POTTED_CORNFLOWER, &Blocks::CORNFLOWER, &Items::CORNFLOWER},
    {&Blocks::POTTED_LILY_OF_THE_VALLEY, &Blocks::LILY_OF_THE_VALLEY,
     &Items::LILY_OF_THE_VALLEY},
    {&Blocks::POTTED_WITHER_ROSE, &Blocks::WITHER_ROSE, &Items::WITHER_ROSE},
    {&Blocks::POTTED_RED_MUSHROOM, &Blocks::RED_MUSHROOM, &Items::RED_MUSHROOM},
    {&Blocks::POTTED_BROWN_MUSHROOM, &Blocks::BROWN_MUSHROOM,
     &Items::BROWN_MUSHROOM},
    {&Blocks::POTTED_DEAD_BUSH, &Blocks::DEAD_BUSH, &Items::DEAD_BUSH},
    {&Blocks::POTTED_CACTUS, &Blocks::CACTUS, &Items::CACTUS},
    {&Blocks::POTTED_BAMBOO, &Blocks::BAMBOO, &Items::BAMBOO},
    {&Blocks::POTTED_CRIMSON_FUNGUS, &Blocks::CRIMSON_FUNGUS,
     &Items::CRIMSON_FUNGUS},
    {&Blocks::POTTED_WARPED_FUNGUS, &Blocks::WARPED_FUNGUS,
     &Items::WARPED_FUNGUS},
    {&Blocks::POTTED_CRIMSON_ROOTS, &Blocks::CRIMSON_ROOTS,
     &Items::CRIMSON_ROOTS},
    {&Blocks::POTTED_WARPED_ROOTS, &Blocks::WARPED_ROOTS, &Items::WARPED_ROOTS},
    {&Blocks::POTTED_AZALEA_BUSH, &Blocks::AZALEA, &Items::AZALEA},
    {&Blocks::POTTED_FLOWERING_AZALEA_BUSH, &Blocks::FLOWERING_AZALEA,
     &Items::FLOWERING_AZALEA},
    {&Blocks::POTTED_OPEN_EYEBLOSSOM, &Blocks::OPEN_EYEBLOSSOM,
     &Items::OPEN_EYEBLOSSOM},
    {&Blocks::POTTED_CLOSED_EYEBLOSSOM, &Blocks::CLOSED_EYEBLOSSOM,
     &Items::CLOSED_EYEBLOSSOM},
}};

const FlowerPotEntry *findPotByPlantItem(const ItemStack &held) noexcept {
  for (const auto &e : kFlowerPotEntries) {
    if (held.item() == e.plantItem || held.id() == e.plantItem->name())
      return &e;
  }
  return nullptr;
}

const FlowerPotEntry *findPotByBlock(const Block &block) noexcept {
  for (const auto &e : kFlowerPotEntries) {
    if (&block == e.pottedBlock)
      return &e;
  }
  return nullptr;
}

BlockState flowerPotUpdateShape(World &world, Pos pos, const BlockState &state,
                                Direction direction, Pos, const BlockState &) {
  if (direction == Direction::Down &&
      !state.block().canSurvive(world, pos, state))
    return airState();
  return state;
}

bool flowerPotUseItemOn(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->empty())
    return false;
  const FlowerPotEntry *entry = findPotByPlantItem(*ctx.heldItem);
  if (!entry)
    return false; // TRY_WITH_EMPTY_HAND
  if (!state.is(Blocks::FLOWER_POT))
    return true; // CONSUME without changing or extracting
  const BlockState newState = entry->pottedBlock->defaultState();
  world.setBlock(pos, newState, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, newState));
  if (!ctx.creative && ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

bool flowerPotUseWithoutItem(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &ctx) {
  if (state.is(Blocks::FLOWER_POT))
    return true;
  const FlowerPotEntry *entry = findPotByBlock(state.block());
  if (!entry)
    return false;
  ItemStack plant = itemStack(*entry->plantItem, 1);
  if (!ctx.giveItem || !ctx.giveItem(plant))
    world.spawnItem(pos, plant);
  const BlockState emptyPot = Blocks::FLOWER_POT.defaultState();
  world.setBlock(pos, emptyPot, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, emptyPot));
  return true;
}

// ---------------------------------------------------------------------------
// updateShape / canSurvive / getStateForPlacement 回调（花草 / 簇群 / 双格植物 / 树苗 / 菌类）
// ---------------------------------------------------------------------------
bool belowHasSupportTag(World &world, Pos pos, std::string_view tag) {
  const BlockState support = world.getBlock(pos.relative(Direction::Down));
  return world.hasBlockTag(support, tag).value_or(false);
}

template <const char *Tag>
bool taggedSupportCanSurvive(World &world, Pos pos, const BlockState &) {
  return belowHasSupportTag(world, pos, Tag);
}

template <const char *Tag>
BlockState taggedSupportUpdateShape(World &world, Pos pos,
                                    const BlockState &state, Direction, Pos,
                                    const BlockState &) {
  return belowHasSupportTag(world, pos, Tag) ? state : airState();
}

template <const char *Tag>
std::optional<BlockState>
taggedSupportGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  if (!belowHasSupportTag(world, ctx.targetPos, Tag))
    return std::nullopt;
  return block.defaultState();
}

inline constexpr char kTagVegetation[] = "minecraft:supports_vegetation";
inline constexpr char kTagDryVegetation[] = "minecraft:supports_dry_vegetation";
inline constexpr char kTagWitherRose[] = "minecraft:supports_wither_rose";
inline constexpr char kTagAzalea[] = "minecraft:supports_azalea";
inline constexpr char kTagCrimsonRoots[] = "minecraft:supports_crimson_roots";
inline constexpr char kTagWarpedRoots[] = "minecraft:supports_warped_roots";
inline constexpr char kTagNetherSprouts[] = "minecraft:supports_nether_sprouts";
inline constexpr char kTagCrimsonFungus[] = "minecraft:supports_crimson_fungus";
inline constexpr char kTagWarpedFungus[] = "minecraft:supports_warped_fungus";

bool cactusFlowerCanSurvive(World &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  return world
             .hasBlockTag(belowState, "minecraft:support_override_cactus_flower")
             .value_or(false) ||
         faceSturdy(world, belowPos, belowState, Direction::Up,
                    SupportType::Center);
}

BlockState cactusFlowerUpdateShape(World &world, Pos pos,
                                   const BlockState &state, Direction, Pos,
                                   const BlockState &) {
  return cactusFlowerCanSurvive(world, pos, state) ? state : airState();
}

std::optional<BlockState>
cactusFlowerGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  return cactusFlowerCanSurvive(world, ctx.targetPos, def)
             ? std::optional<BlockState>{def}
             : std::nullopt;
}

bool lilyPadCanSurvive(World &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  const FluidState belowFluid = fluidStateOf(belowState);
  const FluidState aboveFluid = fluidStateOf(world.getBlock(pos));
  return (belowFluid.isSourceOfType(Fluids::water()) ||
          world.hasBlockTag(belowState, "minecraft:supports_lily_pad")
              .value_or(false)) &&
         aboveFluid.isEmpty();
}

BlockState lilyPadUpdateShape(World &world, Pos pos, const BlockState &state,
                              Direction, Pos, const BlockState &) {
  return lilyPadCanSurvive(world, pos, state) ? state : airState();
}

std::optional<BlockState>
lilyPadGetStateForPlacement(World &world, const Block &block,
                            const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  return lilyPadCanSurvive(world, ctx.targetPos, def)
             ? std::optional<BlockState>{def}
             : std::nullopt;
}

void witherRoseEntityInside(World &world, Pos, const BlockState &, Entity &entity,
                            InsideBlockEffectApplier &, bool) {
  if (world.difficulty == Difficulty::Peaceful || entity.isInvulnerable())
    return;
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&entity);
      sp && (sp->creative || sp->spectator))
    return;
  if (auto *living = dynamic_cast<LivingEntity *>(&entity)) {
    living->addEffect(MobEffectInstance{MobEffectId::Wither, 40, 0});
  }
}

void lilyPadEntityInside(World &world, Pos pos, const BlockState &,
                         Entity &entity, InsideBlockEffectApplier &, bool) {
  if (dynamic_cast<const AbstractBoat *>(&entity) != nullptr) {
    detail::destroyBlockWithFluidFallback(world, pos, true);
  }
}

// ---- SegmentableBlock (pink_petals / wildflowers / leaf_litter) ----
template <const char *AmountProp>
bool segmentableCanBeReplaced(const BlockState &state,
                              const BlockPlaceContext &ctx) {
  if (!ctx.sneaking && ctx.heldItem &&
      ctx.heldItem->id() == state.block().name() &&
      detail::parseIntProp(state, AmountProp, 1) < 4) {
    return true;
  }
  return state.isAir() || state.block().isLiquid() ||
         state.block().metadata().replaceable;
}

template <const char *AmountProp, bool (*SurviveFn)(World &, Pos,
                                                   const BlockState &)>
std::optional<BlockState>
segmentableGetStateForPlacement(World &world, const Block &block,
                                const BlockPlaceContext &ctx) {
  const BlockState existing = world.getBlock(ctx.targetPos);
  if (existing.is(block)) {
    if (!SurviveFn(world, ctx.targetPos, existing))
      return std::nullopt;
    const int next = std::min(4, detail::parseIntProp(existing, AmountProp, 1) + 1);
    return existing.with(AmountProp, std::to_string(next));
  }
  const BlockState candidate = block.defaultState().with(
      "facing", directionName(opposite(ctx.horizontalFacing)));
  if (!SurviveFn(world, ctx.targetPos, candidate))
    return std::nullopt;
  return candidate;
}

inline constexpr char kPropFlowerAmount[] = "flower_amount";
inline constexpr char kPropSegmentAmount[] = "segment_amount";

bool leafLitterCanSurvive(World &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  return faceSturdy(world, belowPos, world.getBlock(belowPos), Direction::Up,
                    SupportType::Full);
}

BlockState leafLitterUpdateShape(World &world, Pos pos, const BlockState &state,
                                 Direction, Pos, const BlockState &) {
  return leafLitterCanSurvive(world, pos, state) ? state : airState();
}

// ---- DoublePlantBlock / TallFlowerBlock ----
bool doublePlantCanSurvive(World &world, Pos pos, const BlockState &state) {
  if (state.getView("half", "lower") == "upper") {
    const BlockState below = world.getBlock(pos.relative(Direction::Down));
    return below.is(state.block()) && below.getView("half", "lower") == "lower";
  }
  return belowHasSupportTag(world, pos, kTagVegetation);
}

BlockState doublePlantUpdateShape(World &world, Pos pos,
                                  const BlockState &state, Direction direction,
                                  Pos, const BlockState &neighbor) {
  const std::string_view half = state.getView("half", "lower");
  const bool isLower = (half == "lower");
  if ((direction != Direction::Up && direction != Direction::Down) ||
      isLower != (direction == Direction::Up) ||
      (neighbor.is(state.block()) && neighbor.getView("half", "lower") != half)) {
    return (isLower && direction == Direction::Down &&
            !doublePlantCanSurvive(world, pos, state))
               ? airState()
               : state;
  }
  return airState();
}

std::optional<BlockState>
doublePlantGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  const Pos pos = ctx.targetPos;
  if (pos.y + 1 >= world.maxY())
    return std::nullopt;
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  if (!aboveState.block().canBeReplaced(aboveState, ctx))
    return std::nullopt;
  const BlockState lower = block.defaultState();
  if (!doublePlantCanSurvive(world, pos, lower))
    return std::nullopt;
  return lower;
}

void doublePlantSetPlacedBy(World &world, Pos pos, const BlockState &state) {
  const Pos abovePos = pos.relative(Direction::Up);
  BlockState upper = state.block().defaultState().with("half", "upper");
  upper = detail::applyStandardWaterlogging(world, abovePos, upper);
  world.setBlock(abovePos, upper, 3);
}

void doublePlantPlayerWillDestroy(World &world, Pos pos,
                                  const BlockState &state, bool creative) {
  if (!creative || state.getView("half", "lower") != "upper")
    return;
  const Pos bottomPos = pos.relative(Direction::Down);
  const BlockState bottomState = world.getBlock(bottomPos);
  if (bottomState.is(state.block()) &&
      bottomState.getView("half", "lower") == "lower") {
    const FluidState fs = fluidStateOf(bottomState);
    const BlockState replacement = fs.isSourceOfType(Fluids::water())
                                       ? Blocks::WATER.defaultState()
                                       : airState();
    world.setBlock(bottomPos, replacement, 35);
    world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, bottomPos,
                               bottomState);
  }
}

// ---- MangrovePropaguleBlock / MangroveLeavesBlock ----
bool mangrovePropaguleCanSurvive(World &world, Pos pos,
                                 const BlockState &state) {
  if (state.getView("hanging", "false") == "true") {
    const BlockState above = world.getBlock(pos.relative(Direction::Up));
    return world
        .hasBlockTag(above, "minecraft:supports_hanging_mangrove_propagule")
        .value_or(false);
  }
  return belowHasSupportTag(world, pos, "minecraft:supports_mangrove_propagule");
}

BlockState mangrovePropaguleUpdateShape(World &world, Pos pos,
                                        const BlockState &state, Direction, Pos,
                                        const BlockState &) {
  if (state.getView("waterlogged", "false") == "true") {
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  }
  return mangrovePropaguleCanSurvive(world, pos, state) ? state : airState();
}

std::optional<BlockState>
mangrovePropaguleGetStateForPlacement(World &world, const Block &block,
                                        const BlockPlaceContext &ctx) {
  const BlockState candidate =
      detail::applyStandardWaterlogging(world, ctx.targetPos, block.defaultState())
          .with("age", "4");
  if (!mangrovePropaguleCanSurvive(world, ctx.targetPos, candidate))
    return std::nullopt;
  return candidate;
}

bool mangroveLeavesIsValidBonemealTarget(const World &world, Pos pos,
                                         const BlockState &) {
  return world.getBlock(pos.relative(Direction::Down)).isAir();
}

bool mangroveLeavesBonemeal(World &world, Pos pos, const BlockState &) {
  world.setBlock(pos.relative(Direction::Down),
                 Blocks::MANGROVE_PROPAGULE.defaultState()
                     .with("hanging", "true")
                     .with("age", "0"),
                 2);
  return true;
}

// ---- MushroomBlock / HugeMushroomBlock / HangingRoots / SporeBlossom ----
bool mushroomCanSurvive(World &world, Pos pos, const BlockState &) {
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  if (world
          .hasBlockTag(below, "minecraft:overrides_mushroom_light_requirement")
          .value_or(false)) {
    return true;
  }
  return world.rawBrightness(pos).value_or(0) < 13 &&
         isSolidRenderState(below);
}

BlockState mushroomUpdateShape(World &world, Pos pos, const BlockState &state,
                               Direction, Pos, const BlockState &) {
  return mushroomCanSurvive(world, pos, state) ? state : airState();
}

std::optional<BlockState>
mushroomGetStateForPlacement(World &world, const Block &block,
                               const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  return mushroomCanSurvive(world, ctx.targetPos, def)
             ? std::optional<BlockState>{def}
             : std::nullopt;
}

std::optional<BlockState>
hugeMushroomGetStateForPlacement(World &world, const Block &block,
                                   const BlockPlaceContext &ctx) {
  BlockState out = block.defaultState();
  for (Direction dir : detail::kAllDirections) {
    const bool expose =
        !world.getBlock(ctx.targetPos.relative(dir)).is(block);
    out = out.with(directionName(dir), expose ? "true" : "false");
  }
  return out;
}

BlockState hugeMushroomUpdateShape(World &, Pos, const BlockState &state,
                                   Direction direction, Pos,
                                   const BlockState &neighbor) {
  if (neighbor.is(state.block()))
    return state.with(directionName(direction), "false");
  return state;
}

bool hangingRootsCanSurvive(World &world, Pos pos, const BlockState &) {
  const Pos abovePos = pos.relative(Direction::Up);
  return faceSturdy(world, abovePos, world.getBlock(abovePos), Direction::Down,
                    SupportType::Full);
}

BlockState hangingRootsUpdateShape(World &world, Pos pos,
                                   const BlockState &state, Direction direction,
                                   Pos, const BlockState &) {
  if (direction == Direction::Up &&
      !hangingRootsCanSurvive(world, pos, state))
    return airState();
  if (state.getView("waterlogged", "false") == "true") {
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  }
  return state;
}

std::optional<BlockState>
hangingRootsGetStateForPlacement(World &world, const Block &block,
                                   const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  if (!hangingRootsCanSurvive(world, ctx.targetPos, def))
    return std::nullopt;
  return detail::applyStandardWaterlogging(world, ctx.targetPos, def);
}

bool sporeBlossomCanSurvive(World &world, Pos pos, const BlockState &) {
  const Pos abovePos = pos.relative(Direction::Up);
  return faceSturdy(world, abovePos, world.getBlock(abovePos), Direction::Down,
                    SupportType::Center) &&
         !fluidHasTag(fluidStateOf(world.getBlock(pos)).getType(),
                      FluidTag::Water);
}

BlockState sporeBlossomUpdateShape(World &world, Pos pos,
                                   const BlockState &state, Direction direction,
                                   Pos, const BlockState &) {
  if (direction == Direction::Up &&
      !sporeBlossomCanSurvive(world, pos, state))
    return airState();
  return state;
}

std::optional<BlockState>
sporeBlossomGetStateForPlacement(World &world, const Block &block,
                                   const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  return sporeBlossomCanSurvive(world, ctx.targetPos, def)
             ? std::optional<BlockState>{def}
             : std::nullopt;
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

bool hangingMossCanSurvive(World &world, Pos pos, const BlockState &) {
  return hangingMossCanStayAtPosition(world, pos);
}

std::optional<BlockState>
hangingMossGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  if (!hangingMossCanStayAtPosition(world, ctx.targetPos))
    return std::nullopt;
  const bool hasMossBelow =
      world.getBlock(ctx.targetPos.relative(Direction::Down))
          .is(Blocks::PALE_HANGING_MOSS);
  return block.defaultState().with("tip", hasMossBelow ? "false" : "true");
}

BlockState hangingMossUpdateShape(World &world, Pos pos,
                                  const BlockState &state, Direction, Pos,
                                  const BlockState &) {
  if (!hangingMossCanStayAtPosition(world, pos))
    world.scheduleTick(pos, state.block(), 1);
  const bool hasMossBelow =
      world.getBlock(pos.relative(Direction::Down)).is(Blocks::PALE_HANGING_MOSS);
  return state.with("tip", hasMossBelow ? "false" : "true");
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

// ---------------------------------------------------------------------------
// MultifaceBlock & MultifaceSpreader (GlowLichenBlock) & MossyCarpetBlock
// ---------------------------------------------------------------------------
bool multifaceCanAttachTo(World &world, Direction dirToNeighbour,
                          Pos neighbourPos, const BlockState &neighbourState) {
  return faceSturdy(world, neighbourPos, neighbourState,
                    opposite(dirToNeighbour), SupportType::Full);
}

bool multifaceCanAttachTo(World &world, Pos pos, Direction dirToNeighbour) {
  const Pos neighbourPos = pos.relative(dirToNeighbour);
  return multifaceCanAttachTo(world, dirToNeighbour, neighbourPos,
                              world.getBlock(neighbourPos));
}

bool multifaceHasFace(const BlockState &state, Direction dir) noexcept {
  const std::string_view prop = detail::multifaceFacePropertyName(dir);
  return !prop.empty() && state.getView(prop, "false") == "true";
}

bool multifaceHasAnyFace(const BlockState &state) noexcept {
  for (Direction d : detail::kAllDirections) {
    if (multifaceHasFace(state, d))
      return true;
  }
  return false;
}

bool multifaceHasAnyVacantFace(const BlockState &state) noexcept {
  for (Direction d : detail::kAllDirections) {
    if (!multifaceHasFace(state, d))
      return true;
  }
  return false;
}

bool multifaceIsValidStateForPlacement(World &world, const Block &block,
                                      const BlockState &oldState,
                                      Pos placementPos,
                                      Direction placementDir) {
  if (!oldState.is(block) || !multifaceHasFace(oldState, placementDir)) {
    const Pos neighbourPos = placementPos.relative(placementDir);
    return multifaceCanAttachTo(world, placementDir, neighbourPos,
                                world.getBlock(neighbourPos));
  }
  return false;
}

std::optional<BlockState> multifaceGetStateForPlacement(const Block &block,
                                                        const BlockState &oldState,
                                                        World &world,
                                                        Pos placementPos,
                                                        Direction placementDir) {
  if (!multifaceIsValidStateForPlacement(world, block, oldState, placementPos,
                                         placementDir)) {
    return std::nullopt;
  }
  BlockState newState = block.defaultState();
  if (oldState.is(block)) {
    newState = oldState;
  } else if (fluidStateOf(oldState).isSourceOfType(Fluids::water())) {
    newState = newState.with("waterlogged", "true");
  }
  return newState.with(detail::multifaceFacePropertyName(placementDir), "true");
}

std::optional<BlockState>
multifaceGetStateForPlacementCtx(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  const BlockState oldState = world.getBlock(ctx.targetPos);
  for (Direction dir : lookingDirections(ctx.playerYaw, ctx.playerPitch)) {
    if (auto placed = multifaceGetStateForPlacement(block, oldState, world,
                                                    ctx.targetPos, dir)) {
      return placed;
    }
  }
  return std::nullopt;
}

bool multifaceCanBeReplaced(const BlockState &state,
                            const BlockPlaceContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->id() != state.block().name())
    return true;
  return multifaceHasAnyVacantFace(state);
}

bool multifaceCanSurvive(World &world, Pos pos, const BlockState &state) {
  bool hasAtLeastOneFace = false;
  for (Direction dir : detail::kAllDirections) {
    if (multifaceHasFace(state, dir)) {
      if (!multifaceCanAttachTo(world, pos, dir))
        return false;
      hasAtLeastOneFace = true;
    }
  }
  return hasAtLeastOneFace;
}

BlockState multifaceUpdateShape(World &world, Pos, const BlockState &state,
                                Direction dirToNeighbour, Pos neighbourPos,
                                const BlockState &neighbourState) {
  if (!multifaceHasAnyFace(state))
    return airState();
  if (multifaceHasFace(state, dirToNeighbour) &&
      !multifaceCanAttachTo(world, dirToNeighbour, neighbourPos,
                            neighbourState)) {
    const BlockState removed =
        state.with(detail::multifaceFacePropertyName(dirToNeighbour), "false");
    return multifaceHasAnyFace(removed) ? removed : airState();
  }
  return state;
}

struct MultifaceSpreadPos {
  Pos pos{};
  Direction face = Direction::Down;
};

enum class MultifaceSpreadType : std::uint8_t {
  SamePosition = 0,
  SamePlane = 1,
  WrapAround = 2,
};

MultifaceSpreadPos multifaceSpreadPos(MultifaceSpreadType type, Pos pos,
                                      Direction spreadDir,
                                      Direction fromFace) noexcept {
  switch (type) {
  case MultifaceSpreadType::SamePosition:
    return MultifaceSpreadPos{pos, spreadDir};
  case MultifaceSpreadType::SamePlane:
    return MultifaceSpreadPos{pos.relative(spreadDir), fromFace};
  case MultifaceSpreadType::WrapAround:
    return MultifaceSpreadPos{pos.relative(spreadDir).relative(fromFace),
                              opposite(spreadDir)};
  }
  return MultifaceSpreadPos{pos, spreadDir};
}

bool multifaceSpreaderStateCanBeReplaced(const Block &block,
                                         const BlockState &existingState) {
  return existingState.isAir() || existingState.is(block) ||
         (existingState.is(Blocks::WATER) &&
          fluidStateOf(existingState).isSource());
}

bool multifaceSpreaderCanSpreadInto(World &world, const Block &block,
                                    const MultifaceSpreadPos &sp) {
  const BlockState existingState = world.getBlock(sp.pos);
  return multifaceSpreaderStateCanBeReplaced(block, existingState) &&
         multifaceIsValidStateForPlacement(world, block, existingState, sp.pos,
                                           sp.face);
}

std::optional<MultifaceSpreadPos> multifaceSpreaderGetSpread(
    const BlockState &state, World &world, const Block &block, Pos pos,
    Direction startingFace, Direction spreadDirection) {
  if (axisOfDirection(spreadDirection) == axisOfDirection(startingFace))
    return std::nullopt;
  if (!multifaceHasFace(state, startingFace) ||
      multifaceHasFace(state, spreadDirection)) {
    return std::nullopt;
  }
  static constexpr std::array<MultifaceSpreadType, 3> kOrder{
      MultifaceSpreadType::SamePosition, MultifaceSpreadType::SamePlane,
      MultifaceSpreadType::WrapAround};
  for (MultifaceSpreadType type : kOrder) {
    const MultifaceSpreadPos sp =
        multifaceSpreadPos(type, pos, spreadDirection, startingFace);
    if (multifaceSpreaderCanSpreadInto(world, block, sp))
      return sp;
  }
  return std::nullopt;
}

bool multifaceSpreaderCanSpreadInAnyDirection(const BlockState &state,
                                              World &world, const Block &block,
                                              Pos pos, Direction startingFace) {
  for (Direction spreadDir : detail::kAllDirections) {
    if (multifaceSpreaderGetSpread(state, world, block, pos, startingFace,
                                   spreadDir)
            .has_value()) {
      return true;
    }
  }
  return false;
}

bool multifaceSpreaderSpreadFromFaceTowardRandomDirection(
    const BlockState &state, World &world, const Block &block, Pos pos,
    Direction startingFace, Random &random) {
  std::array<Direction, 6> dirs = detail::kAllDirections;
  detail::fisherYatesShuffleDirections(dirs, random);
  for (Direction spreadDir : dirs) {
    if (auto sp = multifaceSpreaderGetSpread(state, world, block, pos,
                                             startingFace, spreadDir)) {
      const BlockState oldState = world.getBlock(sp->pos);
      if (auto ns = multifaceGetStateForPlacement(block, oldState, world,
                                                  sp->pos, sp->face)) {
        if (world.setBlock(sp->pos, *ns, 2))
          return true;
      }
      return false;
    }
  }
  return false;
}

bool multifaceSpreaderSpreadFromRandomFaceTowardRandomDirection(
    const BlockState &state, World &world, const Block &block, Pos pos,
    Random &random) {
  std::array<Direction, 6> faces = detail::kAllDirections;
  detail::fisherYatesShuffleDirections(faces, random);
  for (Direction faceDir : faces) {
    if (multifaceHasFace(state, faceDir)) {
      if (multifaceSpreaderSpreadFromFaceTowardRandomDirection(
              state, world, block, pos, faceDir, random)) {
        return true;
      }
    }
  }
  return false;
}

bool glowLichenIsValidBonemealTarget(const World &world, Pos pos,
                                     const BlockState &state) {
  World &mutableWorld = const_cast<World &>(world);
  for (Direction face : detail::kAllDirections) {
    if (multifaceSpreaderCanSpreadInAnyDirection(
            state, mutableWorld, Blocks::GLOW_LICHEN, pos, opposite(face))) {
      return true;
    }
  }
  return false;
}

bool glowLichenBonemeal(World &world, Pos pos, const BlockState &state) {
  return multifaceSpreaderSpreadFromRandomFaceTowardRandomDirection(
      state, world, Blocks::GLOW_LICHEN, pos, world.random);
}

// ---- MossyCarpetBlock (minecraft:pale_moss_carpet) ----
bool mossyCarpetCanSurvive(World &world, Pos pos, const BlockState &state) {
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  return state.getView("bottom", "true") == "true"
             ? !belowState.isAir()
             : (belowState.is(Blocks::PALE_MOSS_CARPET) &&
                belowState.getView("bottom", "true") == "true");
}

bool mossyCarpetHasFaces(const BlockState &state) noexcept {
  if (state.getView("bottom", "true") == "true")
    return true;
  for (Direction dir : detail::kHorizontalDirections) {
    if (state.getView(directionName(dir), "none") != "none")
      return true;
  }
  return false;
}

bool mossyCarpetCanSupportAtFace(World &world, Pos pos, Direction dir) {
  return dir == Direction::Up ? false : multifaceCanAttachTo(world, pos, dir);
}

BlockState mossyCarpetGetUpdatedState(BlockState state, World &world, Pos pos,
                                      bool createSides) {
  const bool isBase = state.getView("bottom", "true") == "true";
  createSides = createSides || isBase;
  std::optional<BlockState> aboveState;
  std::optional<BlockState> belowState;
  for (Direction dir : detail::kHorizontalDirections) {
    const std::string_view prop = directionName(dir);
    std::string_view side = "none";
    if (mossyCarpetCanSupportAtFace(world, pos, dir)) {
      side = createSides ? "low" : state.getView(prop, "none");
      if (side == "low") {
        if (!aboveState)
          aboveState = world.getBlock(pos.relative(Direction::Up));
        if (aboveState->is(Blocks::PALE_MOSS_CARPET) &&
            aboveState->getView(prop, "none") != "none" &&
            aboveState->getView("bottom", "true") != "true") {
          side = "tall";
        }
        if (!isBase) {
          if (!belowState)
            belowState = world.getBlock(pos.relative(Direction::Down));
          if (belowState->is(Blocks::PALE_MOSS_CARPET) &&
              belowState->getView(prop, "none") == "none") {
            side = "none";
          }
        }
      }
    }
    state = state.with(prop, side);
  }
  return state;
}

template <typename Fn>
BlockState mossyCarpetCreateTopperWithSideChance(World &world, Pos pos,
                                                 Fn &&sideSurvivalTest) {
  const Pos above = pos.relative(Direction::Up);
  const BlockState abovePrev = world.getBlock(above);
  const bool isMossyCarpetAbove = abovePrev.is(Blocks::PALE_MOSS_CARPET);
  const bool aboveNotBase =
      !isMossyCarpetAbove || abovePrev.getView("bottom", "true") != "true";
  BlockPlaceContext emptyCtx;
  const bool canPlaceAbove =
      isMossyCarpetAbove || abovePrev.block().canBeReplaced(abovePrev, emptyCtx);
  if (!aboveNotBase || !canPlaceAbove)
    return airState();

  const BlockState noCarpetBase =
      Blocks::PALE_MOSS_CARPET.defaultState().with("bottom", "false");
  BlockState aboveState =
      mossyCarpetGetUpdatedState(noCarpetBase, world, above, true);
  for (Direction dir : detail::kHorizontalDirections) {
    const std::string_view prop = directionName(dir);
    if (aboveState.getView(prop, "none") != "none" && !sideSurvivalTest()) {
      aboveState = aboveState.with(prop, "none");
    }
  }
  return (mossyCarpetHasFaces(aboveState) && aboveState != abovePrev)
             ? aboveState
             : airState();
}

std::optional<BlockState>
mossyCarpetGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  return mossyCarpetGetUpdatedState(block.defaultState(), world, ctx.targetPos,
                                    true);
}

void mossyCarpetSetPlacedBy(World &world, Pos pos, const BlockState &) {
  const BlockState topper = mossyCarpetCreateTopperWithSideChance(
      world, pos, [&] { return world.random.nextInt(2) == 0; });
  if (!topper.isAir()) {
    world.setBlock(pos.relative(Direction::Up), topper, 3);
  }
}

BlockState mossyCarpetUpdateShape(World &world, Pos pos, const BlockState &state,
                                  Direction, Pos, const BlockState &) {
  if (!mossyCarpetCanSurvive(world, pos, state))
    return airState();
  const BlockState next = mossyCarpetGetUpdatedState(state, world, pos, false);
  return mossyCarpetHasFaces(next) ? next : airState();
}

bool mossyCarpetIsValidBonemealTarget(const World &world, Pos pos,
                                      const BlockState &state) {
  if (state.getView("bottom", "true") != "true")
    return false;
  World &mutableWorld = const_cast<World &>(world);
  return !mossyCarpetCreateTopperWithSideChance(mutableWorld, pos,
                                                [] { return true; })
              .isAir();
}

bool mossyCarpetBonemeal(World &world, Pos pos, const BlockState &) {
  const BlockState topper =
      mossyCarpetCreateTopperWithSideChance(world, pos, [] { return true; });
  if (!topper.isAir()) {
    world.setBlock(pos.relative(Direction::Up), topper, 3);
    return true;
  }
  return false;
}

} // namespace

namespace detail {

void bindPlantAndFloraBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr BlockBehavioursBinderFn kBindPot =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &flowerPotUpdateShape;
      };
  static constexpr BlockBehavioursBinderFn kBindVeg =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &taggedSupportUpdateShape<kTagVegetation>;
      };
  static constexpr BlockBehavioursBinderFn kBindDry =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &taggedSupportUpdateShape<kTagDryVegetation>;
      };
  static constexpr BlockBehavioursBinderFn kBindAzalea =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &taggedSupportUpdateShape<kTagAzalea>;
      };
  static constexpr BlockBehavioursBinderFn kBindDouble =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &doublePlantUpdateShape;
      };
  static constexpr BlockBehavioursBinderFn kBindMushroom =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &mushroomUpdateShape;
      };
  static constexpr BlockBehavioursBinderFn kBindHugeMushroom =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &hugeMushroomUpdateShape;
      };
  static constexpr BlockBehavioursBinderFn kBindMultiface =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &multifaceUpdateShape;
      };

  static constexpr auto kEntries = std::to_array<BlockBehavioursEntry>({
      {&Blocks::FLOWER_POT, kBindPot},
      {&Blocks::POTTED_TORCHFLOWER, kBindPot},
      {&Blocks::POTTED_OAK_SAPLING, kBindPot},
      {&Blocks::POTTED_SPRUCE_SAPLING, kBindPot},
      {&Blocks::POTTED_BIRCH_SAPLING, kBindPot},
      {&Blocks::POTTED_JUNGLE_SAPLING, kBindPot},
      {&Blocks::POTTED_ACACIA_SAPLING, kBindPot},
      {&Blocks::POTTED_CHERRY_SAPLING, kBindPot},
      {&Blocks::POTTED_DARK_OAK_SAPLING, kBindPot},
      {&Blocks::POTTED_PALE_OAK_SAPLING, kBindPot},
      {&Blocks::POTTED_MANGROVE_PROPAGULE, kBindPot},
      {&Blocks::POTTED_FERN, kBindPot},
      {&Blocks::POTTED_DANDELION, kBindPot},
      {&Blocks::POTTED_GOLDEN_DANDELION, kBindPot},
      {&Blocks::POTTED_POPPY, kBindPot},
      {&Blocks::POTTED_BLUE_ORCHID, kBindPot},
      {&Blocks::POTTED_ALLIUM, kBindPot},
      {&Blocks::POTTED_AZURE_BLUET, kBindPot},
      {&Blocks::POTTED_RED_TULIP, kBindPot},
      {&Blocks::POTTED_ORANGE_TULIP, kBindPot},
      {&Blocks::POTTED_WHITE_TULIP, kBindPot},
      {&Blocks::POTTED_PINK_TULIP, kBindPot},
      {&Blocks::POTTED_OXEYE_DAISY, kBindPot},
      {&Blocks::POTTED_CORNFLOWER, kBindPot},
      {&Blocks::POTTED_LILY_OF_THE_VALLEY, kBindPot},
      {&Blocks::POTTED_WITHER_ROSE, kBindPot},
      {&Blocks::POTTED_RED_MUSHROOM, kBindPot},
      {&Blocks::POTTED_BROWN_MUSHROOM, kBindPot},
      {&Blocks::POTTED_DEAD_BUSH, kBindPot},
      {&Blocks::POTTED_CACTUS, kBindPot},
      {&Blocks::POTTED_BAMBOO, kBindPot},
      {&Blocks::POTTED_CRIMSON_FUNGUS, kBindPot},
      {&Blocks::POTTED_WARPED_FUNGUS, kBindPot},
      {&Blocks::POTTED_CRIMSON_ROOTS, kBindPot},
      {&Blocks::POTTED_WARPED_ROOTS, kBindPot},
      {&Blocks::POTTED_AZALEA_BUSH, kBindPot},
      {&Blocks::POTTED_FLOWERING_AZALEA_BUSH, kBindPot},
      {&Blocks::POTTED_OPEN_EYEBLOSSOM, kBindPot},
      {&Blocks::POTTED_CLOSED_EYEBLOSSOM, kBindPot},
      {&Blocks::DEAD_BUSH, kBindDry},
      {&Blocks::SHORT_DRY_GRASS, kBindDry},
      {&Blocks::TALL_DRY_GRASS, kBindDry},
      {&Blocks::WITHER_ROSE,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &taggedSupportUpdateShape<kTagWitherRose>;
       }},
      {&Blocks::LILY_PAD,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &lilyPadUpdateShape;
       }},
      {&Blocks::SHORT_GRASS, kBindVeg},
      {&Blocks::FERN, kBindVeg},
      {&Blocks::BUSH, kBindVeg},
      {&Blocks::FIREFLY_BUSH, kBindVeg},
      {&Blocks::PINK_PETALS, kBindVeg},
      {&Blocks::WILDFLOWERS, kBindVeg},
      {&Blocks::LEAF_LITTER,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &leafLitterUpdateShape;
       }},
      {&Blocks::AZALEA, kBindAzalea},
      {&Blocks::FLOWERING_AZALEA, kBindAzalea},
      {&Blocks::CRIMSON_ROOTS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &taggedSupportUpdateShape<kTagCrimsonRoots>;
       }},
      {&Blocks::WARPED_ROOTS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &taggedSupportUpdateShape<kTagWarpedRoots>;
       }},
      {&Blocks::NETHER_SPROUTS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &taggedSupportUpdateShape<kTagNetherSprouts>;
       }},
      {&Blocks::CACTUS_FLOWER,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &cactusFlowerUpdateShape;
       }},
      {&Blocks::TALL_GRASS, kBindDouble},
      {&Blocks::LARGE_FERN, kBindDouble},
      {&Blocks::PITCHER_PLANT, kBindDouble},
      {&Blocks::SUNFLOWER, kBindDouble},
      {&Blocks::LILAC, kBindDouble},
      {&Blocks::ROSE_BUSH, kBindDouble},
      {&Blocks::PEONY, kBindDouble},
      {&Blocks::MANGROVE_PROPAGULE,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &mangrovePropaguleUpdateShape;
       }},
      {&Blocks::BROWN_MUSHROOM, kBindMushroom},
      {&Blocks::RED_MUSHROOM, kBindMushroom},
      {&Blocks::CRIMSON_FUNGUS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &taggedSupportUpdateShape<kTagCrimsonFungus>;
       }},
      {&Blocks::WARPED_FUNGUS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &taggedSupportUpdateShape<kTagWarpedFungus>;
       }},
      {&Blocks::BROWN_MUSHROOM_BLOCK, kBindHugeMushroom},
      {&Blocks::RED_MUSHROOM_BLOCK, kBindHugeMushroom},
      {&Blocks::MUSHROOM_STEM, kBindHugeMushroom},
      {&Blocks::HANGING_ROOTS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &hangingRootsUpdateShape;
       }},
      {&Blocks::PALE_HANGING_MOSS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &hangingMossUpdateShape;
         beh.tick = &hangingMossTick;
       }},
      {&Blocks::SPORE_BLOSSOM,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &sporeBlossomUpdateShape;
       }},
      {&Blocks::PALE_MOSS_CARPET,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &mossyCarpetUpdateShape;
       }},
      {&Blocks::GLOW_LICHEN, kBindMultiface},
      {&Blocks::RESIN_CLUMP, kBindMultiface},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  if (!bindFromMap(kMap, block, b)) {
    if (block.isFlower() || block.isSapling())
      b.updateShape = &taggedSupportUpdateShape<kTagVegetation>;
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
  static constexpr BlockInteractionBinderFn kBindPot =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.useItemOn = &flowerPotUseItemOn;
        ib.useWithoutItem = &flowerPotUseWithoutItem;
      };
  static constexpr BlockInteractionBinderFn kBindVeg =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.canSurvive = &taggedSupportCanSurvive<kTagVegetation>;
        ib.getStateForPlacement =
            &taggedSupportGetStateForPlacement<kTagVegetation>;
      };
  static constexpr BlockInteractionBinderFn kBindDry =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.canSurvive = &taggedSupportCanSurvive<kTagDryVegetation>;
        ib.getStateForPlacement =
            &taggedSupportGetStateForPlacement<kTagDryVegetation>;
      };
  static constexpr BlockInteractionBinderFn kBindAzalea =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.canSurvive = &taggedSupportCanSurvive<kTagAzalea>;
        ib.getStateForPlacement =
            &taggedSupportGetStateForPlacement<kTagAzalea>;
        ib.isValidBonemealTarget = &azaleaIsValidBonemealTarget;
        ib.isBonemealSuccess = &azaleaIsBonemealSuccess;
        ib.performBonemeal = &azaleaBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindTallGrass =
      [](Block &b, BlockInteractionBehaviours &ib) {
        kBindVeg(b, ib);
        ib.isValidBonemealTarget = &tallGrassIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &tallGrassBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindDoublePlant =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.canSurvive = &doublePlantCanSurvive;
        ib.getStateForPlacement = &doublePlantGetStateForPlacement;
        ib.setPlacedBy = &doublePlantSetPlacedBy;
        ib.playerWillDestroy = &doublePlantPlayerWillDestroy;
      };
  static constexpr BlockInteractionBinderFn kBindTallFlower =
      [](Block &b, BlockInteractionBehaviours &ib) {
        kBindDoublePlant(b, ib);
        ib.isValidBonemealTarget = &alwaysValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &tallFlowerBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindFlowerBed =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.canSurvive = &taggedSupportCanSurvive<kTagVegetation>;
        ib.canBeReplaced = &segmentableCanBeReplaced<kPropFlowerAmount>;
        ib.getStateForPlacement =
            &segmentableGetStateForPlacement<
                kPropFlowerAmount, &taggedSupportCanSurvive<kTagVegetation>>;
        ib.isValidBonemealTarget = &alwaysValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &flowerBedBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindBush =
      [](Block &b, BlockInteractionBehaviours &ib) {
        kBindVeg(b, ib);
        ib.isValidBonemealTarget = &bushSpreadIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &bushSpreadBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindMushroom =
      [](Block &, BlockInteractionBehaviours &ib) {
        // TODO(Batch 2)：performBonemeal 需放置 huge_mushroom Feature（WorldGenRegion 阻塞）。
        ib.canSurvive = &mushroomCanSurvive;
        ib.getStateForPlacement = &mushroomGetStateForPlacement;
        ib.isValidBonemealTarget = &mushroomIsValidBonemealTarget;
        ib.isBonemealSuccess = &mushroomIsBonemealSuccess;
      };
  static constexpr BlockInteractionBinderFn kBindHugeMushroom =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.getStateForPlacement = &hugeMushroomGetStateForPlacement;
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

  static constexpr auto kEntries = std::to_array<BlockInteractionEntry>({
      {&Blocks::FLOWER_POT, kBindPot},
      {&Blocks::POTTED_TORCHFLOWER, kBindPot},
      {&Blocks::POTTED_OAK_SAPLING, kBindPot},
      {&Blocks::POTTED_SPRUCE_SAPLING, kBindPot},
      {&Blocks::POTTED_BIRCH_SAPLING, kBindPot},
      {&Blocks::POTTED_JUNGLE_SAPLING, kBindPot},
      {&Blocks::POTTED_ACACIA_SAPLING, kBindPot},
      {&Blocks::POTTED_CHERRY_SAPLING, kBindPot},
      {&Blocks::POTTED_DARK_OAK_SAPLING, kBindPot},
      {&Blocks::POTTED_PALE_OAK_SAPLING, kBindPot},
      {&Blocks::POTTED_MANGROVE_PROPAGULE, kBindPot},
      {&Blocks::POTTED_FERN, kBindPot},
      {&Blocks::POTTED_DANDELION, kBindPot},
      {&Blocks::POTTED_GOLDEN_DANDELION, kBindPot},
      {&Blocks::POTTED_POPPY, kBindPot},
      {&Blocks::POTTED_BLUE_ORCHID, kBindPot},
      {&Blocks::POTTED_ALLIUM, kBindPot},
      {&Blocks::POTTED_AZURE_BLUET, kBindPot},
      {&Blocks::POTTED_RED_TULIP, kBindPot},
      {&Blocks::POTTED_ORANGE_TULIP, kBindPot},
      {&Blocks::POTTED_WHITE_TULIP, kBindPot},
      {&Blocks::POTTED_PINK_TULIP, kBindPot},
      {&Blocks::POTTED_OXEYE_DAISY, kBindPot},
      {&Blocks::POTTED_CORNFLOWER, kBindPot},
      {&Blocks::POTTED_LILY_OF_THE_VALLEY, kBindPot},
      {&Blocks::POTTED_WITHER_ROSE, kBindPot},
      {&Blocks::POTTED_RED_MUSHROOM, kBindPot},
      {&Blocks::POTTED_BROWN_MUSHROOM, kBindPot},
      {&Blocks::POTTED_DEAD_BUSH, kBindPot},
      {&Blocks::POTTED_CACTUS, kBindPot},
      {&Blocks::POTTED_BAMBOO, kBindPot},
      {&Blocks::POTTED_CRIMSON_FUNGUS, kBindPot},
      {&Blocks::POTTED_WARPED_FUNGUS, kBindPot},
      {&Blocks::POTTED_CRIMSON_ROOTS, kBindPot},
      {&Blocks::POTTED_WARPED_ROOTS, kBindPot},
      {&Blocks::POTTED_AZALEA_BUSH, kBindPot},
      {&Blocks::POTTED_FLOWERING_AZALEA_BUSH, kBindPot},
      {&Blocks::POTTED_OPEN_EYEBLOSSOM, kBindPot},
      {&Blocks::POTTED_CLOSED_EYEBLOSSOM, kBindPot},
      {&Blocks::WITHER_ROSE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &taggedSupportCanSurvive<kTagWitherRose>;
         ib.getStateForPlacement =
             &taggedSupportGetStateForPlacement<kTagWitherRose>;
       }},
      {&Blocks::LILY_PAD,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &lilyPadCanSurvive;
         ib.getStateForPlacement = &lilyPadGetStateForPlacement;
       }},
      {&Blocks::DEAD_BUSH, kBindDry},
      {&Blocks::CRIMSON_ROOTS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &taggedSupportCanSurvive<kTagCrimsonRoots>;
         ib.getStateForPlacement =
             &taggedSupportGetStateForPlacement<kTagCrimsonRoots>;
       }},
      {&Blocks::WARPED_ROOTS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &taggedSupportCanSurvive<kTagWarpedRoots>;
         ib.getStateForPlacement =
             &taggedSupportGetStateForPlacement<kTagWarpedRoots>;
       }},
      {&Blocks::NETHER_SPROUTS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &taggedSupportCanSurvive<kTagNetherSprouts>;
         ib.getStateForPlacement =
             &taggedSupportGetStateForPlacement<kTagNetherSprouts>;
       }},
      {&Blocks::CACTUS_FLOWER,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &cactusFlowerCanSurvive;
         ib.getStateForPlacement = &cactusFlowerGetStateForPlacement;
       }},
      {&Blocks::LEAF_LITTER,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &leafLitterCanSurvive;
         ib.canBeReplaced = &segmentableCanBeReplaced<kPropSegmentAmount>;
         ib.getStateForPlacement =
             &segmentableGetStateForPlacement<kPropSegmentAmount,
                                              &leafLitterCanSurvive>;
       }},
      {&Blocks::MANGROVE_PROPAGULE,
       [](Block &, BlockInteractionBehaviours &ib) {
         // `MangrovePropaguleBlock` 只覆写 `performBonemeal`，判定沿用 `SaplingBlock`。
         ib.canSurvive = &mangrovePropaguleCanSurvive;
         ib.getStateForPlacement = &mangrovePropaguleGetStateForPlacement;
         ib.isValidBonemealTarget = &saplingIsValidBonemealTarget;
         ib.isBonemealSuccess = &saplingIsBonemealSuccess;
         ib.performBonemeal = &mangrovePropaguleBonemeal;
       }},
      {&Blocks::MANGROVE_LEAVES,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &mangroveLeavesIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &mangroveLeavesBonemeal;
       }},
      {&Blocks::AZALEA, kBindAzalea},
      {&Blocks::FLOWERING_AZALEA, kBindAzalea},
      {&Blocks::SHORT_GRASS, kBindTallGrass},
      {&Blocks::FERN, kBindTallGrass},
      {&Blocks::TALL_GRASS, kBindDoublePlant},
      {&Blocks::LARGE_FERN, kBindDoublePlant},
      {&Blocks::SUNFLOWER, kBindTallFlower},
      {&Blocks::LILAC, kBindTallFlower},
      {&Blocks::ROSE_BUSH, kBindTallFlower},
      {&Blocks::PEONY, kBindTallFlower},
      {&Blocks::PITCHER_PLANT, kBindDoublePlant},
      {&Blocks::PINK_PETALS, kBindFlowerBed},
      {&Blocks::WILDFLOWERS, kBindFlowerBed},
      {&Blocks::BUSH, kBindBush},
      {&Blocks::FIREFLY_BUSH, kBindBush},
      {&Blocks::SHORT_DRY_GRASS,
       [](Block &b, BlockInteractionBehaviours &ib) {
         kBindDry(b, ib);
         ib.isValidBonemealTarget = &shortDryGrassIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &shortDryGrassBonemeal;
       }},
      {&Blocks::TALL_DRY_GRASS,
       [](Block &b, BlockInteractionBehaviours &ib) {
         kBindDry(b, ib);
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
      {&Blocks::HANGING_ROOTS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &hangingRootsCanSurvive;
         ib.getStateForPlacement = &hangingRootsGetStateForPlacement;
       }},
      {&Blocks::PALE_HANGING_MOSS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &hangingMossCanSurvive;
         ib.getStateForPlacement = &hangingMossGetStateForPlacement;
         ib.isValidBonemealTarget = &hangingMossIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &hangingMossBonemeal;
       }},
      {&Blocks::SPORE_BLOSSOM,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &sporeBlossomCanSurvive;
         ib.getStateForPlacement = &sporeBlossomGetStateForPlacement;
       }},
      {&Blocks::NETHERRACK,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &netherrackIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &netherrackBonemeal;
       }},
      {&Blocks::RED_MUSHROOM, kBindMushroom},
      {&Blocks::BROWN_MUSHROOM, kBindMushroom},
      {&Blocks::CRIMSON_FUNGUS,
       [](Block &, BlockInteractionBehaviours &ib) {
         // TODO: performBonemeal requires huge_fungus ConfiguredFeature on WorldGenRegion.
         ib.canSurvive = &taggedSupportCanSurvive<kTagCrimsonFungus>;
         ib.getStateForPlacement =
             &taggedSupportGetStateForPlacement<kTagCrimsonFungus>;
         ib.isValidBonemealTarget = &netherFungusIsValidBonemealTarget;
         ib.isBonemealSuccess = &netherFungusIsBonemealSuccess;
       }},
      {&Blocks::WARPED_FUNGUS,
       [](Block &, BlockInteractionBehaviours &ib) {
         // TODO: performBonemeal requires huge_fungus ConfiguredFeature on WorldGenRegion.
         ib.canSurvive = &taggedSupportCanSurvive<kTagWarpedFungus>;
         ib.getStateForPlacement =
             &taggedSupportGetStateForPlacement<kTagWarpedFungus>;
         ib.isValidBonemealTarget = &netherFungusIsValidBonemealTarget;
         ib.isBonemealSuccess = &netherFungusIsBonemealSuccess;
       }},
      {&Blocks::BROWN_MUSHROOM_BLOCK, kBindHugeMushroom},
      {&Blocks::RED_MUSHROOM_BLOCK, kBindHugeMushroom},
      {&Blocks::MUSHROOM_STEM, kBindHugeMushroom},
      {&Blocks::CRIMSON_NYLIUM, kBindAboveAir}, // TODO: performBonemeal requires NetherFeatures vegetation feature.
      {&Blocks::WARPED_NYLIUM, kBindAboveAir},  // TODO: performBonemeal requires NetherFeatures vegetation feature.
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
      {&Blocks::PALE_MOSS_CARPET,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &mossyCarpetGetStateForPlacement;
         ib.canSurvive = &mossyCarpetCanSurvive;
         ib.setPlacedBy = &mossyCarpetSetPlacedBy;
         ib.isValidBonemealTarget = &mossyCarpetIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &mossyCarpetBonemeal;
       }},
      {&Blocks::GLOW_LICHEN,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canBeReplaced = &multifaceCanBeReplaced;
         ib.getStateForPlacement = &multifaceGetStateForPlacementCtx;
         ib.canSurvive = &multifaceCanSurvive;
         ib.isValidBonemealTarget = &glowLichenIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &glowLichenBonemeal;
       }},
      {&Blocks::RESIN_CLUMP,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canBeReplaced = &multifaceCanBeReplaced;
         ib.getStateForPlacement = &multifaceGetStateForPlacementCtx;
         ib.canSurvive = &multifaceCanSurvive;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockInteractionEntry>(kEntries));
  if (!bindFromMap(kMap, block, i)) {
    if (block.isSapling()) {
      kBindVeg(block, i);
      i.isValidBonemealTarget = &saplingIsValidBonemealTarget;
      i.isBonemealSuccess = &saplingIsBonemealSuccess;
      i.performBonemeal = &saplingBonemeal;
    } else if (block.isFlower()) {
      kBindVeg(block, i);
    }
  }
}

void bindFloraEntityBehaviours(Block &block, BlockEntityBehaviours &e) {
  if (&block == &Blocks::WITHER_ROSE) {
    e.entityInside = &witherRoseEntityInside;
  } else if (&block == &Blocks::LILY_PAD) {
    e.entityInside = &lilyPadEntityInside;
  }
  bindCropEntityBehaviours(block, e);
  bindGrowingPlantEntityBehaviours(block, e);
}

} // namespace detail
} // namespace tuff
