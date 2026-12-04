#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tuff;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

void loadArena(World &world) {
  for (int cx = -1; cx <= 3; ++cx) {
    for (int cz = -1; cz <= 4; ++cz)
      world.loadChunk(cx, cz);
  }
}

void stepTicks(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i)
    world.tick();
}

int parseIntProp(const BlockState &state, std::string_view key) {
  const std::string_view v = state.getView(key);
  if (v.empty())
    return -1;
  int out = 0;
  for (char c : v) {
    if (c < '0' || c > '9')
      return -1;
    out = out * 10 + (c - '0');
  }
  return out;
}

BlockPlaceContext makePlaceCtx(Pos clicked, Pos target, Direction clickedFace,
                               Direction horizontalFacing, float yaw,
                               float pitch, bool sneaking = false) {
  BlockPlaceContext ctx;
  ctx.clickedPos = clicked;
  ctx.targetPos = target;
  ctx.clickedFace = clickedFace;
  ctx.horizontalFacing = horizontalFacing;
  ctx.playerYaw = yaw;
  ctx.playerPitch = pitch;
  ctx.sneaking = sneaking;
  return ctx;
}

ItemUseOnParams makeUseOnParams(Pos clicked, Direction face = Direction::Up) {
  ItemUseOnParams params;
  params.clickedPos = clicked;
  params.clickedFace = face;
  params.horizontalFacing = Direction::North;
  return params;
}

struct EffectRecorder {
  World &world;
  std::vector<std::string> sounds;
  std::vector<LevelEventBroadcast> levelEvents;

  explicit EffectRecorder(World &w) : world(w) {
    world.observers().soundObserver = [this](const SoundBroadcast &s) {
      sounds.emplace_back(s.soundId);
    };
    world.observers().levelEventObserver =
        [this](const LevelEventBroadcast &e) { levelEvents.push_back(e); };
  }

  ~EffectRecorder() {
    world.observers().soundObserver = {};
    world.observers().levelEventObserver = {};
  }

  bool hasSound(std::string_view id) const {
    for (const auto &s : sounds) {
      if (s == id)
        return true;
    }
    return false;
  }

  void clear() {
    sounds.clear();
    levelEvents.clear();
  }
};

class TestRandomTickAccess final : public RandomTickAccess {
public:
  explicit TestRandomTickAccess(World &w) : world_(w) {}

  BlockState getBlock(Pos pos) const override { return world_.getBlock(pos); }
  std::optional<bool> isFullFluid(Pos pos) const override {
    const FluidState fs = fluidStateOf(world_.getBlock(pos));
    return !fs.isEmpty() && fs.isFull();
  }
  std::optional<bool> isWaterFluid(Pos pos) const override {
    return fluidHasTag(fluidStateOf(world_.getBlock(pos)).getType(),
                       FluidTag::Water);
  }
  std::optional<int> lightBlockIntoUp(BlockState, Pos) const override {
    return std::nullopt;
  }
  std::optional<int> maxLocalRawBrightness(Pos) const override {
    return std::nullopt;
  }
  std::optional<bool> isSnowySetting(Pos) const override {
    return std::nullopt;
  }
  void setBlockAndUpdate(Pos pos, BlockState state) override {
    world_.setBlock(pos, state, 3);
  }
  void setBlock(Pos pos, BlockState state, int flags) override {
    world_.setBlock(pos, state, flags);
  }
  std::optional<bool> growSaplingTree(Pos, BlockState, Random &) override {
    return std::nullopt;
  }
  bool isLoaded(Pos pos) const override { return world_.isLoaded(pos); }
  bool hasChunkAt(Pos pos) const override { return world_.isLoaded(pos); }
  std::optional<bool> hasBlockTag(BlockState state,
                                  std::string_view tag) const override {
    return world_.hasBlockTag(state, tag);
  }
  bool isFaceSturdy(Pos pos, BlockState state, Direction dir) const override {
    return faceSturdy(world_, pos, state, dir);
  }

private:
  World &world_;
};

