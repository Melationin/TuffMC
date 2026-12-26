#include "tuff/world/level/end_dragon_fight.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/scores/boss_bar.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <numbers>
#include <string_view>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;

int floorInt(double v) noexcept { return static_cast<int>(std::floor(v)); }

std::string_view respawnStageName(DragonRespawnStage stage) noexcept {
  switch (stage) {
  case DragonRespawnStage::Start:
    return "start";
  case DragonRespawnStage::PreparingToSummonPillars:
    return "preparing_to_summon_pillars";
  case DragonRespawnStage::SummoningPillars:
    return "summoning_pillars";
  case DragonRespawnStage::SummoningDragon:
    return "summoning_dragon";
  case DragonRespawnStage::End:
    return "end";
  }
  return "end";
}

std::optional<DragonRespawnStage> parseRespawnStage(std::string_view s) noexcept {
  if (s == "start")
    return DragonRespawnStage::Start;
  if (s == "preparing_to_summon_pillars")
    return DragonRespawnStage::PreparingToSummonPillars;
  if (s == "summoning_pillars")
    return DragonRespawnStage::SummoningPillars;
  if (s == "summoning_dragon")
    return DragonRespawnStage::SummoningDragon;
  if (s == "end")
    return DragonRespawnStage::End;
  return std::nullopt;
}

const char *horizontalDirName(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  default:
    return "north";
  }
}

void dropPreviousAndSetBlock(World &world, Pos pos, const Block &block) {
  if (!world.isLoaded(pos))
    return;
  if (!world.getBlock(pos).is(block)) {
    if (!isAirState(world.getBlock(pos)))
      world.setBlock(pos, Blocks::AIR.defaultState(), 3);
    world.setBlock(pos, block.defaultState(), 3);
  }
}

std::optional<EndDragonFight::EntityUuid> readUuidTag(const nbt::Tag *tag) {
  if (!tag)
    return std::nullopt;
  if (tag->isIntArray() && tag->asInts().size() == 4) {
    const auto &v = tag->asInts();
    return EndDragonFight::EntityUuid{v[0], v[1], v[2], v[3]};
  }
  return std::nullopt;
}

std::optional<Pos> readPosTag(const nbt::Tag *tag) {
  if (!tag)
    return std::nullopt;
  if (tag->isIntArray() && tag->asInts().size() == 3) {
    const auto &v = tag->asInts();
    return Pos{v[0], v[1], v[2]};
  }
  if (tag->isCompound()) {
    const nbt::Tag *tx = tag->get("X");
    const nbt::Tag *ty = tag->get("Y");
    const nbt::Tag *tz = tag->get("Z");
    if (tx && ty && tz && tx->isInteger() && ty->isInteger() && tz->isInteger()) {
      return Pos{static_cast<int>(tx->asNumber()),
                 static_cast<int>(ty->asNumber()),
                 static_cast<int>(tz->asNumber())};
    }
  }
  return std::nullopt;
}

CustomBossBar makeDragonBossBar(float progress, bool visible) {
  CustomBossBar bar;
  bar.id = "minecraft:ender_dragon";
  bar.uuidWords = {0x44524147, 0x4f4e4241, 0x52000001, 0x00000001};
  bar.name = nbt::Tag::makeCompound();
  bar.name.put("translate", nbt::Tag::makeString("entity.minecraft.ender_dragon"));
  bar.displayText = "Ender Dragon";
  bar.color = BossBarColor::Pink;
  bar.overlay = BossBarOverlay::Progress;
  bar.max = 10000;
  bar.value = static_cast<int>(std::lround(std::clamp(progress, 0.0f, 1.0f) * 10000.0f));
  bar.visible = visible;
  bar.playMusic = true;
  bar.createWorldFog = true;
  return bar;
}

} // namespace

std::vector<EndSpikeDef> endSpikesForSeed(std::int64_t seed) {
  worldgen::LegacyRandomSource seedRng(seed);
  const std::int64_t cacheKey = seedRng.nextLong() & 65535LL;
  worldgen::LegacyRandomSource spikeRng(cacheKey);

  std::array<int, 10> sizes{};
  std::iota(sizes.begin(), sizes.end(), 0);
  for (int i = 9; i > 0; --i) {
    const int j = spikeRng.nextInt(i + 1);
    std::swap(sizes[static_cast<std::size_t>(i)],
              sizes[static_cast<std::size_t>(j)]);
  }

  std::vector<EndSpikeDef> spikes;
  spikes.reserve(10);
  for (int i = 0; i < 10; ++i) {
    const double ang = 2.0 * (-kPi + (kPi / 10.0) * static_cast<double>(i));
    const int sx = floorInt(42.0 * std::cos(ang));
    const int sz = floorInt(42.0 * std::sin(ang));
    const int szVal = sizes[static_cast<std::size_t>(i)];
    spikes.push_back(EndSpikeDef{sx, sz, 2 + szVal / 3, 76 + szVal * 3,
                                 szVal == 1 || szVal == 2});
  }
  return spikes;
}

