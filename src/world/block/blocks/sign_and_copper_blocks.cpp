// 告示牌 / 悬挂告示牌、铜傀儡雕像与避雷针家族：
// `StandingSignBlock`、`WallSignBlock`、`CeilingHangingSignBlock`、
// `WallHangingSignBlock`、`CopperGolemStatueBlock`（含氧化/涂蜡）与 `LightningRodBlock`。

#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tuff {
namespace {

// ---------------------------------------------------------------------------
// 通用几何与水淹辅助
// ---------------------------------------------------------------------------
bool isBlockSolidForSign(const BlockState &state) {
  return blocksMotion(state) || state.block().metadata().forceSolid;
}

bool isHorizontalDir(Direction d) noexcept {
  return d == Direction::North || d == Direction::South ||
         d == Direction::West || d == Direction::East;
}

int axisOfDir(Direction d) noexcept {
  switch (d) {
  case Direction::East:
  case Direction::West:
    return 0;
  case Direction::Up:
  case Direction::Down:
    return 1;
  case Direction::North:
  case Direction::South:
    return 2;
  }
  return 1;
}

// 对应 26.1 `Direction.fromYRot(double)`：`from2DDataValue(Mth.floor(yRot / 90.0 + 0.5) & 3)`。
Direction horizontalDirectionFromYaw(float yaw) noexcept {
  static constexpr std::array<Direction, 4> k2DDirs{
      Direction::South, Direction::West, Direction::North, Direction::East};
  const int idx =
      static_cast<int>(std::floor(static_cast<double>(yaw) / 90.0 + 0.5)) & 3;
  return k2DDirs[static_cast<std::size_t>(idx)];
}

// 对应 26.1 `RotationSegment.convertToSegment(float)`：Java `Math.round(float)` 为 `floor(x + 0.5f)`。
int rotationSegmentFromDegrees(float degrees) noexcept {
  const float scaled = degrees * (16.0f / 360.0f);
  return static_cast<int>(std::floor(scaled + 0.5f)) & 15;
}

// 对应 26.1 `RotationSegment.convertToSegment(Direction)`：`direction.get2DDataValue() << 2`。
int rotationSegmentFromDirection(Direction dir) noexcept {
  switch (dir) {
  case Direction::South:
    return 0;
  case Direction::West:
    return 4;
  case Direction::North:
    return 8;
  case Direction::East:
    return 12;
  default:
    return 0;
  }
}

// 对应 26.1 `RotationSegment.convertToDirection(int)`（返回其水平轴：0=Z, 4=X, 8=Z, 12=X；其余为 -1）。
int rotationSegmentCardinalAxis(int segment) noexcept {
  if (segment == 0 || segment == 8)
    return 2; // North / South -> Z
  if (segment == 4 || segment == 12)
    return 0; // East / West -> X
  return -1;
}

void scheduleWaterloggedFluidTick(World &world, Pos pos,
                                  const BlockState &state) {
  if (waterloggedOf(state)) {
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  }
}

// ---------------------------------------------------------------------------
// Signs & Hanging Signs (48 blocks: 12 wood types x 4 variants)
// ---------------------------------------------------------------------------
struct SignWoodFamily {
  const Block *standing;
  const Block *wall;
  const Block *ceilingHanging;
  const Block *wallHanging;
};

constexpr std::array<SignWoodFamily, 12> kSignFamilies{{
    {&Blocks::OAK_SIGN, &Blocks::OAK_WALL_SIGN, &Blocks::OAK_HANGING_SIGN,
     &Blocks::OAK_WALL_HANGING_SIGN},
    {&Blocks::SPRUCE_SIGN, &Blocks::SPRUCE_WALL_SIGN,
     &Blocks::SPRUCE_HANGING_SIGN, &Blocks::SPRUCE_WALL_HANGING_SIGN},
    {&Blocks::BIRCH_SIGN, &Blocks::BIRCH_WALL_SIGN, &Blocks::BIRCH_HANGING_SIGN,
     &Blocks::BIRCH_WALL_HANGING_SIGN},
    {&Blocks::ACACIA_SIGN, &Blocks::ACACIA_WALL_SIGN,
     &Blocks::ACACIA_HANGING_SIGN, &Blocks::ACACIA_WALL_HANGING_SIGN},
    {&Blocks::CHERRY_SIGN, &Blocks::CHERRY_WALL_SIGN,
     &Blocks::CHERRY_HANGING_SIGN, &Blocks::CHERRY_WALL_HANGING_SIGN},
    {&Blocks::JUNGLE_SIGN, &Blocks::JUNGLE_WALL_SIGN,
     &Blocks::JUNGLE_HANGING_SIGN, &Blocks::JUNGLE_WALL_HANGING_SIGN},
    {&Blocks::DARK_OAK_SIGN, &Blocks::DARK_OAK_WALL_SIGN,
     &Blocks::DARK_OAK_HANGING_SIGN, &Blocks::DARK_OAK_WALL_HANGING_SIGN},
    {&Blocks::PALE_OAK_SIGN, &Blocks::PALE_OAK_WALL_SIGN,
     &Blocks::PALE_OAK_HANGING_SIGN, &Blocks::PALE_OAK_WALL_HANGING_SIGN},
    {&Blocks::MANGROVE_SIGN, &Blocks::MANGROVE_WALL_SIGN,
     &Blocks::MANGROVE_HANGING_SIGN, &Blocks::MANGROVE_WALL_HANGING_SIGN},
    {&Blocks::BAMBOO_SIGN, &Blocks::BAMBOO_WALL_SIGN,
     &Blocks::BAMBOO_HANGING_SIGN, &Blocks::BAMBOO_WALL_HANGING_SIGN},
    {&Blocks::CRIMSON_SIGN, &Blocks::CRIMSON_WALL_SIGN,
     &Blocks::CRIMSON_HANGING_SIGN, &Blocks::CRIMSON_WALL_HANGING_SIGN},
    {&Blocks::WARPED_SIGN, &Blocks::WARPED_WALL_SIGN,
     &Blocks::WARPED_HANGING_SIGN, &Blocks::WARPED_WALL_HANGING_SIGN},
}};

const Block *wallSignForStanding(const Block &standing) {
  static const phmap::flat_hash_map<const Block *, const Block *> kMap = [] {
    phmap::flat_hash_map<const Block *, const Block *> m;
    m.reserve(kSignFamilies.size());
    for (const auto &f : kSignFamilies)
      m.emplace(f.standing, f.wall);
    return m;
  }();
  const auto it = kMap.find(&standing);
  return it != kMap.end() ? it->second : nullptr;
}

const Block *wallHangingSignForCeiling(const Block &ceiling) {
  static const phmap::flat_hash_map<const Block *, const Block *> kMap = [] {
    phmap::flat_hash_map<const Block *, const Block *> m;
    m.reserve(kSignFamilies.size());
    for (const auto &f : kSignFamilies)
      m.emplace(f.ceilingHanging, f.wallHanging);
    return m;
  }();
  const auto it = kMap.find(&ceiling);
  return it != kMap.end() ? it->second : nullptr;
}

bool standingSignCanSurvive(World &world, Pos pos, const BlockState &) {
  return isBlockSolidForSign(world.getBlock(pos.relative(Direction::Down)));
}

BlockState standingSignUpdateShape(World &world, Pos pos,
                                   const BlockState &state, Direction direction,
                                   Pos, const BlockState &) {
  scheduleWaterloggedFluidTick(world, pos, state);
  return (direction == Direction::Down &&
          !standingSignCanSurvive(world, pos, state))
             ? airState()
             : state;
}

bool wallSignCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction facing = directionOf(state, Direction::North);
  return isBlockSolidForSign(world.getBlock(pos.relative(opposite(facing))));
}

