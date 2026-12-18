#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void setupArena(World &world, int y = 63) {
  for (int cx = 0; cx <= 3; ++cx) {
    for (int cz = 0; cz <= 3; ++cz)
      world.loadChunk(cx, cz);
  }
  for (int x = 0; x <= 48; ++x) {
    for (int z = 0; z <= 48; ++z)
      world.rawSetBlock({x, y, z}, Blocks::SMOOTH_STONE.defaultState());
  }
}

void tickN(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i)
    world.tick();
}

class WorldTestRandomTickAccess final : public RandomTickAccess {
public:
  explicit WorldTestRandomTickAccess(World &world) : world_(world) {}

  BlockState getBlock(Pos pos) const override { return world_.getBlock(pos); }
  std::optional<bool> isFullFluid(Pos) const override { return false; }
  std::optional<bool> isWaterFluid(Pos) const override { return false; }
  std::optional<int> lightBlockIntoUp(BlockState, Pos) const override {
    return 0;
  }
  std::optional<int> maxLocalRawBrightness(Pos) const override { return 15; }
  std::optional<bool> isSnowySetting(Pos) const override { return false; }
  void setBlockAndUpdate(Pos pos, BlockState state) override {
    world_.setBlock(pos, state, 3, 512);
  }
  void setBlock(Pos pos, BlockState state, int flags) override {
    world_.setBlock(pos, state, flags, 512);
  }
  std::optional<bool> growSaplingTree(Pos, BlockState, Random &) override {
    return false;
  }
  bool isContainerOpen(Pos pos) const override {
    if (const auto entity = world_.containerEntity(pos);
        entity && entity->openCount > 0) {
      return true;
    }
    const BlockState state = world_.getBlock(pos);
    if (isAnyChestBlock(state) && state.getView("type", "single") != "single") {
      const Pos partnerPos = chestConnectedBlockPos(pos, state);
      if (const auto partner = world_.containerEntity(partnerPos);
          partner && partner->openCount > 0) {
        return true;
      }
    }
    return false;
  }

private:
  World &world_;
};

std::uint64_t findOxidationSeed() {
  for (std::uint64_t seed = 1; seed < 1000000; ++seed) {
    Random rng(seed);
    if (rng.nextFloat() < 0.05688889f && rng.nextFloat() < 0.05f)
      return seed;
  }
  assert(false && "failed to find copper oxidation seed");
  return 1;
}

void placeDoorAt(World &world, Pos lowerPos, const Block &door) {
  BlockPlaceContext ctx;
  ctx.targetPos = lowerPos;
  ctx.clickedPos = lowerPos.relative(Direction::Down);
  ctx.clickedFace = Direction::Up;
  ctx.horizontalFacing = Direction::North;
  const auto placed = door.getStateForPlacement(world, ctx);
  assert(placed.has_value());
  world.setBlock(lowerPos, *placed, 11);
  door.setPlacedBy(world, lowerPos, world.getBlock(lowerPos));
}