void placeEndPodium(World &world, Pos origin, bool active) {
  const int minY = std::max(world.minY(), origin.y - 1);
  const int maxY = std::min(world.maxY() - 1, origin.y + 32);

  for (int x = origin.x - 4; x <= origin.x + 4; ++x) {
    for (int z = origin.z - 4; z <= origin.z + 4; ++z) {
      for (int y = minY; y <= maxY; ++y) {
        const Pos pos{x, y, z};
        if (!world.isLoaded(pos))
          continue;
        const double dx = static_cast<double>(x - origin.x);
        const double dy = static_cast<double>(y - origin.y);
        const double dz = static_cast<double>(z - origin.z);
        const double distSqr = dx * dx + dy * dy + dz * dz;
        const bool insideRim = distSqr < 2.5 * 2.5;
        const bool withinOuter = distSqr < 3.5 * 3.5;
        if (!insideRim && !withinOuter)
          continue;

        if (y < origin.y) {
          if (insideRim) {
            world.setBlock(pos, Blocks::BEDROCK.defaultState(), 3);
          } else {
            if (active)
              dropPreviousAndSetBlock(world, pos, Blocks::END_STONE);
            else
              world.setBlock(pos, Blocks::END_STONE.defaultState(), 3);
          }
        } else if (y > origin.y) {
          if (active)
            dropPreviousAndSetBlock(world, pos, Blocks::AIR);
          else
            world.setBlock(pos, Blocks::AIR.defaultState(), 3);
        } else if (!insideRim) {
          world.setBlock(pos, Blocks::BEDROCK.defaultState(), 3);
        } else if (active) {
          dropPreviousAndSetBlock(world, pos, Blocks::END_PORTAL);
        } else {
          world.setBlock(pos, Blocks::AIR.defaultState(), 3);
        }
      }
    }
  }

  for (int y = 0; y < 4; ++y) {
    const Pos p{origin.x, origin.y + y, origin.z};
    if (world.isLoaded(p))
      world.setBlock(p, Blocks::BEDROCK.defaultState(), 3);
  }

  const Pos centerOfPillar{origin.x, origin.y + 2, origin.z};
  static constexpr std::array<Direction, 4> kHorizontal{
      Direction::North, Direction::East, Direction::South, Direction::West};
  for (Direction face : kHorizontal) {
    const Pos torchPos = centerOfPillar.relative(face);
    if (world.isLoaded(torchPos)) {
      BlockState torchState = Blocks::WALL_TORCH.defaultState();
      if (torchState.hasProperty("facing"))
        torchState = torchState.with("facing", horizontalDirName(face));
      world.setBlock(torchPos, torchState, 3);
    }
  }
}

void placeEndSpike(World &world, const EndSpikeDef &spike,
                   std::optional<Pos> beamTarget, bool crystalInvulnerable) {
  const int r = spike.radius;
  const int minY = world.minY();
  const int maxY = std::min(world.maxY() - 1, spike.height + 10);

  for (int x = spike.centerX - r; x <= spike.centerX + r; ++x) {
    for (int z = spike.centerZ - r; z <= spike.centerZ + r; ++z) {
      for (int y = minY; y <= maxY; ++y) {
        const Pos pos{x, y, z};
        if (!world.isLoaded(pos))
          continue;
        const int dx = x - spike.centerX;
        const int dz = z - spike.centerZ;
        if (dx * dx + dz * dz <= r * r + 1 && y < spike.height) {
          world.setBlock(pos, Blocks::OBSIDIAN.defaultState(), 2);
        } else if (y > 65) {
          world.setBlock(pos, Blocks::AIR.defaultState(), 2);
        }
      }
    }
  }

  if (spike.guarded) {
    for (int dx = -2; dx <= 2; ++dx) {
      for (int dz = -2; dz <= 2; ++dz) {
        for (int dy = 0; dy <= 3; ++dy) {
          const bool isX = std::abs(dx) == 2;
          const bool isZ = std::abs(dz) == 2;
          const bool top = dy == 3;
          if (isX || isZ || top) {
            const bool xe = dx == -2 || dx == 2 || top;
            const bool ze = dz == -2 || dz == 2 || top;
            BlockState bars = Blocks::IRON_BARS.defaultState();
            if (bars.hasProperty("north")) {
              bars = bars.with("north", (xe && dz != -2) ? "true" : "false")
                         .with("south", (xe && dz != 2) ? "true" : "false")
                         .with("west", (ze && dx != -2) ? "true" : "false")
                         .with("east", (ze && dx != 2) ? "true" : "false");
            }
            const Pos p{spike.centerX + dx, spike.height + dy,
                        spike.centerZ + dz};
            if (world.isLoaded(p))
              world.setBlock(p, bars, 2);
          }
        }
      }
    }
  }

  auto crystal = std::make_shared<EndCrystal>(
      world, Vec3{spike.centerX + 0.5, static_cast<double>(spike.height + 1),
                  spike.centerZ + 0.5});
  crystal->setBeamTarget(beamTarget);
  crystal->setInvulnerable(crystalInvulnerable);
  crystal->yaw = world.random.nextFloat() * 360.0f;
  crystal->syncDataFields();
  const Pos crystalPos = crystal->blockPosition();
  world.addEntity(std::move(crystal));
  const Pos belowCrystal{crystalPos.x, crystalPos.y - 1, crystalPos.z};
  if (world.isLoaded(belowCrystal))
    world.setBlock(belowCrystal, Blocks::BEDROCK.defaultState(), 2);
  if (world.isLoaded(crystalPos))
    world.setBlock(crystalPos, Blocks::FIRE.defaultState(), 2);
}

// ===========================================================================
// EndDragonFight
// ===========================================================================