BlockState wallSignUpdateShape(World &world, Pos pos, const BlockState &state,
                               Direction direction, Pos, const BlockState &) {
  scheduleWaterloggedFluidTick(world, pos, state);
  return (opposite(direction) == directionOf(state, Direction::North) &&
          !wallSignCanSurvive(world, pos, state))
             ? airState()
             : state;
}

std::optional<BlockState>
wallSignGetStateForPlacement(World &world, const Block &block,
                             const BlockPlaceContext &ctx) {
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (!isHorizontalDir(d))
      continue;
    const Direction facing = opposite(d);
    const BlockState candidate =
        block.defaultState().with("facing", directionName(facing));
    if (wallSignCanSurvive(world, ctx.targetPos, candidate))
      return detail::applyStandardWaterlogging(world, ctx.targetPos, candidate);
  }
  return std::nullopt;
}

BlockState standingSignSelfPlacementState(World &world, const Block &block,
                                          const BlockPlaceContext &ctx) {
  const int seg = rotationSegmentFromDegrees(ctx.playerYaw + 180.0f);
  return detail::applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with("rotation", std::to_string(seg)));
}

// 对应 `SignItem`（`StandingAndWallBlockItem(standing, wall, Direction.DOWN)`）：
// 本引擎由 `StandingSign` 主方块承载物品放置分派，按视线方向尝试站立或贴墙形态。
std::optional<BlockState>
standingSignGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Up)
      continue;
    if (d == Direction::Down) {
      const BlockState candidate =
          standingSignSelfPlacementState(world, block, ctx);
      if (standingSignCanSurvive(world, ctx.targetPos, candidate))
        return candidate;
    } else if (const Block *wallBlock = wallSignForStanding(block)) {
      if (auto wall = wallSignGetStateForPlacement(world, *wallBlock, ctx))
        return wall;
    }
  }
  return std::nullopt;
}

