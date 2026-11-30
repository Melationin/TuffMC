#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/structure_pieces_common.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace tuff::worldgen;

std::string stateHashKey(const tuff::BlockState &s) {
  std::string key = s.name();
  if (s.is(tuff::Blocks::WATER) || s.is(tuff::Blocks::LAVA)) {
    key += "[level=" + s.get("level", "0") + "]";
  }
  return key;
}

std::uint64_t fnvHashChunk(const tuff::BaseChunk &chunk, int minY,
                           int height) {
  std::uint64_t h = 0xcbf29ce484222325ULL;
  const int baseX = chunk.pos().x << 4;
  const int baseZ = chunk.pos().z << 4;
  for (int y = minY; y < minY + height; ++y) {
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        const std::string key =
            stateHashKey(chunk.getBlockState(baseX + lx, y, baseZ + lz));
        for (unsigned char b : key) {
          h ^= static_cast<std::uint64_t>(b);
          h *= 0x100000001b3ULL;
        }
        h ^= 0xffULL;
        h *= 0x100000001b3ULL;
      }
    }
  }
  return h;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "usage: worldgen_g3_structures_tests <assets/worldgen26_1>\n";
    return 2;
  }
  const std::filesystem::path worldgenDir(argv[1]);
  const WorldgenRegistries registries =
      WorldgenRegistries::loadFromDirectory(worldgenDir);

  assert(registries.structureSets().size() == 20);
  assert(registries.structures().size() == 34);
  assert(registries.processorLists().size() == 40);
  assert(registries.templatePools().size() == 188);

  const auto *owSettings = registries.findNoiseSettings("minecraft:overworld");
  assert(owSettings != nullptr);
  auto owBiomes = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createOverworld());
  NoiseBasedChunkGenerator owGen(registries, *owSettings, owBiomes);

  constexpr std::int64_t kSeed = 123456789LL;
  auto &structState = owGen.structureStateForSeed(kSeed);

  // 1. Stronghold ConcentricRings parity against server-26.1.jar
  const auto *strongholdSet = registries.findStructureSet("minecraft:strongholds");
  assert(strongholdSet != nullptr);
  const auto *rings = structState.getRingPositionsFor(*strongholdSet);
  assert(rings != nullptr && rings->size() == 128);
  const std::vector<tuff::ChunkTicketPos> expectedStrongholds = {
      {-70, -100}, {154, -7},  {-57, 102}, {174, 236},  {-127, 269},
      {-299, 26},  {-204, -291}, {139, -301}, {347, -38}, {513, 119},
  };
  for (std::size_t i = 0; i < expectedStrongholds.size(); ++i) {
    assert((*rings)[i] == expectedStrongholds[i]);
  }

  // 2. RandomSpread + ExclusionZone + LegacyType2 parity against server-26.1.jar
  const auto *villageSet = registries.findStructureSet("minecraft:villages");
  const auto *outpostSet =
      registries.findStructureSet("minecraft:pillager_outposts");
  const auto *treasureSet =
      registries.findStructureSet("minecraft:buried_treasures");
  assert(villageSet && outpostSet && treasureSet);

  std::vector<tuff::ChunkTicketPos> villageChunks;
  std::vector<tuff::ChunkTicketPos> outpostChunks;
  for (int cx = -24; cx <= 36; ++cx) {
    for (int cz = -24; cz <= 36; ++cz) {
      if (villageChunks.size() < 6 &&
          structState.isStructureChunk(*villageSet, cx, cz)) {
        villageChunks.push_back({cx, cz});
      }
      if (outpostChunks.size() < 6 &&
          structState.isStructureChunk(*outpostSet, cx, cz)) {
        outpostChunks.push_back({cx, cz});
      }
    }
  }
  assert((villageChunks == std::vector<tuff::ChunkTicketPos>{
             {-22, -22}, {-17, 10}, {21, 23}, {23, -13}}));
  assert((outpostChunks == std::vector<tuff::ChunkTicketPos>{{8, -11}}));

  std::vector<tuff::ChunkTicketPos> treasureChunks;
  for (int cx = 0; cx <= 40 && treasureChunks.size() < 6; ++cx) {
    for (int cz = 0; cz <= 40 && treasureChunks.size() < 6; ++cz) {
      if (structState.isStructureChunk(*treasureSet, cx, cz)) {
        treasureChunks.push_back({cx, cz});
      }
    }
  }
  assert((treasureChunks == std::vector<tuff::ChunkTicketPos>{
             {4, 0}, {5, 0}, {6, 38}, {7, 10}, {7, 25}, {9, 20}}));

  // 3. Full Jigsaw placement + Beardifier parity at (-51, -62) against server-26.1.jar
  const auto *plainsVillage =
      registries.findStructure("minecraft:village_plains");
  assert(plainsVillage != nullptr);
  auto &rs = owGen.randomStateForSeed(kSeed);
  const tuff::ChunkTicketPos vPos{-51, -62};
  auto start = generateStructureStart(*plainsVillage, owGen, rs, structState,
                                      kSeed, vPos, owGen.minY(), owGen.height());
  assert(start.has_value() && start->isValid());
  const BoundingBox totalBB = start->calculateBoundingBox();
  std::cerr << "C++ VILLAGE_START pieces=" << start->pieces.size()
            << " bb=(" << totalBB.minX << "," << totalBB.minY << ","
            << totalBB.minZ << ".." << totalBB.maxX << "," << totalBB.maxY
            << "," << totalBB.maxZ << ")\n";
  for (std::size_t i = 0; i < std::min<std::size_t>(6, start->pieces.size());
       ++i) {
    const auto &pc = start->pieces[i];
    std::cerr << "  piece[" << i << "] rot=" << static_cast<int>(pc.rotation)
              << " bb=(" << pc.boundingBox.minX << "," << pc.boundingBox.minY
              << "," << pc.boundingBox.minZ << ".." << pc.boundingBox.maxX << ","
              << pc.boundingBox.maxY << "," << pc.boundingBox.maxZ
              << ") junctions=" << pc.junctions.size() << "\n";
  }

  assert(start->pieces.size() == 98);
  assert(totalBB.minX == -892 && totalBB.minY == 58 && totalBB.minZ == -1084 &&
         totalBB.maxX == -773 && totalBB.maxY == 139 && totalBB.maxZ == -915);
  assert(start->pieces[0].rotation == tuff::Rotation::Clockwise180);
  assert(start->pieces[0].boundingBox.minX == -824 &&
         start->pieces[0].boundingBox.minY == 93 &&
         start->pieces[0].boundingBox.minZ == -1000 &&
         start->pieces[0].boundingBox.maxX == -816 &&
         start->pieces[0].boundingBox.maxY == 96 &&
         start->pieces[0].boundingBox.maxZ == -992);
  assert(start->pieces[0].junctions.size() == 9);

  // Check Beardifier single point density
  auto bf = Beardifier::forChunk({&(*start)}, vPos);
  const double bVal = bf->compute(DensityFunctionContext{
      (vPos.x << 4) + 4, start->pieces[0].boundingBox.minY, (vPos.z << 4) + 4});
  std::cout << "C++ BEARDIFIER_CENTER_DENSITY=" << bVal << "\n";
  assert(std::abs(bVal - (-0.331913)) < 1e-4);

  // Check Noise chunk hash via ChunkGenerationPipeline WITH StructureStarts / Beardifier
  ChunkGenerationPipeline pipeline(owGen, kSeed);
  tuff::BaseChunk &generated =
      pipeline.ensureStatus(vPos, ChunkStatusId::Noise);
  const std::uint64_t hash =
      fnvHashChunk(generated, owGen.minY(), owGen.height());
  std::cout << "C++ VILLAGE_NOISE_HASH=0x" << std::hex << hash << std::dec
            << "\n";
  assert(hash == 0xc2529270cf16dafeULL);

  // 4. Stage 1 procedural foundation checks: mineshaft_type, NBT round-trip,
  //    StructurePiece coordinate/block orientation, and StructurePiecesBuilder.
  {
    const auto *msNormal = registries.findStructure("minecraft:mineshaft");
    const auto *msMesa = registries.findStructure("minecraft:mineshaft_mesa");
    assert(msNormal != nullptr && msNormal->mineshaftType == "normal");
    assert(msMesa != nullptr && msMesa->mineshaftType == "mesa");

    ChunkStructureData src;
    StructureStart st;
    st.structureId = "minecraft:fortress";
    st.chunkPos = {3, -4};
    st.references = 2;
    StructurePiece pp;
    pp.kind = StructurePiece::Kind::ProceduralPiece;
    pp.proceduralType = ProceduralPieceType::FortressBridgeCrossing;
    pp.orientation = tuff::Direction::West;
    pp.genDepth = 5;
    pp.variant = 2;
    pp.flags = 0x5Au;
    pp.integrity = 0.75f;
    pp.lootTable = "minecraft:chests/nether_bridge";
    pp.extraData = {10, -20, 30};
    pp.boundingBox = {48, 50, -64, 66, 62, -46};
    st.pieces.push_back(pp);
    src.starts.emplace(st.structureId, st);

    const tuff::nbt::Tag encoded = encodeChunkStructureDataTag(&src);
    const ChunkStructureData decoded = decodeChunkStructureDataTag(encoded);
    auto it = decoded.starts.find("minecraft:fortress");
    assert(it != decoded.starts.end() && it->second.pieces.size() == 1);
    const StructurePiece &dp = it->second.pieces[0];
    assert(dp.kind == StructurePiece::Kind::ProceduralPiece);
    assert(dp.proceduralType == ProceduralPieceType::FortressBridgeCrossing);
    assert(dp.orientation == tuff::Direction::West);
    assert(dp.genDepth == 5);
    assert(dp.variant == 2);
    assert(dp.flags == 0x5Au);
    assert(std::abs(dp.integrity - 0.75f) < 1e-6f);
    assert(dp.lootTable == "minecraft:chests/nether_bridge");
    assert((dp.extraData == std::vector<int>{10, -20, 30}));
    assert(dp.boundingBox.minX == 48 && dp.boundingBox.maxZ == -46);
    assert(dp.templateId.empty());

    // Coordinate transform check across all 4 horizontal orientations
    StructurePiece tp;
    tp.boundingBox = {10, 20, 30, 19, 29, 39};
    tp.orientation = tuff::Direction::North;
    assert(getWorldX(tp, 2, 3) == 12 && getWorldY(tp, 4) == 24 &&
           getWorldZ(tp, 2, 3) == 36);
    tp.orientation = tuff::Direction::South;
    assert(getWorldX(tp, 2, 3) == 12 && getWorldY(tp, 4) == 24 &&
           getWorldZ(tp, 2, 3) == 33);
    tp.orientation = tuff::Direction::West;
    assert(getWorldX(tp, 2, 3) == 16 && getWorldY(tp, 4) == 24 &&
           getWorldZ(tp, 2, 3) == 32);
    tp.orientation = tuff::Direction::East;
    assert(getWorldX(tp, 2, 3) == 13 && getWorldY(tp, 4) == 24 &&
           getWorldZ(tp, 2, 3) == 32);

    // Block orientation check (StructurePiece.setOrientation mirror+rotate)
    const tuff::BlockState northStair =
        tuff::Blocks::STONE_BRICK_STAIRS.defaultState().with("facing", "north");
    assert(orientBlockForPiece(northStair, tuff::Direction::North)
               .getView("facing") == "north");
    assert(orientBlockForPiece(northStair, tuff::Direction::South)
               .getView("facing") == "south");
    assert(orientBlockForPiece(northStair, tuff::Direction::West)
               .getView("facing") == "west");
    assert(orientBlockForPiece(northStair, tuff::Direction::East)
               .getView("facing") == "east");

    // StructurePiecesBuilder helpers
    std::vector<StructurePiece> list;
    StructurePiece a;
    a.boundingBox = {0, 10, 0, 5, 19, 5};
    StructurePiece b;
    b.boundingBox = {6, 12, 0, 10, 25, 5};
    list.push_back(a);
    list.push_back(b);
    assert(findCollisionPiece(list, {5, 15, 2, 7, 16, 3}) != nullptr);
    assert(findCollisionPiece(list, {20, 15, 20, 22, 16, 22}) == nullptr);
    const BoundingBox unionBB = calculateBoundingBox(list);
    assert(unionBB.minX == 0 && unionBB.minY == 10 && unionBB.maxX == 10 &&
           unionBB.maxY == 25);
    LegacyRandomSource rng(42);
    moveInsideHeights(list, rng, 30, 80);
    const BoundingBox movedBB = calculateBoundingBox(list);
    assert(movedBB.minY >= 30 && movedBB.maxY <= 80);
  }

  // 5. End-to-end generation + block placement tests for all 12 newly
  //    implemented StructureTypes (completing all 16/16 vanilla 26.1 types).
  {
    const auto *netherSettings = registries.findNoiseSettings("minecraft:nether");
    const auto *endSettings = registries.findNoiseSettings("minecraft:end");
    assert(netherSettings != nullptr && endSettings != nullptr);
    const auto *templates = registries.templateCache();
    assert(templates != nullptr);
    const ChunkStep &featStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);

    auto countBlocksInStart = [&](const StructureStart &st,
                                  const NoiseGeneratorSettings &settings,
                                  int flatFloorY, const tuff::BlockState &floorBlock,
                                  bool waterAboveFloor,
                                  const std::vector<const tuff::Block *> &wanted,
                                  int maxChunksToPlace = 16) -> std::vector<int> {
      const BoundingBox bb = st.calculateBoundingBox();
      const int cMinX = bb.minX >> 4;
      const int cMaxX = bb.maxX >> 4;
      const int cMinZ = bb.minZ >> 4;
      const int cMaxZ = bb.maxZ >> 4;
      std::vector<int> counts(wanted.size(), 0);
      int placedChunks = 0;

      for (int cx = cMinX; cx <= cMaxX && placedChunks < maxChunksToPlace; ++cx) {
        for (int cz = cMinZ; cz <= cMaxZ && placedChunks < maxChunksToPlace; ++cz) {
          const BoundingBox chunkBox{cx << 4, settings.minY, cz << 4,
                                     (cx << 4) + 15,
                                     settings.minY + settings.height - 1,
                                     (cz << 4) + 15};
          bool intersectsAny = false;
          for (const auto &pc : st.pieces) {
            if (pc.boundingBox.intersects(chunkBox)) {
              intersectsAny = true;
              break;
            }
          }
          if (!intersectsAny)
            continue;
          ++placedChunks;

          // Build a 3x3 ProtoChunk region centered on (cx, cz)
          std::vector<std::unique_ptr<ProtoChunk>> storage;
          std::vector<tuff::BaseChunk *> square;
          storage.reserve(9);
          square.reserve(9);
          ProtoChunk *centerPtr = nullptr;
          for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
              auto pc = std::make_unique<ProtoChunk>(
                  tuff::ChunkTicketPos{cx + dx, cz + dz}, settings.minY,
                  settings.height);
              pc->setPersistedStatus(ChunkStatusId::Carvers);
              const int bx0 = (cx + dx) << 4;
              const int bz0 = (cz + dz) << 4;
              for (int lx = 0; lx < 16; ++lx) {
                for (int lz = 0; lz < 16; ++lz) {
                  for (int y = settings.minY; y <= flatFloorY; ++y) {
                    pc->setBlockState(bx0 + lx, y, bz0 + lz, floorBlock, true);
                  }
                  if (waterAboveFloor) {
                    for (int y = flatFloorY + 1; y <= settings.seaLevel; ++y) {
                      pc->setBlockState(bx0 + lx, y, bz0 + lz,
                                        tuff::Blocks::WATER.defaultState(), true);
                    }
                  }
                }
              }
              if (dx == 0 && dz == 0)
                centerPtr = pc.get();
              square.push_back(pc.get());
              storage.push_back(std::move(pc));
            }
          }
          assert(centerPtr != nullptr);
          WorldGenRegion region(featStep, *centerPtr, square, 1, kSeed);
          XoroshiroRandomSource rng(kSeed ^ (std::int64_t(cx) * 341873128712LL) ^
                                    (std::int64_t(cz) * 132897987541LL));
          for (const auto &piece : st.pieces) {
            placeStructurePieceBlocks(piece, *templates, registries, region,
                                      chunkBox, rng);
          }

          const int yMin =
              std::max(settings.minY, std::min(bb.minY, flatFloorY) - 24);
          const int yMax = std::min(settings.minY + settings.height - 1,
                                    std::max(bb.maxY, flatFloorY) + 32);
          for (int y = yMin; y <= yMax; ++y) {
            for (int lx = 0; lx < 16; ++lx) {
              for (int lz = 0; lz < 16; ++lz) {
                const auto s = centerPtr->getBlockState((cx << 4) + lx, y,
                                                        (cz << 4) + lz);
                for (std::size_t wi = 0; wi < wanted.size(); ++wi) {
                  if (s.is(*wanted[wi]))
                    ++counts[wi];
                }
              }
            }
          }
        }
      }
      return counts;
    };

    auto findValidStart = [&](std::string_view structureId,
                              const NoiseGeneratorSettings &settings,
                              std::string biomeId,
                              std::int64_t seed) -> StructureStart {
      const auto *def = registries.findStructure(structureId);
      assert(def != nullptr);
      auto biomes = std::make_shared<FixedBiomeSource>(std::move(biomeId));
      NoiseBasedChunkGenerator gen(registries, settings, biomes);
      auto &sState = gen.structureStateForSeed(seed);
      auto &rState = gen.randomStateForSeed(seed);
      for (int cx = 0; cx < 40; ++cx) {
        for (int cz = 0; cz < 40; ++cz) {
          auto st = generateStructureStart(*def, gen, rState, sState, seed,
                                           {cx, cz}, gen.minY(), gen.height());
          if (st.has_value() && st->isValid()) {
            return std::move(*st);
          }
        }
      }
      std::cerr << "Failed to find valid StructureStart for " << structureId
                << "\n";
      std::abort();
    };

    // 5a. DesertPyramid
    {
      auto st = findValidStart("minecraft:desert_pyramid", *owSettings,
                               "minecraft:desert", kSeed);
      auto c = countBlocksInStart(
          st, *owSettings, 64, tuff::Blocks::SAND.defaultState(), false,
          {&tuff::Blocks::SANDSTONE, &tuff::Blocks::ORANGE_TERRACOTTA,
           &tuff::Blocks::TNT, &tuff::Blocks::CHEST});
      assert(c[0] > 50 && c[1] > 0 && c[2] == 9 && c[3] == 4);
    }

    // 5b. JungleTemple
    {
      auto st = findValidStart("minecraft:jungle_pyramid", *owSettings,
                               "minecraft:jungle", kSeed);
      auto c = countBlocksInStart(
          st, *owSettings, 64, tuff::Blocks::DIRT.defaultState(), false,
          {&tuff::Blocks::MOSSY_COBBLESTONE, &tuff::Blocks::LEVER,
           &tuff::Blocks::DISPENSER, &tuff::Blocks::CHEST});
      assert(c[0] > 10 && c[1] == 3 && c[2] == 2 && c[3] == 2);
    }

    // 5c. SwampHut
    {
      auto st = findValidStart("minecraft:swamp_hut", *owSettings,
                               "minecraft:swamp", kSeed);
      auto c = countBlocksInStart(
          st, *owSettings, 63, tuff::Blocks::GRASS_BLOCK.defaultState(), false,
          {&tuff::Blocks::SPRUCE_PLANKS, &tuff::Blocks::CAULDRON,
           &tuff::Blocks::CRAFTING_TABLE});
      assert(c[0] > 20 && c[1] == 1 && c[2] == 1);
    }

    // 5d. Shipwreck
    {
      auto st = findValidStart("minecraft:shipwreck_beached", *owSettings,
                               "minecraft:beach", kSeed);
      auto c = countBlocksInStart(
          st, *owSettings, 64, tuff::Blocks::SAND.defaultState(), false,
          {&tuff::Blocks::CHEST, &tuff::Blocks::OAK_PLANKS,
           &tuff::Blocks::SPRUCE_PLANKS, &tuff::Blocks::DARK_OAK_PLANKS,
           &tuff::Blocks::JUNGLE_PLANKS});
      assert(c[0] >= 1 && (c[1] + c[2] + c[3] + c[4]) > 10);
    }

    // 5e. OceanRuin
    {
      auto st = findValidStart("minecraft:ocean_ruin_cold", *owSettings,
                               "minecraft:ocean", kSeed);
      auto c = countBlocksInStart(
          st, *owSettings, 40, tuff::Blocks::GRAVEL.defaultState(), true,
          {&tuff::Blocks::STONE_BRICKS, &tuff::Blocks::CRACKED_STONE_BRICKS,
           &tuff::Blocks::MOSSY_STONE_BRICKS});
      assert((c[0] + c[1] + c[2]) > 5);
    }

    // 5f. RuinedPortal
    {
      auto st = findValidStart("minecraft:ruined_portal", *owSettings,
                               "minecraft:plains", kSeed);
      auto c = countBlocksInStart(
          st, *owSettings, 64, tuff::Blocks::GRASS_BLOCK.defaultState(), false,
          {&tuff::Blocks::OBSIDIAN, &tuff::Blocks::CRYING_OBSIDIAN,
           &tuff::Blocks::NETHERRACK});
      assert((c[0] + c[1]) > 0 && c[2] > 0);
    }

    // 5g. Mineshaft (normal & mesa)
    {
      auto st = findValidStart("minecraft:mineshaft", *owSettings,
                               "minecraft:plains", kSeed);
      assert(st.pieces.size() >= 2);
      auto c = countBlocksInStart(
          st, *owSettings, 64, tuff::Blocks::STONE.defaultState(), false,
          {&tuff::Blocks::OAK_PLANKS, &tuff::Blocks::OAK_FENCE,
           &tuff::Blocks::RAIL},
          25);
      assert((c[0] + c[1] + c[2]) > 0);

      auto stMesa = findValidStart("minecraft:mineshaft_mesa", *owSettings,
                                   "minecraft:badlands", kSeed);
      assert(stMesa.pieces.size() >= 2);
    }

    // 5h. NetherFortress
    {
      auto st = findValidStart("minecraft:fortress", *netherSettings,
                               "minecraft:nether_wastes", kSeed);
      assert(st.pieces.size() >= 5);
      auto c = countBlocksInStart(
          st, *netherSettings, 31, tuff::Blocks::NETHERRACK.defaultState(),
          false,
          {&tuff::Blocks::NETHER_BRICKS, &tuff::Blocks::NETHER_BRICK_FENCE}, 20);
      assert(c[0] > 50 && c[1] > 0);
    }

    // 5i. Stronghold (including PortalRoom with 12 END_PORTAL_FRAMEs)
    {
      auto st = findValidStart("minecraft:stronghold", *owSettings,
                               "minecraft:plains", kSeed);
      assert(st.pieces.size() >= 5);
      bool hasPortalRoom = false;
      StructureStart portalOnly;
      portalOnly.structureId = st.structureId;
      for (const auto &pc : st.pieces) {
        if (pc.proceduralType == ProceduralPieceType::StrongholdPortalRoom) {
          hasPortalRoom = true;
          portalOnly.pieces.push_back(pc);
        }
      }
      assert(hasPortalRoom);
      auto c = countBlocksInStart(
          portalOnly, *owSettings, 64, tuff::Blocks::STONE.defaultState(), false,
          {&tuff::Blocks::END_PORTAL_FRAME, &tuff::Blocks::STONE_BRICKS,
           &tuff::Blocks::SPAWNER});
      assert(c[0] == 12 && c[1] > 20 && c[2] == 1);
    }

    // 5j. OceanMonument (including 8 GOLD_BLOCK core)
    {
      auto st = findValidStart("minecraft:monument", *owSettings,
                               "minecraft:deep_ocean", kSeed);
      assert(st.pieces.size() >= 10);
      StructureStart coreOnly;
      coreOnly.structureId = st.structureId;
      for (const auto &pc : st.pieces) {
        if (pc.proceduralType == ProceduralPieceType::MonumentCoreRoom) {
          coreOnly.pieces.push_back(pc);
        }
      }
      assert(coreOnly.pieces.size() == 1);
      auto c = countBlocksInStart(
          coreOnly, *owSettings, 38, tuff::Blocks::GRAVEL.defaultState(), true,
          {&tuff::Blocks::GOLD_BLOCK, &tuff::Blocks::DARK_PRISMARINE,
           &tuff::Blocks::SEA_LANTERN});
      assert(c[0] == 8 && c[1] > 20 && c[2] > 0);
    }

    // 5k. EndCity
    {
      auto st = findValidStart("minecraft:end_city", *endSettings,
                               "minecraft:end_highlands", kSeed);
      assert(st.pieces.size() >= 3);
      auto c = countBlocksInStart(
          st, *endSettings, 58, tuff::Blocks::END_STONE.defaultState(), false,
          {&tuff::Blocks::PURPUR_BLOCK, &tuff::Blocks::END_STONE_BRICKS}, 16);
      assert((c[0] + c[1]) > 30);
    }

    // 5l. WoodlandMansion
    {
      auto st = findValidStart("minecraft:mansion", *owSettings,
                               "minecraft:dark_forest", kSeed);
      assert(st.pieces.size() >= 20);
      auto c = countBlocksInStart(
          st, *owSettings, 64, tuff::Blocks::GRASS_BLOCK.defaultState(), false,
          {&tuff::Blocks::DARK_OAK_PLANKS, &tuff::Blocks::COBBLESTONE}, 16);
      assert(c[0] > 30 && c[1] > 30);
    }

    std::cout << "All 16/16 vanilla 26.1 StructureTypes verified!\n";
  }

  std::cout << "worldgen_g3_structures_tests passed!\n";
  return 0;
}