void EndDragonFight::init(World &world, std::int64_t seed, Pos origin) {
  (void)world;
  origin_ = origin;
  if (gateways_.empty()) {
    gateways_.resize(kGatewayCount);
    std::iota(gateways_.begin(), gateways_.end(), 0);
    worldgen::LegacyRandomSource rng(seed);
    for (int i = static_cast<int>(gateways_.size()) - 1; i > 0; --i) {
      const int j = rng.nextInt(i + 1);
      std::swap(gateways_[static_cast<std::size_t>(i)],
                gateways_[static_cast<std::size_t>(j)]);
    }
    setDirty();
  }
}

void EndDragonFight::updatePlayers(World &world) {
  bossBarPlayerIds_.clear();
  const Vec3 center{static_cast<double>(origin_.x),
                    static_cast<double>(origin_.y + kDragonSpawnY),
                    static_cast<double>(origin_.z)};
  for (Entity *ent : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(ent);
    if (!player || player->isRemoved() || !player->isAlive())
      continue;
    if (player->distanceToSqr(center) < 192.0 * 192.0)
      bossBarPlayerIds_.push_back(player->id);
  }
}

bool EndDragonFight::isArenaLoaded(const World &world) const {
  if (skipArenaLoadedCheck_)
    return true;
  const int chunkX = origin_.x >> 4;
  const int chunkZ = origin_.z >> 4;
  // Matches Java 26.1 EnderDragonFight.isArenaLoaded (EnderDragonFight.java:355-375):
  // verify outer row z = chunkZ + 8 across x in [chunkX - 8, chunkX + 8] has
  // FULL chunk residency and BLOCK_TICKING status, plus central 3x3 entity readiness.
  const int outerZ = chunkZ + kArenaSizeChunks;
  for (int x = chunkX - kArenaSizeChunks; x <= chunkX + kArenaSizeChunks; ++x) {
    if (!world.isChunkLoaded(x, outerZ))
      return false;
    if (world.observers().blockEventPositionReady &&
        !world.observers().blockEventPositionReady(
            Pos{x << 4, origin_.y, outerZ << 4})) {
      return false;
    }
  }
  if (world.observers().chunkEntitiesLoaded) {
    for (int cx = chunkX - 1; cx <= chunkX + 1; ++cx) {
      for (int cz = chunkZ - 1; cz <= chunkZ + 1; ++cz) {
        if (!world.observers().chunkEntitiesLoaded(cx, cz))
          return false;
      }
    }
  }
  return true;
}

bool EndDragonFight::hasActiveExitPortal(const World &world) const {
  for (int cx = -8; cx <= 8; ++cx) {
    for (int cz = -8; cz <= 8; ++cz) {
      const WorldChunk *chunk = world.chunkMap().findWorldChunk(cx, cz);
      if (!chunk || !chunk->loaded)
        continue;
      for (const auto &[posKey, be] : chunk->blockEntities) {
        (void)posKey;
        if (be && be->type == BlockEntityType::EndPortal)
          return true;
      }
      // Fallback block scan around origin if block entities were not materialized
      if (std::abs(cx) <= 1 && std::abs(cz) <= 1) {
        for (int lx = 0; lx < 16; ++lx) {
          for (int lz = 0; lz < 16; ++lz) {
            for (int y = world.minY(); y < world.maxY(); ++y) {
              if (chunk->getBlock(lx, y - world.minY(), lz).is(Blocks::END_PORTAL))
                return true;
            }
          }
        }
      }
    }
  }
  return false;
}

bool EndDragonFight::matchesExitPortalPattern(const World &world,
                                              Pos center) const {
  // Check EndPodiumFeature bedrock structure centered at `center` (3,3,3).
  static constexpr std::array<std::string_view, 7> kUnderLayer{
      "       ", "  ###  ", " ##### ", " ##### ",
      " ##### ", "  ###  ", "       "};
  static constexpr std::array<std::string_view, 7> kRimLayer{
      "  ###  ", " #   # ", "#     #", "#  #  #",
      "#     #", " #   # ", "  ###  "};
  for (int dx = -3; dx <= 3; ++dx) {
    for (int dz = -3; dz <= 3; ++dz) {
      const std::size_t ix = static_cast<std::size_t>(dx + 3);
      const std::size_t iz = static_cast<std::size_t>(dz + 3);
      if (kUnderLayer[iz][ix] == '#' &&
          !world.getBlock(Pos{center.x + dx, center.y - 1, center.z + dz})
               .is(Blocks::BEDROCK)) {
        return false;
      }
      if (kRimLayer[iz][ix] == '#' &&
          !world.getBlock(Pos{center.x + dx, center.y, center.z + dz})
               .is(Blocks::BEDROCK)) {
        return false;
      }
    }
  }
  for (int dy = 1; dy <= 3; ++dy) {
    if (!world.getBlock(Pos{center.x, center.y + dy, center.z})
             .is(Blocks::BEDROCK))
      return false;
  }
  return true;
}

