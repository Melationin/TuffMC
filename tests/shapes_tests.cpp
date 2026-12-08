#include "tuff/core/shapes.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/rail.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>
using namespace tuff;
void require(bool c, const char *s) {
  if (!c)
    throw std::runtime_error(s);
}
int main() {
  try {
    World w;
    const auto &stableShape = collisionShape(defaultState("smooth_stone"));
    const auto *stableAddress = &stableShape;
    const auto extendedState = defaultState("bedrock");
    collisionShape(extendedState);
    require(&collisionShape(defaultState("smooth_stone")) == stableAddress &&
                stableShape.size() == 1 && stableShape[0].x1 == 16,
            "cached collision shape reference survives cache growth");
    for (int x = -1; x <= 1; ++x)
      for (int z = -1; z <= 1; ++z)
        w.loadChunk(x, z);
    auto wall = defaultState("cobblestone_wall");
    auto stoneWall = defaultState("stone_brick_wall");
    auto gate = defaultState("oak_fence_gate");
    auto gateClosed = collisionShape(gate);
    require(gateClosed.size() == 1 && gateClosed[0].x1 == 16 &&
                gateClosed[0].z0 == 6 && gateClosed[0].z1 == 10 &&
                gateClosed[0].y1 == 24, "north gate collision");
    require(collisionShape(gate.with("open", "true")).empty(),
            "open gate has no collision");
    auto eastGate = collisionShape(gate.with("facing", "east"));
    require(eastGate[0].x0 == 6 && eastGate[0].x1 == 10 &&
                eastGate[0].z1 == 16, "east gate collision rotates");
    auto gateOutline = outlineShape(gate.with("in_wall", "true"));
    require(gateOutline.size() == 1 && gateOutline[0].y0 == 0 &&
                gateOutline[0].y1 == 13, "in-wall gate outline");
    w.rawSetBlock({1, 0, 0}, gate);
    auto joinedWall = wallUpdateShape(w, {0, 0, 0}, wall, Direction::East);
    require(joinedWall.get("east") != "none", "wall connects to gate across its axis");
    w.rawSetBlock({1, 0, 0}, gate.with("facing", "east"));
    joinedWall = wallUpdateShape(w, {0, 0, 0}, joinedWall, Direction::East);
    require(joinedWall.get("east") == "none", "wall does not connect to gate along its axis");
    w.rawSetBlock({1, 0, 0}, airState());
    require(isWallBlock(stoneWall) && stoneWall.get("waterlogged") == "false",
            "stone brick wall shares wall defaults");
    Pos p{0, 0, 0};
    w.rawSetBlock(p, wall);
    w.rawSetBlock({0, 0, -1}, defaultState("smooth_stone"));
    auto s = wallUpdateShape(w, p, wall, Direction::North);
    require(s.get("north") == "low" && s.get("up") == "true",
            "wall connects to full block");
    auto stoneConnected = wallUpdateShape(w, p, stoneWall, Direction::North);
    require(stoneConnected.properties() == s.properties(),
            "stone brick wall has the same connection properties as cobblestone");
    w.rawSetBlock({1, 0, 0}, stoneWall);
    auto crossConnected = wallUpdateShape(w, p, wall, Direction::East);
    require(crossConnected.get("east") == "low",
            "cobblestone connects to stone brick wall tag member");
    w.rawSetBlock({1, 0, 0}, defaultState("air"));
    auto stoneShape = collisionShape(stoneConnected);
    auto cobbleShape = collisionShape(s);
    require(stoneShape.size() == cobbleShape.size(), "wall collision part counts");
    for (size_t i = 0; i < stoneShape.size(); ++i) {
      auto a = stoneShape[i], b = cobbleShape[i];
      require(a.x0 == b.x0 && a.y0 == b.y0 && a.z0 == b.z0 &&
                  a.x1 == b.x1 && a.y1 == b.y1 && a.z1 == b.z1,
              "stone wall collision matches original wall including 24/16 height");
    }
    w.rawSetBlock({0, 0, 1}, defaultState("slime_block"));
    s = wallUpdateShape(w, p, s, Direction::South);
    require(s.get("south") == "low" && s.get("up") == "false",
            "straight wall removes post");
    w.rawSetBlock({0, 1, 0}, defaultState("smooth_stone"));
    s = wallUpdateShape(w, p, s, Direction::Up);
    require(s.get("north") == "tall" && s.get("south") == "tall" &&
                s.get("up") == "false",
            "covered straight wall is tall without post");
    w.rawSetBlock({0, 0, -1}, defaultState("honey_block"));
    s = wallUpdateShape(w, p, s, Direction::North);
    require(s.get("north") == "none", "honey inset face does not connect");
    require(faceSturdy(defaultState("slime_block"), Direction::Up),
            "slime sturdy top");
    require(!faceSturdy(defaultState("honey_block"), Direction::Up),
            "honey inset top");
    auto piston =
        defaultState("piston").with("facing", "up").with("extended", "true");
    require(!faceSturdy(piston, Direction::Up) &&
                faceSturdy(piston, Direction::Down),
            "extended piston face geometry");
    w.rawSetBlock({0, -1, 0}, defaultState("glass"));
    require(coralCanSurvive(w, p, defaultState("dead_tube_coral_fan")),
            "coral supported by glass");
    w.rawSetBlock({0, -1, 0}, defaultState("honey_block"));
    require(!coralCanSurvive(w, p, defaultState("dead_tube_coral_fan")),
            "coral cannot stand on honey");
    auto carpet = defaultState("blue_carpet");
    auto carpetShape = collisionShape(carpet);
    require(carpetShape.size() == 1 && carpetShape[0].y0 == 0 &&
                carpetShape[0].y1 == 1 && carpetShape[0].x1 == 16 &&
                carpetShape[0].z1 == 16,
            "carpet collision height");
    require(!faceSturdy(carpet, Direction::Up), "carpet is not sturdy on top");
    const Direction directions[] = {Direction::Down, Direction::Up,
                                    Direction::North, Direction::South,
                                    Direction::West, Direction::East};
    for (auto d : directions) {
      require(faceSturdy(defaultState("smooth_stone"), d),
              "full cube is sturdy on every face");
      require(!faceSturdy(defaultState("air"), d),
              "empty shape is never sturdy");
      require(!faceSturdy(defaultState("honey_block"), d),
              "inset honey is not sturdy on any face");
      require(faceSturdy(carpet, d) == (d == Direction::Down),
              "carpet supports only its bottom face");
      require(faceSturdy(w, p, piston, d) == faceSturdy(piston, d),
              "world and cached shape agree for ordinary blocks");
    }
    require(faceSturdy(piston, Direction::North) == false &&
                faceSturdy(piston, Direction::South) == false &&
                faceSturdy(piston, Direction::East) == false &&
                faceSturdy(piston, Direction::West) == false,
            "extended upward piston side faces are incomplete");
    require(!faceSturdy(w, p, defaultState("moving_piston"), Direction::Up),
            "moving piston without block entity has empty collision");
    auto head = defaultState("piston_head").with("facing", "up");
    require(faceSturdy(head, Direction::Up) &&
                !faceSturdy(head, Direction::Down),
            "multi-box piston head has a sturdy outer face only");

    // Stair corner shapes: inner/outer left/right, plus half mismatch stays straight.
    {
      World sw;
      sw.loadChunk(0, 0);
      const Pos sp{8, 64, 8};
      const auto northBottom =
          defaultState("oak_stairs").with("facing", "north").with("half", "bottom");
      sw.rawSetBlock(sp, northBottom);
      sw.rawSetBlock(sp.relative(Direction::North),
                     defaultState("oak_stairs").with("facing", "west").with("half", "bottom"));
      require(stairUpdateShape(sw, sp, sw.getBlock(sp)).getView("shape") == "outer_left",
              "behind west-facing bottom stair creates outer_left");
      sw.rawSetBlock(sp.relative(Direction::North),
                     defaultState("oak_stairs").with("facing", "east").with("half", "bottom"));
      require(stairUpdateShape(sw, sp, sw.getBlock(sp)).getView("shape") == "outer_right",
              "behind east-facing bottom stair creates outer_right");
      sw.rawSetBlock(sp.relative(Direction::North),
                     defaultState("oak_stairs").with("facing", "west").with("half", "top"));
      require(stairUpdateShape(sw, sp, sw.getBlock(sp)).getView("shape") == "straight",
              "mismatched half ignores behind stair");
      sw.rawSetBlock(sp.relative(Direction::North), airState());
      sw.setBlock(sp.relative(Direction::South),
                  defaultState("oak_stairs").with("facing", "west").with("half", "bottom"));
      require(sw.getBlock(sp).getView("shape") == "inner_left",
              "neighbor setBlock updates stair to inner_left");
      sw.setBlock(sp.relative(Direction::South),
                  defaultState("oak_stairs").with("facing", "east").with("half", "bottom"));
      require(sw.getBlock(sp).getView("shape") == "inner_right",
              "neighbor setBlock updates stair to inner_right");
    }

    // Fence and iron bars / glass pane connection rules.
    {
      World fw;
      fw.loadChunk(0, 0);
      const Pos fp{8, 64, 8};
      fw.rawSetBlock(fp, defaultState("oak_fence"));
      fw.setBlock(fp.relative(Direction::North), defaultState("spruce_fence"));
      fw.setBlock(fp.relative(Direction::East), defaultState("nether_brick_fence"));
      fw.setBlock(fp.relative(Direction::South),
                  defaultState("oak_fence_gate").with("facing", "east"));
      fw.setBlock(fp.relative(Direction::West), defaultState("oak_leaves"));
      const auto f = fw.getBlock(fp);
      require(f.getView("north") == "true", "wooden fence connects to wooden fence");
      require(f.getView("east") == "false",
              "wooden fence does not connect to nether_brick_fence");
      require(f.getView("south") == "true",
              "fence connects to perpendicular fence gate");
      require(f.getView("west") == "false",
              "fence does not connect to leaves exception");

      const Pos gp{4, 64, 4};
      fw.rawSetBlock(gp, defaultState("glass_pane"));
      fw.setBlock(gp.relative(Direction::North), defaultState("iron_bars"));
      fw.setBlock(gp.relative(Direction::East), defaultState("cobblestone_wall"));
      fw.setBlock(gp.relative(Direction::South), defaultState("smooth_stone"));
      fw.setBlock(gp.relative(Direction::West), defaultState("barrier"));
      const auto g = fw.getBlock(gp);
      require(g.getView("north") == "true" && g.getView("east") == "true" &&
                  g.getView("south") == "true" && g.getView("west") == "false",
              "glass pane connects to bars, walls, sturdy blocks, and skips barrier");
      require(fw.getBlock(gp.relative(Direction::East)).getView("west") == "low",
              "cobblestone wall connects to glass pane / bars");
    }

    // 26.1 precomputed isRedstoneConductor & blocksMotion parity checks.
    {
      const auto checkParity = [&](const BlockState &s, bool expectCond,
                                   bool expectMotion, const char *label) {
        require(isRedstoneConductor(s) == stateIsRedstoneConductor(s),
                (std::string(label) + ": isRedstoneConductor must match kStateBasicInfo").c_str());
        require(blocksMotion(s) == stateBlocksMotion(s),
                (std::string(label) + ": blocksMotion must match kStateBasicInfo").c_str());
        require(isRedstoneConductor(s) == expectCond,
                (std::string(label) + ": unexpected isRedstoneConductor").c_str());
        require(blocksMotion(s) == expectMotion,
                (std::string(label) + ": unexpected blocksMotion").c_str());
      };

      // Blocks.java:6772 pistonProperties().isRedstoneConductor(Blocks::never)
      checkParity(Blocks::PISTON.defaultState().with("extended", "false"),
                  false, true, "retracted piston");
      checkParity(Blocks::PISTON.defaultState().with("extended", "true"),
                  false, true, "extended piston");
      checkParity(Blocks::STICKY_PISTON.defaultState().with("extended", "false"),
                  false, true, "retracted sticky piston");
      checkParity(Blocks::STICKY_PISTON.defaultState().with("extended", "true"),
                  false, true, "extended sticky piston");
      checkParity(Blocks::MOVING_PISTON.defaultState(),
                  false, true, "moving piston");
      // FenceGate has forceSolidOn() -> blocksMotion true even when open.
      checkParity(Blocks::OAK_FENCE_GATE.defaultState().with("open", "false"),
                  false, true, "closed fence gate");
      checkParity(Blocks::OAK_FENCE_GATE.defaultState().with("open", "true"),
                  false, true, "open fence gate");
      // Glass, slime, honey, soul sand.
      checkParity(Blocks::GLASS.defaultState(), false, true, "glass");
      checkParity(Blocks::SLIME_BLOCK.defaultState(), true, true, "slime block");
      checkParity(Blocks::HONEY_BLOCK.defaultState(), false, true, "honey block");
      checkParity(Blocks::SOUL_SAND.defaultState(), true, true, "soul sand");
      // Slabs: single non-conductor, double full-block conductor.
      checkParity(Blocks::OAK_SLAB.defaultState().with("type", "bottom"),
                  false, true, "bottom slab");
      checkParity(Blocks::OAK_SLAB.defaultState().with("type", "top"),
                  false, true, "top slab");
      checkParity(Blocks::OAK_SLAB.defaultState().with("type", "double"),
                  true, true, "double slab");
      // BlockBehaviour.java:542: COBWEB has forceSolidOn but blocksMotion == false.
      checkParity(Blocks::COBWEB.defaultState(), false, false, "cobweb");
      require(blockMetadata(Blocks::COBWEB.defaultState()).forceSolid,
              "cobweb retains forceSolid metadata");
      // Snow has forceSolidOff -> blocksMotion == false for all layer counts.
      checkParity(Blocks::SNOW.defaultState().with("layers", "1"),
                  false, false, "snow layer 1");
      checkParity(Blocks::SNOW.defaultState().with("layers", "8"),
                  false, false, "snow layer 8");
    }

    // VoxelShape SBO tests.
    {
      VoxelShape empty;
      require(empty.empty() && empty.size() == 0 && !empty.usesHeap(),
              "empty VoxelShape stays inline");
      empty.reserve(2);
      require(!empty.usesHeap(), "reserve(2) on inline VoxelShape is a no-op");

      VoxelShape one;
      one.push_back({0, 0, 0, 16, 8, 16});
      require(one.size() == 1 && !one.usesHeap(),
              "1-box VoxelShape stays inline");
      require(one.front() == one[0] && one.back() == one[0],
              "1-box front/back match");

      VoxelShape two{{0, 0, 0, 8, 8, 8}, {8, 8, 8, 16, 16, 16}};
      require(two.size() == 2 && !two.usesHeap(),
              "2-box VoxelShape stays inline");
      require(two.front() == (ShapeBox{0, 0, 0, 8, 8, 8}) &&
                  two.back() == (ShapeBox{8, 8, 8, 16, 16, 16}),
              "2-box inline values preserved");

      VoxelShape copyInline = two;
      require(!copyInline.usesHeap() && copyInline == two,
              "inline copy preserves values without heap");
      VoxelShape moveInline = std::move(copyInline);
      require(!moveInline.usesHeap() && moveInline == two,
              "inline move preserves values without heap");

      two.emplace_back(1, 2, 3, 4, 5, 6);
      require(two.size() == 3 && two.usesHeap(),
              "3rd box transitions VoxelShape to heap");
      require(two[0] == (ShapeBox{0, 0, 0, 8, 8, 8}) &&
                  two[1] == (ShapeBox{8, 8, 8, 16, 16, 16}) &&
                  two[2] == (ShapeBox{1, 2, 3, 4, 5, 6}),
              "overflow preserves first two boxes and 3rd box");

      double sumX1 = 0.0;
      for (const ShapeBox &b : two)
        sumX1 += b.x1;
      require(sumX1 == 28.0 && two.cbegin() + 3 == two.cend() &&
                  two.data() == &two[0],
              "VoxelShape iterators and data() work across heap");

      VoxelShape copyHeap = two;
      require(copyHeap.usesHeap() && copyHeap == two,
              "heap copy preserves values");
      VoxelShape assignInline;
      assignInline.push_back({0, 0, 0, 1, 1, 1});
      copyHeap = assignInline;
      require(!copyHeap.usesHeap() && copyHeap == assignInline,
              "assigning inline to heap VoxelShape clears heap");

      copyHeap = two;
      require(copyHeap.usesHeap() && copyHeap == two,
              "assigning heap to inline VoxelShape works");
      copyHeap.clear();
      require(copyHeap.empty() && copyHeap.size() == 0 && !copyHeap.usesHeap(),
              "clear() resets heap VoxelShape back to inline");

      VoxelShape large;
      for (int i = 0; i < 300; ++i)
        large.emplace_back(0, 0, 0, static_cast<double>(i + 1), 16, 16);
      require(large.usesHeap() && large.size() == 300 &&
                  large.back().x1 == 300.0,
              "VoxelShape supports >254 boxes via kOverflowCount");
    }

    // World::isLoaded(pos, outChunk) and World::getBlockInChunk tests.
    {
      World cw;
      cw.loadChunk(0, 0);
      cw.rawSetBlock({3, 64, 5}, defaultState("smooth_stone"));
      cw.rawSetBlock({3, 65, 5}, defaultState("oak_slab").with("type", "top"));

      const WorldChunk *cChunk = nullptr;
      WorldChunk *mChunk = nullptr;
      require(cw.isLoaded({3, 64, 5}, cChunk) && cChunk != nullptr,
              "const isLoaded returns true and chunk for loaded in-bounds pos");
      require(cw.isLoaded({3, 64, 5}, mChunk) && mChunk == cChunk,
              "mutable isLoaded returns true and matching chunk");

      require(cChunk->getBlock({3, 64, 5}) == cw.getBlock({3, 64, 5}),
              "chunk->getBlock matches World::getBlock for stone");
      require(cChunk->getBlock({3, 65, 5}) == cw.getBlock({3, 65, 5}),
              "chunk->getBlock matches World::getBlock for slab");
      require(cChunk->getBlock({3, 128, 5}) == cw.getBlock({3, 128, 5}) &&
                  cChunk->getBlock({3, 128, 5}).isAir(),
              "chunk->getBlock matches World::getBlock for air section");
      require(cChunk->getBlock({3, cw.minY() - 1, 5}).isAir() &&
                  cChunk->getBlock({3, cw.maxY(), 5}).isAir(),
              "chunk->getBlock returns air out of Y bounds");

      const WorldChunk *missingConst = cChunk;
      WorldChunk *missingMut = mChunk;
      require(!cw.isLoaded({32, 64, 5}, missingConst) && missingConst == nullptr,
              "const isLoaded resets outChunk to nullptr for unloaded chunk");
      require(!cw.isLoaded({32, 64, 5}, missingMut) && missingMut == nullptr,
              "mutable isLoaded resets outChunk to nullptr for unloaded chunk");
      require(!cw.isLoaded({3, cw.minY() - 1, 5}, cChunk) && cChunk == nullptr,
              "isLoaded resets outChunk to nullptr when Y < minY");
      require(!cw.isLoaded({3, cw.maxY(), 5}, mChunk) && mChunk == nullptr,
              "isLoaded resets outChunk to nullptr when Y >= maxY");
    }

    // World::findSupportingBlock tightened bounds tests.
    {
      World sw;
      for (int cx = -1; cx <= 1; ++cx)
        for (int cz = -1; cz <= 1; ++cz)
          sw.loadChunk(cx, cz);

      auto testEntity = std::make_shared<ItemEntity>(sw, Vec3{4.5, 65.0, 4.5},
                                                     itemStack("stone", 1));
      auto boxAt = [](double x, double y, double z, double halfW = 0.3) {
        return Aabb{x - halfW, y - 1.0e-6, z - halfW,
                    x + halfW, y,          z + halfW};
      };

      // 1. Standing on full cube.
      sw.rawSetBlock({4, 64, 4}, defaultState("smooth_stone"));
      testEntity->setPos({4.5, 65.0, 4.5});
      require(sw.findSupportingBlock(*testEntity, boxAt(4.5, 65.0, 4.5)) ==
                  std::optional<Pos>{Pos{4, 64, 4}},
              "findSupportingBlock finds full cube directly below");

      // 2. Standing on edge of a slab.
      sw.rawSetBlock({4, 64, 4}, airState());
      sw.rawSetBlock({4, 64, 4}, defaultState("oak_slab").with("type", "bottom"));
      testEntity->setPos({3.8, 64.5, 4.5});
      require(sw.findSupportingBlock(*testEntity, boxAt(3.8, 64.5, 4.5)) ==
                  std::optional<Pos>{Pos{4, 64, 4}},
              "findSupportingBlock finds bottom slab when standing on its edge");

      // 3. Standing on fence / wall (1.5-block tall collision at y - 1).
      sw.rawSetBlock({4, 64, 4}, airState());
      sw.rawSetBlock({4, 63, 4}, defaultState("oak_fence"));
      testEntity->setPos({4.5, 64.5, 4.5});
      require(sw.findSupportingBlock(*testEntity, boxAt(4.5, 64.5, 4.5)) ==
                  std::optional<Pos>{Pos{4, 63, 4}},
              "findSupportingBlock finds fence at y - 1 via 1.5-block collision");

      // 4. Standing on minY_ bedrock (y0 < minY_ must still inspect y == minY_).
      sw.rawSetBlock({4, sw.minY(), 4}, defaultState("bedrock"));
      testEntity->setPos({4.5, static_cast<double>(sw.minY() + 1), 4.5});
      require(sw.findSupportingBlock(
                  *testEntity,
                  boxAt(4.5, static_cast<double>(sw.minY() + 1), 4.5)) ==
                  std::optional<Pos>{Pos{4, sw.minY(), 4}},
              "findSupportingBlock finds block at minY_ even when y0 < minY_");

      // 5. Standing on moving piston.
      sw.rawSetBlock({6, 64, 6}, defaultState("moving_piston"));
      auto pistonBe = std::make_shared<PistonMovingBlockEntity>();
      pistonBe->pos = {6, 64, 6};
      pistonBe->movedState = defaultState("smooth_stone");
      pistonBe->direction = Direction::Up;
      pistonBe->extending = true;
      pistonBe->source = false;
      pistonBe->progress = 0.5f;
      pistonBe->progressO = 0.5f;
      sw.setPistonEntity({6, 64, 6}, pistonBe);
      testEntity->setPos({6.5, 64.5, 6.5});
      require(sw.findSupportingBlock(*testEntity, boxAt(6.5, 64.5, 6.5)) ==
                  std::optional<Pos>{Pos{6, 64, 6}},
              "findSupportingBlock finds moving piston at current progress");
    }

    // S3A-R-P1-2: Mud and Soul Sand have 14px collision height but full-cube
    // block support shape, so rails and redstone dust survive on top of them.
    {
      for (const Block *block : {&Blocks::MUD, &Blocks::SOUL_SAND}) {
        const BlockState state = block->defaultState();
        const VoxelShape &col = collisionShape(state);
        require(col.size() == 1 && col[0].y1 == 14.0,
                "S3A-R-P1-2: mud/soul_sand retain 14px collision shape");
        for (SupportType st :
             {SupportType::Full, SupportType::Center, SupportType::Rigid}) {
          require(faceSturdy(state, Direction::Up, st),
                  "S3A-R-P1-2: mud/soul_sand static faceSturdy is true");
          require(faceSturdy(w, {2, 63, 2}, state, Direction::Up, st),
                  "S3A-R-P1-2: mud/soul_sand world faceSturdy is true");
          require(faceSturdy(w, {2, 63, 2}, state, Direction::Up,
                             CollisionContext::empty(), st),
                  "S3A-R-P1-2: mud/soul_sand context faceSturdy is true");
        }
        w.rawSetBlock({2, 63, 2}, state);
        require(railCanSurvive(w, {2, 64, 2}, Blocks::RAIL.defaultState()),
                "S3A-R-P1-2: rail survives on mud/soul_sand");
        require(redstoneWireCanSurvive(w, {2, 64, 2}),
                "S3A-R-P1-2: redstone wire survives on mud/soul_sand");
        require(diodeCanSurvive(w, {2, 64, 2}),
                "S3A-R-P1-2: diode survives on mud/soul_sand");
      }
    }

    // S5D-P0-14: ShulkerBoxBlock.getBlockSupportShape uses full cube when closed
    // and SHAPES_OPEN_SUPPORT.get(facing.getOpposite()) (1px plate) when open.
    {
      const Pos sp{3, 64, 3};
      const BlockState upShulker =
          Blocks::SHULKER_BOX.defaultState().with("facing", "up");
      w.setBlock(sp, upShulker, 0);
      auto be = w.getBlockEntity<ShulkerBoxBlockEntity>(sp);
      require(be != nullptr && be->isClosed(),
              "S5D-P0-14: shulker box starts closed");

      const std::array<Direction, 6> allDirs{
          Direction::Down,  Direction::Up,   Direction::North,
          Direction::South, Direction::West, Direction::East};
      for (Direction d : allDirs) {
        for (SupportType st :
             {SupportType::Full, SupportType::Center, SupportType::Rigid}) {
          require(faceSturdy(w, sp, upShulker, d, st),
                  "S5D-P0-14: closed shulker box is sturdy on all faces");
          require(faceSturdy(w, sp, upShulker, d, CollisionContext::empty(), st),
                  "S5D-P0-14: closed shulker box (context) is sturdy on all faces");
        }
      }

      // Open shulker facing Up -> only opposite face (Down) is sturdy.
      be->animationStatus = ShulkerAnimationStatus::Opened;
      be->progress = 1.0f;
      be->progressOld = 1.0f;
      for (Direction d : allDirs) {
        const bool expected = (d == Direction::Down);
        for (SupportType st :
             {SupportType::Full, SupportType::Center, SupportType::Rigid}) {
          require(faceSturdy(w, sp, upShulker, d, st) == expected,
                  "S5D-P0-14: open Up shulker sturdy only on Down face");
          require(faceSturdy(w, sp, upShulker, d, CollisionContext::empty(), st) ==
                      expected,
                  "S5D-P0-14: open Up shulker (context) sturdy only on Down face");
        }
      }

      // Open shulker facing North -> only opposite face (South) is sturdy.
      const BlockState northShulker =
          Blocks::SHULKER_BOX.defaultState().with("facing", "north");
      w.rawSetBlock(sp, northShulker);
      for (Direction d : allDirs) {
        const bool expected = (d == Direction::South);
        for (SupportType st :
             {SupportType::Full, SupportType::Center, SupportType::Rigid}) {
          require(faceSturdy(w, sp, northShulker, d, st) == expected,
                  "S5D-P0-14: open North shulker sturdy only on South face");
        }
      }
    }
    std::cout << "shape tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
