#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/structure.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace tuff {
namespace {
std::int64_t wrappingAdd(std::int64_t left, std::int64_t right) {
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(left) +
                                   static_cast<std::uint64_t>(right));
}

std::int32_t savedDelay(std::int64_t trigger, std::int64_t currentTime) {
  const std::uint64_t difference =
      static_cast<std::uint64_t>(trigger) -
      static_cast<std::uint64_t>(currentTime);
  return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(difference));
}
} // namespace

bool WorldChunkManager::installLoaded(LifecycleLoadedChunk &&loaded) {
  const ChunkTicketPos position = loaded.position;
  if (!accepting()) {
    errors_[position] = "late chunk read rejected during shutdown";
    return false;
  }
  if (loaded.hasUnsupportedBlockEntities) {
    errors_[position] = loaded.blockEntityError.empty()
                            ? "chunk has unsupported persisted block entities"
                            : loaded.blockEntityError;
    return false;
  }
  // 生成期实体标签（S-3：`ProtoChunk::entities()` -> `LifecycleLoadedChunk::entities`）
  // 与磁盘实体记录（`entityRecords`）走同一条**主线程**物化路径：这里先做结构校验，
  // 再把它们并入 `entityRecords`，由下面的统一循环调用 `decodeEntityNbt` 建实体。
  // 同一区块同时携带两者时**合并**（重复 UUID 会被下面的检查显式拒绝），绝不丢任何一侧。
  if (!loaded.entities.empty()) {
    loaded.entityRecords.reserve(loaded.entityRecords.size() +
                                 loaded.entities.size());
    for (const nbt::Tag &tag : loaded.entities) {
      if (!tag.isCompound()) {
        errors_[position] = "generated entity tag must be TAG_Compound";
        return false;
      }
      const nbt::Tag *uuidTag = tag.get("UUID");
      if (uuidTag == nullptr || !uuidTag->isIntArray() ||
          uuidTag->asInts().size() != 4) {
        errors_[position] = "generated entity tag UUID must be IntArray[4]";
        return false;
      }
      const nbt::Tag *posTag = tag.get("Pos");
      if (posTag == nullptr || !posTag->isList() ||
          posTag->asList().size() != 3) {
        errors_[position] = "generated entity tag is missing Pos[3]";
        return false;
      }
      std::array<double, 3> entityPos{};
      const auto &posList = posTag->asList();
      for (int axis = 0; axis < 3; ++axis) {
        const nbt::Tag &component = posList[static_cast<std::size_t>(axis)];
        if ((!component.isFloat() && !component.isDouble()) ||
            !std::isfinite(component.asReal())) {
          errors_[position] =
              "generated entity Pos component is not a finite number";
          return false;
        }
        entityPos[static_cast<std::size_t>(axis)] = component.asReal();
      }
      const auto &uuidInts = uuidTag->asInts();
      entity_codec::GeneralEntityData record;
      record.tag = tag;
      record.uuid = {uuidInts[0], uuidInts[1], uuidInts[2], uuidInts[3]};
      record.pos = entityPos;
      loaded.entityRecords.emplace_back(std::move(record));
    }
    loaded.entities.clear();
  }
  EntityChunkDataResult entityData =
      loaded.entityData.value_or(EntityChunkDataResult{});
  if (entityData.status == EntityChunkDataResult::Status::Unsupported ||
      entityData.status == EntityChunkDataResult::Status::Error ||
      (entityData.status == EntityChunkDataResult::Status::NonEmpty &&
       loaded.entityRecords.empty())) {
    errors_[position] =
        "entity chunk data is not safely loadable: " + entityData.detail;
    return false;
  }

  const auto inChunk = [&](const terrain::SavedTick &tick) {
    return (tick.x >> 4) == position.x && (tick.z >> 4) == position.z;
  };
  std::vector<terrain::SavedTick> pendingBlockTicks;
  std::vector<terrain::SavedTick> pendingFluidTicks;
  pendingBlockTicks.reserve(loaded.blockTicks.size());
  pendingFluidTicks.reserve(loaded.fluidTicks.size());
  for (const terrain::SavedTick &tick : loaded.blockTicks) {
    if (!inChunk(tick))
      continue;
    if (!isSupportedBlock(tick.id)) {
      // 生成区块可能携带尚未实现模拟的计划刻类型：安全丢弃而不是拒绝整块。
      if (loaded.generated)
        continue;
      errors_[position] = "unsupported saved block tick type: " + tick.id;
      return false;
    }
    const BlockRef block(tick.id);
    if (block.empty()) {
      errors_[position] = "unknown saved block tick type: " + tick.id;
      return false;
    }
    terrain::SavedTick normalized = tick;
    normalized.priority = std::clamp(tick.priority, -3, 3);
    pendingBlockTicks.push_back(std::move(normalized));
  }
  for (const terrain::SavedTick &tick : loaded.fluidTicks) {
    if (!inChunk(tick))
      continue;
    const FluidRef fluid(tick.id);
    if (fluid.empty()) {
      errors_[position] = "unknown saved fluid tick type: " + tick.id;
      return false;
    }
    terrain::SavedTick normalized = tick;
    normalized.priority = std::clamp(tick.priority, -3, 3);
    pendingFluidTicks.push_back(std::move(normalized));
  }

  World::Chunk chunk;
  chunk.loaded = false;
  ChunkPersistenceState managed;
  const int worldMinSecY = world_.minY() >> 4;
  const int worldSecCount = world_.sectionCount();
  managed.initWritableSections(worldMinSecY);
  for (int i = 0; i < worldSecCount; ++i)
    managed.markSectionWritable(worldMinSecY + i);

  if (loaded.generatedProto) {
    auto holder = world_.chunkMap().findHolder(position);
    std::unique_lock<std::shared_mutex> protoLock;
    if (holder && holder->protoShared().get() == loaded.generatedProto.get())
      protoLock = std::unique_lock<std::shared_mutex>(holder->chunkMutex());
    const auto &proto = *loaded.generatedProto;
    chunk.initialize(position, world_.minY(), world_.maxY() - world_.minY());
    chunk.setDefaultBiome(std::string(proto.defaultBiome()));
    chunk.inhabitedTime = proto.inhabitedTime();
    const int minSecY = world_.minY() >> 4;
    const int count = world_.sectionCount();
    const int protoCount = proto.sectionCount();
    const auto &protoBase = static_cast<const BaseChunk &>(proto);
    for (int i = 0; i < count; ++i) {
      const int secY = minSecY + i;
      managed.markSectionWritable(secY);
      const std::size_t idx = static_cast<std::size_t>(i);
      if (i < protoCount) {
        chunk.sections[idx] = protoBase.sections[idx].share();
        chunk.sections[idx].setSectionY(static_cast<std::int8_t>(secY));
        chunk.sections[idx].blockLight.reset();
        chunk.sections[idx].skyLight.reset();
        chunk.biomeSections[idx] = protoBase.biomeSections[idx];
      }
    }
    if (auto finalMaps = loaded.generatedProto->takeFinalHeightmaps()) {
      chunk.heightmaps.assign(std::move(*finalMaps));
    }
    chunk.setStructureStartsRaw(worldgen::cloneChunkStructureDataRaw(
        loaded.generatedProto->structureStartsRaw()));
    chunk.setBlendingDataRaw(loaded.generatedProto->blendingDataRaw());
    if (!chunk.hasBlendingData() && loaded.blendingDataTag.has_value()) {
      if (auto bd = worldgen::decodeBlendingDataTag(*loaded.blendingDataTag))
        chunk.setBlendingDataRaw(std::move(bd));
    }
    chunk.setLightCorrect(proto.isLightCorrect());
    const LightService *liveLight = world_.lightService();
    const bool alreadyInLiveLight =
        proto.isLightCorrect() && liveLight != nullptr &&
        proto.litLightServiceId() == liveLight->instanceId() &&
        proto.litLightEpoch() != 0 &&
        liveLight->chunkEpoch(position.x, position.z) == proto.litLightEpoch();
    if (alreadyInLiveLight)
      chunk.setLitLightIdentity(proto.litLightServiceId(),
                                proto.litLightEpoch(), proto.litLightGen());
    else
      chunk.clearLitLightIdentity();
    if (loaded.isLightOn && !alreadyInLiveLight &&
        !chunk.persistedLight.has_value()) {
      PersistedChunkLight persisted;
      persisted.isLightOn = true;
      for (int i = 0; i < protoCount; ++i) {
        const BlockSection &sec = proto.section(i);
        if (!sec.blockLight.has_value() && !sec.skyLight.has_value())
          continue;
        PersistedLightSection lightSec;
        lightSec.sectionY = sec.sectionY();
        lightSec.blockLight = sec.blockLight.copy();
        lightSec.skyLight = sec.skyLight.copy();
        persisted.sections.push_back(std::move(lightSec));
      }
      chunk.persistedLight = std::move(persisted);
      chunk.refreshPersistedLightIndex(minSecY, count);
    }
    if (protoLock.owns_lock())
      protoLock.unlock();
    for (int i = 0; i < count && i < protoCount; ++i) {
      chunk.sections[static_cast<std::size_t>(i)].compact();
    }
  } else {
    chunk.inhabitedTime = loaded.inhabitedTime;
    if (loaded.structuresTag.has_value()) {
      worldgen::ChunkStructureData parsed =
          worldgen::decodeChunkStructureDataTag(*loaded.structuresTag);
      if (!parsed.starts.empty() || !parsed.references.empty())
        worldgen::chunkStructureData(chunk) = std::move(parsed);
    }
    if (loaded.blendingDataTag.has_value()) {
      if (auto bd = worldgen::decodeBlendingDataTag(*loaded.blendingDataTag))
        chunk.setBlendingDataRaw(std::move(bd));
    }
    if (loaded.prebuiltSections && loaded.prebuiltBiomes) {
      // 生成路径：区段存储已经在 ProtoChunk 里按最终位宽构建好，直接 move 进来。
      for (int i = 0; i < loaded.prebuiltSectionCount; ++i) {
        const int sectionY = loaded.prebuiltMinSectionY + i;
        const int baseY = sectionY * 16;
        if (baseY < world_.minY() || baseY + 15 >= world_.maxY()) {
          errors_[position] = "generated section Y is outside World height";
          return false;
        }
        const int sectionIndex = world_.sectionIndex(baseY);
        if (sectionIndex < 0 || sectionIndex >= world_.sectionCount()) {
          errors_[position] = "generated section cannot map into World storage";
          return false;
        }
        const std::size_t index = static_cast<std::size_t>(sectionIndex);
        World::Section &section = chunk.sections[index];
        section = std::move((*loaded.prebuiltSections)[static_cast<std::size_t>(i)]);
        section.compact();
        // 光照的权威数据在 LightService 里，World 区段不保留原型携带的层。
        section.blockLight.reset();
        section.skyLight.reset();
        chunk.biomeSections[index] =
            std::move((*loaded.prebuiltBiomes)[static_cast<std::size_t>(i)]);
        managed.markSectionWritable(sectionY);
      }
    }
  }

  for (terrain::Section &loadedSection : loaded.sections) {
    const int sectionY = loadedSection.y;
    if (!loadedSection.blockStates && !loadedSection.biomes)
      continue;
    const int baseY = sectionY * 16;
    if (baseY < world_.minY() || baseY + 15 >= world_.maxY()) {
      errors_[position] = "decoded section Y is outside World height";
      return false;
    }
    const int sectionIndex = world_.sectionIndex(baseY);
    if (sectionIndex < 0 || sectionIndex >= world_.sectionCount()) {
      errors_[position] = "decoded section cannot map into World storage";
      return false;
    }
    // 区段是否可作为增量存盘目标：磁盘区块只有携带 block_states 的区段存在补丁目标；
    // 生成模板（encodeProtoChunkToNbt）对全部区段都写了 block_states，包括纯空气段，
    // 因此生成区块的每个区段都必须可写，否则在空区段放置方块会被误判为模板缺失。
    if (loadedSection.blockStates || loaded.generated)
      managed.markSectionWritable(sectionY);
    World::Section &section = chunk.sections[sectionIndex];
    if (loadedSection.biomes && !loadedSection.biomes->palette.empty()) {
      const auto &srcBiomes = *loadedSection.biomes;
      if (srcBiomes.palette.size() == 1) {
        const BiomeId bid = internBiomeId(srcBiomes.palette.front());
        chunk.biomeSections[static_cast<std::size_t>(sectionIndex)].fill(bid);
      } else {
        std::array<BiomeId, 64> palIds{};
        const std::size_t palCount =
            std::min<std::size_t>(srcBiomes.palette.size(), palIds.size());
        for (std::size_t p = 0; p < palCount; ++p)
          palIds[p] = internBiomeId(srcBiomes.palette[p]);
        std::array<BiomeId, 64> cells{};
        for (std::size_t i = 0; i < 64; ++i) {
          const std::size_t cellVal = srcBiomes.cell(i);
          cells[i] = cellVal < palCount ? palIds[cellVal] : palIds[0];
        }
        chunk.biomeSections[static_cast<std::size_t>(sectionIndex)] =
            BiomePalettedContainer::fromValues(cells);
      }
    }
    if (!loadedSection.blockStates)
      continue;
    terrain::PackedBlockStates &packed = *loadedSection.blockStates;
    section.tickingBlockCount = 0;
    section.fluidCount = 0;
    section.resetRandomTickFilter(true);
    section.resetCollisionCounts();
    if (packed.palette.size() == 1) {
      const BlockState::Id id = packed.palette.front().state.id();
      section.setSingleValue(id);
      section.nonEmpty = BlockState::fromId(id).isAir() ? 0 : 4096;
      section.initSingleRandomTick(id);
    } else {
      const std::uint8_t targetBits =
          packed.palette.size() > 256
              ? 16
              : World::minBitsForPaletteSize(packed.palette.size());
      auto storage = World::makeSectionStorageForBits(targetBits);
      std::vector<std::uint8_t> paletteTicking(packed.palette.size(), 0);
      std::vector<std::uint8_t> paletteFluid(packed.palette.size(), 0);
      for (std::size_t i = 0; i < packed.palette.size(); ++i) {
        const BlockState::Id sid = packed.palette[i].state.id();
        paletteTicking[i] = stateIsRandomlyTickingId(sid) ? 1 : 0;
        paletteFluid[i] = blockStateHasFluid(sid) ? 1 : 0;
      }
      std::uint16_t tickingCount = 0;
      std::uint16_t nonEmpty = 0;
      std::uint16_t fluidCount = 0;
      bool outOfRange = false;
      World::visitSectionStorage(storage.get(), [&](auto *block) {
        using BlockT = std::remove_pointer_t<decltype(block)>;
        if constexpr (BlockT::kIsDirect) {
          const std::size_t paletteCount = packed.palette.size();
          for (std::size_t i = 0; i < terrain::PackedBlockStates::CellCount;
               ++i) {
            const std::size_t value = packed.cell(i);
            if (value >= paletteCount) {
              outOfRange = true;
              return;
            }
            const BlockState::Id sid = packed.palette[value].state.id();
            block->setIndexAt(i, static_cast<std::uint16_t>(sid));
            section.noteImportedCollisionCell(packed.palette[value].state.id());
            if (!packed.palette[value].state.isAir())
              ++nonEmpty;
            if (paletteFluid[value])
              ++fluidCount;
            if (paletteTicking[value]) {
              section.noteImportedRandomTickCell(static_cast<int>(i),
                                                 tickingCount);
              ++tickingCount;
            }
          }
        } else {
          const std::size_t paletteCount =
              std::min(packed.palette.size(), BlockT::kPaletteCapacity);
          block->paletteSize = static_cast<std::uint16_t>(paletteCount);
          for (std::size_t i = 0; i < paletteCount; ++i) {
            block->palette[i] = packed.palette[i].state.id();
            block->extra.setTickingIndex(static_cast<std::uint16_t>(i),
                                         paletteTicking[i] != 0);
          }
          for (std::size_t i = 0; i < terrain::PackedBlockStates::CellCount;
               ++i) {
            const std::size_t value = packed.cell(i);
            if (value >= paletteCount) {
              outOfRange = true;
              return;
            }
            block->setIndexAt(i, static_cast<std::uint16_t>(value));
            section.noteImportedCollisionCell(packed.palette[value].state.id());
            if (!packed.palette[value].state.isAir())
              ++nonEmpty;
            if (paletteFluid[value])
              ++fluidCount;
            if (paletteTicking[value]) {
              section.noteImportedRandomTickCell(static_cast<int>(i),
                                                 tickingCount);
              ++tickingCount;
            }
          }
        }
      });
      if (outOfRange) {
        errors_[position] = "decoded palette cell is out of range";
        return false;
      }
      section.nonEmpty = nonEmpty;
      section.tickingBlockCount = tickingCount;
      section.fluidCount = fluidCount;
      section.storageSharedMut() = std::move(storage);
    }
  }
  chunk.refreshRandomTickMask(world_.sectionCount());

  if (!chunk.heightmaps.initialized()) {
    const int totalHeight = world_.sectionCount() * 16;
    static constexpr std::array<HeightmapType, 4> kFinalTypes = {
        HeightmapType::WorldSurface,
        HeightmapType::OceanFloor,
        HeightmapType::MotionBlocking,
        HeightmapType::MotionBlockingNoLeaves,
    };
    std::array<Heightmap, 4> maps = {
        Heightmap(HeightmapType::WorldSurface, world_.minY(), totalHeight),
        Heightmap(HeightmapType::OceanFloor, world_.minY(), totalHeight),
        Heightmap(HeightmapType::MotionBlocking, world_.minY(), totalHeight),
        Heightmap(HeightmapType::MotionBlockingNoLeaves, world_.minY(),
                  totalHeight),
    };
    std::array<bool, 4> needsRebuild{false, false, false, false};
    bool anyRebuild = false;
    for (std::size_t i = 0; i < kFinalTypes.size(); ++i) {
      const auto it = loaded.heightmaps.find(kFinalTypes[i]);
      if (it != loaded.heightmaps.end() &&
          it->second.size() == maps[i].rawData().size()) {
        (void)maps[i].setRawData(it->second, world_.maxY(),
                                 [](int, int, int) { return airState(); });
      } else {
        needsRebuild[i] = true;
        anyRebuild = true;
      }
    }
    if (anyRebuild) {
      int highestSectionPosition = world_.minY();
      for (int section = world_.sectionCount(); section-- > 0;) {
        if (!chunk.sections[section].hasOnlyAir()) {
          highestSectionPosition =
              (world_.minY() >> 4) * 16 + section * 16 + 16;
          break;
        }
      }
      const auto getBlock = [&chunk, this](int x, int y, int z) {
        const int section = world_.sectionIndex(y);
        if (section < 0 || section >= world_.sectionCount())
          return airState();
        const int index = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15);
        return BlockState::fromId(chunk.sections[section].get(index));
      };
      for (std::size_t i = 0; i < kFinalTypes.size(); ++i) {
        if (needsRebuild[i])
          (void)maps[i].setRawData({}, highestSectionPosition, getBlock);
      }
    }
    chunk.heightmaps.assign(std::move(maps));
  }

  chunk.postProcessing.assign(static_cast<std::size_t>(worldSecCount), {});
  if (loaded.generatedProto) {
    const auto &protoPP = loaded.generatedProto->postProcessing();
    for (std::size_t s = 0;
         s < protoPP.size() && s < chunk.postProcessing.size(); ++s) {
      chunk.postProcessing[s] = protoPP[s];
    }
  } else if (!loaded.postProcessing.empty()) {
    for (std::size_t s = 0; s < loaded.postProcessing.size() &&
                            s < chunk.postProcessing.size();
         ++s) {
      chunk.postProcessing[s] = loaded.postProcessing[s];
    }
  } else if (!loaded.postProcessingPositions.empty()) {
    for (const Pos &post : loaded.postProcessingPositions) {
      if (post.y < world_.minY() || post.y >= world_.maxY())
        continue;
      if ((post.x >> 4) != position.x || (post.z >> 4) != position.z)
        continue;
      const int secIdx = world_.sectionIndex(post.y);
      if (secIdx >= 0 && secIdx < worldSecCount) {
        chunk.postProcessing[static_cast<std::size_t>(secIdx)].push_back(
            worldgen::ProtoChunk::packOffsetCoordinates(post.x, post.y,
                                                        post.z));
      }
    }
  }
  const bool hadPostProcessing = chunk.hasPendingPostProcessing();
  chunk.pendingSavedBlockTicks = std::move(pendingBlockTicks);
  chunk.pendingSavedFluidTicks = std::move(pendingFluidTicks);

  std::vector<std::shared_ptr<PistonMovingBlockEntity>> movingPistons;
  if (loaded.blockEntities.empty()) {
    movingPistons.reserve(loaded.movingPistons.size());
    for (const terrain::MovingPistonEntity &decoded : loaded.movingPistons) {
      if (decoded.y < world_.minY() || decoded.y >= world_.maxY()) {
        errors_[position] = "moving piston Y is outside World height";
        return false;
      }
      auto piston = std::make_shared<PistonMovingBlockEntity>();
      piston->pos = {decoded.x, decoded.y, decoded.z};
      piston->movedState = decoded.movedState;
      piston->direction = static_cast<Direction>(decoded.facing);
      piston->extending = decoded.extending;
      piston->source = decoded.source;
      piston->progress = decoded.progressO;
      piston->progressO = decoded.progressO;
      piston->lastTicked = -1;
      movingPistons.push_back(std::move(piston));
    }
  }

  std::vector<std::shared_ptr<Entity>> storedEntities;
  storedEntities.reserve(loaded.entityRecords.size());
  phmap::flat_hash_set<EntityUuid, EntityUuidHash> entityUuids;
  // 单个 GeneralEntityData 的骑乘树：root 进 storedEntities，乘客按 root 之后的顺序紧随其后。
  std::vector<std::shared_ptr<Entity>> treePassengers;
  for (const entity_codec::EntityRecord &record : loaded.entityRecords) {
    std::shared_ptr<Entity> entity;
    EntityUuid uuid{};
    Vec3 position;
    std::visit(
        [&](const auto &decoded) {
          using T = std::decay_t<decltype(decoded)>;
          uuid = decoded.uuid;
          position = {decoded.pos[0], decoded.pos[1], decoded.pos[2]};
          if constexpr (std::is_same_v<T, entity_codec::ItemEntityData>) {
            ItemStack stack = itemStack(decoded.itemId, decoded.itemCount);
            if (stack.empty()) {
              errors_[loaded.position] = "persisted item stack is empty";
              return;
            }
            auto item = std::make_shared<ItemEntity>(
                world_, position, stack,
                Vec3{decoded.motion[0], decoded.motion[1], decoded.motion[2]},
                RestoreFromStorageTag{});
            item->yaw = decoded.rotation[0];
            item->pitch = decoded.rotation[1];
            item->onGround = decoded.onGround;
            item->remainingFireTicks = decoded.fireTicks;
            item->fallDistance = decoded.fallDistance;
            item->age = decoded.age;
            item->pickupDelay = decoded.pickupDelay;
            item->health = decoded.health;
            item->thrower = decoded.thrower;
            item->owner = decoded.owner;
            entity = std::move(item);
          } else if constexpr (std::is_same_v<T,
                                              entity_codec::TntEntityData>) {
            auto tnt = std::make_shared<PrimedTnt>(
                world_, position,
                Vec3{decoded.motion[0], decoded.motion[1], decoded.motion[2]});
            tnt->yaw = decoded.rotation[0];
            tnt->pitch = decoded.rotation[1];
            tnt->onGround = decoded.onGround;
            tnt->remainingFireTicks = decoded.fireTicks;
            tnt->fallDistance = decoded.fallDistance;
            tnt->fuse = decoded.fuse;
            tnt->explosionPower = decoded.explosionPower;
            tnt->blockState = defaultState("tnt");
            tnt->usedPortal = false;
            entity = std::move(tnt);
          } else if constexpr (std::is_same_v<
                                   T, entity_codec::FallingBlockEntityData>) {
            BlockState fallingState = defaultState(decoded.blockId);
            if (const Block *block = findBlockByName(decoded.blockId)) {
              std::uint32_t variant = block->stateDefinition().defaultVariant();
              if (block->stateDefinition().variantOf(decoded.blockProperties,
                                                     variant))
                fallingState = BlockState::fromId(block->firstState() + variant);
            }
            auto falling = std::make_shared<FallingBlockEntity>(
                world_, position, std::move(fallingState));
            falling->setDeltaMovement(
                Vec3{decoded.motion[0], decoded.motion[1], decoded.motion[2]});
            falling->yaw = decoded.rotation[0];
            falling->pitch = decoded.rotation[1];
            falling->onGround = decoded.onGround;
            falling->remainingFireTicks = decoded.fireTicks;
            falling->fallDistance = decoded.fallDistance;
            falling->time = decoded.time;
            falling->dropItem = decoded.dropItem;
            falling->cancelDrop = decoded.cancelDrop;
            falling->hurtEntities = decoded.hurtEntities;
            falling->fallDamagePerDistance =
                decoded.fallDamagePerDistance;
            falling->fallDamageMax = decoded.fallDamageMax;
            entity = std::move(falling);
          } else if constexpr (std::is_same_v<
                                   T, entity_codec::MinecartEntityData>) {
            auto minecart = std::make_shared<Minecart>(world_, position);
            minecart->setDeltaMovement(
                Vec3{decoded.motion[0], decoded.motion[1], decoded.motion[2]});
            minecart->yaw = decoded.rotation[0];
            minecart->pitch = decoded.rotation[1];
            minecart->onGround = decoded.onGround;
            minecart->remainingFireTicks = decoded.fireTicks;
            minecart->fallDistance = decoded.fallDistance;
            minecart->flipped = decoded.flipped;
            minecart->restoreFirstTick(decoded.firstTick);
            entity = std::move(minecart);
          } else if constexpr (std::is_same_v<
                                   T, entity_codec::GeneralEntityData>) {
            // S-1：生物标签的物化必须发生在主线程（installLoaded 由 drain() 调用），
            // I/O 线程只搬运 nbt::Tag。decodeEntityNbt 同时会把 Passengers 递归建成骑乘树。
            entity_codec::DecodedGeneralEntity general =
                entity_codec::decodeStoredEntity(world_, decoded.tag);
            if (general.status != entity_codec::DecodeStatus::Ok ||
                !general.entity) {
              errors_[loaded.position] =
                  "persisted entity cannot be materialized: " + general.detail;
              return;
            }
            uuid = general.entity->uuid;
            position = general.entity->position;
            entity = general.entity;
            treePassengers.clear();
            for (const auto &owned : general.entities) {
              if (owned && owned != entity)
                treePassengers.push_back(owned);
            }
          }
        },
        record.payload);
    if (!entity)
      return false;
    if (uuid == EntityUuid{} || !entityUuids.insert(uuid).second ||
        world_.hasEntityUuid(uuid)) {
      errors_[loaded.position] = "duplicate or zero persisted entity UUID";
      return false;
    }
    entity->uuid = uuid;
    storedEntities.push_back(std::move(entity));
    for (auto &passenger : treePassengers) {
      if (!passenger || passenger->uuid == EntityUuid{} ||
          !entityUuids.insert(passenger->uuid).second ||
          world_.hasEntityUuid(passenger->uuid)) {
        errors_[loaded.position] =
            "duplicate or zero persisted passenger entity UUID";
        return false;
      }
      storedEntities.push_back(std::move(passenger));
    }
    treePassengers.clear();
  }

  if (loaded.isLightOn && !chunk.hasLitLightIdentity() &&
      !chunk.persistedLight.has_value()) {
    PersistedChunkLight persisted;
    persisted.isLightOn = true;
    const int minLightSec = (world_.minY() >> 4) - 1;
    const int maxLightSec = (world_.minY() >> 4) + world_.sectionCount();
    std::size_t lightSecCount = 0;
    for (const terrain::Section &sec : loaded.sections) {
      if ((sec.blockLight || sec.skyLight) && sec.y >= minLightSec &&
          sec.y <= maxLightSec)
        ++lightSecCount;
    }
    persisted.sections.reserve(lightSecCount);
    for (const terrain::Section &sec : loaded.sections) {
      if ((!sec.blockLight && !sec.skyLight) || sec.y < minLightSec ||
          sec.y > maxLightSec)
        continue;
      PersistedLightSection lightSec;
      lightSec.sectionY = sec.y;
      lightSec.blockLight = sec.blockLight;
      lightSec.skyLight = sec.skyLight;
      persisted.sections.push_back(std::move(lightSec));
    }
    chunk.persistedLight = std::move(persisted);
  }
  try {
    const std::vector<ScheduledTick> emptyBlockTicks;
    const std::vector<std::pair<ScheduledTick, FluidRef>> emptyFluidTicks;
    if (!world_.installManagedChunk(position.x, position.z,
                                    std::move(chunk), emptyBlockTicks,
                                    emptyFluidTicks, movingPistons,
                                    storedEntities, {},
                                    loaded.blockEntities, loaded.poiData)) {
      errors_[position] = "World already has a chunk node at this position";
      return false;
    }
  } catch (const std::exception &error) {
    errors_[position] = error.what();
    return false;
  }
  std::shared_ptr<ChunkHolder> holder = world_.chunkMap().findHolder(position);
  if (!holder) {
    errors_[position] = "ChunkHolder missing after installManagedChunk";
    return false;
  }

  for (const auto &ent : storedEntities) {
    if (!ent || ent->isPlayer())
      continue;
    const int ecx = static_cast<int>(std::floor(ent->position.x)) >> 4;
    const int ecz = static_cast<int>(std::floor(ent->position.z)) >> 4;
    if (!ent->persistenceChunkTracked) {
      ent->persistenceChunkTracked = true;
      ++trackedEntityCount_;
    }
    ent->persistenceChunkX = ecx;
    ent->persistenceChunkZ = ecz;
  }

  const auto status = controller_->status(position);
  managed.epoch = status ? status->epoch : loaded.epoch;
  managed.savedDirtyVersion = status ? status->savedDirtyVersion : 0;
  managed.setHasDemand(status ? status->demand
                              : (tickets_.query(position).loadingLevel <=
                                 ticket_levels::FullChunkLevel));
  managed.lastObservedGameTime = world_.gameTime();
  managed.entityDataReady =
      static_cast<bool>(entityStore_) ||
      entityData.status == EntityChunkDataResult::Status::Empty ||
      !loaded.entityRecords.empty();
  managed.entitySlotPresent = loaded.entitySlotPresent;
  managed.poiSlotPresent = loaded.poiSlotPresent;
  managed.entityDataDetail = std::move(entityData.detail);
  managed.initialLightComplete = loaded.isLightOn;
  managed.needsLightSave = world_.lightingEnabled() && !loaded.isLightOn;
  managed.generated = loaded.generated;
  managed.directEncode = loaded.directEncode;
  managed.hadPostProcessing = hadPostProcessing;
  if (managed.needsLightSave &&
      managed.setFlagEdge(ChunkPersistenceState::kPendingLightSave)) {
    pendingLightSave_.insert(position);
  }
  dirtyOffTerrainPois_.erase(position);
  ChunkPersistenceState &fresh = holder->ensurePersistence();
  fresh = std::move(managed);
  managedHolders_.emplace(position, std::move(holder));
  portalFreeColumns_.erase(position);
  const bool deferGeneratedLightDirty =
      loaded.generated && world_.lightingEnabled() && !loaded.isLightOn;
  if (loaded.generated) {
    // 生成区块还没有任何存档副本：
    // - 无论是否等待异步光照收敛，都先递增 dirtyVersion 记录存在未持久化生成内容；
    // - 若光照已关闭或已完成初始光照，立即标脏给生命周期控制器（saveOnlyOnUnload_ 仅推迟积极自动保存，
    //   仍在卸载/关服时落盘）；
    // - 若仍在等待异步光照首次收敛，则暂不提前触发自动保存，待 processLightSaveCompletions 收敛后落盘；
    //   若收敛前发生逐出（evictLoaded / applyTicketUpdate）或关服（close），则立刻同步 markDirty 并以 isLightOn=false 落盘。
    fresh.terrainDirtyVersion = ++fresh.dirtyVersion;
  }
  if (poiStore_) {
    if (const PoiChunkColumn *poiCol =
            world_.pois().findColumn(position.x, position.z);
        poiCol != nullptr && poiCol->dirty) {
      fresh.poiDirty = true;
      fresh.poiDirtyRevision = poiCol->revision;
      if (!deferGeneratedLightDirty)
        ++fresh.dirtyVersion;
    }
  }
  if (!deferGeneratedLightDirty && fresh.dirtyVersion > 0) {
    (void)controller_->markDirty(position, fresh.dirtyVersion);
    if (!saveOnlyOnUnload_ || fresh.poiDirty)
      enqueueAutosaveCandidate(position, fresh);
  }
  errors_.erase(position);
  refreshReadinessAround(position);
  if (managedChunkInstalled)
    managedChunkInstalled(position);
  return true;
}