std::optional<Pos> EndDragonFight::findExitPortalCenter(World &world) {
  // Matches Java 26.1 EnderDragonFight.findExitPortal (EnderDragonFight.java:313-352):
  // 1) Scan loaded arena chunks [-8..8] around chunkOrigin for EndPortal block
  //    entities and locate any surrounding exit portal podium pattern.
  const int chunkOriginX = origin_.x >> 4;
  const int chunkOriginZ = origin_.z >> 4;
  for (int cx = chunkOriginX - kArenaSizeChunks;
       cx <= chunkOriginX + kArenaSizeChunks; ++cx) {
    for (int cz = chunkOriginZ - kArenaSizeChunks;
         cz <= chunkOriginZ + kArenaSizeChunks; ++cz) {
      const WorldChunk *chunk = world.chunkMap().findWorldChunk(cx, cz);
      if (!chunk || !chunk->loaded)
        continue;
      for (const auto &[posKey, be] : chunk->blockEntities) {
        (void)posKey;
        if (!be || be->type != BlockEntityType::EndPortal)
          continue;
        const Pos bePos = be->pos;
        for (int ox = -3; ox <= 3; ++ox) {
          for (int oz = -3; oz <= 3; ++oz) {
            const Pos candidate{bePos.x + ox, bePos.y, bePos.z + oz};
            if (matchesExitPortalPattern(world, candidate)) {
              if (!exitPortalLocation_.has_value()) {
                exitPortalLocation_ = candidate;
                setDirty();
              }
              return candidate;
            }
          }
        }
      }
    }
  }

  // 2) Fallback: scan the center column (origin_.x, y, origin_.z) downward.
  const Pos podiumXZ = origin_;
  const int maxY = std::min(
      world.maxY() - 4,
      std::max(world.minY() + 1,
               world.height(HeightmapType::MotionBlocking, podiumXZ.x,
                            podiumXZ.z) +
                   1));
  for (int y = maxY; y >= world.minY() + 1; --y) {
    const Pos candidate{podiumXZ.x, y, podiumXZ.z};
    if (matchesExitPortalPattern(world, candidate)) {
      if (!exitPortalLocation_.has_value()) {
        exitPortalLocation_ = candidate;
        setDirty();
      }
      return candidate;
    }
  }
  return std::nullopt;
}

bool EndDragonFight::findExitPortal(World &world) {
  return findExitPortalCenter(world).has_value();
}

void EndDragonFight::spawnExitPortal(World &world, bool active) {
  if (!exitPortalLocation_.has_value()) {
    int y = world.height(HeightmapType::MotionBlockingNoLeaves, origin_.x,
                         origin_.z);
    while (y > 63 &&
           world.getBlock(Pos{origin_.x, y, origin_.z}).is(Blocks::BEDROCK)) {
      --y;
    }
    exitPortalLocation_ =
        Pos{origin_.x, std::max(world.minY() + 1, y), origin_.z};
    setDirty();
  }
  placeEndPodium(world, *exitPortalLocation_, active);
}

std::shared_ptr<EnderDragon> EndDragonFight::createNewDragon(World &world) {
  const Pos spawnBlock{origin_.x, origin_.y + kDragonSpawnY, origin_.z};
  world.loadChunk(spawnBlock.x >> 4, spawnBlock.z >> 4);
  auto mob = createMob(world, "minecraft:ender_dragon");
  auto dragon = std::dynamic_pointer_cast<EnderDragon>(mob);
  if (!dragon)
    return nullptr;

  dragon->setSpawnReason(EntitySpawnReason::Event);
  dragon->setDragonFight(this);
  dragon->setFightOrigin(origin_);
  dragon->phaseManager().setPhase(EnderDragonPhaseId::HoldingPattern);
  dragon->setPos(static_cast<double>(spawnBlock.x),
                 static_cast<double>(spawnBlock.y),
                 static_cast<double>(spawnBlock.z));
  dragon->yaw = world.random.nextFloat() * 360.0f;
  dragon->pitch = 0.0f;
  dragon->setOldPosAndRot();
  dragon->setYHeadRot(dragon->yaw);
  dragon->yHeadRotO = dragon->yaw;
  dragon->yBodyRot = dragon->yBodyRotO = dragon->yaw;
  dragon->syncDataFields();
  if (!world.addEntity(dragon))
    return nullptr;
  dragonUuid_ = dragon->uuid;
  setDirty();
  return dragon;
}

void EndDragonFight::scanState(World &world) {
  const bool activePortalExists = hasActiveExitPortal(world);
  if (activePortalExists) {
    hasPreviouslyKilledDragon_ = true;
  } else {
    hasPreviouslyKilledDragon_ = false;
    if (!findExitPortal(world))
      spawnExitPortal(world, false);
  }

  std::shared_ptr<EnderDragon> foundDragon;
  for (const auto &ent : world.entities) {
    if (!ent || ent->isRemoved())
      continue;
    if (auto d = std::dynamic_pointer_cast<EnderDragon>(ent)) {
      foundDragon = d;
      break;
    }
  }

  if (!foundDragon) {
    dragonKilled_ = true;
  } else {
    dragonUuid_ = foundDragon->uuid;
    foundDragon->setDragonFight(this);
    dragonKilled_ = false;
    if (!activePortalExists) {
      foundDragon->discard();
      dragonUuid_.reset();
    }
  }

  if (!hasPreviouslyKilledDragon_ && dragonKilled_)
    dragonKilled_ = false;

  setDirty();
}

void EndDragonFight::findOrCreateDragon(World &world) {
  for (const auto &ent : world.entities) {
    if (!ent || ent->isRemoved())
      continue;
    if (auto d = std::dynamic_pointer_cast<EnderDragon>(ent)) {
      dragonUuid_ = d->uuid;
      d->setDragonFight(this);
      setDirty();
      return;
    }
  }
  (void)createNewDragon(world);
}