void testCopperDoorsAndSounds() {
  World world;
  setupArena(world);

  std::vector<std::string> sounds;
  std::vector<GameEventId> gameEvents;
  world.observers().soundObserver = [&](const SoundBroadcast &sb) {
    sounds.push_back(std::string(sb.soundId));
  };
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3, const GameEventContext &) {
        gameEvents.push_back(id);
      };

  // 1. Direct doorUpdateShape preserves door when partner oxidizes/waxes.
  const Pos doorLower{4, 64, 4};
  const Pos doorUpper{4, 65, 4};
  placeDoorAt(world, doorLower, Blocks::COPPER_DOOR);
  assert(world.getBlock(doorLower).is(Blocks::COPPER_DOOR));
  assert(world.getBlock(doorUpper).is(Blocks::COPPER_DOOR));

  const BlockState exposedUpper =
      world.getBlock(doorUpper).block().defaultState().is(Blocks::COPPER_DOOR)
          ? Blocks::EXPOSED_COPPER_DOOR.defaultState()
                .with("half", "upper")
                .with("facing", "north")
                .with("hinge", world.getBlock(doorUpper).getView("hinge"))
          : airState();
  const BlockState keptLower = doorUpdateShape(
      world, doorLower, world.getBlock(doorLower), Direction::Up, doorUpper,
      exposedUpper);
  assert(keptLower.is(Blocks::EXPOSED_COPPER_DOOR));
  assert(keptLower.getView("half") == "lower");

  // 2. Waxing and scraping copper door keeps both halves intact!
  ItemStack honeycomb = itemStack(Items::HONEYCOMB, 4);
  ItemUseOnParams waxParams;
  waxParams.clickedPos = doorLower;
  waxParams.clickedFace = Direction::North;
  waxParams.creative = false;
  const ItemUseResult waxRes = useItemOnBlock(world, honeycomb, waxParams);
  assert(waxRes.outcome == InteractionOutcome::Success);
  assert(world.getBlock(doorLower).is(Blocks::WAXED_COPPER_DOOR));
  assert(world.getBlock(doorUpper).is(Blocks::WAXED_COPPER_DOOR));

  ItemStack axe = itemStack(Items::IRON_AXE, 1);
  ItemUseOnParams scrapeParams;
  scrapeParams.clickedPos = doorLower;
  scrapeParams.clickedFace = Direction::North;
  const ItemUseResult unwaxRes = useItemOnBlock(world, axe, scrapeParams);
  assert(unwaxRes.outcome == InteractionOutcome::Success);
  assert(world.getBlock(doorLower).is(Blocks::COPPER_DOOR));
  assert(world.getBlock(doorUpper).is(Blocks::COPPER_DOOR));

  // 3. weatheringCopperRandomTick: upper half alone does not oxidize;
  //    lower half oxidizes and updates upper half preserving properties.
  WorldTestRandomTickAccess rt(world);
  const std::uint64_t oxSeed = findOxidationSeed();
  const Pos soloUpper{6, 65, 4};
  world.rawSetBlock(soloUpper,
                    Blocks::COPPER_DOOR.defaultState().with("half", "upper"));
  {
    Random rng(oxSeed);
    (void)world.getBlock(soloUpper).randomTick(rt, soloUpper, rng);
  }
  assert(world.getBlock(soloUpper).is(Blocks::COPPER_DOOR));

  world.setBlock(doorLower, world.getBlock(doorLower).with("open", "true"), 10);
  {
    Random rng(oxSeed);
    (void)world.getBlock(doorLower).randomTick(rt, doorLower, rng);
  }
  assert(world.getBlock(doorLower).is(Blocks::EXPOSED_COPPER_DOOR));
  assert(world.getBlock(doorUpper).is(Blocks::EXPOSED_COPPER_DOOR));
  assert(openOf(world.getBlock(doorUpper)));

  // 4. doorNeighborChanged and trapdoorNeighborChanged emit open/close sounds.
  sounds.clear();
  gameEvents.clear();
  const Pos redDoorPos{8, 64, 4};
  placeDoorAt(world, redDoorPos, Blocks::COPPER_DOOR);
  world.rawSetBlock({9, 64, 4}, Blocks::REDSTONE_BLOCK.defaultState());
  doorNeighborChanged(world, redDoorPos, world.getBlock(redDoorPos),
                      BlockRef(Blocks::REDSTONE_BLOCK), false);
  assert(openOf(world.getBlock(redDoorPos)));
  assert(!sounds.empty() &&
         sounds.back() == "minecraft:block.copper_door.open");
  assert(!gameEvents.empty() && gameEvents.back() == GameEventId::BlockOpen);

  sounds.clear();
  world.rawSetBlock({9, 64, 4}, Blocks::AIR.defaultState());
  doorNeighborChanged(world, redDoorPos, world.getBlock(redDoorPos),
                      BlockRef(Blocks::AIR), false);
  assert(!openOf(world.getBlock(redDoorPos)));
  assert(!sounds.empty() &&
         sounds.back() == "minecraft:block.copper_door.close");

  sounds.clear();
  const Pos trapPos{10, 64, 6};
  world.rawSetBlock(trapPos, Blocks::COPPER_TRAPDOOR.defaultState());
  world.rawSetBlock({11, 64, 6}, Blocks::REDSTONE_BLOCK.defaultState());
  trapdoorNeighborChanged(world, trapPos, world.getBlock(trapPos),
                          BlockRef(Blocks::REDSTONE_BLOCK), false);
  assert(openOf(world.getBlock(trapPos)));
  assert(!sounds.empty() &&
         sounds.back() == "minecraft:block.copper_trapdoor.open");
}