bool WorldChunkManager::evictLoaded(const ChunkTicketPos &position,
                                    std::uint64_t epoch) {
  auto found = managedHolders_.find(position);
  if (found == managedHolders_.end() || !found->second)
    return false;
  ChunkHolder *holder = found->second.get();
  ChunkPersistenceState *chunkPtr = holder->persistence();
  if (!chunkPtr || chunkPtr->epoch != epoch)
    return false;
  ChunkPersistenceState &chunk = *chunkPtr;
  if (!autoSaveEnabled_ && !closing_.load(std::memory_order_acquire))
    return false;
  std::string reason;
  if (persistenceBlocker(position, reason)) {
    noteDynamicBlocker(position, chunk, std::move(reason));
    return false;
  }
  chunk.clearFlag(ChunkPersistenceState::kDynamicBlocked);
  // A client disconnect can enqueue a chest lid event after the last tick.
  // Only normal evictions can wait one tick for transient block events.
  // removeManagedChunk independently rejects active ticks and generation pins,
  // and we still require all terrain, scheduled ticks and entities to be saved.
  bool allowTransientDrop = closing_.load(std::memory_order_acquire);
  if (!allowTransientDrop && transientUnloadBlocker(position, reason)) {
    if (!chunk.transientEventRetryScheduled) {
      chunk.transientEventRetryScheduled = true;
      chunk.transientEventRetryTime = world_.gameTime() + 1;
      errors_[position] = std::move(reason);
      return false;
    }
    if (world_.gameTime() < chunk.transientEventRetryTime) {
      errors_[position] = std::move(reason);
      return false;
    }
    allowTransientDrop = true;
  }
  if (chunk.isDirty()) {
    if (chunk.inFlightVersion != 0) {
      // 控制器 drain() 可能在 processSaveCompletions() 之前直接触发 evictLoaded()：
      // 先从控制器同步已完成的在途保存版本，再判断是否有更新的未落盘编辑。
      const auto status = controller_->status(position);
      if (status && status->savedDirtyVersion >= chunk.inFlightVersion)
        finishInFlightSave(position, chunk, true, status->savedDirtyVersion);
    }
    if (chunk.isDirty()) {
      chunk.clearFlag(ChunkPersistenceState::kControllerDirtyPending);
      (void)controller_->markDirty(position, chunk.dirtyVersion);
      enqueueDemandSaveCandidate(position, chunk);
      errors_[position] = "dirty managed chunk cannot be evicted";
      return false;
    }
  }
  chunk.clearFlag(ChunkPersistenceState::kControllerDirtyPending);
  std::vector<std::shared_ptr<Entity>> detachedCandidates;
  {
    // 在 removeManagedChunk 递归卸下以本区块为根载具的跨区块骑乘树之前，先收集所有
    // 候选受追踪非玩家实体及其递归乘客；卸载后仅清理已实际脱离 World 的条目，
    // 确保根载具位于邻区块而保留在 World 中的乘客不会被误清。
    const std::vector<Entity *> chunkEntities =
        world_.entitiesInSectionRange(position.x, position.x, position.z,
                                      position.z);
    detachedCandidates.reserve(chunkEntities.size());
    auto collectTree = [&](auto &&self, Entity *entity) -> void {
      if (!entity)
        return;
      if (!entity->isPlayer() && entity->persistenceChunkTracked)
        detachedCandidates.push_back(entity->shared_from_this());
      if (entity->isVehicle()) {
        for (const auto &passenger : entity->getPassengers()) {
          if (passenger)
            self(self, passenger.get());
        }
      }
    };
    for (Entity *entity : chunkEntities)
      collectTree(collectTree, entity);
  }
  if (!world_.removeManagedChunk(position.x, position.z, reason,
                                 allowTransientDrop)) {
    if (reason == "chunk is pinned by active world generation") {
      chunk.transientEventRetryScheduled = true;
      chunk.transientEventRetryTime = world_.gameTime() + 1;
      errors_[position] = std::move(reason);
      return false;
    }
    chunk.blocker = reason;
    errors_[position] = std::move(reason);
    return false;
  }
  for (const std::shared_ptr<Entity> &ent : detachedCandidates) {
    if (ent && ent->persistenceChunkTracked && !ent->isRegisteredInWorld()) {
      ent->persistenceChunkTracked = false;
      ent->persistenceChunkX = 0;
      ent->persistenceChunkZ = 0;
      if (trackedEntityCount_ > 0)
        --trackedEntityCount_;
    }
  }
  if (chunk.hasFlag(ChunkPersistenceState::kCooldownScheduled)) {
    heldSaveCooldowns_.erase({chunk.nextSaveAttempt, position});
    noDemandSaveCooldowns_.erase({chunk.nextSaveAttempt, position});
  }
  if (chunk.clearFlagEdge(ChunkPersistenceState::kSavingInFlight) &&
      inFlightSaveCount_ > 0) {
    --inFlightSaveCount_;
  }
  if (chunk.clearFlagEdge(ChunkPersistenceState::kPendingLightSave))
    pendingLightSave_.erase(position);
  if (chunk.clearFlagEdge(ChunkPersistenceState::kLightNotified))
    lightNotificationQueue_.erase(position);
  if (chunk.clearFlagEdge(ChunkPersistenceState::kTickTimeSensitive))
    tickTimeSensitive_.erase(position);
  holder->clearPersistence();
  managedHolders_.erase(found);
  errors_.erase(position);
  refreshReadinessAround(position);
  if (managedChunkRemoved)
    managedChunkRemoved(position);
  return true;
}