// ---------------------------------------------------------------------------
// 1. Signs & Hanging Signs (48 blocks: 12 wood types x 4 variants)
// ---------------------------------------------------------------------------
void testAll48SignsAndHangingSigns() {
  static constexpr std::array<const char *, 12> kWoods{{
      "oak", "spruce", "birch", "acacia", "cherry", "jungle", "dark_oak",
      "pale_oak", "mangrove", "bamboo", "crimson", "warped",
  }};

  World world;
  loadArena(world);
  EffectRecorder recorder(world);

  for (std::size_t idx = 0; idx < kWoods.size(); ++idx) {
    const std::string wood(kWoods[idx]);
    const Block &standing = blockByName("minecraft:" + wood + "_sign");
    const Block &wall = blockByName("minecraft:" + wood + "_wall_sign");
    const Block &ceilingHanging =
        blockByName("minecraft:" + wood + "_hanging_sign");
    const Block &wallHanging =
        blockByName("minecraft:" + wood + "_wall_hanging_sign");

    const Pos base{static_cast<int>(idx) * 2, 64, 0};

    // 1a) StandingSign: placement yaw rotation, waterlogged, canSurvive, updateShape
    world.rawSetBlock(base.relative(Direction::Down),
                      Blocks::SMOOTH_STONE.defaultState());
    world.rawSetBlock(base, Blocks::AIR.defaultState());
    {
      // yaw = 0 (South looking) -> +180 -> segment 8 (North)
      const auto ctxSouthYaw =
          makePlaceCtx(base.relative(Direction::Down), base, Direction::Up,
                       Direction::South, 0.0f, 30.0f);
      const auto placed0 = standing.getStateForPlacement(world, ctxSouthYaw);
      require(placed0.has_value() && placed0->is(standing),
              wood + "_sign standing placement failed");
      require(parseIntProp(*placed0, "rotation") == 8,
              wood + "_sign yaw=0 expected rotation 8");
      require(placed0->getView("waterlogged") == "false",
              wood + "_sign should be dry in air");

      // yaw = 180 -> segment 0, yaw = 22.5 -> segment 9
      const auto placed180 = standing.getStateForPlacement(
          world, makePlaceCtx(base.relative(Direction::Down), base,
                              Direction::Up, Direction::North, 180.0f, 30.0f));
      require(placed180 && parseIntProp(*placed180, "rotation") == 0,
              wood + "_sign yaw=180 expected rotation 0");

      const auto placedFrac = standing.getStateForPlacement(
          world, makePlaceCtx(base.relative(Direction::Down), base,
                              Direction::Up, Direction::South, 22.5f, 30.0f));
      require(placedFrac && parseIntProp(*placedFrac, "rotation") == 9,
              wood + "_sign yaw=22.5 expected rotation 9");

      // Waterlogged in water source vs dry in flowing level=4
      world.rawSetBlock(base, Blocks::WATER.defaultState());
      const auto wetPlaced =
          standing.getStateForPlacement(world, ctxSouthYaw);
      require(wetPlaced && wetPlaced->getView("waterlogged") == "true",
              wood + "_sign should waterlog in source water");

      world.rawSetBlock(
          base, Blocks::WATER.defaultState().with("level", "4"));
      const auto flowingPlaced =
          standing.getStateForPlacement(world, ctxSouthYaw);
      require(flowingPlaced &&
                  flowingPlaced->getView("waterlogged") == "false",
              wood + "_sign must not waterlog in flowing water");

      // Survival + updateShape
      world.rawSetBlock(base, Blocks::AIR.defaultState());
      world.setBlock(base, *placed0, 3);
      require(standing.canSurvive(world, base, *placed0),
              wood + "_sign canSurvive on stone");
      world.setBlock(base.relative(Direction::Down),
                     Blocks::AIR.defaultState(), 3);
      require(world.getBlock(base).isAir(),
              wood + "_sign should break on support removal");
    }

    // 1b) SignItem StandingAndWall fallback + WallSign placement/survival
    {
      const Pos northWall = base.relative(Direction::North);
      world.rawSetBlock(base.relative(Direction::Down),
                        Blocks::AIR.defaultState());
      world.rawSetBlock(northWall, Blocks::SMOOTH_STONE.defaultState());
      world.rawSetBlock(base, Blocks::WATER.defaultState());

      const auto wallCtx = makePlaceCtx(northWall, base, Direction::South,
                                        Direction::North, 180.0f, 0.0f);
      const auto dispatchedWall = standing.getStateForPlacement(world, wallCtx);
      require(dispatchedWall.has_value() && dispatchedWall->is(wall),
              wood + "_sign SignItem must dispatch to wall_sign");
      require(dispatchedWall->getView("facing") == "south" &&
                  dispatchedWall->getView("waterlogged") == "true",
              wood + "_wall_sign unexpected facing/waterlogged");

      world.rawSetBlock(base, Blocks::AIR.defaultState());
      const auto directWall = wall.getStateForPlacement(world, wallCtx);
      require(directWall.has_value() && directWall->is(wall) &&
                  directWall->getView("facing") == "south",
              wood + "_wall_sign direct getStateForPlacement failed");
      world.setBlock(base, *directWall, 3);
      require(wall.canSurvive(world, base, *directWall),
              wood + "_wall_sign canSurvive on north wall");
      world.setBlock(northWall, Blocks::AIR.defaultState(), 3);
      require(world.getBlock(base).isAir(),
              wood + "_wall_sign should break on wall removal");
    }

    // 1c) CeilingHangingSign: attached flag (stone vs sneaking vs chain vs leaves)
    const Pos hangPos{base.x, 70, 0};
    {
      const Pos above = hangPos.relative(Direction::Up);
      world.rawSetBlock(above, Blocks::SMOOTH_STONE.defaultState());
      world.rawSetBlock(hangPos, Blocks::AIR.defaultState());

      // Non-sneaking under full stone: attached=false, cardinal-snapped rotation
      const auto underStone = ceilingHanging.getStateForPlacement(
          world, makePlaceCtx(above, hangPos, Direction::Down, Direction::South,
                              22.5f, -45.0f, false));
      require(underStone && underStone->is(ceilingHanging),
              wood + "_hanging_sign under stone failed");
      require(underStone->getView("attached") == "false",
              wood + "_hanging_sign under full stone should have attached=false");
      require(parseIntProp(*underStone, "rotation") == 8,
              wood + "_hanging_sign attached=false must snap to cardinal 8");

      // Sneaking under full stone: attached=true, 16-segment rotation=9
      const auto sneakyUnderStone = ceilingHanging.getStateForPlacement(
          world, makePlaceCtx(above, hangPos, Direction::Down, Direction::South,
                              22.5f, -45.0f, true));
      require(sneakyUnderStone &&
                  sneakyUnderStone->getView("attached") == "true" &&
                  parseIntProp(*sneakyUnderStone, "rotation") == 9,
              wood + "_hanging_sign sneaking should attach with 16-seg rotation");

      // Under iron_chain: narrow non-full center sturdy -> attached=true
      world.rawSetBlock(above, Blocks::IRON_CHAIN.defaultState());
      world.rawSetBlock(hangPos, Blocks::WATER.defaultState());
      const auto underChain = ceilingHanging.getStateForPlacement(
          world, makePlaceCtx(above, hangPos, Direction::Down, Direction::South,
                              22.5f, -45.0f, false));
      require(underChain && underChain->getView("attached") == "true" &&
                  underChain->getView("waterlogged") == "true" &&
                  parseIntProp(*underChain, "rotation") == 9,
              wood + "_hanging_sign under iron_chain failed");

      // Survival: true under chain, false under oak_leaves
      world.rawSetBlock(hangPos, Blocks::AIR.defaultState());
      world.setBlock(hangPos, *underStone, 3);
      require(ceilingHanging.canSurvive(world, hangPos, *underStone),
              wood + "_hanging_sign should survive under iron_chain");
      world.setBlock(above, Blocks::OAK_LEAVES.defaultState(), 3);
      require(!ceilingHanging.canSurvive(world, hangPos, *underStone),
              wood + "_hanging_sign must not survive under leaves");
      require(world.getBlock(hangPos).isAir(),
              wood + "_hanging_sign should break when leaves replace support");
    }

    // 1d) WallHangingSign + HangingSignItem dispatch + 26.1 canSurvive quirk
    {
      const Pos wallHangingPos{base.x, 74, 0};
      const Pos sideWall = wallHangingPos.relative(Direction::North);
      world.rawSetBlock(wallHangingPos.relative(Direction::Up),
                        Blocks::AIR.defaultState());
      world.rawSetBlock(sideWall, Blocks::SMOOTH_STONE.defaultState());
      world.rawSetBlock(wallHangingPos, Blocks::WATER.defaultState());

      // Clicking South face of North wall with player looking East -> facing perpendicular (West)
      const auto whCtx = makePlaceCtx(sideWall, wallHangingPos, Direction::South,
                                      Direction::East, -90.0f, 0.0f);
      const auto dispatched =
          ceilingHanging.getStateForPlacement(world, whCtx);
      require(dispatched && dispatched->is(wallHanging),
              wood + "_hanging_sign must dispatch to wall_hanging_sign");
      require(dispatched->getView("facing") == "west" &&
                  dispatched->getView("waterlogged") == "true",
              wood + "_wall_hanging_sign perpendicular facing/waterlogged mismatch");

      world.rawSetBlock(wallHangingPos, Blocks::AIR.defaultState());
      const auto placedDirect = wallHanging.getStateForPlacement(world, whCtx);
      require(placedDirect && placedDirect->is(wallHanging),
              wood + "_wall_hanging_sign direct getStateForPlacement failed");
      world.setBlock(wallHangingPos, *placedDirect, 3);

      // 26.1 parity quirk: WallHangingSignBlock inherits BlockBehaviour.canSurvive (true)
      world.setBlock(sideWall, Blocks::AIR.defaultState(), 3);
      require(wallHanging.canSurvive(world, wallHangingPos, *placedDirect),
              wood + "_wall_hanging_sign matches 26.1 canSurvive == true");
      require(world.getBlock(wallHangingPos).is(wallHanging),
              wood + "_wall_hanging_sign stays floating after support removal per 26.1");

      // Placing wall hanging sign without sturdy side returns nullopt
      world.rawSetBlock(wallHangingPos, Blocks::AIR.defaultState());
      require(!wallHanging.getStateForPlacement(world, whCtx).has_value(),
              wood + "_wall_hanging_sign without side support must reject placement");
    }

    // 1e) SignBlockEntity & SignBlock interactions across ALL 48 sign blocks!
    const std::array<const Block *, 4> variants{
        &standing, &wall, &ceilingHanging, &wallHanging};
    for (std::size_t v = 0; v < variants.size(); ++v) {
      const Block &blk = *variants[v];
      const Pos p{base.x, 80 + static_cast<int>(v) * 2, 0};
      world.rawSetBlock(p, Blocks::AIR.defaultState());
      BlockState st = blk.defaultState();
      if (st.hasProperty("facing"))
        st = st.with("facing", "south"); // signYRotation = 180.0f
      else
        st = st.with("rotation", "8"); // signYRotation = 8 * 22.5f = 180.0f
      world.setBlock(p, st, 3);

      auto sign = signEntityAt(world, p);
      require(sign != nullptr,
              std::string(blk.name()) + " missing SignBlockEntity on setBlock");

      BlockUseContext useCtx;
      useCtx.playerYaw = 180.0f; // facing front of rotation=8 / facing=south

      // Unwaxed useWithoutItem returns true (editable)
      require(blk.useWithoutItem(world, p, st, useCtx),
              std::string(blk.name()) + " unwaxed useWithoutItem should succeed");

      // Blank sign ignores dye before text is written
      bool consume = false;
      ItemStack redDye = itemStack("minecraft:red_dye", 1);
      useCtx.heldItem = &redDye;
      useCtx.consumeHeldItem = &consume;
      require(!blk.useItemOn(world, p, st, useCtx) && !consume,
              std::string(blk.name()) + " blank sign must reject dye");

      // Populate front text -> Dye -> Glow ink sac -> Ink sac -> Honeycomb
      sign->frontText.setLiteralMessages({"Front", "", "", ""});
      require(blk.useItemOn(world, p, st, useCtx) && consume &&
                  sign->frontText.color == "red",
              std::string(blk.name()) + " red_dye failed");

      consume = false;
      ItemStack glowInk = itemStack("minecraft:glow_ink_sac", 1);
      useCtx.heldItem = &glowInk;
      require(blk.useItemOn(world, p, st, useCtx) && consume &&
                  sign->frontText.hasGlowingText,
              std::string(blk.name()) + " glow_ink_sac failed");

      consume = false;
      ItemStack inkSac = itemStack("minecraft:ink_sac", 1);
      useCtx.heldItem = &inkSac;
      require(blk.useItemOn(world, p, st, useCtx) && consume &&
                  !sign->frontText.hasGlowingText,
              std::string(blk.name()) + " ink_sac failed");

      consume = false;
      ItemStack honeycomb = itemStack("minecraft:honeycomb", 1);
      useCtx.heldItem = &honeycomb;
      require(blk.useItemOn(world, p, st, useCtx) && consume && sign->isWaxed,
              std::string(blk.name()) + " honeycomb waxing failed");

      // Once waxed, dye must return false and useWithoutItem must play waxed_interact_fail
      consume = false;
      ItemStack blueDye = itemStack("minecraft:blue_dye", 1);
      useCtx.heldItem = &blueDye;
      require(!blk.useItemOn(world, p, st, useCtx) && !consume &&
                  sign->frontText.color == "red",
              std::string(blk.name()) + " waxed sign must reject dye");

      recorder.clear();
      useCtx.heldItem = nullptr;
      useCtx.consumeHeldItem = nullptr;
      require(blk.useWithoutItem(world, p, st, useCtx),
              std::string(blk.name()) + " waxed useWithoutItem must consume");
      const std::string expectedFail =
          (v >= 2) ? "minecraft:block.hanging_sign.waxed_interact_fail"
                   : "minecraft:block.sign.waxed_interact_fail";
      require(recorder.hasSound(expectedFail),
              std::string(blk.name()) + " missing sound " + expectedFail);
    }
  }
}