bool ceilingHangingSignCanSurvive(World &world, Pos pos, const BlockState &) {
  const Pos abovePos = pos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);
  // 26.1 `CeilingHangingSignBlock` 与 `WallHangingSignBlock` 无碰撞体积但覆写了
  // `getBlockSupportShape` 返回轮廓，使其底面始终满足 `SupportType.CENTER`。
  if (world.hasBlockTag(aboveState, "minecraft:all_hanging_signs")
          .value_or(false)) {
    return true;
  }
  if (aboveState.block().isLeaves())
    return false;
  return faceSturdy(world, abovePos, aboveState, Direction::Down,
                    SupportType::Center);
}

BlockState ceilingHangingSignUpdateShape(World &world, Pos pos,
                                         const BlockState &state,
                                         Direction direction, Pos,
                                         const BlockState &) {
  scheduleWaterloggedFluidTick(world, pos, state);
  return (direction == Direction::Up &&
          !ceilingHangingSignCanSurvive(world, pos, state))
             ? airState()
             : state;
}

bool wallHangingSignCanAttachTo(World &world, Pos attachPos,
                                Direction attachFace, Direction selfFacing) {
  const BlockState attachState = world.getBlock(attachPos);
  if (world.hasBlockTag(attachState, "minecraft:wall_hanging_signs")
          .value_or(false)) {
    return axisOfDir(directionOf(attachState, Direction::North)) ==
           axisOfDir(selfFacing);
  }
  if (attachState.block().isLeaves())
    return false;
  return faceSturdy(world, attachPos, attachState, attachFace,
                    SupportType::Full);
}

// 对应 `WallHangingSignBlock.canPlace`（`WallHangingSignBlock.java:108-119`）。
// 注意：26.1 原版 `WallHangingSignBlock` **未覆写** `canSurvive`（继承 `BlockBehaviour` 返回 true），
// 因此已放置的墙挂牌在侧面方块被拆掉后不会自动掉落；仅在放置阶段校验 `canPlace`。
bool wallHangingSignCanPlace(World &world, Pos pos, const BlockState &state) {
  const Direction facing = directionOf(state, Direction::North);
  const Direction cw = detail::clockwise(facing);
  const Direction ccw = detail::counterClockwise(facing);
  return wallHangingSignCanAttachTo(world, pos.relative(cw), ccw, facing) ||
         wallHangingSignCanAttachTo(world, pos.relative(ccw), cw, facing);
}