void EndDragonFight::tick(World &world) {
  const bool prevShown = bossBarVisible_ && !bossBarPlayerIds_.empty();
  bossBarVisible_ = !dragonKilled_;
  if (++ticksSinceLastPlayerScan_ >= kTimeBetweenPlayerScans) {
    updatePlayers(world);
    ticksSinceLastPlayerScan_ = 0;
  }
  const bool nowShown = bossBarVisible_ && !bossBarPlayerIds_.empty();
  if (world.observers().bossBarObserver) {
    if (!prevShown && nowShown) {
      world.observers().bossBarObserver(
          makeDragonBossBar(bossBarProgress_, true), 0);
    } else if (prevShown && !nowShown) {
      world.observers().bossBarObserver(
          makeDragonBossBar(bossBarProgress_, false), 1);
    }
  }

  if (!bossBarPlayerIds_.empty()) {
    // 对应 EnderDragonFight.java:184 addTicketWithRadius(TicketType.DRAGON, ChunkPos(0, 0), 9);
    if (world.observers().dragonTicketObserver) {
      world.observers().dragonTicketObserver(true, ChunkTicketPos{0, 0}, 9);
    }
    if (!isArenaLoaded(world))
      return;

    if (needsStateScanning_) {
      scanState(world);
      needsStateScanning_ = false;
      setDirty();
    }

    if (respawnStage_.has_value()) {
      std::vector<std::shared_ptr<EndCrystal>> crystals;
      for (const EntityUuid &cid : respawnCrystals_) {
        for (const auto &ent : world.entities) {
          if (ent && !ent->isRemoved() && ent->uuid == cid) {
            if (auto c = std::dynamic_pointer_cast<EndCrystal>(ent))
              crystals.push_back(c);
            break;
          }
        }
      }
      if (crystals.empty()) {
        abortRespawnSequence(world);
        return;
      }
      tickRespawnStage(world, crystals);
      setDirty();
    }

    if (!dragonKilled_) {
      if (!dragonUuid_.has_value() ||
          ++ticksSinceDragonSeen_ >= kMaxTicksBeforeDragonRespawn) {
        findOrCreateDragon(world);
        ticksSinceDragonSeen_ = 0;
      }
      if (++ticksSinceCrystalsScanned_ >= kTimeBetweenCrystalScans) {
        updateCrystalCount(world);
        ticksSinceCrystalsScanned_ = 0;
      }
    }
  } else {
    // 对应 EnderDragonFight.java:222 removeTicketWithRadius(TicketType.DRAGON, ChunkPos(0, 0), 9);
    if (world.observers().dragonTicketObserver) {
      world.observers().dragonTicketObserver(false, ChunkTicketPos{0, 0}, 9);
    }
  }
}

void EndDragonFight::updateCrystalCount(World &world) {
  ticksSinceCrystalsScanned_ = 0;
  aliveCrystals_ = 0;
  const std::vector<EndSpikeDef> spikes =
      endSpikesForSeed(world.randomSequenceSeed());
  for (const EndSpikeDef &spike : spikes) {
    const Aabb box = spike.topBoundingBox(world.minY(), world.maxY());
    for (Entity *ent : world.entitiesIn(box)) {
      if (ent && !ent->isRemoved() &&
          dynamic_cast<EndCrystal *>(ent) != nullptr) {
        ++aliveCrystals_;
      }
    }
  }
}

void EndDragonFight::updateDragon(World &world, EnderDragon &dragon) {
  if (dragonUuid_.has_value() && dragon.uuid == *dragonUuid_) {
    const float prevProgress = bossBarProgress_;
    bossBarProgress_ =
        dragon.maxHealth() > 0.0f
            ? std::clamp(dragon.health() / dragon.maxHealth(), 0.0f, 1.0f)
            : 0.0f;
    ticksSinceDragonSeen_ = 0;
    if (bossBarVisible_ && !bossBarPlayerIds_.empty() &&
        std::abs(bossBarProgress_ - prevProgress) > 1.0e-4f &&
        world.observers().bossBarObserver) {
      world.observers().bossBarObserver(
          makeDragonBossBar(bossBarProgress_, true), 2);
    }
  }
}

void EndDragonFight::setDragonKilled(World &world, EnderDragon &dragon) {
  if (dragonUuid_.has_value() && dragon.uuid == *dragonUuid_) {
    const bool wasShown = bossBarVisible_ && !bossBarPlayerIds_.empty();
    bossBarProgress_ = 0.0f;
    bossBarVisible_ = false;
    if (wasShown && world.observers().bossBarObserver) {
      world.observers().bossBarObserver(makeDragonBossBar(0.0f, false), 1);
    }
    spawnExitPortal(world, true);
    spawnNewGateway(world);
    if (!hasPreviouslyKilledDragon_) {
      const Pos podiumBase{origin_.x, origin_.y, origin_.z};
      const int eggY =
          world.height(HeightmapType::MotionBlocking, podiumBase.x, podiumBase.z) +
          1;
      const Pos eggPos{podiumBase.x,
                       std::clamp(eggY, world.minY(), world.maxY() - 1),
                       podiumBase.z};
      if (world.isLoaded(eggPos))
        world.setBlock(eggPos, Blocks::DRAGON_EGG.defaultState(), 3);
    }
    hasPreviouslyKilledDragon_ = true;
    dragonKilled_ = true;
    setDirty();
  }
}