// ---------------------------------------------------------------------------
// 2. Coral Family (25 unsupported + 10 dead coral fans = 35 blocks)
// ---------------------------------------------------------------------------
void testAllCoralFamily() {
  static constexpr std::array<const char *, 5> kCoralColors{{
      "tube", "brain", "bubble", "fire", "horn",
  }};

  // Verify the supported() assumption holds: dead fans start supported=true while
  // the 25 unsupported coral blocks start supported=false.
  require(Blocks::DEAD_TUBE_CORAL_FAN.supported() &&
              Blocks::DEAD_TUBE_CORAL_WALL_FAN.supported(),
          "dead coral fans expected supported=true in registry");
  require(Blocks::TUBE_CORAL_BLOCK.supported() &&
              Blocks::TUBE_CORAL.supported() &&
              Blocks::TUBE_CORAL_FAN.supported() &&
              Blocks::TUBE_CORAL_WALL_FAN.supported() &&
              Blocks::DEAD_TUBE_CORAL.supported(),
          "25 target coral blocks expected supported=true after registry flip");

  World world;
  loadArena(world);

  for (std::size_t idx = 0; idx < kCoralColors.size(); ++idx) {
    const std::string color(kCoralColors[idx]);
    const Block &liveBlock = blockByName("minecraft:" + color + "_coral_block");
    const Block &deadBlock =
        blockByName("minecraft:dead_" + color + "_coral_block");
    const Block &livePlant = blockByName("minecraft:" + color + "_coral");
    const Block &deadPlant = blockByName("minecraft:dead_" + color + "_coral");
    const Block &liveFan = blockByName("minecraft:" + color + "_coral_fan");
    const Block &deadFan =
        blockByName("minecraft:dead_" + color + "_coral_fan");
    const Block &liveWallFan =
        blockByName("minecraft:" + color + "_coral_wall_fan");
    const Block &deadWallFan =
        blockByName("minecraft:dead_" + color + "_coral_wall_fan");

    const int x = static_cast<int>(idx) * 4;

    // 2a) CoralBlock: water prevents bleaching; dry placement/updateShape bleaches in 60..100 ticks
    {
      const Pos wetPos{x, 64, 16};
      const Pos dryPos{x + 2, 64, 16};
      world.rawSetBlock(wetPos.relative(Direction::East),
                        Blocks::WATER.defaultState());
      const auto wetPlace = liveBlock.getStateForPlacement(
          world, makePlaceCtx(wetPos.relative(Direction::Down), wetPos,
                              Direction::Up, Direction::North, 0.0f, 0.0f));
      require(wetPlace && wetPlace->is(liveBlock),
              color + "_coral_block wet placement failed");
      world.setBlock(wetPos, *wetPlace, 3);
      require(!world.hasScheduledTick(wetPos, liveBlock),
              color + "_coral_block near water should not schedule die tick");
      stepTicks(world, 105);
      require(world.getBlock(wetPos).is(liveBlock),
              color + "_coral_block near water must stay alive");

      // Remove water -> updateShape schedules die tick -> bleaches after 105 ticks
      world.setBlock(wetPos.relative(Direction::East),
                     Blocks::AIR.defaultState(), 3);
      require(world.hasScheduledTick(wetPos, liveBlock),
              color + "_coral_block must schedule die tick on water removal");
      stepTicks(world, 105);
      require(world.getBlock(wetPos).is(deadBlock),
              color + "_coral_block must bleach to dead_" + color + "_coral_block");

      // Dry placement directly schedules die tick
      const auto dryPlace = liveBlock.getStateForPlacement(
          world, makePlaceCtx(dryPos.relative(Direction::Down), dryPos,
                              Direction::Up, Direction::North, 0.0f, 0.0f));
      require(dryPlace && world.hasScheduledTick(dryPos, liveBlock),
              color + "_coral_block dry placement must schedule die tick");
      world.setBlock(dryPos, *dryPlace, 3);
      stepTicks(world, 105);
      require(world.getBlock(dryPos).is(deadBlock),
              color + "_coral_block dry placed must bleach");
    }

    // 2b) CoralPlantBlock & BaseCoralPlantBlock (live + dead *_coral)
    {
      const Pos plantPos{x, 64, 20};
      const Pos floorPos = plantPos.relative(Direction::Down);
      world.rawSetBlock(floorPos, Blocks::SMOOTH_STONE.defaultState());

      for (const Block *plant : {&livePlant, &deadPlant}) {
        const auto floorCtx = makePlaceCtx(floorPos, plantPos, Direction::Up,
                                           Direction::North, 0.0f, 0.0f);
        // Waterlogging: source water -> true; water[level=8] -> true; water[level=4] -> false
        world.rawSetBlock(plantPos, Blocks::WATER.defaultState());
        const auto sSrc = plant->getStateForPlacement(world, floorCtx);
        require(sSrc && sSrc->getView("waterlogged") == "true",
                std::string(plant->name()) + " source waterlog failed");

        world.rawSetBlock(plantPos,
                          Blocks::WATER.defaultState().with("level", "8"));
        const auto sFall = plant->getStateForPlacement(world, floorCtx);
        require(sFall && sFall->getView("waterlogged") == "true",
                std::string(plant->name()) + " falling water[level=8] should waterlog");

        world.rawSetBlock(plantPos,
                          Blocks::WATER.defaultState().with("level", "4"));
        const auto sShallow = plant->getStateForPlacement(world, floorCtx);
        require(sShallow && sShallow->getView("waterlogged") == "false",
                std::string(plant->name()) + " shallow water[level=4] must stay dry");

        world.rawSetBlock(plantPos, Blocks::AIR.defaultState());
        const auto sDry = plant->getStateForPlacement(world, floorCtx);
        require(sDry && plant->canSurvive(world, plantPos, *sDry),
                std::string(plant->name()) + " canSurvive failed on stone");
      }

      // Live plant bleaches when dry, stays alive when waterlogged, breaks on support loss
      const auto liveDry = livePlant.getStateForPlacement(
          world, makePlaceCtx(floorPos, plantPos, Direction::Up,
                              Direction::North, 0.0f, 0.0f));
      world.setBlock(plantPos, *liveDry, 3);
      require(world.hasScheduledTick(plantPos, livePlant),
              color + "_coral dry onPlace must schedule die tick");
      stepTicks(world, 105);
      require(world.getBlock(plantPos).is(deadPlant) &&
                  world.getBlock(plantPos).getView("waterlogged") == "false",
              color + "_coral must bleach to dead_" + color + "_coral[waterlogged=false]");

      // Dead plant breaks on support removal & does NOT schedule die ticks
      require(!world.hasScheduledTick(plantPos, deadPlant),
              "dead_" + color + "_coral must not schedule die tick");
      world.setBlock(floorPos, Blocks::AIR.defaultState(), 3);
      require(world.getBlock(plantPos).isAir(),
              "dead_" + color + "_coral must break when support breaks");
    }

    // 2c) CoralFanBlock & BaseCoralFanBlock + CoralWallFanBlock & BaseCoralWallFanBlock
    for (int isDead = 0; isDead < 2; ++isDead) {
      const Block &floorFan = isDead ? deadFan : liveFan;
      const Block &wallFan = isDead ? deadWallFan : liveWallFan;
      const Pos floorCell{x, 64, 24 + isDead * 2};
      const Pos wallCell{x + 1, 64, 24 + isDead * 2};
      const Pos floorBase = floorCell.relative(Direction::Down);
      const Pos wallSupport = wallCell.relative(Direction::North);

      world.rawSetBlock(floorBase, Blocks::SMOOTH_STONE.defaultState());
      world.rawSetBlock(floorCell,
                        Blocks::WATER.defaultState().with("level", "8"));
      const auto placedFloor = floorFan.getStateForPlacement(
          world, makePlaceCtx(floorBase, floorCell, Direction::Up,
                              Direction::North, 0.0f, 45.0f));
      require(placedFloor && placedFloor->is(floorFan) &&
                  placedFloor->getView("waterlogged") == "true",
              std::string(floorFan.name()) + " floor placement failed");
      world.setBlock(floorCell, *placedFloor, 3);
      require(floorFan.canSurvive(world, floorCell, *placedFloor),
              std::string(floorFan.name()) + " floor canSurvive failed");
      world.setBlock(floorBase, Blocks::AIR.defaultState(), 3);
      require(world.getBlock(floorCell).is(Blocks::WATER),
              std::string(floorFan.name()) +
                  " waterlogged floor updateShape break must leave water");
      world.rawSetBlock(floorCell, Blocks::AIR.defaultState());

      // Wall dispatch via floor fan (StandingAndWallBlockItem) + direct wall placement
      world.rawSetBlock(wallCell.relative(Direction::Down),
                        Blocks::AIR.defaultState());
      world.rawSetBlock(wallSupport, Blocks::SMOOTH_STONE.defaultState());
      world.rawSetBlock(wallCell, Blocks::AIR.defaultState());
      const auto wallCtx = makePlaceCtx(wallSupport, wallCell, Direction::South,
                                        Direction::North, 180.0f, 0.0f);
      const auto placedViaItem = floorFan.getStateForPlacement(world, wallCtx);
      require(placedViaItem && placedViaItem->is(wallFan) &&
                  placedViaItem->getView("facing") == "south" &&
                  placedViaItem->getView("waterlogged") == "false",
              std::string(floorFan.name()) + " StandingAndWall dispatch to wall fan failed");

      const auto placedDirectWall = wallFan.getStateForPlacement(world, wallCtx);
      require(placedDirectWall && placedDirectWall->is(wallFan) &&
                  placedDirectWall->getView("facing") == "south",
              std::string(wallFan.name()) + " direct placement failed");

      world.setBlock(wallCell, *placedViaItem, 3);
      require(wallFan.canSurvive(world, wallCell, *placedViaItem),
              std::string(wallFan.name()) + " canSurvive failed");

      if (!isDead) {
        // Live wall fan bleaches to matching dead wall fan keeping facing & clearing waterlogged
        require(world.hasScheduledTick(wallCell, liveWallFan),
                color + "_coral_wall_fan dry must schedule die tick");
        stepTicks(world, 105);
        const BlockState bleached = world.getBlock(wallCell);
        require(bleached.is(deadWallFan) &&
                    bleached.getView("facing") == "south" &&
                    bleached.getView("waterlogged") == "false",
                color + "_coral_wall_fan must bleach keeping facing");
      }

      // Breaking wall breaks wall fan cleanly
      world.setBlock(wallSupport, Blocks::AIR.defaultState(), 3);
      require(world.getBlock(wallCell).isAir(),
              std::string(wallFan.name()) + " must break when wall removed");

      // Placement with no floor & no wall must return nullopt
      require(!floorFan.getStateForPlacement(world, wallCtx).has_value() &&
                  !wallFan.getStateForPlacement(world, wallCtx).has_value(),
              std::string(floorFan.name()) + " unsupported placement must return nullopt");
    }
  }
}