BlockState wallHangingSignUpdateShape(World &world, Pos pos,
                                      const BlockState &state,
                                      Direction direction, Pos,
                                      const BlockState &) {
  scheduleWaterloggedFluidTick(world, pos, state);
  const Direction cw =
      detail::clockwise(directionOf(state, Direction::North));
  if (axisOfDir(direction) == axisOfDir(cw) &&
      !state.block().canSurvive(world, pos, state)) {
    return airState();
  }
  return state;
}

std::optional<BlockState>
wallHangingSignGetStateForPlacement(World &world, const Block &block,
                                    const BlockPlaceContext &ctx) {
  const int clickedAxis = axisOfDir(ctx.clickedFace);
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (isHorizontalDir(d) && axisOfDir(d) != clickedAxis) {
      const Direction facing = opposite(d);
      const BlockState candidate =
          block.defaultState().with("facing", directionName(facing));
      if (candidate.block().canSurvive(world, ctx.targetPos, candidate) &&
          wallHangingSignCanPlace(world, ctx.targetPos, candidate)) {
        return detail::applyStandardWaterlogging(world, ctx.targetPos,
                                                 candidate);
      }
    }
  }
  return std::nullopt;
}

BlockState ceilingHangingSignSelfPlacementState(World &world,
                                                const Block &block,
                                                const BlockPlaceContext &ctx) {
  const Pos abovePos = ctx.targetPos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);
  const bool isBelowHangingSign =
      world.hasBlockTag(aboveState, "minecraft:all_hanging_signs")
          .value_or(false);
  const Direction playerDir = horizontalDirectionFromYaw(ctx.playerYaw);
  const int playerAxis = axisOfDir(playerDir);
  // 26.1 `CeilingHangingSignBlock.getStateForPlacement`：检查上方碰撞箱底面是否整面实心，
  // 若非整面实心或玩家潜行则默认 `attached=true`（除非挂在同轴悬挂告示牌下方且未潜行）。
  bool attachedToMiddle =
      !faceSturdy(world, abovePos, aboveState, Direction::Down,
                  SupportType::Full) ||
      ctx.sneaking;
  if (isBelowHangingSign && !ctx.sneaking) {
    if (aboveState.hasProperty("facing")) {
      const Direction aboveDir = directionOf(aboveState, Direction::North);
      if (axisOfDir(aboveDir) == playerAxis)
        attachedToMiddle = false;
    } else if (aboveState.hasProperty("rotation")) {
      const int seg = detail::parseIntProp(aboveState, "rotation", 0);
      if (rotationSegmentCardinalAxis(seg) == playerAxis)
        attachedToMiddle = false;
    }
  }
  const int rotationSegment =
      !attachedToMiddle
          ? rotationSegmentFromDirection(opposite(playerDir))
          : rotationSegmentFromDegrees(ctx.playerYaw + 180.0f);
  return detail::applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState()
          .with("attached", attachedToMiddle ? "true" : "false")
          .with("rotation", std::to_string(rotationSegment)));
}

// 对应 `HangingSignItem`（`StandingAndWallBlockItem(ceiling, wall, Direction.UP)`）。
std::optional<BlockState>
ceilingHangingSignGetStateForPlacement(World &world, const Block &block,
                                         const BlockPlaceContext &ctx) {
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Down)
      continue;
    if (d == Direction::Up) {
      const BlockState candidate =
          ceilingHangingSignSelfPlacementState(world, block, ctx);
      if (ceilingHangingSignCanSurvive(world, ctx.targetPos, candidate))
        return candidate;
    } else if (const Block *wallBlock = wallHangingSignForCeiling(block)) {
      if (auto wall =
              wallHangingSignGetStateForPlacement(world, *wallBlock, ctx)) {
        return wall;
      }
    }
  }
  return std::nullopt;
}

// ---------------------------------------------------------------------------
// Copper Golem Statues (8 blocks: 4 weathering + 4 waxed)
// ---------------------------------------------------------------------------
bool isWaxedCopperGolemStatue(const Block &block) noexcept {
  return &block == &Blocks::WAXED_COPPER_GOLEM_STATUE ||
         &block == &Blocks::WAXED_EXPOSED_COPPER_GOLEM_STATUE ||
         &block == &Blocks::WAXED_WEATHERED_COPPER_GOLEM_STATUE ||
         &block == &Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE;
}