void EndDragonFight::spawnNewGateway(World &world) {
  if (gateways_.empty())
    return;
  const int gateway = gateways_.back();
  gateways_.pop_back();
  const double ang = 2.0 * (-kPi + (kPi / 20.0) * static_cast<double>(gateway));
  const int x = floorInt(static_cast<double>(kGatewayDistance) * std::cos(ang));
  const int z = floorInt(static_cast<double>(kGatewayDistance) * std::sin(ang));
  spawnNewGatewayAt(world, Pos{x, 75, z});
  setDirty();
}

void EndDragonFight::spawnNewGatewayAt(World &world, Pos pos) {
  world.levelEvent(3000, pos, 0);
  // 对应 EndGatewayFeature 核心放置：中心 `end_gateway`，上下各 2 层菱形基岩壳。
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -2; dy <= 2; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        const Pos p{pos.x + dx, pos.y + dy, pos.z + dz};
        if (!world.isLoaded(p))
          continue;
        const bool isCenter = (dx == 0 && dy == 0 && dz == 0);
        const bool isOuterX = std::abs(dx) == 1;
        const bool isOuterZ = std::abs(dz) == 1;
        const bool isOuterY = std::abs(dy) == 2;
        if (isCenter) {
          world.setBlock(p, Blocks::END_GATEWAY.defaultState(), 2);
          auto gw = world.getBlockEntity<EndGatewayBlockEntity>(p);
          if (!gw) {
            gw = std::make_shared<EndGatewayBlockEntity>(
                p, Blocks::END_GATEWAY.defaultState());
            world.setBlockEntity(gw);
          }
          gw->age = 0;
          gw->teleportCooldown = 0;
          gw->exitPortal.reset();
          gw->exactTeleport = false;
          world.notifyBlockEntityUpdate(p);
        } else if (dy == 0) {
          world.setBlock(p, Blocks::AIR.defaultState(), 2);
        } else if (isOuterY && !isOuterX && !isOuterZ) {
          world.setBlock(p, Blocks::BEDROCK.defaultState(), 2);
        } else if ((dx == 0 || dz == 0) && !isOuterY) {
          world.setBlock(p, Blocks::BEDROCK.defaultState(), 2);
        } else {
          // 对应 EndGatewayFeature.java:40-41：清掉四角与顶部外圈方块为空气。
          world.setBlock(p, Blocks::AIR.defaultState(), 2);
        }
      }
    }
  }
}

void EndDragonFight::onCrystalDestroyed(World &world, EndCrystal &crystal,
                                        const DamageSource &source) {
  if (respawnStage_.has_value()) {
    const auto it = std::find(respawnCrystals_.begin(), respawnCrystals_.end(),
                              crystal.uuid);
    if (it != respawnCrystals_.end()) {
      abortRespawnSequence(world);
      return;
    }
  }

  updateCrystalCount(world);
  if (dragonUuid_.has_value()) {
    for (const auto &ent : world.entities) {
      if (!ent || ent->isRemoved() || ent->uuid != *dragonUuid_)
        continue;
      if (auto *dragon = dynamic_cast<EnderDragon *>(ent.get())) {
        dragon->onCrystalDestroyed(world, crystal, crystal.blockPosition(),
                                   source);
      }
      break;
    }
  }
}

void EndDragonFight::abortRespawnSequence(World &world) {
  respawnStage_.reset();
  respawnTime_ = 0;
  resetSpikeCrystals(world);
  spawnExitPortal(world, true);
  setDirty();
}

void EndDragonFight::tryRespawn(World &world) {
  if (!dragonKilled_ || respawnStage_.has_value())
    return;
  if (!exitPortalLocation_.has_value()) {
    if (!findExitPortal(world))
      spawnExitPortal(world, true);
  }
  if (!exitPortalLocation_.has_value())
    return;

  std::vector<std::shared_ptr<EndCrystal>> crystals;
  const Pos center{exitPortalLocation_->x, exitPortalLocation_->y + 1,
                   exitPortalLocation_->z};
  static constexpr std::array<Direction, 4> kHorizontal{
      Direction::North, Direction::East, Direction::South, Direction::West};
  for (Direction dir : kHorizontal) {
    const Pos target = center.relative(dir).relative(dir).relative(dir);
    const Aabb box{static_cast<double>(target.x), static_cast<double>(target.y),
                   static_cast<double>(target.z),
                   static_cast<double>(target.x + 1),
                   static_cast<double>(target.y + 1),
                   static_cast<double>(target.z + 1)};
    bool foundSide = false;
    for (Entity *ent : world.entitiesIn(box)) {
      if (!ent || ent->isRemoved())
        continue;
      if (auto c = std::dynamic_pointer_cast<EndCrystal>(
              ent->weak_from_this().lock())) {
        crystals.push_back(std::move(c));
        foundSide = true;
      }
    }
    if (!foundSide)
      return;
  }

  respawnDragon(world, crystals);
}