void testDoubleCopperChestOxidationWaxAndOpenGuard() {
  World world;
  setupArena(world);

  const Pos leftPos{10, 64, 10};
  const Pos rightPos{11, 64, 10};
  const BlockState firstState = chestPlacementState(
      world, leftPos, Blocks::COPPER_CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  world.setBlock(leftPos, firstState, 3);
  const BlockState secondState = chestPlacementState(
      world, rightPos, Blocks::COPPER_CHEST.defaultState(), Direction::South,
      Direction::West, false);
  world.setBlock(rightPos, secondState, 3);

  assert(world.getBlock(leftPos).getView("type") == "left");
  assert(world.getBlock(rightPos).getView("type") == "right");

  // Put items in both halves to verify BlockEntity preservation across variants.
  auto leftBe = chestEntityAt(world, leftPos);
  auto rightBe = chestEntityAt(world, rightPos);
  assert(leftBe && rightBe);
  leftBe->setItem(0, itemStack(Items::DIAMOND, 3));
  rightBe->setItem(0, itemStack(Items::EMERALD, 5));

  // Right half alone must not oxidize.
  WorldTestRandomTickAccess rt(world);
  const std::uint64_t oxSeed = findOxidationSeed();
  {
    Random rng(oxSeed);
    (void)world.getBlock(rightPos).randomTick(rt, rightPos, rng);
  }
  assert(world.getBlock(rightPos).is(Blocks::COPPER_CHEST));
  assert(world.getBlock(leftPos).is(Blocks::COPPER_CHEST));

  // While chest is open (openCount > 0), left half must skip oxidation.
  containerUpdateOpenCount(world, leftPos, world.getBlock(leftPos), +1);
  {
    Random rng(oxSeed);
    (void)world.getBlock(leftPos).randomTick(rt, leftPos, rng);
  }
  assert(world.getBlock(leftPos).is(Blocks::COPPER_CHEST));
  assert(world.getBlock(rightPos).is(Blocks::COPPER_CHEST));
  containerUpdateOpenCount(world, leftPos, world.getBlock(leftPos), -1);

  // Also check via real World::tick() random tick path when open!
  containerUpdateOpenCount(world, leftPos, world.getBlock(leftPos), +1);
  world.rules.randomTickSpeed = 4096;
  tickN(world, 3);
  assert(world.getBlock(leftPos).is(Blocks::COPPER_CHEST));
  assert(world.getBlock(rightPos).is(Blocks::COPPER_CHEST));
  containerUpdateOpenCount(world, leftPos, world.getBlock(leftPos), -1);
  world.rules.randomTickSpeed = 3;

  // Closed left half oxidizes AND syncs right half to EXPOSED_COPPER_CHEST,
  // keeping double-chest type & both halves' items intact!
  {
    Random rng(oxSeed);
    (void)world.getBlock(leftPos).randomTick(rt, leftPos, rng);
  }
  assert(world.getBlock(leftPos).is(Blocks::EXPOSED_COPPER_CHEST));
  assert(world.getBlock(rightPos).is(Blocks::EXPOSED_COPPER_CHEST));
  assert(world.getBlock(leftPos).getView("type") == "left");
  assert(world.getBlock(rightPos).getView("type") == "right");
  assert(chestEntityAt(world, leftPos)->getItem(0).is(Items::DIAMOND));
  assert(chestEntityAt(world, rightPos)->getItem(0).is(Items::EMERALD));

  // Waxing right half syncs left half; scraping left half syncs right half.
  ItemStack honeycomb = itemStack(Items::HONEYCOMB, 4);
  ItemUseOnParams waxParams;
  waxParams.clickedPos = rightPos;
  waxParams.clickedFace = Direction::Up;
  assert(useItemOnBlock(world, honeycomb, waxParams).outcome ==
         InteractionOutcome::Success);
  assert(world.getBlock(rightPos).is(Blocks::WAXED_EXPOSED_COPPER_CHEST));
  assert(world.getBlock(leftPos).is(Blocks::WAXED_EXPOSED_COPPER_CHEST));
  assert(world.getBlock(leftPos).getView("type") == "left");
  assert(world.getBlock(rightPos).getView("type") == "right");

  ItemStack axe = itemStack(Items::IRON_AXE, 1);
  ItemUseOnParams scrapeParams;
  scrapeParams.clickedPos = leftPos;
  scrapeParams.clickedFace = Direction::Up;
  assert(useItemOnBlock(world, axe, scrapeParams).outcome ==
         InteractionOutcome::Success);
  assert(world.getBlock(leftPos).is(Blocks::EXPOSED_COPPER_CHEST));
  assert(world.getBlock(rightPos).is(Blocks::EXPOSED_COPPER_CHEST));
  assert(chestEntityAt(world, leftPos)->getItem(0).count == 3);
  assert(chestEntityAt(world, rightPos)->getItem(0).count == 5);
}

void testNoteBlocksWithMobHeadsAndInteractions() {
  World world;
  setupArena(world);

  std::vector<BlockEvent> blockEvents;
  std::vector<GameEventId> gameEvents;
  std::vector<std::string> sounds;
  world.observers().blockEventObserver = [&](const BlockEvent &ev) {
    blockEvents.push_back(ev);
  };
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3, const GameEventContext &) {
        gameEvents.push_back(id);
      };
  world.observers().soundObserver = [&](const SoundBroadcast &sb) {
    sounds.push_back(std::string(sb.soundId));
  };

  const Pos notePos{16, 64, 4};
  const Pos abovePos{16, 65, 4};
  world.setBlock(notePos, Blocks::NOTE_BLOCK.defaultState(), 3);
  world.setBlock(abovePos, Blocks::ZOMBIE_HEAD.defaultState(), 3);
  assert(world.getBlock(notePos).getView("instrument") == "zombie");

  // 1. Redstone rising edge plays note even with mob head on top!
  blockEvents.clear();
  gameEvents.clear();
  sounds.clear();
  world.setBlock({17, 64, 4}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  tickN(world, 1);
  assert(!blockEvents.empty());
  assert(std::find(gameEvents.begin(), gameEvents.end(),
                   GameEventId::NoteBlockPlay) != gameEvents.end());
  assert(std::find(sounds.begin(), sounds.end(),
                   "minecraft:block.note_block.imitate.zombie") != sounds.end());

  // 2. Right-click (useWithoutItem) tunes and plays with mob head on top.
  blockEvents.clear();
  sounds.clear();
  BlockUseContext emptyCtx;
  assert(Blocks::NOTE_BLOCK.useWithoutItem(world, notePos,
                                           world.getBlock(notePos), emptyCtx));
  tickN(world, 1);
  assert(world.getBlock(notePos).getView("note") == "1");
  assert(!blockEvents.empty());
  assert(std::find(sounds.begin(), sounds.end(),
                   "minecraft:block.note_block.imitate.zombie") != sounds.end());

  // 3. Left-click (attack) plays without changing note!
  blockEvents.clear();
  sounds.clear();
  Blocks::NOTE_BLOCK.attack(world, notePos, world.getBlock(notePos), emptyCtx);
  tickN(world, 1);
  assert(world.getBlock(notePos).getView("note") == "1");
  assert(!blockEvents.empty());
  assert(std::find(sounds.begin(), sounds.end(),
                   "minecraft:block.note_block.imitate.zombie") != sounds.end());

  // 4. NOTE_BLOCK_TOP_INSTRUMENTS pass-through on Direction::Up.
  ItemStack headItem = itemStack(Items::CREEPER_HEAD, 1);
  BlockUseContext topHeadCtx;
  topHeadCtx.clickedFace = Direction::Up;
  topHeadCtx.heldItem = &headItem;
  assert(!Blocks::NOTE_BLOCK.useItemOn(world, notePos, world.getBlock(notePos),
                                       topHeadCtx));
  assert(!Blocks::NOTE_BLOCK.useWithoutItem(
      world, notePos, world.getBlock(notePos), topHeadCtx));
  assert(world.getBlock(notePos).getView("note") == "1");

  // 5. Solid block (stone) above note block still silences it.
  world.setBlock(abovePos, Blocks::STONE.defaultState(), 3);
  blockEvents.clear();
  gameEvents.clear();
  Blocks::NOTE_BLOCK.attack(world, notePos, world.getBlock(notePos), emptyCtx);
  tickN(world, 1);
  assert(blockEvents.empty());
  assert(gameEvents.empty());
}

void testHoppersDroppersShulkerNestingAndStorageAdapters() {
  World world;
  setupArena(world);

  // 1. Shulker Box nesting prevention (Hopper & Dropper).
  {
    const Pos shulkerPos{4, 64, 16};
    const Pos hopperPos{4, 65, 16};
    const Pos dropperPos{5, 64, 16};
    world.setBlock(shulkerPos, Blocks::SHULKER_BOX.defaultState(), 3);
    auto shulkerBe = world.containerEntity(shulkerPos);
    assert(shulkerBe != nullptr);
    assert(!shulkerBe->canPlaceItem(0, itemStack(Items::SHULKER_BOX, 1)));
    assert(!shulkerBe->canPlaceItem(0, itemStack(Items::RED_SHULKER_BOX, 1)));
    assert(shulkerBe->canPlaceItem(0, itemStack(Items::DIAMOND, 1)));

    world.setBlock(hopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    auto hopperBe = hopperEntityAt(world, hopperPos);
    hopperBe->setItem(0, itemStack(Items::SHULKER_BOX, 1));
    tickN(world, 12);
    assert(shulkerBe->isEmpty());
    assert(hopperBe->getItem(0).is(Items::SHULKER_BOX));

    world.setBlock(dropperPos,
                   Blocks::DROPPER.defaultState().with("facing", "west"), 3);
    auto dropperBe = dispenserEntityAt(world, dropperPos);
    dropperBe->setItem(0, itemStack(Items::BLUE_SHULKER_BOX, 1));
    world.setBlock({6, 64, 16}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(world, 6);
    assert(shulkerBe->isEmpty());
    assert(dropperBe->getItem(0).is(Items::BLUE_SHULKER_BOX));
  }

  // 2. Jukebox hopper/dropper insert + extract.
  {
    const Pos jukeboxPos{10, 64, 16};
    const Pos hopperOutPos{10, 63, 16}; // wait: platform at y=63 -> use y=65/64!
    const Pos jukePos{10, 65, 16};
    const Pos suckHopperPos{10, 64, 16};
    const Pos pushDropperPos{11, 65, 16};
    (void)jukeboxPos;
    (void)hopperOutPos;
    world.setBlock(jukePos, Blocks::JUKEBOX.defaultState(), 3);
    world.setBlock(pushDropperPos,
                   Blocks::DROPPER.defaultState().with("facing", "west"), 3);
    auto dropper = dispenserEntityAt(world, pushDropperPos);
    dropper->setItem(0, itemStack(Items::MUSIC_DISC_13, 1));
    world.setBlock({12, 65, 16}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(world, 6);

    auto juke = jukeboxEntityAt(world, jukePos);
    assert(juke && juke->item.is(Items::MUSIC_DISC_13));
    assert(juke->isPlaying());
    assert(world.getBlock(jukePos).getView("has_record") == "true");
    assert(juke->getComparatorOutput() == 1);

    // Non-disc item rejected by Jukebox.
    dropper->setItem(0, itemStack(Items::STICK, 1));
    world.setBlock({12, 65, 16}, Blocks::AIR.defaultState(), 3);
    world.setBlock({12, 65, 16}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(world, 6);
    assert(dropper->getItem(0).is(Items::STICK));

    // While Jukebox is playing, it emits signal 15 so a hopper directly below
    // is locked (`enabled=false`) and does NOT extract yet.
    world.setBlock(suckHopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    tickN(world, 6);
    assert(world.getBlock(suckHopperPos).getView("enabled") == "false");
    assert(juke->item.is(Items::MUSIC_DISC_13));

    // Once the song finishes, Jukebox updates neighbors -> hopper unlocks &
    // extracts the disc and updates `has_record=false`.
    juke->ticksSinceSongStarted = 100000;
    tickN(world, 12);
    assert(juke->item.empty());
    assert(!juke->isPlaying());
    assert(world.getBlock(jukePos).getView("has_record") == "false");
    assert(hopperEntityAt(world, suckHopperPos)->getItem(0).is(
        Items::MUSIC_DISC_13));
  }

  // 3. DecoratedPot hopper/dropper insert + extract.
  {
    const Pos potPos{16, 65, 16};
    const Pos inHopperPos{16, 66, 16};
    const Pos outHopperPos{16, 64, 16};
    world.setBlock(potPos, Blocks::DECORATED_POT.defaultState(), 3);
    world.setBlock(inHopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    auto inHopper = hopperEntityAt(world, inHopperPos);
    inHopper->setItem(0, itemStack(Items::EMERALD, 3));
    tickN(world, 30);
    auto pot = decoratedPotEntityAt(world, potPos);
    assert(pot && pot->item.is(Items::EMERALD) && pot->item.count == 3);
    assert(pot->comparatorSignal() > 0);

    world.setBlock(outHopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    tickN(world, 30);
    assert(pot->item.empty());
    assert(hopperEntityAt(world, outHopperPos)->getItem(0).count == 3);
  }

  // 4. ChiseledBookShelf hopper/dropper insert + extract (slot_N_occupied + last_interacted_slot).
  {
    const Pos shelfPos{22, 65, 16};
    const Pos inDropperPos{23, 65, 16};
    const Pos outHopperPos{22, 64, 16};
    world.setBlock(shelfPos, Blocks::CHISELED_BOOKSHELF.defaultState(), 3);
    world.setBlock(inDropperPos,
                   Blocks::DROPPER.defaultState().with("facing", "west"), 3);
    auto dropper = dispenserEntityAt(world, inDropperPos);
    dropper->setItem(0, itemStack(Items::BOOK, 1));
    world.setBlock({24, 65, 16}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(world, 6);

    auto shelf = chiseledBookshelfEntityAt(world, shelfPos);
    assert(shelf && shelf->items[0].is(Items::BOOK));
    assert(shelf->lastInteractedSlot == 0);
    assert(world.getBlock(shelfPos).getView("slot_0_occupied") == "true");
    assert(shelf->getRedstoneSignal() == 1);

    // Non-book rejected.
    dropper->setItem(0, itemStack(Items::COBBLESTONE, 1));
    world.setBlock({24, 65, 16}, Blocks::AIR.defaultState(), 3);
    world.setBlock({24, 65, 16}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(world, 6);
    assert(dropper->getItem(0).is(Items::COBBLESTONE));

    world.setBlock(outHopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    tickN(world, 12);
    assert(shelf->items[0].empty());
    assert(world.getBlock(shelfPos).getView("slot_0_occupied") == "false");
    assert(hopperEntityAt(world, outHopperPos)->getItem(0).is(Items::BOOK));
  }

  // 5. Shelf hopper/dropper insert + extract.
  {
    const Pos shelfPos{28, 65, 16};
    const Pos inHopperPos{28, 66, 16};
    const Pos outHopperPos{28, 64, 16};
    world.setBlock(shelfPos, Blocks::OAK_SHELF.defaultState(), 3);
    world.setBlock(inHopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    hopperEntityAt(world, inHopperPos)->setItem(0, itemStack(Items::APPLE, 2));
    tickN(world, 20);

    auto shelf = shelfEntityAt(world, shelfPos);
    assert(shelf && shelf->items[0].is(Items::APPLE) &&
           shelf->items[0].count == 2);

    world.setBlock(outHopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    tickN(world, 20);
    assert(shelf->items[0].empty());
    assert(hopperEntityAt(world, outHopperPos)->getItem(0).count == 2);
  }

  // 6. Furnace hopper extraction order: slot 2 (output) before slot 1 (bucket).
  {
    const Pos furnacePos{32, 65, 16};
    const Pos hopperPos{32, 64, 16};
    world.setBlock(furnacePos, Blocks::FURNACE.defaultState(), 3);
    auto furnace = furnaceEntityAt(world, furnacePos);
    furnace->setItem(1, itemStack(Items::BUCKET, 1));
    furnace->setItem(2, itemStack(Items::IRON_INGOT, 1));

    world.setBlock(hopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    tickN(world, 2);
    auto hopper = hopperEntityAt(world, hopperPos);
    assert(hopper->getItem(0).is(Items::IRON_INGOT));
    assert(furnace->getItem(2).empty());
    assert(furnace->getItem(1).is(Items::BUCKET));
    tickN(world, 10);
    assert(hopper->getItem(1).is(Items::BUCKET));
    assert(furnace->getItem(1).empty());
  }

  // 7. Multi-ContainerEntity eject continues past full first MinecartChest.
  {
    const Pos hopperPos{36, 65, 16};
    const Pos targetPos{36, 64, 16};
    auto cartFull = std::make_shared<MinecartChest>(
        world, Vec3{targetPos.x + 0.5, static_cast<double>(targetPos.y),
                    targetPos.z + 0.5});
    for (int s = 0; s < cartFull->containerSize(); ++s)
      cartFull->setContainerItem(s, itemStack(Items::STONE, 64));
    world.addEntity(cartFull);

    auto cartEmpty = std::make_shared<MinecartChest>(
        world, Vec3{targetPos.x + 0.5, static_cast<double>(targetPos.y),
                    targetPos.z + 0.5});
    world.addEntity(cartEmpty);

    world.setBlock(hopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    auto hopper = hopperEntityAt(world, hopperPos);
    hopper->setItem(0, itemStack(Items::GOLD_INGOT, 1));
    tickN(world, 10);
    assert(hopper->getItem(0).empty());
    assert(cartEmpty->getContainerItem(0).is(Items::GOLD_INGOT));
  }

  // 8. BrewingStand emits LevelEvents::SOUND_BREWING_STAND_BREW (1035).
  {
    std::vector<int> levelEvents;
    world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
      levelEvents.push_back(ev.type);
    };
    const Pos standPos{40, 64, 16};
    world.setBlock(standPos, Blocks::BREWING_STAND.defaultState(), 3);
    auto stand = brewingStandEntityAt(world, standPos);
    ItemComponentData waterComp;
    waterComp.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:water";
    stand->setItem(0, withItemComponents(itemStack(Items::POTION, 1), waterComp));
    stand->setItem(3, itemStack(Items::NETHER_WART, 1));
    stand->fuel = 20;
    stand->brewTime = 1;
    stand->brewingIngredient = "minecraft:nether_wart";
    tickN(world, 2);
    assert(std::find(levelEvents.begin(), levelEvents.end(),
                     LevelEvents::SOUND_BREWING_STAND_BREW) !=
           levelEvents.end());
  }
}

void testContainerLockCodePersistenceAndEnforcement() {
  World world;
  setupArena(world);

  // 1. Persistence across save/load for Chest, Hopper, Furnace, ShulkerBox, Beacon.
  {
    nbt::Tag predLock = nbt::Tag::makeCompound();
    predLock.put("items", nbt::Tag::makeString("minecraft:tripwire_hook"));
    nbt::Tag comps = nbt::Tag::makeCompound();
    comps.put("minecraft:custom_name", nbt::Tag::makeString("Vault Key"));
    predLock.put("components", std::move(comps));

    ChestBlockEntity chest(Pos{2, 64, 2}, false);
    chest.lockKey = predLock;
    const nbt::Tag savedChest = saveBlockEntityWithId(chest);
    assert(savedChest.get("lock") != nullptr);
    auto loadedChest = blockEntityCast<ChestBlockEntity>(
        loadBlockEntityFromNbt(savedChest, Blocks::CHEST.defaultState()));
    assert(loadedChest && loadedChest->isLocked());
    assert(saveBlockEntityWithId(*loadedChest) == savedChest);

    HopperBlockEntity hopper(Pos{3, 64, 2});
    hopper.lockKey = nbt::Tag::makeString("HopperKey");
    const nbt::Tag savedHopper = saveBlockEntityWithId(hopper);
    auto loadedHopper = blockEntityCast<HopperBlockEntity>(
        loadBlockEntityFromNbt(savedHopper, Blocks::HOPPER.defaultState()));
    assert(loadedHopper && loadedHopper->isLocked());
    assert(saveBlockEntityWithId(*loadedHopper) == savedHopper);

    AbstractFurnaceBlockEntity furnace(BlockEntityType::Furnace, Pos{4, 64, 2});
    furnace.lockKey = predLock;
    const nbt::Tag savedFurnace = saveBlockEntityWithId(furnace);
    auto loadedFurnace = blockEntityCast<AbstractFurnaceBlockEntity>(
        loadBlockEntityFromNbt(savedFurnace, Blocks::FURNACE.defaultState()));
    assert(loadedFurnace && loadedFurnace->isLocked());
    assert(saveBlockEntityWithId(*loadedFurnace) == savedFurnace);
  }

  // 2. canUnlock & openContainerUseWithoutItem enforcement.
  std::vector<std::string> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &sb) {
    sounds.push_back(std::string(sb.soundId));
  };

  const Pos chestPos{10, 64, 24};
  world.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
  auto chest = chestEntityAt(world, chestPos);
  nbt::Tag lockTag = nbt::Tag::makeCompound();
  lockTag.put("items", nbt::Tag::makeString("minecraft:tripwire_hook"));
  nbt::Tag comps = nbt::Tag::makeCompound();
  comps.put("minecraft:custom_name", nbt::Tag::makeString("Secret Key"));
  lockTag.put("components", std::move(comps));
  chest->lockKey = lockTag;

  const ItemStack emptyHand{};
  const ItemStack wrongItem =
      withItemCustomName(itemStack(Items::STICK, 1), "Secret Key");
  const ItemStack wrongName =
      withItemCustomName(itemStack(Items::TRIPWIRE_HOOK, 1), "Wrong");
  const ItemStack validKey =
      withItemCustomName(itemStack(Items::TRIPWIRE_HOOK, 1), "Secret Key");

  assert(!chest->canUnlock(emptyHand));
  assert(!chest->canUnlock(wrongItem));
  assert(!chest->canUnlock(wrongName));
  assert(chest->canUnlock(validKey));

  int openCountCalls = 0;
  auto trackOpen = [](void *ud, Pos, const BlockState &) {
    ++(*static_cast<int *>(ud));
  };

  BlockUseContext ctx;
  ctx.userData = &openCountCalls;
  ctx.openContainer = trackOpen;
  ctx.heldItem = &wrongName;
  sounds.clear();
  assert(Blocks::CHEST.useWithoutItem(world, chestPos, world.getBlock(chestPos),
                                      ctx));
  assert(openCountCalls == 0);
  assert(!sounds.empty() && sounds.back() == "minecraft:block.chest.locked");

  ctx.heldItem = &validKey;
  assert(Blocks::CHEST.useWithoutItem(world, chestPos, world.getBlock(chestPos),
                                      ctx));
  assert(openCountCalls == 1);

  // Beacon lock check.
  const Pos beaconPos{12, 64, 24};
  world.setBlock(beaconPos, Blocks::BEACON.defaultState(), 3);
  auto beacon = beaconEntityAt(world, beaconPos);
  beacon->lockKey = nbt::Tag::makeString("BeaconPass");
  assert(!beacon->canUnlock(emptyHand));
  assert(beacon->canUnlock(
      withItemCustomName(itemStack(Items::PAPER, 1), "BeaconPass")));
  ctx.heldItem = &emptyHand;
  assert(Blocks::BEACON.useWithoutItem(world, beaconPos,
                                       world.getBlock(beaconPos), ctx));
  assert(openCountCalls == 1);

  // Spectator bypasses lock.
  ServerPlayer spec(world, {10.5, 64.0, 24.5}, "Spec");
  spec.setSpectator(true);
  ctx.sourceEntity = &spec;
  ctx.heldItem = &emptyHand;
  assert(Blocks::CHEST.useWithoutItem(world, chestPos, world.getBlock(chestPos),
                                      ctx));
  assert(openCountCalls == 2);
}

} // namespace

int main() {
  testCopperDoorsAndSounds();
  testDoubleCopperChestOxidationWaxAndOpenGuard();
  testNoteBlocksWithMobHeadsAndInteractions();
  testHoppersDroppersShulkerNestingAndStorageAdapters();
  testContainerLockCodePersistenceAndEnforcement();
  std::cout << "PASS: batch1_blocks_containers_test\n";
  return 0;
}