void WorldChunkManager::markChunkDirty(const ChunkTicketPos &position,
                                       ChunkPersistenceState &chunk,
                                       bool terrainDirty) {
  ++chunk.dirtyVersion;
  if (terrainDirty)
    chunk.terrainDirtyVersion = chunk.dirtyVersion;
  if (!chunk.hasDemand()) {
    chunk.clearFlag(ChunkPersistenceState::kControllerDirtyPending);
    (void)controller_->markDirty(position, chunk.dirtyVersion);
    if (chunk.inFlightVersion == 0 &&
        !chunk.hasFlag(ChunkPersistenceState::kSavingInFlight) &&
        chunk.blocker.empty() &&
        !chunk.hasFlag(ChunkPersistenceState::kCooldownScheduled)) {
      const auto now = std::chrono::steady_clock::now();
      if (now < chunk.nextSaveAttempt) {
        deferSaveCandidate(
            position, chunk,
            std::chrono::duration_cast<std::chrono::milliseconds>(
                chunk.nextSaveAttempt - now));
      } else {
        enqueueDemandSaveCandidate(position, chunk);
      }
    }
    return;
  }
  if (chunk.setFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
    pendingControllerDirtySync_.push_back({position, chunk.epoch});
  if (!chunk.hasFlag(ChunkPersistenceState::kAutosaveQueued |
                    ChunkPersistenceState::kCooldownScheduled |
                    ChunkPersistenceState::kSavingInFlight) &&
      chunk.blocker.empty() && !(saveOnlyOnUnload_ && chunk.generated)) {
    enqueueAutosaveCandidate(position, chunk);
  }
}

void WorldChunkManager::flushPendingControllerDirtySync() {
  if (pendingControllerDirtySync_.empty())
    return;
  std::vector<SaveCandidate> pending;
  pending.swap(pendingControllerDirtySync_);
  for (const SaveCandidate &candidate : pending) {
    ChunkPersistenceState *chunk = findManagedChunk(candidate.position);
    if (!chunk || chunk->epoch != candidate.epoch)
      continue;
    if (chunk->clearFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
      (void)controller_->markDirty(candidate.position, chunk->dirtyVersion);
  }
}

void WorldChunkManager::recordBlockMutation(Pos pos,
                                            const BlockState &oldState,
                                            const BlockState &newState) {
  if (!accepting() || oldState == newState)
    return;
  const int cx = pos.x >> 4;
  const int cz = pos.z >> 4;
  World::Chunk *wc = world_.chunkAt(cx, cz);
  ChunkPersistenceState *chunkPtr =
      (wc != nullptr && wc->holder != nullptr) ? wc->holder->persistence()
                                               : nullptr;
  if (!chunkPtr) {
    const auto it = managedHolders_.find(ChunkTicketPos{cx, cz});
    if (it == managedHolders_.end() || !it->second)
      return;
    chunkPtr = it->second->persistence();
  }
  if (!chunkPtr)
    return;
  ChunkPersistenceState &chunk = *chunkPtr;
  const ChunkTicketPos position{cx, cz};
  const int sectionY = pos.y >> 4;
  if (!chunk.isSectionWritable(sectionY)) {
    chunk.blocker = "edited block belongs to a section absent from the save template";
    errors_[position] = chunk.blocker;
  }
  if (!newState.isSchemaState()) {
    chunk.blocker = "edited block state is outside the persistent codec support";
    errors_[position] = chunk.blocker;
  }
  if (wc != nullptr) {
    const int secRel = sectionY - wc->minSectionY();
    if (secRel >= 0 && secRel < 64)
      wc->dirtySectionMask |= (std::uint64_t{1} << secRel);
  }
  if (!chunk.needsLightSave || chunk.initialLightComplete) {
    if (LightService *light = world_.lightService()) {
      const auto table = light->opticalTable();
      if (!table ||
          table->classForState(oldState.id()) !=
              table->classForState(newState.id())) {
        chunk.initialLightComplete = false;
        chunk.needsLightSave = true;
        if (chunk.setFlagEdge(ChunkPersistenceState::kPendingLightSave))
          pendingLightSave_.insert(position);
      }
    }
  }
  if (!chunk.directEncode)
    chunk.markSectionDirty(sectionY);
  markChunkDirty(position, chunk, /*terrainDirty=*/true);
}

void WorldChunkManager::recordTickMutation(Pos pos) {
  if (!accepting() || unpackingSavedTicks_)
    return;
  const int cx = pos.x >> 4;
  const int cz = pos.z >> 4;
  ChunkPersistenceState *chunk = findManagedChunk(cx, cz);
  if (!chunk)
    return;
  const ChunkTicketPos position{cx, cz};
  chunk->lastObservedGameTime = world_.gameTime();
  if (world_.chunkTickCount(cx, cz) != 0) {
    if (chunk->setFlagEdge(ChunkPersistenceState::kTickTimeSensitive))
      tickTimeSensitive_.insert(position);
  } else if (chunk->clearFlagEdge(ChunkPersistenceState::kTickTimeSensitive)) {
    tickTimeSensitive_.erase(position);
  }
  markChunkDirty(position, *chunk, /*terrainDirty=*/true);
}

void WorldChunkManager::recordLightPublished(int chunkX, int chunkZ) {
  if (closed_.load(std::memory_order_acquire))
    return;
  ChunkPersistenceState *chunk = findManagedChunk(chunkX, chunkZ);
  if (chunk && chunk->setFlagEdge(ChunkPersistenceState::kLightNotified))
    lightNotificationQueue_.insert(ChunkTicketPos{chunkX, chunkZ});
}

void WorldChunkManager::processLightSaveCompletions() {
  LightService *light = world_.lightService();
  if (!light || (lightNotificationQueue_.empty() && pendingLightSave_.empty()))
    return;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> candidates;
  candidates.swap(lightNotificationQueue_);
  for (const ChunkTicketPos &position : candidates) {
    if (ChunkPersistenceState *chunk = findManagedChunk(position))
      chunk->clearFlag(ChunkPersistenceState::kLightNotified);
  }
  candidates.insert(pendingLightSave_.begin(), pendingLightSave_.end());
  for (const ChunkTicketPos &position : candidates) {
    ChunkPersistenceState *chunkPtr = findManagedChunk(position);
    if (!chunkPtr) {
      pendingLightSave_.erase(position);
      continue;
    }
    ChunkPersistenceState &chunk = *chunkPtr;
    const World::Chunk *worldChunk = world_.chunkAt(position.x, position.z);
    if (!worldChunk) {
      if (chunk.clearFlagEdge(ChunkPersistenceState::kPendingLightSave))
        pendingLightSave_.erase(position);
      continue;
    }
    const LightService::ChunkStatus lstatus =
        light->chunkStatus(position.x, position.z);
    const auto blockSnap =
        light->latestLayerChunk(LightLayer::Block, position.x, position.z);
    const bool skyEnabled = blockSnap ? blockSnap->skyLightEnabled : true;
    const auto skySnap =
        skyEnabled
            ? light->latestLayerChunk(LightLayer::Sky, position.x, position.z)
            : nullptr;
    const std::uint64_t satisfiedGen =
        skyEnabled
            ? std::min(lstatus.publishedBlockGeneration,
                       lstatus.publishedSkyGeneration)
            : lstatus.publishedBlockGeneration;
    const bool ready =
        lstatus.loaded && !lstatus.pending && lstatus.complete &&
        lstatus.lifecycleEpoch == worldChunk->lightLifecycleEpoch &&
        satisfiedGen >= worldChunk->requiredLightGeneration &&
        blockSnap &&
        blockSnap->lifecycleEpoch == worldChunk->lightLifecycleEpoch &&
        (!skyEnabled ||
         (skySnap && skySnap->lifecycleEpoch == worldChunk->lightLifecycleEpoch));
    if (!ready) {
      // 保留尚未就绪的候选，避免一次性发布通知被无关批次或瞬时 pending 吞掉后永久漏存。
      if (chunk.setFlagEdge(ChunkPersistenceState::kPendingLightSave))
        pendingLightSave_.insert(position);
      continue;
    }

    const std::uint64_t blockRev = blockSnap->revision;
    const std::uint64_t skyRev = skySnap ? skySnap->revision : 0;
    const bool firstBaseline =
        chunk.initialLightComplete && !chunk.initialLightBaselineRecorded;
    if (firstBaseline && blockRev == lstatus.persistedBlockRevision &&
        skyRev == lstatus.persistedSkyRevision) {
      chunk.savedBlockLightRevision = blockRev;
      chunk.savedSkyLightRevision = skyRev;
      chunk.initialLightBaselineRecorded = true;
      chunk.needsLightSave = false;
      if (chunk.clearFlagEdge(ChunkPersistenceState::kPendingLightSave))
        pendingLightSave_.erase(position);
      continue;
    }
    if (firstBaseline || chunk.needsLightSave ||
        blockRev != chunk.savedBlockLightRevision ||
        skyRev != chunk.savedSkyLightRevision) {
      chunk.initialLightComplete = true;
      chunk.needsLightSave = false;
      chunk.initialLightBaselineRecorded = true;
      if (chunk.clearFlagEdge(ChunkPersistenceState::kPendingLightSave))
        pendingLightSave_.erase(position);
      chunk.terrainDirtyVersion = ++chunk.dirtyVersion;
      if (chunk.hasDemand()) {
        if (chunk.setFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
          pendingControllerDirtySync_.push_back({position, chunk.epoch});
        if (!saveOnlyOnUnload_)
          enqueueAutosaveCandidate(position, chunk);
      } else {
        chunk.clearFlag(ChunkPersistenceState::kControllerDirtyPending);
        (void)controller_->markDirty(position, chunk.dirtyVersion);
        if (chunk.inFlightVersion == 0 &&
            !chunk.hasFlag(ChunkPersistenceState::kSavingInFlight) &&
            chunk.blocker.empty() &&
            !chunk.hasFlag(ChunkPersistenceState::kCooldownScheduled)) {
          enqueueDemandSaveCandidate(position, chunk);
        }
      }
    }
  }
}

void WorldChunkManager::recordEntityMutation(Entity &entity,
                                             Vec3 oldPosition,
                                             bool removed) {
  if (!accepting() || entity.isPlayer())
    return;
  const ChunkTicketPos oldChunk =
      entity.persistenceChunkTracked
          ? ChunkTicketPos{entity.persistenceChunkX, entity.persistenceChunkZ}
          : ChunkTicketPos{static_cast<int>(std::floor(oldPosition.x)) >> 4,
                           static_cast<int>(std::floor(oldPosition.z)) >> 4};
  const ChunkTicketPos newChunk{
      static_cast<int>(std::floor(entity.position.x)) >> 4,
      static_cast<int>(std::floor(entity.position.z)) >> 4};

  if (removed) {
    if (entity.persistenceChunkTracked) {
      entity.persistenceChunkTracked = false;
      entity.persistenceChunkX = 0;
      entity.persistenceChunkZ = 0;
      if (trackedEntityCount_ > 0)
        --trackedEntityCount_;
    }
  } else {
    if (!entity.persistenceChunkTracked) {
      entity.persistenceChunkTracked = true;
      ++trackedEntityCount_;
    }
    entity.persistenceChunkX = newChunk.x;
    entity.persistenceChunkZ = newChunk.z;
  }

  const auto touch = [&](const ChunkTicketPos &position) {
    ChunkPersistenceState *chunk = findManagedChunk(position);
    if (chunk)
      markChunkDirty(position, *chunk, /*terrainDirty=*/true);
  };
  touch(oldChunk);
  if (newChunk != oldChunk)
    touch(newChunk);
}

void WorldChunkManager::recordPistonMutation(Pos pos) {
  recordBlockEntityMutation(pos);
}

void WorldChunkManager::recordBlockEntityMutation(Pos pos) {
  if (!accepting())
    return;
  const int cx = pos.x >> 4;
  const int cz = pos.z >> 4;
  ChunkPersistenceState *chunk = findManagedChunk(cx, cz);
  if (!chunk)
    return;
  markChunkDirty(ChunkTicketPos{cx, cz}, *chunk, /*terrainDirty=*/true);
}

void WorldChunkManager::recordPoiMutation(int chunkX, int chunkZ) {
  portalFreeColumns_.erase({chunkX, chunkZ});
  if (!accepting() || !poiStore_)
    return;
  const ChunkTicketPos position{chunkX, chunkZ};
  ChunkPersistenceState *chunk = findManagedChunk(chunkX, chunkZ);
  if (!chunk) {
    // 脱载区块上的 POI 变更（例如村民在地形已卸载后释放床/工作站认领）：
    // 记录到脱载脏集合，在 pump/saveAll/close 时独立刷回 poi/r.x.z.mca。
    dirtyOffTerrainPois_.insert(position);
    return;
  }
  const PoiChunkColumn *col = world_.pois().findColumn(chunkX, chunkZ);
  chunk->poiDirty = true;
  if (col)
    chunk->poiDirtyRevision = col->revision;
  markChunkDirty(position, *chunk, /*terrainDirty=*/false);
}

void WorldChunkManager::finishInFlightSave(const ChunkTicketPos &position,
                                           ChunkPersistenceState &chunk,
                                           bool succeeded,
                                           std::uint64_t completedVersion) {
  if (succeeded) {
    chunk.savedDirtyVersion = std::max(
        chunk.savedDirtyVersion, std::max(completedVersion, chunk.inFlightVersion));
    if (chunk.inFlightTerrainVersion != 0) {
      chunk.savedTerrainVersion =
          std::max(chunk.savedTerrainVersion, chunk.inFlightTerrainVersion);
      chunk.inFlightTerrainVersion = 0;
      chunk.inFlightSectionMask = 0;
      chunk.inFlightSectionOverflow.clear();
    }
    if (chunk.inFlightPoiVersion != 0) {
      chunk.poiSlotPresent = true;
      const PoiChunkColumn *poiCol =
          world_.pois().findColumn(position.x, position.z);
      if (!poiCol || poiCol->revision == chunk.inFlightPoiRevision) {
        chunk.poiDirty = false;
        world_.pois().clearChunkDirty(position.x, position.z);
      }
      chunk.inFlightPoiVersion = 0;
      chunk.inFlightPoiRevision = 0;
    }
    chunk.inFlightVersion = 0;
    chunk.failedVersion = 0;
  } else {
    if (chunk.inFlightTerrainVersion != 0) {
      chunk.retainedSectionMask |= chunk.inFlightSectionMask;
      for (int secY : chunk.inFlightSectionOverflow) {
        if (std::find(chunk.retainedSectionOverflow.begin(),
                      chunk.retainedSectionOverflow.end(),
                      secY) == chunk.retainedSectionOverflow.end()) {
          chunk.retainedSectionOverflow.push_back(secY);
        }
      }
      chunk.inFlightSectionMask = 0;
      chunk.inFlightSectionOverflow.clear();
    }
    chunk.inFlightTerrainVersion = 0;
    chunk.inFlightPoiVersion = 0;
    chunk.inFlightPoiRevision = 0;
    chunk.inFlightVersion = 0;
  }
  if (chunk.clearFlagEdge(ChunkPersistenceState::kSavingInFlight) &&
      inFlightSaveCount_ > 0) {
    --inFlightSaveCount_;
  }
}

void WorldChunkManager::observeTickTime() {
  const std::int64_t now = world_.gameTime();
  if (lastObservedTickTime_ == now)
    return;
  lastObservedTickTime_ = now;
  for (auto it = tickTimeSensitive_.begin(); it != tickTimeSensitive_.end();) {
    const ChunkTicketPos position = *it;
    ++tickTimeEntriesVisited_;
    ChunkPersistenceState *chunk = findManagedChunk(position);
    if (!chunk) {
      it = tickTimeSensitive_.erase(it);
      continue;
    }
    if (chunk->lastObservedGameTime == now) {
      ++it;
      continue;
    }
    if (world_.chunkTickCount(position.x, position.z) == 0) {
      chunk->lastObservedGameTime = now;
      chunk->clearFlag(ChunkPersistenceState::kTickTimeSensitive);
      it = tickTimeSensitive_.erase(it);
      continue;
    }
    if (!chunk->hasDemand()) {
      // 无加载需求的区块已进入卸载/落盘流程，不得随 gameTime 推进反复标脏，
      // 否则异步写盘期间每刻递增 dirtyVersion 会导致无限重试写盘、无法驱逐。
      ++it;
      continue;
    }
    chunk->lastObservedGameTime = now;
    markChunkDirty(position, *chunk, /*terrainDirty=*/true);
    ++it;
  }
}

bool WorldChunkManager::scheduleSave(const ChunkTicketPos &position,
                                     ChunkPersistenceState &chunk,
                                     bool forceRetry) {
  if (!chunk.blocker.empty() || chunk.inFlightVersion != 0 ||
      chunk.hasFlag(ChunkPersistenceState::kSavingInFlight))
    return false;
  const auto now = std::chrono::steady_clock::now();
  if (!forceRetry && now < chunk.nextSaveAttempt)
    return false;
  if (forceRetry) {
    if (chunk.clearFlagEdge(ChunkPersistenceState::kCooldownScheduled)) {
      heldSaveCooldowns_.erase({chunk.nextSaveAttempt, position});
      noDemandSaveCooldowns_.erase({chunk.nextSaveAttempt, position});
    }
    chunk.nextSaveAttempt = {};
    chunk.failedVersion = 0;
  }
  if (!chunk.isDirty())
    return true;
  std::string dynamicReason;
  if (persistenceBlocker(position, dynamicReason)) {
    noteDynamicBlocker(position, chunk, std::move(dynamicReason));
    return false;
  }
  chunk.clearFlag(ChunkPersistenceState::kDynamicBlocked);

  const PoiChunkColumn *poiCol =
      world_.pois().findColumn(position.x, position.z);
  const bool needTerrainSave =
      chunk.terrainDirtyVersion > chunk.savedTerrainVersion ||
      chunk.hasDirtySections() || chunk.hasRetainedSections();
  const bool needPoiSave =
      poiStore_ != nullptr &&
      (chunk.poiDirty || (poiCol != nullptr && poiCol->dirty));

  ChunkLifecycleController::ChunkSavePayload payload;
  payload.writeTerrain = needTerrainSave;
  payload.preserveBlockStateNbt = preserveBlockStateNbt_;
  std::uint64_t maskToSave = 0;
  std::vector<int> overflowToSave;

  if (needTerrainSave) {
    const std::int64_t snapshotTime = world_.gameTime();
    chunk.lastObservedGameTime = snapshotTime;
    const World::Chunk *worldChunk = world_.chunkAt(position.x, position.z);
    if (worldChunk) {
      payload.inhabitedTime = worldChunk->inhabitedTime;
      if (chunk.hadPostProcessing || worldChunk->hasPendingPostProcessing() ||
          chunk.directEncode) {
        payload.postProcessing = worldChunk->postProcessing;
      }
      if (worldChunk->hasBlendingData()) {
        if (const auto *bd = static_cast<const worldgen::BlendingData *>(
                worldChunk->blendingDataRaw().get())) {
          payload.blendingData = *bd;
        }
      }
    }

    static constexpr std::array<HeightmapType, 4> kFinalHeightmaps = {
        HeightmapType::WorldSurface,
        HeightmapType::OceanFloor,
        HeightmapType::MotionBlocking,
        HeightmapType::MotionBlockingNoLeaves,
    };
    auto snapshotResidentHeightmaps = [&]() {
      std::vector<std::pair<std::string, std::vector<std::uint64_t>>> out;
      if (!worldChunk)
        return out;
      out.reserve(kFinalHeightmaps.size());
      for (HeightmapType hmType : kFinalHeightmaps) {
        if (const Heightmap *hm = worldChunk->heightmaps.find(hmType)) {
          const auto raw = hm->rawData();
          out.emplace_back(
              std::string(heightmapSerializationKey(hmType)),
              std::vector<std::uint64_t>(raw.begin(), raw.end()));
        }
      }
      return out;
    };

    if (chunk.directEncode) {
      if (!worldChunk) {
        errors_[position] = "resident direct-encode chunk is missing from World";
        return false;
      }
      auto snap = std::make_shared<DirectChunkTerrainSnapshot>();
      snap->position = position;
      snap->minSectionY = world_.minY() >> 4;
      snap->sectionCount = world_.sectionCount();
      snap->lastUpdate = snapshotTime;
      snap->inhabitedTime = worldChunk->inhabitedTime;
      const std::size_t secCount = static_cast<std::size_t>(snap->sectionCount);
      snap->blockSections.reserve(secCount);
      snap->biomeSections.reserve(secCount);
      for (std::size_t i = 0; i < secCount; ++i) {
        snap->blockSections.push_back(worldChunk->sections[i].blocks.clone());
        snap->biomeSections.push_back(worldChunk->biomeSections[i].clone());
      }
      snap->heightmaps = snapshotResidentHeightmaps();
      if (const auto *sdata = worldgen::findChunkStructureData(*worldChunk);
          sdata && (!sdata->starts.empty() || !sdata->references.empty())) {
        snap->structuresTag =
            worldgen::encodeChunkStructureDataTag(sdata, nullptr);
      }
      payload.directTerrain = std::move(snap);
    } else {
      maskToSave = chunk.dirtySectionMask | chunk.retainedSectionMask;
      overflowToSave = chunk.retainedSectionOverflow;
      for (int secY : chunk.dirtySectionOverflow) {
        if (std::find(overflowToSave.begin(), overflowToSave.end(), secY) ==
            overflowToSave.end()) {
          overflowToSave.push_back(secY);
        }
      }
      if (maskToSave != 0 || !overflowToSave.empty()) {
        if (!worldChunk) {
          errors_[position] = "resident chunk is missing from World";
          return false;
        }
        auto sectionPatches =
            std::make_shared<std::vector<SectionBlockPatchEntry>>();
        sectionPatches->reserve(
            static_cast<std::size_t>(std::popcount(maskToSave)) +
            overflowToSave.size());
        const int worldMinSecY = worldChunk->minSectionY();
        const int worldSecCount = world_.sectionCount();
        std::uint64_t bits = maskToSave;
        while (bits != 0) {
          const unsigned bit = static_cast<unsigned>(std::countr_zero(bits));
          bits &= (bits - 1);
          const int secY = chunk.writableSectionBase + static_cast<int>(bit);
          const int secIdx = secY - worldMinSecY;
          if (secIdx >= 0 && secIdx < worldSecCount) {
            sectionPatches->push_back(
                {secY, worldChunk->sections[static_cast<std::size_t>(secIdx)]
                           .blocks.clone()});
          }
        }
        for (int secY : overflowToSave) {
          const int secIdx = secY - worldMinSecY;
          if (secIdx >= 0 && secIdx < worldSecCount) {
            sectionPatches->push_back(
                {secY, worldChunk->sections[static_cast<std::size_t>(secIdx)]
                           .blocks.clone()});
          }
        }
        if (!sectionPatches->empty())
          payload.sectionPatches = std::move(sectionPatches);
      }
      // Matches 26.1 LevelChunk + SerializableChunkData.java:378-385:
      // serialize the 4 live resident heightmaps on incremental template-patched saves
      // instead of leaving Heightmaps cleared after block edits.
      auto residentHeightmaps = snapshotResidentHeightmaps();
      if (!residentHeightmaps.empty())
        payload.heightmaps = std::move(residentHeightmaps);
    }

    const ChunkTickSnapshot tickSnapshot =
        world_.snapshotChunkTicks(position.x, position.z);
    payload.blockEntities =
        world_.snapshotChunkBlockEntities(position.x, position.z);
    World::ItemEntitySnapshotResult itemSnapshot =
        world_.snapshotChunkItemEntities(position.x, position.z);
    if (itemSnapshot.hasUnsupported) {
      noteDynamicBlocker(position, chunk, std::move(itemSnapshot.detail));
      return false;
    }
    if (!entityStore_ && !itemSnapshot.records.empty()) {
      noteDynamicBlocker(position, chunk, "entity store is unavailable");
      return false;
    }
    if (!itemSnapshot.records.empty() || chunk.entitySlotPresent) {
      if (!itemSnapshot.records.empty())
        chunk.entitySlotPresent = true;
      payload.entityRecords = std::move(itemSnapshot.records);
    }
    ChunkLifecycleController::ChunkTickSaveData tickSave;
    tickSave.snapshotTime = snapshotTime;
    tickSave.ticks.blockTicks.emplace();
    tickSave.ticks.fluidTicks.emplace();
    const std::size_t pendingBlockCount =
        worldChunk ? worldChunk->pendingSavedBlockTicks.size() : 0;
    const std::size_t pendingFluidCount =
        worldChunk ? worldChunk->pendingSavedFluidTicks.size() : 0;
    tickSave.ticks.blockTicks->reserve(pendingBlockCount +
                                       tickSnapshot.blockTicks.size());
    if (worldChunk) {
      for (const terrain::SavedTick &pending :
           worldChunk->pendingSavedBlockTicks) {
        tickSave.ticks.blockTicks->push_back(pending);
      }
    }
    for (const ScheduledTick &tick : tickSnapshot.blockTicks) {
      tickSave.ticks.blockTicks->push_back(
          {tick.block.str(), tick.pos.x, tick.pos.y, tick.pos.z,
           savedDelay(tick.trigger, snapshotTime), tick.priority});
    }
    tickSave.ticks.fluidTicks->reserve(pendingFluidCount +
                                       tickSnapshot.fluidTicks.size());
    if (worldChunk) {
      for (const terrain::SavedTick &pending :
           worldChunk->pendingSavedFluidTicks) {
        tickSave.ticks.fluidTicks->push_back(pending);
      }
    }
    for (const auto &[tick, fluid] : tickSnapshot.fluidTicks) {
      tickSave.ticks.fluidTicks->push_back(
          {fluid.str(), tick.pos.x, tick.pos.y, tick.pos.z,
           savedDelay(tick.trigger, snapshotTime), tick.priority});
    }
    payload.ticks = std::move(tickSave);

    if (LightService *light = world_.lightService()) {
      world_.flushPendingLightCells();
      world_.drainLightPublications();
      const World::Chunk *worldChunk = world_.chunkAt(position.x, position.z);
      const std::uint64_t requiredGen =
          worldChunk ? worldChunk->requiredLightGeneration : 0;
      const LightService::ChunkStatus lstatus =
          light->chunkStatus(position.x, position.z);
      const auto blockSnap =
          light->latestLayerChunk(LightLayer::Block, position.x, position.z);
      const bool skyEnabled = blockSnap ? blockSnap->skyLightEnabled : true;
      const auto skySnap =
          skyEnabled
              ? light->latestLayerChunk(LightLayer::Sky, position.x, position.z)
              : nullptr;
      const std::uint64_t satisfiedGen =
          skyEnabled
              ? std::min(lstatus.publishedBlockGeneration,
                         lstatus.publishedSkyGeneration)
              : lstatus.publishedBlockGeneration;
      const bool lightReady =
          worldChunk && lstatus.loaded && !lstatus.pending &&
          lstatus.complete &&
          lstatus.lifecycleEpoch == worldChunk->lightLifecycleEpoch &&
          satisfiedGen >= requiredGen && blockSnap &&
          blockSnap->lifecycleEpoch == worldChunk->lightLifecycleEpoch &&
          (!skyEnabled ||
           (skySnap &&
            skySnap->lifecycleEpoch == worldChunk->lightLifecycleEpoch));
      auto buildLightPatchFromSnapshots = [&]() {
        terrain::ChunkLightPatch out;
        out.isLightOn = true;
        const int minLightSec = blockSnap->minLightSectionY();
        const int maxLightSec =
            blockSnap->minBlockSectionY + blockSnap->blockSectionCount;
        out.sections.reserve(
            static_cast<std::size_t>(maxLightSec - minLightSec + 1));
        auto extractLayer = [](const LightSectionSnapshot *sec,
                               LightLayer layer,
                               std::optional<std::array<std::uint8_t, 2048>> &dst) {
          if (!sec)
            return;
          const auto &ref = sec->layers[static_cast<std::size_t>(layer)];
          if (ref.isUniform()) {
            // SkyLight 的 Uniform(0) 与 Missing（向下继承）语义不同，必须保留显式全零层；
            // BlockLight 的 Uniform(0) 与 Missing 语义一致，继续省略以保持紧凑。
            if (ref.uniformValue() != 0 || layer == LightLayer::Sky) {
              const std::uint8_t byte = static_cast<std::uint8_t>(
                  ref.uniformValue() | (ref.uniformValue() << 4));
              dst.emplace().fill(byte);
            }
          } else if (ref.isMixed() && ref.shared()) {
            auto &arr = dst.emplace();
            for (std::size_t i = 0; i < 2048; ++i)
              arr[i] = ref.shared()->bytes[i].load(std::memory_order_relaxed);
          }
        };
        for (int secY = minLightSec; secY <= maxLightSec; ++secY) {
          terrain::SectionLightPatch secPatch;
          secPatch.y = static_cast<std::int8_t>(secY);
          extractLayer(blockSnap->section(secY), LightLayer::Block,
                       secPatch.blockLight);
          if (skyEnabled && skySnap)
            extractLayer(skySnap->section(secY), LightLayer::Sky,
                         secPatch.skyLight);
          out.sections.push_back(std::move(secPatch));
        }
        return out;
      };
      const bool lightPendingOrIncomplete =
          lstatus.loaded &&
          (lstatus.pending || lstatus.needsUpdate || !lstatus.complete);
      const bool lightInvalidated =
          !chunk.initialLightComplete || lightPendingOrIncomplete ||
          (chunk.initialLightBaselineRecorded && requiredGen > 0 &&
           satisfiedGen < requiredGen);
      if (lightReady) {
        payload.light = buildLightPatchFromSnapshots();
        chunk.savedBlockLightRevision = blockSnap->revision;
        chunk.savedSkyLightRevision = skySnap ? skySnap->revision : 0;
        chunk.initialLightComplete = true;
        chunk.initialLightBaselineRecorded = true;
        chunk.needsLightSave = false;
        if (chunk.clearFlagEdge(ChunkPersistenceState::kPendingLightSave))
          pendingLightSave_.erase(position);
      } else if (lightInvalidated || chunk.directEncode) {
        // 未通过完整收敛校验时绝不以 isLightOn=1 落盘旧快照，写入 isLightOn=0 并保持待补存队列。
        terrain::ChunkLightPatch lightPatch;
        lightPatch.isLightOn = false;
        chunk.initialLightComplete = false;
        chunk.needsLightSave = true;
        if (chunk.setFlagEdge(ChunkPersistenceState::kPendingLightSave))
          pendingLightSave_.insert(position);
        payload.light = std::move(lightPatch);
      }
    } else if (chunk.directEncode && worldChunk &&
               worldChunk->persistedLight.has_value() &&
               worldChunk->persistedLight->isLightOn) {
      terrain::ChunkLightPatch lightPatch;
      lightPatch.isLightOn = true;
      lightPatch.sections.reserve(worldChunk->persistedLight->sections.size());
      auto copyCompactLayer = [](const CompactLightLayer &layer,
                                 LightLayer kind,
                                 std::optional<std::array<std::uint8_t, 2048>> &out) {
        if (!layer)
          return;
        if (layer.isUniform()) {
          if (layer.uniformValue() != 0 || kind == LightLayer::Sky) {
            const std::uint8_t byte = static_cast<std::uint8_t>(
                layer.uniformValue() | (layer.uniformValue() << 4));
            out.emplace().fill(byte);
          }
        } else if (const auto *ptr = layer.packedPtr()) {
          out.emplace(*ptr);
        }
      };
      for (const PersistedLightSection &sec :
           worldChunk->persistedLight->sections) {
        terrain::SectionLightPatch secPatch;
        secPatch.y = sec.sectionY;
        copyCompactLayer(sec.blockLight, LightLayer::Block,
                         secPatch.blockLight);
        copyCompactLayer(sec.skyLight, LightLayer::Sky, secPatch.skyLight);
        if (secPatch.blockLight || secPatch.skyLight)
          lightPatch.sections.push_back(std::move(secPatch));
      }
      payload.light = std::move(lightPatch);
    }
  }

  std::uint64_t poiRevision = 0;
  if (needPoiSave) {
    poiRevision = poiCol ? poiCol->revision : chunk.poiDirtyRevision;
    if (poiCol) {
      payload.poiBytes = encodePoiChunk(
          position.x, position.z, world_.pois().minSectionY(),
          world_.pois().sectionCount(), *poiCol);
    } else {
      const PoiChunkColumn emptyCol;
      payload.poiBytes = encodePoiChunk(
          position.x, position.z, world_.pois().minSectionY(),
          world_.pois().sectionCount(), emptyCol);
    }
  }

  const std::uint64_t snapshotVersion = chunk.dirtyVersion;
  if (!controller_->requestSavePayload(position, snapshotVersion,
                                       std::move(payload))) {
    errors_[position] = "snapshot version was rejected by lifecycle owner";
    return false;
  }
  chunk.clearFlag(ChunkPersistenceState::kControllerDirtyPending);
  if (needTerrainSave) {
    if (!chunk.directEncode) {
      chunk.inFlightSectionMask = maskToSave;
      chunk.inFlightSectionOverflow = std::move(overflowToSave);
      chunk.dirtySectionMask = 0;
      chunk.dirtySectionOverflow.clear();
      chunk.retainedSectionMask = 0;
      chunk.retainedSectionOverflow.clear();
    }
    chunk.inFlightTerrainVersion = snapshotVersion;
  }
  if (needPoiSave) {
    chunk.inFlightPoiVersion = snapshotVersion;
    chunk.inFlightPoiRevision = poiRevision;
  }
  chunk.inFlightVersion = snapshotVersion;
  if (chunk.setFlagEdge(ChunkPersistenceState::kSavingInFlight)) {
    ++inFlightSaveCount_;
    savingInFlightList_.push_back({position, chunk.epoch});
  }
  errors_.erase(position);
  return true;
}

ChunkTickReadiness WorldChunkManager::computeReadiness(
    const ChunkTicketPos &position) const {
  ChunkTickReadiness result;
  const ChunkDemandSnapshot demand = tickets_.query(position);
  result.loadingLevel = demand.loadingLevel;
  result.simulationLevel = demand.simulationLevel;
  const ChunkPersistenceState *center = findManagedChunk(position);
  result.entityDataReady = center != nullptr && center->entityDataReady;
  if (center != nullptr && !center->entityDataDetail.empty())
    result.limitation = center->entityDataDetail;
  else if (!result.entityDataReady)
    result.limitation = "entity chunk data is not known empty";

  const auto fullRing = [&](int radius) {
    for (int dx = -radius; dx <= radius; ++dx) {
      for (int dz = -radius; dz <= radius; ++dz) {
        const ChunkTicketPos nearby{position.x + dx, position.z + dz};
        if (!isManaged(nearby))
          return false;
        if (tickets_.query(nearby).loadingLevel >
            ticket_levels::FullChunkLevel)
          return false;
      }
    }
    return true;
  };
  // Matches ChunkHolder.updateFutures (ChunkHolder.java:291-297) and
  // ChunkMap.prepareTickingChunk (ChunkMap.java:674-688):
  // postProcessGeneration + startTickingChunk (unpackTicks) trigger on
  // loading-ticket promotion to BLOCK_TICKING (loadingLevel <= 32) once the
  // 3x3 neighborhood is Full, independent of simulationLevel and entityDataReady.
  const bool fullRing1 = fullRing(1);
  result.blockTickPrepared =
      demand.loadingLevel <= ticket_levels::BlockTickingLevel && fullRing1;
  // Note: `blockEventPositionReady` (`ServerLevel.shouldTickBlocksAt`) checks
  // `simulationLevel <= ticket_levels::BlockTickingLevel` directly without
  // waiting for `entityDataReady` or `fullRing(1)`, whereas `blockTicking` /
  // `entityTicking` retain their existing ring/entity-data gates.
  result.blockTicking =
      result.entityDataReady &&
      demand.simulationLevel <= ticket_levels::BlockTickingLevel &&
      fullRing1;
  result.entityTicking =
      result.entityDataReady &&
      demand.simulationLevel <= ticket_levels::EntityTickingLevel &&
      fullRing(2);
  // Matches ChunkMap.forEachBlockTickingChunk (ChunkMap.java:945-955),
  // ChunkMap.prepareTickingChunk (ChunkMap.java:674-688), and
  // DistanceManager.forEachEntityTickingChunk (DistanceManager.java:177-185):
  // random ticks & precipitation only require simulationLevel <= EntityTickingLevel (31)
  // plus a prepared ticking chunk (loadingLevel <= BlockTickingLevel (32) and fullRing(1)),
  // without waiting for entityDataReady or fullRing(2).
  result.randomTicking =
      demand.simulationLevel <= ticket_levels::EntityTickingLevel &&
      result.blockTickPrepared;
  return result;
}

void WorldChunkManager::postProcessChunkGeneration(
    const ChunkTicketPos &position, World::Chunk &worldChunk,
    ChunkPersistenceState &managed) {
  bool processedAny = false;
  const int minSecY = world_.minY() >> 4;
  for (std::size_t s = 0; s < worldChunk.postProcessing.size(); ++s) {
    if (worldChunk.postProcessing[s].empty())
      continue;
    processedAny = true;
    std::vector<std::int16_t> offsets =
        std::move(worldChunk.postProcessing[s]);
    worldChunk.postProcessing[s].clear();
    const int secY = minSecY + static_cast<int>(s);
    for (std::int16_t packed : offsets) {
      const Pos blockPos = worldgen::ProtoChunk::unpackOffsetCoordinates(
          packed, position, secY);
      if (blockPos.y < world_.minY() || blockPos.y >= world_.maxY())
        continue;
      const BlockState blockState = world_.getBlock(blockPos);
      const FluidState fluidState = fluidStateOf(blockState);
      if (!fluidState.isEmpty())
        fluidTick(world_, blockPos, blockState, fluidState);
      if (isLiquidBlock(blockState)) {
        blockState.block().tick(world_, blockPos, blockState, world_.random);
      } else {
        const BlockState blockStateNew =
            world_.updateFromNeighbourShapes(blockPos, blockState);
        if (!(blockStateNew == blockState))
          world_.setBlock(blockPos, blockStateNew, 276);
      }
    }
  }
  if (processedAny) {
    world_.flushPendingLightCells();
    managed.terrainDirtyVersion = ++managed.dirtyVersion;
    const bool deferGeneratedLightDirty =
        managed.generated && world_.lightingEnabled() &&
        !managed.initialLightComplete;
    if (!deferGeneratedLightDirty) {
      if (managed.hasDemand()) {
        if (managed.setFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
          pendingControllerDirtySync_.push_back({position, managed.epoch});
      } else {
        managed.clearFlag(ChunkPersistenceState::kControllerDirtyPending);
        (void)controller_->markDirty(position, managed.dirtyVersion);
      }
      if (!saveOnlyOnUnload_ || !managed.generated)
        enqueueAutosaveCandidate(position, managed);
    }
  }
}

void WorldChunkManager::startTickingChunk(const ChunkTicketPos &position,
                                          World::Chunk &worldChunk,
                                          ChunkPersistenceState &managed) {
  std::vector<terrain::SavedTick> pendingBlocks =
      std::move(worldChunk.pendingSavedBlockTicks);
  worldChunk.pendingSavedBlockTicks.clear();
  std::vector<terrain::SavedTick> pendingFluids =
      std::move(worldChunk.pendingSavedFluidTicks);
  worldChunk.pendingSavedFluidTicks.clear();
  if (pendingBlocks.empty() && pendingFluids.empty())
    return;

  struct UnpackGuard {
    bool &flag;
    explicit UnpackGuard(bool &f) : flag(f) { flag = true; }
    ~UnpackGuard() { flag = false; }
  } guard(unpackingSavedTicks_);

  const std::int64_t now = world_.gameTime();
  std::int64_t blockOrder = -static_cast<std::int64_t>(pendingBlocks.size());
  for (const terrain::SavedTick &tick : pendingBlocks) {
    const BlockRef block(tick.id);
    if (block.empty())
      continue;
    (void)world_.restoreScheduledTick(
        ScheduledTick{{tick.x, tick.y, tick.z},
                      block,
                      wrappingAdd(now, tick.delay),
                      std::clamp(tick.priority, -3, 3),
                      blockOrder++});
  }
  std::int64_t fluidOrder = -static_cast<std::int64_t>(pendingFluids.size());
  for (const terrain::SavedTick &tick : pendingFluids) {
    const FluidRef fluid(tick.id);
    if (fluid.empty())
      continue;
    (void)world_.restoreFluidTick(
        ScheduledTick{{tick.x, tick.y, tick.z},
                      BlockRef{},
                      wrappingAdd(now, tick.delay),
                      std::clamp(tick.priority, -3, 3),
                      fluidOrder++},
        fluid);
  }
  managed.lastObservedGameTime = now;
  if (world_.chunkTickCount(position.x, position.z) != 0 &&
      managed.setFlagEdge(ChunkPersistenceState::kTickTimeSensitive)) {
    tickTimeSensitive_.insert(position);
  }
}

void WorldChunkManager::prepareTickingChunk(const ChunkTicketPos &position) {
  ChunkPersistenceState *managed = findManagedChunk(position);
  if (!managed)
    return;
  World::Chunk *worldChunk = world_.chunkAt(position.x, position.z);
  if (!worldChunk)
    return;
  if (worldChunk->hasPendingPostProcessing())
    postProcessChunkGeneration(position, *worldChunk, *managed);
  // Re-fetch managed pointer in case callbacks changed residency.
  managed = findManagedChunk(position);
  if (!managed)
    return;
  worldChunk = world_.chunkAt(position.x, position.z);
  if (!worldChunk)
    return;
  if (worldChunk->hasPendingSavedTicks())
    startTickingChunk(position, *worldChunk, *managed);
}

void WorldChunkManager::refreshReadinessAround(
    const ChunkTicketPos &position) {
  std::vector<ChunkTicketPos> newlyReady;
  for (int dx = -2; dx <= 2; ++dx) {
    for (int dz = -2; dz <= 2; ++dz) {
      const ChunkTicketPos nearby{position.x + dx, position.z + dz};
      if (isManaged(nearby)) {
        const ChunkTickReadiness next = computeReadiness(nearby);
        readiness_[nearby] = next;
        if (next.blockTickPrepared)
          newlyReady.push_back(nearby);
      } else {
        readiness_.erase(nearby);
      }
    }
  }
  std::sort(newlyReady.begin(), newlyReady.end());
  for (const ChunkTicketPos &readyPos : newlyReady)
    prepareTickingChunk(readyPos);
}

void WorldChunkManager::refreshReadinessForChanges(
    std::span<const ChunkLevelChange> loading,
    std::span<const ChunkLevelChange> simulation) {
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> affected;
  for (const ChunkLevelChange &change : loading) {
    for (int dx = -2; dx <= 2; ++dx)
      for (int dz = -2; dz <= 2; ++dz)
        affected.insert(
            {change.position.x + dx, change.position.z + dz});
  }
  for (const ChunkLevelChange &change : simulation)
    affected.insert(change.position);
  std::vector<ChunkTicketPos> newlyReady;
  for (const ChunkTicketPos &position : affected) {
    if (isManaged(position)) {
      const ChunkTickReadiness next = computeReadiness(position);
      readiness_[position] = next;
      if (next.blockTickPrepared)
        newlyReady.push_back(position);
    } else {
      readiness_.erase(position);
    }
  }
  std::sort(newlyReady.begin(), newlyReady.end());
  for (const ChunkTicketPos &readyPos : newlyReady)
    prepareTickingChunk(readyPos);
}

bool WorldChunkManager::persistenceBlocker(
    const ChunkTicketPos &position, std::string &reason) const {
  return world_.managedChunkPersistenceState(position.x, position.z, reason);
}

bool WorldChunkManager::transientUnloadBlocker(
    const ChunkTicketPos &position, std::string &reason) const {
  return world_.managedChunkTransientUnloadState(position.x, position.z,
                                                 reason);
}

} // namespace tuff