bool isUnwaxedCopperGolemStatue(const Block &block) noexcept {
  return &block == &Blocks::COPPER_GOLEM_STATUE ||
         &block == &Blocks::EXPOSED_COPPER_GOLEM_STATUE ||
         &block == &Blocks::WEATHERED_COPPER_GOLEM_STATUE ||
         &block == &Blocks::OXIDIZED_COPPER_GOLEM_STATUE;
}

bool isCopperGolemStatue(const Block &block) noexcept {
  return isUnwaxedCopperGolemStatue(block) || isWaxedCopperGolemStatue(block);
}

std::optional<BlockState>
copperGolemStatueGetStateForPlacement(World &world, const Block &block,
                                      const BlockPlaceContext &ctx) {
  return detail::applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with(
          "facing", directionName(opposite(ctx.horizontalFacing))));
}

BlockState copperGolemStatueUpdateShape(World &world, Pos pos,
                                        const BlockState &state, Direction, Pos,
                                        const BlockState &) {
  scheduleWaterloggedFluidTick(world, pos, state);
  return state;
}

bool isAxeStack(const ItemStack *held) noexcept {
  return held && !held->empty() && held->item() &&
         held->item()->behavior() == ItemBehaviorKind::Axe;
}

bool copperGolemStatueCyclePose(World &world, Pos pos, const BlockState &state,
                                Entity *sourceEntity) {
  const std::uint8_t curPose = static_cast<std::uint8_t>(
      propertyValue(state, PropertyKind::CopperGolemPose, 0));
  const std::uint8_t nextPose = static_cast<std::uint8_t>((curPose + 1) % 4);
  const BlockState nextState =
      state.with(PropertyKind::CopperGolemPose, nextPose);
  world.playSound("minecraft:entity.copper_golem_become_statue",
                  SoundSource::Blocks, pos, 1.0f, 1.0f);
  world.setBlock(pos, nextState, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(sourceEntity, nextState));
  return true;
}

bool copperGolemStatueUseItemOn(World &world, Pos pos, const BlockState &state,
                                const BlockUseContext &ctx) {
  const ItemStack *held =
      (ctx.heldItem && !ctx.heldItem->empty()) ? ctx.heldItem : nullptr;
  if (!held)
    return false;
  if (isAxeStack(held)) {
    if (state.is(Blocks::COPPER_GOLEM_STATUE)) {
      std::shared_ptr<CopperGolem> golem;
      if (auto be = world.getBlockEntity<CopperGolemStatueBlockEntity>(pos)) {
        golem = be->removeStatue(world, pos, state);
      } else {
        CopperGolemStatueBlockEntity fallback(pos, state);
        golem = fallback.removeStatue(world, pos, state);
      }
      if (golem) {
        if (!ctx.creative && ctx.getHotbarSlot && ctx.setHotbarSlot &&
            ctx.selectedHotbarSlot >= 0 && ctx.selectedHotbarSlot <= 8) {
          ItemStack axe = ctx.getHotbarSlot(ctx.selectedHotbarSlot);
          if (isAxeStack(&axe)) {
            axe.hurtAndBreak(1, false, &world.random);
            ctx.setHotbarSlot(ctx.selectedHotbarSlot, std::move(axe));
          }
        }
        return true;
      }
    }
    return false;
  }
  if (!isWaxedCopperGolemStatue(state.block()) &&
      held->id() == "minecraft:honeycomb") {
    return false;
  }
  return copperGolemStatueCyclePose(world, pos, state, ctx.sourceEntity);
}

bool copperGolemStatueUseWithoutItem(World &world, Pos pos,
                                     const BlockState &state,
                                     const BlockUseContext &ctx) {
  if (ctx.heldItem && !ctx.heldItem->empty()) {
    if (isAxeStack(ctx.heldItem))
      return false;
    if (!isWaxedCopperGolemStatue(state.block()) &&
        ctx.heldItem->id() == "minecraft:honeycomb") {
      return false;
    }
  }
  return copperGolemStatueCyclePose(world, pos, state, ctx.sourceEntity);
}