// ---------------------------------------------------------------------------
// 3. ShelfBlock (12 wood types + comparator analog bitmask)
// ---------------------------------------------------------------------------
void testAll12ShelfBlocksAndComparator() {
  static constexpr std::array<const char *, 12> kShelfNames{{
      "minecraft:oak_shelf", "minecraft:spruce_shelf", "minecraft:birch_shelf",
      "minecraft:acacia_shelf", "minecraft:cherry_shelf",
      "minecraft:jungle_shelf", "minecraft:dark_oak_shelf",
      "minecraft:pale_oak_shelf", "minecraft:mangrove_shelf",
      "minecraft:bamboo_shelf", "minecraft:crimson_shelf",
      "minecraft:warped_shelf",
  }};

  World world;
  loadArena(world);

  for (std::size_t idx = 0; idx < kShelfNames.size(); ++idx) {
    const Block &shelf = blockByName(kShelfNames[idx]);
    const Pos p{static_cast<int>(idx) * 2, 64, 30};
    const Pos p2{p.x + 1, 64, 30};
    world.rawSetBlock(p, Blocks::WATER.defaultState());
    world.rawSetBlock(p.relative(Direction::Down),
                      Blocks::REDSTONE_BLOCK.defaultState());

    const auto placed = shelf.getStateForPlacement(
        world, makePlaceCtx(p.relative(Direction::Down), p, Direction::Up,
                            Direction::South, 0.0f, 0.0f));
    require(placed && placed->is(shelf) &&
                placed->getView("facing") == "north" &&
                placed->getView("waterlogged") == "true" &&
                placed->getView("powered") == "true",
            std::string(shelf.name()) + " placement failed");

    world.rawSetBlock(p, Blocks::AIR.defaultState());
    world.rawSetBlock(p2.relative(Direction::Down),
                      Blocks::REDSTONE_BLOCK.defaultState());
    world.setBlock(p, *placed, 3);
    world.setBlock(p2,
                   shelf.defaultState()
                       .with("facing", "north")
                       .with(PropertyKind::Powered, std::uint8_t{1}),
                   3);
    require(world.getBlock(p).getView("side_chain") == "right" &&
                world.getBlock(p2).getView("side_chain") == "left",
            std::string(shelf.name()) + " powered side_chain connection failed");

    // Power off p2 -> neighborChanged clears powered and resets side_chain
    world.setBlock(p2.relative(Direction::Down), Blocks::SMOOTH_STONE.defaultState(), 3);
    require(world.getBlock(p2).getView("powered") == "false" &&
                world.getBlock(p).getView("side_chain") == "unconnected",
            std::string(shelf.name()) + " neighborChanged unpower failed");

    // Analog output signal bitmask 0..7 only from opposite(facing) = South
    require(shelf.hasAnalogOutputSignal(),
            std::string(shelf.name()) + " must report hasAnalogOutputSignal");
    auto be = shelfEntityAt(world, p);
    require(be != nullptr, std::string(shelf.name()) + " missing ShelfBlockEntity");
    be->items[0] = itemStack("minecraft:stone", 1);
    be->items[2] = itemStack("minecraft:diamond", 1);
    const BlockState st = world.getBlock(p);
    require(shelf.getAnalogOutputSignal(world, p, st, Direction::South) == 5,
            std::string(shelf.name()) + " expected analog bitmask 5 from South");
    for (Direction other :
         {Direction::North, Direction::East, Direction::West, Direction::Up,
          Direction::Down}) {
      require(shelf.getAnalogOutputSignal(world, p, st, other) == 0,
              std::string(shelf.name()) + " must return 0 from non-back direction");
    }
    be->items[1] = itemStack("minecraft:iron_ingot", 1);
    require(shelf.getAnalogOutputSignal(world, p, st, Direction::South) == 7,
            std::string(shelf.name()) + " expected analog bitmask 7 when full");
  }

  // Real Comparator tick reading oak_shelf from behind (South of North-facing shelf)
  {
    const Pos floor1{0, 63, 36};
    const Pos floor2{0, 63, 37};
    const Pos floor3{0, 63, 38};
    world.rawSetBlock(floor1, Blocks::SMOOTH_STONE.defaultState());
    world.rawSetBlock(floor2, Blocks::SMOOTH_STONE.defaultState());
    world.rawSetBlock(floor3, Blocks::SMOOTH_STONE.defaultState());

    const Pos shelfPos{0, 64, 36};
    const Pos compPos{0, 64, 37};
    const Pos wirePos{0, 64, 38};
    world.setBlock(shelfPos,
                   Blocks::OAK_SHELF.defaultState().with("facing", "north"), 3);
    // Comparator facing North points into shelfPos -> queries opposite(North)=South!
    world.setBlock(compPos, comparatorPlacementState(Direction::South), 3);
    world.setBlock(wirePos, Blocks::REDSTONE_WIRE.defaultState(), 3);

    auto be = shelfEntityAt(world, shelfPos);
    require(be != nullptr, "comparator test missing oak_shelf BE");
    be->items[1] = itemStack("minecraft:emerald", 1); // bit 1 -> 2
    be->items[2] = itemStack("minecraft:gold_ingot", 1); // bit 2 -> 4 => total 6
    world.updateNeighbourForOutputSignal(shelfPos, Blocks::OAK_SHELF);
    stepTicks(world, 4);
    require(world.comparatorOutput(compPos) == 6,
            "comparator reading oak_shelf expected output 6");
    require(parseIntProp(world.getBlock(wirePos), "power") == 6,
            "wire powered by comparator behind oak_shelf expected power 6");
  }
}