void EndDragonFight::respawnDragon(
    World &world, const std::vector<std::shared_ptr<EndCrystal>> &crystals) {
  if (!dragonKilled_ || respawnStage_.has_value())
    return;

  // Matches Java 26.1 EnderDragonFight.respawnDragon (EnderDragonFight.java:558-571):
  // repeatedly find and clear EVERY matching exit portal podium in the arena
  // before rebuilding the inactive exit portal.
  for (auto portal = findExitPortalCenter(world); portal.has_value();
       portal = findExitPortalCenter(world)) {
    bool clearedAny = false;
    for (int dx = -3; dx <= 3; ++dx) {
      for (int dy = -1; dy <= 3; ++dy) {
        for (int dz = -3; dz <= 3; ++dz) {
          const Pos p{portal->x + dx, portal->y + dy, portal->z + dz};
          if (!world.isLoaded(p))
            continue;
          const BlockState s = world.getBlock(p);
          if (s.is(Blocks::BEDROCK) || s.is(Blocks::END_PORTAL)) {
            world.setBlock(p, Blocks::END_STONE.defaultState(), 3);
            clearedAny = true;
          }
        }
      }
    }
    if (!clearedAny)
      break;
  }

  respawnStage_ = DragonRespawnStage::Start;
  respawnTime_ = 0;
  spawnExitPortal(world, false);
  respawnCrystals_.clear();
  respawnCrystals_.reserve(crystals.size());
  for (const auto &c : crystals) {
    if (c)
      respawnCrystals_.push_back(c->uuid);
  }
  setDirty();
}

void EndDragonFight::setRespawnStage(World &world, DragonRespawnStage stage) {
  if (!respawnStage_.has_value())
    return;
  respawnTime_ = 0;
  if (stage == DragonRespawnStage::End) {
    respawnStage_.reset();
    dragonKilled_ = false;
    auto dragon = createNewDragon(world);
    // Matches Java 26.1 EnderDragonFight.setRespawnStage (EnderDragonFight.java:282-287):
    // trigger CriteriaTriggers.SUMMONED_ENTITY for every player in dragonEvent.
    if (dragon && world.observers().summonedEntityObserver) {
      if (bossBarPlayerIds_.empty())
        updatePlayers(world);
      for (int playerId : bossBarPlayerIds_) {
        for (Entity *ent : world.players()) {
          if (!ent || ent->isRemoved() || ent->id != playerId)
            continue;
          world.observers().summonedEntityObserver(ent->uuid,
                                                   "minecraft:ender_dragon");
          break;
        }
      }
    }
  } else {
    respawnStage_ = stage;
  }
  setDirty();
}

void EndDragonFight::tickRespawnStage(
    World &world, const std::vector<std::shared_ptr<EndCrystal>> &crystals) {
  const int time = respawnTime_++;
  const DragonRespawnStage stage = *respawnStage_;
  const Pos beamSummit{origin_.x, origin_.y + kDragonSpawnY, origin_.z};

  switch (stage) {
  case DragonRespawnStage::Start:
    for (const auto &c : crystals) {
      if (c) {
        c->setBeamTarget(beamSummit);
        c->syncDataFields();
      }
    }
    setRespawnStage(world, DragonRespawnStage::PreparingToSummonPillars);
    break;

  case DragonRespawnStage::PreparingToSummonPillars:
    if (time < 100) {
      if (time == 0 || time == 50 || time == 51 || time == 52 || time >= 95)
        world.levelEvent(3001, beamSummit, 0);
    } else {
      setRespawnStage(world, DragonRespawnStage::SummoningPillars);
    }
    break;

  case DragonRespawnStage::SummoningPillars: {
    constexpr int kInterval = 40;
    const bool startOfBeam = (time % kInterval) == 0;
    const bool endOfBeam = (time % kInterval) == (kInterval - 1);
    if (startOfBeam || endOfBeam) {
      const std::vector<EndSpikeDef> spikes =
          endSpikesForSeed(world.randomSequenceSeed());
      const std::size_t index = static_cast<std::size_t>(time / kInterval);
      if (index < spikes.size()) {
        const EndSpikeDef &spike = spikes[index];
        if (startOfBeam) {
          for (const auto &c : crystals) {
            if (c) {
              c->setBeamTarget(Pos{spike.centerX, spike.height + 1, spike.centerZ});
              c->syncDataFields();
            }
          }
        } else {
          for (int x = spike.centerX - 10; x <= spike.centerX + 10; ++x) {
            for (int y = spike.height - 10; y <= spike.height + 10; ++y) {
              for (int z = spike.centerZ - 10; z <= spike.centerZ + 10; ++z) {
                const Pos p{x, y, z};
                if (world.isLoaded(p))
                  world.setBlock(p, Blocks::AIR.defaultState(), 3);
              }
            }
          }
          world.explode(nullptr,
                        Vec3{spike.centerX + 0.5,
                             static_cast<double>(spike.height),
                             spike.centerZ + 0.5},
                        5.0f, false, nullptr, ExplosionInteraction::Block);
          placeEndSpike(world, spike, beamSummit, true);
        }
      } else if (startOfBeam) {
        setRespawnStage(world, DragonRespawnStage::SummoningDragon);
      }
    }
    break;
  }

  case DragonRespawnStage::SummoningDragon:
    if (time >= 100) {
      setRespawnStage(world, DragonRespawnStage::End);
      resetSpikeCrystals(world);
      for (const auto &c : crystals) {
        if (!c || c->isRemoved())
          continue;
        c->setBeamTarget(std::nullopt);
        c->syncDataFields();
        const Vec3 cpos = c->position;
        c->discard();
        world.explode(c.get(), cpos, 6.0f, false, nullptr,
                      ExplosionInteraction::None);
      }
    } else if (time >= 80) {
      world.levelEvent(3001, beamSummit, 0);
    } else if (time == 0) {
      for (const auto &c : crystals) {
        if (c) {
          c->setBeamTarget(beamSummit);
          c->syncDataFields();
        }
      }
    } else if (time < 5) {
      world.levelEvent(3001, beamSummit, 0);
    }
    break;

  case DragonRespawnStage::End:
    break;
  }
}