// ---------------------------------------------------------------------------
// Lightning Rods (8 blocks: 4 weathering + 4 waxed)
// ---------------------------------------------------------------------------
bool isLightningRod(const Block &block) noexcept {
  return block.shortName().ends_with("lightning_rod");
}

std::optional<BlockState>
lightningRodGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  return detail::applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with("facing", directionName(ctx.clickedFace)));
}

void lightningRodOnPlace(World &world, Pos pos, const BlockState &state,
                         const BlockState &oldState, bool) {
  if (!state.sameBlock(oldState) && poweredOf(state) &&
      !world.hasScheduledTick(pos, state.block())) {
    world.scheduleTick(pos, state.block(), 8);
  }
}

void lightningRodAffectRemoval(World &world, Pos pos, const BlockState &state,
                               bool) {
  if (poweredOf(state)) {
    const Direction front = opposite(directionOf(state, Direction::Up));
    world.updateNeighborsAt(pos.relative(front), state.block());
  }
}

BlockState lightningRodUpdateShape(World &world, Pos pos,
                                   const BlockState &state, Direction, Pos,
                                   const BlockState &) {
  scheduleWaterloggedFluidTick(world, pos, state);
  return state;
}

} // namespace

namespace detail {

void bindSignAndCopperBehaviours(Block &block, BlockBehaviours &b) {
  if (block.isSign()) {
    const std::string_view n = block.shortName();
    if (n.ends_with("_wall_hanging_sign")) {
      b.updateShape = &wallHangingSignUpdateShape;
    } else if (n.ends_with("_hanging_sign")) {
      b.updateShape = &ceilingHangingSignUpdateShape;
    } else if (n.ends_with("_wall_sign")) {
      b.updateShape = &wallSignUpdateShape;
    } else if (n.ends_with("_sign")) {
      b.updateShape = &standingSignUpdateShape;
    }
    return;
  }

  if (isCopperGolemStatue(block)) {
    b.updateShape = &copperGolemStatueUpdateShape;
    return;
  }

  if (isLightningRod(block)) {
    b.onPlace = &lightningRodOnPlace;
    b.affectNeighborsAfterRemoval = &lightningRodAffectRemoval;
    b.updateShape = &lightningRodUpdateShape;
  }
}

void bindSignAndCopperRandomTick(Block &, BlockBehaviours &) {
  // 铜傀儡雕像与避雷针的 `WeatheringCopper` 随机刻已由
  // `dripstone_and_crystal_blocks.cpp` 的 `kCopperStages` 统一绑定。
}

void bindSignAndCopperInteractions(Block &block,
                                   BlockInteractionBehaviours &i) {
  if (block.isSign()) {
    const std::string_view n = block.shortName();
    if (n.ends_with("_wall_hanging_sign")) {
      i.getStateForPlacement = &wallHangingSignGetStateForPlacement;
    } else if (n.ends_with("_hanging_sign")) {
      i.getStateForPlacement = &ceilingHangingSignGetStateForPlacement;
      i.canSurvive = &ceilingHangingSignCanSurvive;
    } else if (n.ends_with("_wall_sign")) {
      i.getStateForPlacement = &wallSignGetStateForPlacement;
      i.canSurvive = &wallSignCanSurvive;
    } else if (n.ends_with("_sign")) {
      i.getStateForPlacement = &standingSignGetStateForPlacement;
      i.canSurvive = &standingSignCanSurvive;
    }
    return;
  }

  if (isCopperGolemStatue(block)) {
    i.getStateForPlacement = &copperGolemStatueGetStateForPlacement;
    i.useItemOn = &copperGolemStatueUseItemOn;
    i.useWithoutItem = &copperGolemStatueUseWithoutItem;
    return;
  }

  if (isLightningRod(block)) {
    i.getStateForPlacement = &lightningRodGetStateForPlacement;
  }
}

} // namespace detail
} // namespace tuff