// ---------------------------------------------------------------------------
// 4. Copper Golem Statue (8 blocks: 4 weathering + 4 waxed)
// ---------------------------------------------------------------------------
void testAll8CopperGolemStatues() {
  static constexpr std::array<const Block *, 8> kStatues{{
      &Blocks::COPPER_GOLEM_STATUE,
      &Blocks::EXPOSED_COPPER_GOLEM_STATUE,
      &Blocks::WEATHERED_COPPER_GOLEM_STATUE,
      &Blocks::OXIDIZED_COPPER_GOLEM_STATUE,
      &Blocks::WAXED_COPPER_GOLEM_STATUE,
      &Blocks::WAXED_EXPOSED_COPPER_GOLEM_STATUE,
      &Blocks::WAXED_WEATHERED_COPPER_GOLEM_STATUE,
      &Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE,
  }};

  World world;
  loadArena(world);
  EffectRecorder recorder(world);

  for (std::size_t idx = 0; idx < kStatues.size(); ++idx) {
    const Block &statue = *kStatues[idx];
    const Pos p{static_cast<int>(idx) * 2, 64, 42};
    world.rawSetBlock(p, Blocks::WATER.defaultState());
    const auto placed = statue.getStateForPlacement(
        world, makePlaceCtx(p.relative(Direction::Down), p, Direction::Up,
                            Direction::West, 90.0f, 0.0f));
    require(placed && placed->is(statue) &&
                placed->getView("facing") == "east" &&
                placed->getView("waterlogged") == "true" &&
                placed->getView("copper_golem_pose") == "standing",
            std::string(statue.name()) + " placement mismatch");

    world.setBlock(p, *placed, 3);
    require(statue.hasAnalogOutputSignal(),
            std::string(statue.name()) + " must support comparator analog output");
    require(statue.getAnalogOutputSignal(world, p, world.getBlock(p),
                                         Direction::North) == 1,
            std::string(statue.name()) + " standing pose signal expected 1");

    // useWithoutItem cycles standing -> sitting (2) -> running (3) -> star (4) -> standing (1)
    static constexpr std::array<std::pair<const char *, int>, 4> kExpectedPoses{{
        {"sitting", 2},
        {"running", 3},
        {"star", 4},
        {"standing", 1},
    }};
    BlockUseContext useCtx;
    for (const auto &[poseName, sig] : kExpectedPoses) {
      recorder.clear();
      require(statue.useWithoutItem(world, p, world.getBlock(p), useCtx),
              std::string(statue.name()) + " useWithoutItem cycle failed");
      const BlockState cur = world.getBlock(p);
      require(cur.getView("copper_golem_pose") == poseName &&
                  cur.getView("facing") == "east" &&
                  cur.getView("waterlogged") == "true",
              std::string(statue.name()) + " pose cycle or property preserve failed");
      require(statue.getAnalogOutputSignal(world, p, cur, Direction::North) ==
                  sig,
              std::string(statue.name()) + " analog signal mismatch");
      require(recorder.hasSound("minecraft:entity.copper_golem_become_statue"),
              std::string(statue.name()) + " missing pose cycle sound");
    }

    // Set to running before testing useItemOn (stick / honeycomb / axe)
    world.setBlock(p,
                   world.getBlock(p).with("copper_golem_pose", "running"), 3);
    ItemStack stick = itemStack("minecraft:stick", 1);
    useCtx.heldItem = &stick;
    require(statue.useItemOn(world, p, world.getBlock(p), useCtx),
            std::string(statue.name()) + " stick useItemOn should cycle pose");
    require(world.getBlock(p).getView("copper_golem_pose") == "star",
            std::string(statue.name()) + " stick useItemOn expected star");
  }

  // Honeycomb waxing & Axe scraping preserving pose, facing, waterlogged
  {
    const Pos p{20, 64, 42};
    world.setBlock(p,
                   Blocks::OXIDIZED_COPPER_GOLEM_STATUE.defaultState()
                       .with("facing", "south")
                       .with("copper_golem_pose", "star")
                       .with("waterlogged", "true"),
                   3);
    BlockUseContext ctx;
    ItemStack comb = itemStack("minecraft:honeycomb", 2);
    ctx.heldItem = &comb;
    // Unwaxed statue delegates honeycomb to HoneycombItem useOn
    require(!Blocks::OXIDIZED_COPPER_GOLEM_STATUE.useItemOn(
                world, p, world.getBlock(p), ctx),
            "unwaxed statue must pass honeycomb to Item::useOn");
    const auto waxRes =
        useItemOnBlock(world, comb, makeUseOnParams(p, Direction::Up));
    require(waxRes.consumesAction() &&
                world.getBlock(p).is(Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE) &&
                world.getBlock(p).getView("facing") == "south" &&
                world.getBlock(p).getView("copper_golem_pose") == "star" &&
                world.getBlock(p).getView("waterlogged") == "true",
            "honeycomb waxing on oxidized statue failed");

    // Waxed statue + honeycomb cycles pose directly (CopperGolemStatueBlock.java)
    require(Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE.useItemOn(
                world, p, world.getBlock(p), ctx) &&
                world.getBlock(p).getView("copper_golem_pose") == "standing",
            "waxed statue + honeycomb must cycle pose");

    // Axe scrapes waxed -> unwaxed -> weathered -> exposed -> unaffected, then TODO PASS on unaffected
    ItemStack axe = itemStack("minecraft:iron_axe", 1);
    ctx.heldItem = &axe;
    for (const Block *expected : {&Blocks::OXIDIZED_COPPER_GOLEM_STATUE,
                                  &Blocks::WEATHERED_COPPER_GOLEM_STATUE,
                                  &Blocks::EXPOSED_COPPER_GOLEM_STATUE,
                                  &Blocks::COPPER_GOLEM_STATUE}) {
      require(!world.getBlock(p).block().useItemOn(world, p, world.getBlock(p), ctx),
              "statue must pass axe to Item::useOn");
      const auto res =
          useItemOnBlock(world, axe, makeUseOnParams(p, Direction::Up));
      require(res.consumesAction() && world.getBlock(p).is(*expected) &&
                  world.getBlock(p).getView("facing") == "south" &&
                  world.getBlock(p).getView("copper_golem_pose") == "standing" &&
                  world.getBlock(p).getView("waterlogged") == "true",
              "axe scraping on copper golem statue failed");
    }
    // Unaffected statue + axe: restores live CopperGolem entity and removes statue block
    const std::size_t beforeCount = world.entities.size();
    require(Blocks::COPPER_GOLEM_STATUE.useItemOn(world, p, world.getBlock(p), ctx),
            "unaffected statue useItemOn must convert to CopperGolem on axe");
    require(world.getBlock(p).is(Blocks::WATER) &&
                world.entities.size() == beforeCount + 1 &&
                dynamic_cast<CopperGolem *>(world.entities.back().get()) != nullptr,
            "unaffected statue axe should remove waterlogged statue to water and spawn CopperGolem");
  }

  // RandomTick weathering vs waxed & real Comparator output for waxed statue
  {
    const Pos p{22, 64, 42};
    world.setBlock(p,
                   Blocks::COPPER_GOLEM_STATUE.defaultState()
                       .with("copper_golem_pose", "running"),
                   3);
    TestRandomTickAccess rt(world);
    Random rng(1);
    // Step until weathered at least one stage (each roll has ~1/28..1 chance when isolated)
    for (int i = 0; i < 64 && world.getBlock(p).is(Blocks::COPPER_GOLEM_STATUE);
         ++i) {
      (void)world.getBlock(p).randomTick(rt, p, rng);
    }
    require(world.getBlock(p).is(Blocks::EXPOSED_COPPER_GOLEM_STATUE) &&
                world.getBlock(p).getView("copper_golem_pose") == "running",
            "unwaxed copper golem statue should weather via randomTick");

    require(Blocks::WAXED_COPPER_GOLEM_STATUE.defaultState()
                    .isRandomlyTicking() == std::optional<bool>(false) &&
                Blocks::WAXED_COPPER_GOLEM_STATUE.randomTick(
                    rt, p, Blocks::WAXED_COPPER_GOLEM_STATUE.defaultState(),
                    rng) == RandomTickResult::Unsupported,
            "waxed copper golem statue must not randomly tick");

    // Comparator reading WAXED_OXIDIZED_COPPER_GOLEM_STATUE[running -> star] -> 3 -> 4
    const Pos compBase1{24, 63, 42};
    const Pos compBase2{24, 63, 43};
    world.rawSetBlock(compBase1, Blocks::SMOOTH_STONE.defaultState());
    world.rawSetBlock(compBase2, Blocks::SMOOTH_STONE.defaultState());
    world.setBlock({24, 64, 42},
                   Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE.defaultState()
                       .with("copper_golem_pose", "running"),
                   3);
    const BlockState compState = comparatorPlacementState(Direction::South);
    world.setBlock({24, 64, 43}, compState, 3);
    Blocks::COMPARATOR.setPlacedBy(world, {24, 64, 43}, compState);
    stepTicks(world, 4);
    require(world.comparatorOutput({24, 64, 43}) == 3,
            "comparator reading waxed_oxidized_copper_golem_statue[running] expected 3");
    BlockUseContext cycleCtx;
    require(Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE.useWithoutItem(
                world, {24, 64, 42}, world.getBlock({24, 64, 42}), cycleCtx),
            "cycling waxed statue in front of comparator failed");
    stepTicks(world, 4);
    require(world.comparatorOutput({24, 64, 43}) == 4,
            "comparator reading waxed_oxidized_copper_golem_statue[star] expected 4");
  }
}

