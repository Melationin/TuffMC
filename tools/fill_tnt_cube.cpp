// Fills a solid TNT cube into an existing TuffMC world (ticketed-world format).
// Usage: tuff_fill_tnt <worldDir> <x0> <y0> <z0> <size> [cx0 cz0 cx1 cz1]
#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/server_worlds.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace tuff;

int number(const char *text) {
  std::string_view s(text);
  int n{};
  auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), n);
  if (error != std::errc{} || end != s.data() + s.size())
    throw std::runtime_error("invalid integer: " + std::string(s));
  return n;
}

// ? create_test_world ??????? + ???????????? 6 ????
void loadChunks(ServerWorldSet &worldSet, DimensionLevel &level,
                const std::vector<ChunkTicketPos> &chunks) {
  for (const ChunkTicketPos &cp : chunks)
    (void)level.chunkManager->setForced(cp, true);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (std::chrono::steady_clock::now() < deadline) {
    worldSet.pumpAll();
    bool ready = true;
    for (const ChunkTicketPos &cp : chunks) {
      if (!level.world->isChunkLoaded(cp.x, cp.z) || !level.chunkManager->isManaged(cp)) {
        ready = false;
        break;
      }
    }
    if (ready)
      return;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  throw std::runtime_error("timed out loading chunks");
}
} // namespace

int main(int argc, char **argv) {
  try {
    if (argc < 6) {
      std::cerr << "usage: tuff_fill_tnt <worldDir> <x0> <y0> <z0> <size> [cx0 cz0 cx1 cz1]\n";
      return 1;
    }
    const std::filesystem::path worldDir = argv[1];
    const int x0 = number(argv[2]), y0 = number(argv[3]), z0 = number(argv[4]);
    const int size = number(argv[5]);
    // ?????? [cx0,cz0]-[cx1,cz1] ???????????? world ? tickets?
    int fcx0 = 0, fcz0 = 0, fcx1 = -1, fcz1 = -1;
    if (argc >= 10) {
      fcx0 = number(argv[6]); fcz0 = number(argv[7]);
      fcx1 = number(argv[8]); fcz1 = number(argv[9]);
    }

    ServerWorldOptions opts;
    opts.withChunkManagers = true;
    opts.viewDistance = 10;
    opts.simulationDistance = 10;
    opts.saveOnlyOnUnload = false;

    ServerWorldSet worldSet = ServerWorldSet::open(worldDir, opts);
    DimensionLevel *level = worldSet.overworld();
    if (!level || !level->world || !level->chunkManager)
      throw std::runtime_error("overworld missing");

    // ???????? chunk?? 16 ????
    std::vector<ChunkTicketPos> chunks;
    for (int cx = x0 >> 4; cx <= (x0 + size - 1) >> 4; ++cx)
      for (int cz = z0 >> 4; cz <= (z0 + size - 1) >> 4; ++cz)
        chunks.push_back(ChunkTicketPos{cx, cz});
    std::cerr << "chunks=" << chunks.size() << std::endl;
    loadChunks(worldSet, *level, chunks);

    if (fcx1 >= fcx0 && fcz1 >= fcz0) {
      for (int cx = fcx0; cx <= fcx1; ++cx)
        for (int cz = fcz0; cz <= fcz1; ++cz)
          (void)level->chunkManager->setForced(ChunkTicketPos{cx, cz}, true);
      std::cerr << "forced=" << (fcx1 - fcx0 + 1) * (fcz1 - fcz0 + 1) << std::endl;
    }

    const BlockState tnt = Blocks::TNT.defaultState();
    std::size_t placed = 0;
    for (int x = x0; x < x0 + size; ++x)
      for (int y = y0; y < y0 + size; ++y)
        for (int z = z0; z < z0 + size; ++z) {
          level->world->rawSetBlock(Pos{x, y, z}, tnt);
          ++placed;
        }
    std::cerr << "placed=" << placed << std::endl;

    level->world->primeHeightmaps();
    level->world->refreshLightSnapshots();
    worldSet.pumpAll();
    worldSet.flushAndSaveOnShutdown();
    std::cout << "TNT_CUBE_FILLED dir=" << worldDir.string() << " blocks=" << placed
              << " origin=" << x0 << "," << y0 << "," << z0 << " size=" << size << std::endl;
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "ERROR: " << ex.what() << std::endl;
    return 1;
  }
}