void EndDragonFight::resetSpikeCrystals(World &world) {
  const std::vector<EndSpikeDef> spikes =
      endSpikesForSeed(world.randomSequenceSeed());
  for (const EndSpikeDef &spike : spikes) {
    const Aabb box = spike.topBoundingBox(world.minY(), world.maxY());
    for (Entity *ent : world.entitiesIn(box)) {
      if (auto *crystal = dynamic_cast<EndCrystal *>(ent)) {
        crystal->setInvulnerable(false);
        crystal->setBeamTarget(std::nullopt);
        crystal->syncDataFields();
      }
    }
  }
}

nbt::Tag EndDragonFight::saveNbt() const {
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("needs_state_scanning",
          nbt::Tag::makeByte(needsStateScanning_ ? 1 : 0));
  tag.put("dragon_killed", nbt::Tag::makeByte(dragonKilled_ ? 1 : 0));
  tag.put("previously_killed",
          nbt::Tag::makeByte(hasPreviouslyKilledDragon_ ? 1 : 0));
  if (respawnStage_.has_value()) {
    tag.put("respawn_stage",
            nbt::Tag::makeString(respawnStageName(*respawnStage_)));
  }
  tag.put("respawn_time", nbt::Tag::makeInt(respawnTime_));
  if (dragonUuid_.has_value()) {
    tag.put("dragon_uuid",
            nbt::Tag::makeIntArray({(*dragonUuid_)[0], (*dragonUuid_)[1],
                                    (*dragonUuid_)[2], (*dragonUuid_)[3]}));
  }
  if (exitPortalLocation_.has_value()) {
    tag.put("exit_portal_location",
            nbt::Tag::makeIntArray({exitPortalLocation_->x,
                                    exitPortalLocation_->y,
                                    exitPortalLocation_->z}));
  }
  nbt::Tag gwList = nbt::Tag::makeList(3);
  for (int gw : gateways_)
    gwList.asList().push_back(nbt::Tag::makeInt(gw));
  tag.put("gateways", std::move(gwList));

  nbt::Tag rcList = nbt::Tag::makeList(11);
  for (const EntityUuid &u : respawnCrystals_) {
    rcList.asList().push_back(nbt::Tag::makeIntArray({u[0], u[1], u[2], u[3]}));
  }
  tag.put("respawn_crystals", std::move(rcList));
  return tag;
}

void EndDragonFight::loadNbt(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return;

  if (const nbt::Tag *t = tag.get("needs_state_scanning"))
    needsStateScanning_ = t->asNumber() != 0;
  else if (const nbt::Tag *lt = tag.get("NeedsStateScanning"))
    needsStateScanning_ = lt->asNumber() != 0;

  if (const nbt::Tag *t = tag.get("dragon_killed"))
    dragonKilled_ = t->asNumber() != 0;
  else if (const nbt::Tag *lt = tag.get("DragonKilled"))
    dragonKilled_ = lt->asNumber() != 0;

  if (const nbt::Tag *t = tag.get("previously_killed"))
    hasPreviouslyKilledDragon_ = t->asNumber() != 0;
  else if (const nbt::Tag *lt = tag.get("PreviouslyKilled"))
    hasPreviouslyKilledDragon_ = lt->asNumber() != 0;

  if (const nbt::Tag *t = tag.get("respawn_stage"); t && t->isString())
    respawnStage_ = parseRespawnStage(t->asStringView());
  else
    respawnStage_.reset();

  if (const nbt::Tag *t = tag.get("respawn_time"); t && t->isInteger())
    respawnTime_ = static_cast<int>(t->asNumber());
  else
    respawnTime_ = 0;

  dragonUuid_ = readUuidTag(tag.get("dragon_uuid"));
  if (!dragonUuid_.has_value())
    dragonUuid_ = readUuidTag(tag.get("Dragon"));

  exitPortalLocation_ = readPosTag(tag.get("exit_portal_location"));
  if (!exitPortalLocation_.has_value())
    exitPortalLocation_ = readPosTag(tag.get("ExitPortalLocation"));

  gateways_.clear();
  const nbt::Tag *gwTag = tag.get("gateways");
  if (!gwTag)
    gwTag = tag.get("Gateways");
  if (gwTag && gwTag->isList()) {
    for (const nbt::Tag &el : gwTag->asList()) {
      if (el.isInteger())
        gateways_.push_back(static_cast<int>(el.asNumber()));
    }
  } else if (gwTag && gwTag->isIntArray()) {
    for (std::int32_t v : gwTag->asInts())
      gateways_.push_back(v);
  }

  respawnCrystals_.clear();
  if (const nbt::Tag *rcTag = tag.get("respawn_crystals");
      rcTag && rcTag->isList()) {
    for (const nbt::Tag &el : rcTag->asList()) {
      if (auto u = readUuidTag(&el))
        respawnCrystals_.push_back(*u);
    }
  }
}

void EndDragonFight::loadFromDocument(const nbt::RootTag &root) {
  document_ = root;
  const nbt::Tag *data = root.value.get("data");
  if (data && data->isCompound())
    loadNbt(*data);
  else
    loadNbt(root.value);
}

void EndDragonFight::saveToDocument(nbt::RootTag &document) const {
  if (!document.value.isCompound())
    document.value = nbt::Tag::makeCompound();
  document.value.put("DataVersion", nbt::Tag::makeInt(expectedDataVersion()));
  document.value.put("data", saveNbt());
}

} // namespace tuff