// ---------------------------------------------------------------------------
// 5. Lightning Rod (8 blocks: 4 weathering + 4 waxed)
// ---------------------------------------------------------------------------
void testAll8LightningRods() {
  static constexpr std::array<const Block *, 8> kRods{{
      &Blocks::LIGHTNING_ROD,
      &Blocks::EXPOSED_LIGHTNING_ROD,
      &Blocks::WEATHERED_LIGHTNING_ROD,
      &Blocks::OXIDIZED_LIGHTNING_ROD,
      &Blocks::WAXED_LIGHTNING_ROD,
      &Blocks::WAXED_EXPOSED_LIGHTNING_ROD,
      &Blocks::WAXED_WEATHERED_LIGHTNING_ROD,
      &Blocks::WAXED_OXIDIZED_LIGHTNING_ROD,
  }};

  World world;
  loadArena(world);

  for (std::size_t idx = 0; idx < kRods.size(); ++idx) {
    const Block &rod = *kRods[idx];
    const Pos base{static_cast<int>(idx) * 3, 64, 50};
    const Pos support = base.relative(Direction::Down);
    const Pos wireOnOtherSide = support.relative(Direction::South);
    world.rawSetBlock(support.relative(Direction::South).relative(Direction::Down),
                      Blocks::SMOOTH_STONE.defaultState());
    world.rawSetBlock(support, Blocks::SMOOTH_STONE.defaultState());
    world.rawSetBlock(wireOnOtherSide, Blocks::REDSTONE_WIRE.defaultState());

    // Test placement on all 6 faces
    for (Direction face : {Direction::Up, Direction::Down, Direction::North,
                           Direction::South, Direction::West, Direction::East}) {
      world.rawSetBlock(base, Blocks::AIR.defaultState());
      const auto s = rod.getStateForPlacement(
          world, makePlaceCtx(base.relative(opposite(face)), base, face,
                              Direction::North, 0.0f, 0.0f));
      require(s && s->is(rod) &&
                  s->getView("facing") == directionName(face) &&
                  s->getView("waterlogged") == "false",
              std::string(rod.name()) + " placement facing " +
                  std::string(directionName(face)) + " failed");
    }

    // Waterlogged check (source = true, level=4 = false)
    world.rawSetBlock(base, Blocks::WATER.defaultState());
    const auto wetRod = rod.getStateForPlacement(
        world, makePlaceCtx(support, base, Direction::Up, Direction::North,
                            0.0f, 0.0f));
    require(wetRod && wetRod->getView("waterlogged") == "true",
            std::string(rod.name()) + " source waterlog failed");
    world.rawSetBlock(base, Blocks::WATER.defaultState().with("level", "4"));
    const auto flowRod = rod.getStateForPlacement(
        world, makePlaceCtx(support, base, Direction::Up, Direction::North,
                            0.0f, 0.0f));
    require(flowRod && flowRod->getView("waterlogged") == "false",
            std::string(rod.name()) + " flowing water[level=4] must stay dry");

    // Place unpowered UP rod -> power via LightningBolt tick (on unaffected) or powered placement -> 8-tick pulse + signal 15
    world.rawSetBlock(base, Blocks::AIR.defaultState());
    world.setBlock(base,
                   rod.defaultState()
                       .with("facing", "up")
                       .with(PropertyKind::Powered, std::uint8_t{0}),
                   3);
    require(rod.isSignalSource(world, world.getBlock(base)),
            std::string(rod.name()) + " isSignalSource must be true");
    require(rod.getSignal(world, base, world.getBlock(base), Direction::Up) == 0,
            std::string(rod.name()) + " unpowered signal must be 0");

    if (idx == 0) {
      auto bolt = std::make_unique<LightningBolt>();
      bolt->setVisualOnly(true);
      bolt->setPos(base.x + 0.5, base.y + 1.0, base.z + 0.5);
      bolt->tick(world);
    } else {
      world.rawSetBlock(base, Blocks::AIR.defaultState());
      world.setBlock(base,
                     rod.defaultState()
                         .with("facing", "up")
                         .with(PropertyKind::Powered, std::uint8_t{1}),
                     3);
      world.updateNeighborsAt(support, rod);
    }

    const BlockState poweredState = world.getBlock(base);
    require(poweredOf(poweredState) && world.hasScheduledTick(base, rod),
            std::string(rod.name()) + " strike must power & schedule 8-tick pulse");
    require(rod.getSignal(world, base, poweredState, Direction::North) == 15 &&
                rod.getSignal(world, base, poweredState, Direction::Up) == 15,
            std::string(rod.name()) + " weak signal must be 15 in all dirs");
    require(rod.getDirectSignal(world, base, poweredState, Direction::Up) == 15 &&
                rod.getDirectSignal(world, base, poweredState, Direction::Down) == 0 &&
                rod.getDirectSignal(world, base, poweredState, Direction::North) == 0,
            std::string(rod.name()) + " direct signal must be 15 ONLY on facing==dir");
    require(world.getDirectSignalTo(support) == 15,
            std::string(rod.name()) + " must strongly power attached support block");
    require(parseIntProp(world.getBlock(wireOnOtherSide), "power") == 15,
            std::string(rod.name()) + " attached support block must power adjacent wire");

    // After 7 ticks still powered; on 8th tick clears powered & drops wire to 0
    stepTicks(world, 7);
    require(poweredOf(world.getBlock(base)),
            std::string(rod.name()) + " must stay powered for 7 ticks");
    stepTicks(world, 1);
    require(!poweredOf(world.getBlock(base)) &&
                world.getDirectSignalTo(support) == 0 &&
                parseIntProp(world.getBlock(wireOnOtherSide), "power") == 0,
            std::string(rod.name()) + " 8th tick must depower rod & neighbors");

    // onPlace from air with powered=true schedules 8-tick pulse + removal while powered updates neighbors
    world.rawSetBlock(base, Blocks::AIR.defaultState());
    world.setBlock(base,
                   rod.defaultState()
                       .with("facing", "up")
                       .with(PropertyKind::Powered, std::uint8_t{1}),
                   3);
    require(world.hasScheduledTick(base, rod) &&
                world.getDirectSignalTo(support) == 15,
            std::string(rod.name()) + " onPlace powered=true must schedule pulse");
    world.updateNeighborsAt(support, rod);
    require(parseIntProp(world.getBlock(wireOnOtherSide), "power") == 15,
            std::string(rod.name()) + " powered rod should power adjacent wire");
    world.setBlock(base, Blocks::AIR.defaultState(), 3);
    require(parseIntProp(world.getBlock(wireOnOtherSide), "power") == 0,
            std::string(rod.name()) + " removal while powered must clear neighbor power");
  }

  // RandomTick weathering + Honeycomb/Axe conversions on LightningRod
  {
    const Pos p{26, 64, 50};
    world.setBlock(p,
                   Blocks::LIGHTNING_ROD.defaultState().with("facing", "east"),
                   3);
    TestRandomTickAccess rt(world);
    Random rng(7);
    for (int i = 0; i < 64 && world.getBlock(p).is(Blocks::LIGHTNING_ROD); ++i)
      (void)world.getBlock(p).randomTick(rt, p, rng);
    require(world.getBlock(p).is(Blocks::EXPOSED_LIGHTNING_ROD) &&
                world.getBlock(p).getView("facing") == "east",
            "lightning_rod randomTick weathering failed");

    ItemStack comb = itemStack("minecraft:honeycomb", 1);
    require(useItemOnBlock(world, comb, makeUseOnParams(p, Direction::Up))
                .consumesAction() &&
                world.getBlock(p).is(Blocks::WAXED_EXPOSED_LIGHTNING_ROD),
            "lightning_rod honeycomb waxing failed");
    require(Blocks::WAXED_LIGHTNING_ROD.defaultState().isRandomlyTicking() ==
                    std::optional<bool>(false) &&
                Blocks::WAXED_LIGHTNING_ROD.randomTick(
                    rt, p, Blocks::WAXED_LIGHTNING_ROD.defaultState(), rng) ==
                    RandomTickResult::Unsupported,
            "waxed lightning rod must not randomly tick");
  }
}

// ---------------------------------------------------------------------------
// 6. Amethyst Cluster & Buds (4 blocks)
// ---------------------------------------------------------------------------
void testAll4AmethystClusterAndBuds() {
  static constexpr std::array<const Block *, 4> kClusters{{
      &Blocks::AMETHYST_CLUSTER,
      &Blocks::LARGE_AMETHYST_BUD,
      &Blocks::MEDIUM_AMETHYST_BUD,
      &Blocks::SMALL_AMETHYST_BUD,
  }};

  World world;
  loadArena(world);

  for (std::size_t idx = 0; idx < kClusters.size(); ++idx) {
    const Block &cluster = *kClusters[idx];
    const Pos p{static_cast<int>(idx) * 3, 64, 60};

    // Placement on all 6 faces + waterlogging
    for (Direction face : {Direction::Up, Direction::Down, Direction::North,
                           Direction::South, Direction::West, Direction::East}) {
      const Pos support = p.relative(opposite(face));
      world.rawSetBlock(support, Blocks::AMETHYST_BLOCK.defaultState());
      world.rawSetBlock(p, Blocks::AIR.defaultState());
      const auto placedDry = cluster.getStateForPlacement(
          world, makePlaceCtx(support, p, face, Direction::North, 0.0f, 0.0f));
      require(placedDry && placedDry->is(cluster) &&
                  placedDry->getView("facing") == directionName(face) &&
                  placedDry->getView("waterlogged") == "false",
              std::string(cluster.name()) + " dry placement mismatch");
      require(cluster.canSurvive(world, p, *placedDry),
              std::string(cluster.name()) + " must survive on amethyst_block");

      // Placing in water source sets waterlogged=true
      world.rawSetBlock(p, Blocks::WATER.defaultState());
      const auto placedWet = cluster.getStateForPlacement(
          world, makePlaceCtx(support, p, face, Direction::North, 0.0f, 0.0f));
      require(placedWet && placedWet->getView("waterlogged") == "true",
              std::string(cluster.name()) + " water source placement mismatch");

      // updateShape removes cluster when support face disappears
      world.rawSetBlock(p, Blocks::AIR.defaultState());
      world.setBlock(p, *placedDry, 3);
      world.setBlock(support, Blocks::AIR.defaultState(), 3);
      require(world.getBlock(p).isAir(),
              std::string(cluster.name()) + " must break when support removed");

      // canSurvive false against unsupported neighbor
      require(!cluster.canSurvive(world, p, *placedDry),
              std::string(cluster.name()) + " must not survive in air");
    }
  }
}

} // namespace

int main() {
  testAll48SignsAndHangingSigns();
  testAllCoralFamily();
  testAll12ShelfBlocksAndComparator();
  testAll8CopperGolemStatues();
  testAll8LightningRods();
  testAll4AmethystClusterAndBuds();
  std::cout << "PASS: blocks_clear_signs_copper_coral_tests\n";
  return 0;
}
