#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "world/level/internal.hpp"

#include "tuff/core/shapes.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/weather.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/levelgen/climate.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace tuff {
namespace {

int sampleUniformInt(Random &random, int minInclusive, int maxInclusive) {
  return minInclusive + random.nextInt(maxInclusive - minInclusive + 1);
}

worldgen::BiomeClimateProperties fallbackBiomeClimate(std::string_view biomeId) {
  if (biomeId == "minecraft:desert" || biomeId == "minecraft:savanna" ||
      biomeId == "minecraft:savanna_plateau" ||
      biomeId == "minecraft:windswept_savanna" ||
      biomeId == "minecraft:badlands" ||
      biomeId == "minecraft:eroded_badlands" ||
      biomeId == "minecraft:wooded_badlands" ||
      biomeId == "minecraft:the_nether" ||
      biomeId == "minecraft:nether_wastes" ||
      biomeId == "minecraft:soul_sand_valley" ||
      biomeId == "minecraft:crimson_forest" ||
      biomeId == "minecraft:warped_forest" ||
      biomeId == "minecraft:basalt_deltas") {
    return worldgen::BiomeClimateProperties{
        false, 2.0f, worldgen::BiomeTemperatureModifier::None, 0.0f};
  }
  if (biomeId == "minecraft:the_end" || biomeId == "minecraft:end_highlands" ||
      biomeId == "minecraft:end_midlands" ||
      biomeId == "minecraft:small_end_islands" ||
      biomeId == "minecraft:end_barrens" || biomeId == "minecraft:the_void") {
    return worldgen::BiomeClimateProperties{
        false, 0.5f, worldgen::BiomeTemperatureModifier::None, 0.5f};
  }
  if (biomeId == "minecraft:frozen_ocean" ||
      biomeId == "minecraft:deep_frozen_ocean") {
    return worldgen::BiomeClimateProperties{
        true, 0.0f, worldgen::BiomeTemperatureModifier::Frozen, 0.5f};
  }
  if (biomeId == "minecraft:snowy_plains" || biomeId == "minecraft:ice_spikes" ||
      biomeId == "minecraft:frozen_river") {
    return worldgen::BiomeClimateProperties{
        true, 0.0f, worldgen::BiomeTemperatureModifier::None, 0.5f};
  }
  if (biomeId == "minecraft:snowy_taiga") {
    return worldgen::BiomeClimateProperties{
        true, -0.5f, worldgen::BiomeTemperatureModifier::None, 0.4f};
  }
  if (biomeId == "minecraft:snowy_beach") {
    return worldgen::BiomeClimateProperties{
        true, 0.05f, worldgen::BiomeTemperatureModifier::None, 0.3f};
  }
  if (biomeId == "minecraft:snowy_slopes") {
    return worldgen::BiomeClimateProperties{
        true, -0.3f, worldgen::BiomeTemperatureModifier::None, 0.9f};
  }
  if (biomeId == "minecraft:jagged_peaks" ||
      biomeId == "minecraft:frozen_peaks") {
    return worldgen::BiomeClimateProperties{
        true, -0.7f, worldgen::BiomeTemperatureModifier::None, 0.9f};
  }
  if (biomeId == "minecraft:grove") {
    return worldgen::BiomeClimateProperties{
        true, -0.2f, worldgen::BiomeTemperatureModifier::None, 0.8f};
  }
  if (biomeId == "minecraft:taiga") {
    return worldgen::BiomeClimateProperties{
        true, 0.25f, worldgen::BiomeTemperatureModifier::None, 0.8f};
  }
  if (biomeId == "minecraft:windswept_hills" ||
      biomeId == "minecraft:windswept_gravelly_hills" ||
      biomeId == "minecraft:windswept_forest" ||
      biomeId == "minecraft:stony_shore") {
    return worldgen::BiomeClimateProperties{
        true, 0.2f, worldgen::BiomeTemperatureModifier::None, 0.3f};
  }
  return worldgen::BiomeClimateProperties{
      true, 0.8f, worldgen::BiomeTemperatureModifier::None, 0.4f};
}

worldgen::BiomeClimateProperties
resolveBiomeClimate(const World &world, Pos pos) {
  const std::string_view biomeId = world.getBiome(pos);
  if (world.spawnRegistries != nullptr) {
    if (const auto *found = world.spawnRegistries->findBiomeClimate(biomeId))
      return *found;
  }
  return fallbackBiomeClimate(biomeId);
}

Precipitation precipitationForClimate(const worldgen::BiomeClimateProperties &c,
                                      Pos pos, int seaLevel) noexcept {
  if (!c.hasPrecipitation)
    return Precipitation::None;
  return c.coldEnoughToSnow(pos.x, pos.y, pos.z, seaLevel)
             ? Precipitation::Snow
             : Precipitation::Rain;
}

std::vector<ShapeBox> subtractVoxelShapesWorld(const VoxelShape &oldShape,
                                               const VoxelShape &newShape,
                                               Pos pos) {
  constexpr double kEps = 1.0e-9;
  std::vector<ShapeBox> result;
  result.reserve(newShape.size());
  for (const ShapeBox &b : newShape) {
    result.push_back(ShapeBox{pos.x + b.x0 / 16.0, pos.y + b.y0 / 16.0,
                              pos.z + b.z0 / 16.0, pos.x + b.x1 / 16.0,
                              pos.y + b.y1 / 16.0, pos.z + b.z1 / 16.0});
  }
  if (result.empty() || oldShape.empty())
    return result;
  for (const ShapeBox &cutRaw : oldShape) {
    const ShapeBox cut{pos.x + cutRaw.x0 / 16.0, pos.y + cutRaw.y0 / 16.0,
                       pos.z + cutRaw.z0 / 16.0, pos.x + cutRaw.x1 / 16.0,
                       pos.y + cutRaw.y1 / 16.0, pos.z + cutRaw.z1 / 16.0};
    std::vector<ShapeBox> next;
    next.reserve(result.size());
    for (const ShapeBox &cur : result) {
      if (cur.x1 <= cut.x0 + kEps || cur.x0 >= cut.x1 - kEps ||
          cur.y1 <= cut.y0 + kEps || cur.y0 >= cut.y1 - kEps ||
          cur.z1 <= cut.z0 + kEps || cur.z0 >= cut.z1 - kEps) {
        next.push_back(cur);
        continue;
      }
      if (cur.x0 < cut.x0 - kEps)
        next.push_back({cur.x0, cur.y0, cur.z0, cut.x0, cur.y1, cur.z1});
      if (cur.x1 > cut.x1 + kEps)
        next.push_back({cut.x1, cur.y0, cur.z0, cur.x1, cur.y1, cur.z1});
      const double ix0 = std::max(cur.x0, cut.x0);
      const double ix1 = std::min(cur.x1, cut.x1);
      if (ix1 > ix0 + kEps) {
        if (cur.y0 < cut.y0 - kEps)
          next.push_back({ix0, cur.y0, cur.z0, ix1, cut.y0, cur.z1});
        if (cur.y1 > cut.y1 + kEps)
          next.push_back({ix0, cut.y1, cur.z0, ix1, cur.y1, cur.z1});
        const double iy0 = std::max(cur.y0, cut.y0);
        const double iy1 = std::min(cur.y1, cut.y1);
        if (iy1 > iy0 + kEps) {
          if (cur.z0 < cut.z0 - kEps)
            next.push_back({ix0, iy0, cur.z0, ix1, iy1, cut.z0});
          if (cur.z1 > cut.z1 + kEps)
            next.push_back({ix0, iy0, cut.z1, ix1, iy1, cur.z1});
        }
      }
    }
    result = std::move(next);
    if (result.empty())
      break;
  }
  return result;
}

void pushEntitiesUp(const BlockState &oldState, const BlockState &newState,
                    World &world, Pos pos) {
  const VoxelShape oldShape = collisionShape(world, pos, oldState);
  const VoxelShape newShape = collisionShape(world, pos, newState);
  const std::vector<ShapeBox> offsetBoxes =
      subtractVoxelShapesWorld(oldShape, newShape, pos);
  if (offsetBoxes.empty())
    return;

  Aabb bounds{offsetBoxes[0].x0, offsetBoxes[0].y0, offsetBoxes[0].z0,
              offsetBoxes[0].x1, offsetBoxes[0].y1, offsetBoxes[0].z1};
  for (std::size_t i = 1; i < offsetBoxes.size(); ++i) {
    bounds.minX = std::min(bounds.minX, offsetBoxes[i].x0);
    bounds.minY = std::min(bounds.minY, offsetBoxes[i].y0);
    bounds.minZ = std::min(bounds.minZ, offsetBoxes[i].z0);
    bounds.maxX = std::max(bounds.maxX, offsetBoxes[i].x1);
    bounds.maxY = std::max(bounds.maxY, offsetBoxes[i].y1);
    bounds.maxZ = std::max(bounds.maxZ, offsetBoxes[i].z1);
  }

  for (Entity *entity : world.entitiesIn(bounds)) {
    if (!entity || entity->isRemoved() || entity->isSpectator())
      continue;
    const Aabb entityBox = entity->boundingBox();
    if (!entityBox.intersects(bounds))
      continue;
    bool overlapsPart = false;
    for (const ShapeBox &part : offsetBoxes) {
      if (entityBox.maxX > part.x0 && entityBox.minX < part.x1 &&
          entityBox.maxY > part.y0 && entityBox.minY < part.y1 &&
          entityBox.maxZ > part.z0 && entityBox.minZ < part.z1) {
        overlapsPart = true;
        break;
      }
    }
    if (!overlapsPart)
      continue;
    const Aabb movedBox = entityBox.move(0.0, 1.0, 0.0);
    double offset = -1.0;
    for (const ShapeBox &part : offsetBoxes) {
      if (movedBox.maxX > part.x0 + 1.0e-7 &&
          movedBox.minX < part.x1 - 1.0e-7 &&
          movedBox.maxZ > part.z0 + 1.0e-7 &&
          movedBox.minZ < part.z1 - 1.0e-7 &&
          part.y1 <= movedBox.minY + 1.0e-7) {
        offset = std::max(offset, part.y1 - movedBox.minY);
      }
    }
    const double deltaY = 1.0 + offset;
    if (std::abs(deltaY) > 1.0e-9) {
      const Vec3 prevPos = entity->position;
      entity->setPos(prevPos.x, prevPos.y + deltaY, prevPos.z);
      world.synchronizeEntityAfterMove(*entity, prevPos);
    }
  }
}

} // namespace

bool World::canHaveWeather() const noexcept {
  return dimension_.hasWeather && dimension_.hasSkyLight &&
         !dimension_.hasCeiling;
}

void World::setRainLevel(float value) noexcept {
  const float clamped = std::clamp(value, 0.0f, 1.0f);
  weather_.oRainLevel = clamped;
  weather_.rainLevel = clamped;
}

void World::setThunderLevel(float value) noexcept {
  const float clamped = std::clamp(value, 0.0f, 1.0f);
  weather_.oThunderLevel = clamped;
  weather_.thunderLevel = clamped;
}

void World::bindSharedWeather(std::shared_ptr<SharedWeatherData> shared,
                              bool ownsCycle) noexcept {
  weather_.sharedData = std::move(shared);
  weather_.ownsSharedWeatherCycle =
      weather_.sharedData ? ownsCycle : true;
  syncWeatherFromShared();
}

void World::syncWeatherFromShared() noexcept {
  if (!weather_.sharedData)
    return;
  weather_.clearWeatherTime = weather_.sharedData->clearWeatherTime;
  weather_.raining = weather_.sharedData->raining;
  weather_.rainTime = weather_.sharedData->rainTime;
  weather_.thundering = weather_.sharedData->thundering;
  weather_.thunderTime = weather_.sharedData->thunderTime;
}

void World::syncSharedFromWeather() noexcept {
  if (!weather_.sharedData)
    return;
  weather_.sharedData->clearWeatherTime = weather_.clearWeatherTime;
  weather_.sharedData->raining = weather_.raining;
  weather_.sharedData->rainTime = weather_.rainTime;
  weather_.sharedData->thundering = weather_.thundering;
  weather_.sharedData->thunderTime = weather_.thunderTime;
}

void World::setWeatherParameters(int clearTime, int rainTimeVal,
                                 bool isRainingVal,
                                 bool isThunderingVal) noexcept {
  weather_.clearWeatherTime = clearTime;
  weather_.rainTime = rainTimeVal;
  weather_.thunderTime = rainTimeVal; // MinecraftServer.setWeatherParameters sets both.
  weather_.raining = isRainingVal;
  weather_.thundering = isThunderingVal;
  syncSharedFromWeather();
}

void World::prepareWeather() noexcept {
  syncWeatherFromShared();
  if (!canHaveWeather()) {
    weather_.oRainLevel = 0.0f;
    weather_.rainLevel = 0.0f;
    weather_.oThunderLevel = 0.0f;
    weather_.thunderLevel = 0.0f;
    return;
  }
  if (weather_.raining) {
    weather_.oRainLevel = 1.0f;
    weather_.rainLevel = 1.0f;
    if (weather_.thundering) {
      weather_.oThunderLevel = 1.0f;
      weather_.thunderLevel = 1.0f;
    } else {
      weather_.oThunderLevel = 0.0f;
      weather_.thunderLevel = 0.0f;
    }
  } else {
    weather_.oRainLevel = 0.0f;
    weather_.rainLevel = 0.0f;
    weather_.oThunderLevel = 0.0f;
    weather_.thunderLevel = 0.0f;
  }
}

void World::resetWeatherCycle() noexcept {
  syncWeatherFromShared();
  weather_.rainTime = 0;
  weather_.raining = false;
  weather_.thunderTime = 0;
  weather_.thundering = false;
  syncSharedFromWeather();
}

void World::advanceWeatherCycle() {
  syncWeatherFromShared();
  const bool wasRaining = isRaining();
  if (canHaveWeather()) {
    // Matches 26.1 ServerLevel.advanceWeatherCycle (ServerLevel.java:699-759):
    // every weather-capable dimension advances the shared WeatherData timers
    // during its own tick in level order when ADVANCE_WEATHER is enabled.
    if (rules.advanceWeather) {
      int clearTime = weather_.clearWeatherTime;
      int tTime = weather_.thunderTime;
      int rTime = weather_.rainTime;
      bool isThunderingFlag = weather_.thundering;
      bool isRainingFlag = weather_.raining;
      if (clearTime > 0) {
        --clearTime;
        tTime = isThunderingFlag ? 0 : 1;
        rTime = isRainingFlag ? 0 : 1;
        isThunderingFlag = false;
        isRainingFlag = false;
      } else {
        if (tTime > 0) {
          if (--tTime == 0)
            isThunderingFlag = !isThunderingFlag;
        } else if (isThunderingFlag) {
          tTime = sampleUniformInt(random, 3600, 15600);
        } else {
          tTime = sampleUniformInt(random, 12000, 180000);
        }

        if (rTime > 0) {
          if (--rTime == 0)
            isRainingFlag = !isRainingFlag;
        } else if (isRainingFlag) {
          rTime = sampleUniformInt(random, 12000, 24000);
        } else {
          rTime = sampleUniformInt(random, 12000, 180000);
        }
      }
#ifdef TUFF_PLUGIN_LOADER
      // A veto retains the target flag. Expired timers are sampled by the
      // native cycle on the next tick. Forced clear keeps its timer semantics.
      auto decide = [&](plugin::Action &a, bool old, bool &next) {
        if (!a || old == next) return false;
        a.value = next;
        a.flags = weather_.clearWeatherTime > 0;
        if (a.allow()) return true;
        next = old;
        return false;
      };
      plugin::Action thunder(*this, nullptr, TP_THUNDER);
      plugin::Action rain(*this, nullptr, TP_RAIN_TOGGLE);
      const bool thunderAccepted = decide(thunder, weather_.thundering, isThunderingFlag);
      const bool rainAccepted = decide(rain, weather_.raining, isRainingFlag);
#endif
      weather_.thunderTime = tTime;
      weather_.rainTime = rTime;
      weather_.clearWeatherTime = clearTime;
      weather_.thundering = isThunderingFlag;
      weather_.raining = isRainingFlag;
      syncSharedFromWeather();
#ifdef TUFF_PLUGIN_LOADER
      if (thunderAccepted) thunder.finish(true);
      if (rainAccepted) rain.finish(true);
#endif
    }

    weather_.oThunderLevel = weather_.thunderLevel;
    weather_.thunderLevel += weather_.thundering ? 0.01f : -0.01f;
    weather_.thunderLevel = std::clamp(weather_.thunderLevel, 0.0f, 1.0f);

    weather_.oRainLevel = weather_.rainLevel;
    weather_.rainLevel += weather_.raining ? 0.01f : -0.01f;
    weather_.rainLevel = std::clamp(weather_.rainLevel, 0.0f, 1.0f);
  }

#ifdef TUFF_PLUGIN_LOADER
  if (wasRaining != isRaining()) {
    plugin::Action change(*this, nullptr, TP_WEATHER);
    change.value = isRaining();
    change.finish(true);
  }
#endif
  if (observers().weatherEventObserver) {
    if (weather_.oRainLevel != weather_.rainLevel)
      observers().weatherEventObserver(7, weather_.rainLevel, true); // RAIN_LEVEL_CHANGE
    if (weather_.oThunderLevel != weather_.thunderLevel)
      observers().weatherEventObserver(8, weather_.thunderLevel, true); // THUNDER_LEVEL_CHANGE
    if (wasRaining != isRaining()) {
      // ClientboundGameEventPacket: START_RAINING = 1, STOP_RAINING = 2.
      observers().weatherEventObserver(wasRaining ? 2 : 1, 0.0f, false);
      observers().weatherEventObserver(7, weather_.rainLevel, false);
      observers().weatherEventObserver(8, weather_.thunderLevel, false);
    }
  }
}

void World::updateSkyBrightness() noexcept {
  if (skyDarken != weather_.lastUpdatedSkyDarken) {
    const int clamped = skyDarken < 0 ? 0 : (skyDarken > 15 ? 15 : skyDarken);
    weather_.baseSkyLightLevel = 15.0f - static_cast<float>(clamped);
  }
  float skyLight = weather_.baseSkyLightLevel;
  if (canHaveWeather()) {
    const float thunder = getThunderLevel(1.0f);
    const float rain = getRainLevel(1.0f) - thunder;
    if (rain > 0.0f) {
      const float rainValue = skyLight + 0.3125f * (4.0f - skyLight);
      skyLight += rain * (rainValue - skyLight);
    }
    if (thunder > 0.0f) {
      const float thunderValue = skyLight + 0.52734375f * (4.0f - skyLight);
      skyLight += thunder * (thunderValue - skyLight);
    }
  }
  skyDarken = std::clamp(static_cast<int>(15.0f - skyLight), 0, 15);
  weather_.lastUpdatedSkyDarken = skyDarken;
}

Precipitation World::precipitationAt(Pos pos) const {
  if (!isRaining())
    return Precipitation::None;
  if (!canSeeSky(pos))
    return Precipitation::None;
  if (getHeight(HeightmapType::MotionBlocking, pos.x, pos.z) > pos.y)
    return Precipitation::None;
  const worldgen::BiomeClimateProperties climate =
      resolveBiomeClimate(*this, pos);
  return precipitationForClimate(climate, pos, seaLevel);
}

void World::tickPrecipitation(Pos pos) {
  const int topY = getHeight(HeightmapType::MotionBlocking, pos.x, pos.z);
  const Pos topPos{pos.x, topY, pos.z};
  const Pos belowPos{pos.x, topY - 1, pos.z};
  if (!isChunkLoaded(chunkIndex(topPos.x), chunkIndex(topPos.z)))
    return;

  const worldgen::BiomeClimateProperties climate =
      resolveBiomeClimate(*this, topPos);

  // Biome.shouldFreeze(level, belowPos, true)
  if (!climate.warmEnoughToRain(belowPos.x, belowPos.y, belowPos.z, seaLevel) &&
      belowPos.y >= minY_ && belowPos.y < maxY_ &&
      blockBrightness(belowPos).value_or(0) < 10) {
    const BlockState belowState = getBlock(belowPos);
    const FluidState belowFluid = fluidStateOf(belowState);
    if (belowState.is(Blocks::WATER) && belowFluid.isSource()) {
      const auto isWaterAt = [this](Pos p) {
        return fluidHasTag(fluidStateOf(getBlock(p)).getType(),
                           FluidTag::Water);
      };
      const bool surroundedByWater =
          isWaterAt(belowPos.relative(Direction::West)) &&
          isWaterAt(belowPos.relative(Direction::East)) &&
          isWaterAt(belowPos.relative(Direction::North)) &&
          isWaterAt(belowPos.relative(Direction::South));
      if (!surroundedByWater)
        setBlock(belowPos, Blocks::ICE.defaultState(), 3);
    }
  }

  if (!isRaining())
    return;

  // Snow accumulation (ServerLevel.tickPrecipitation + Biome.shouldSnow)
  if (rules.maxSnowAccumulationHeight > 0 &&
      precipitationForClimate(climate, topPos, seaLevel) ==
          Precipitation::Snow &&
      topPos.y >= minY_ && topPos.y < maxY_ &&
      blockBrightness(topPos).value_or(0) < 10) {
    const BlockState topState = getBlock(topPos);
    if (topState.isAir() || topState.is(Blocks::SNOW)) {
      const Pos snowSupportPos = topPos.relative(Direction::Down);
      bool canSurvive = false;
      if (snowSupportPos.y >= minY_) {
        const BlockState supportState = getBlock(snowSupportPos);
        if (!hasBlockTag(supportState, "minecraft:cannot_support_snow_layer")
                 .value_or(false)) {
          canSurvive =
              hasBlockTag(supportState, "minecraft:support_override_snow_layer")
                  .value_or(false) ||
              faceSturdy(*this, snowSupportPos, supportState, Direction::Up,
                         SupportType::Full) ||
              (supportState.is(Blocks::SNOW) &&
               supportState.getView("layers") == "8");
        }
      }
      if (canSurvive) {
        if (topState.is(Blocks::SNOW)) {
          int currentLayers = 1;
          const std::string_view lv = topState.getView("layers");
          if (lv.size() == 1 && lv[0] >= '1' && lv[0] <= '8')
            currentLayers = lv[0] - '0';
          const int limit = std::min(rules.maxSnowAccumulationHeight, 8);
          if (currentLayers < limit) {
            const char digit[2] = {static_cast<char>('0' + currentLayers + 1),
                                   '\0'};
            const BlockState newState = topState.with("layers", digit);
            pushEntitiesUp(topState, newState, *this, topPos);
            setBlock(topPos, newState, 3);
          }
        } else {
          setBlock(topPos, Blocks::SNOW.defaultState(), 3);
        }
      }
    }
  }

  // Cauldron precipitation fill (ServerLevel.tickPrecipitation ->
  // CauldronBlock / LayeredCauldronBlock.handlePrecipitation)
  const worldgen::BiomeClimateProperties belowClimate =
      resolveBiomeClimate(*this, belowPos);
  const Precipitation belowPrecip =
      precipitationForClimate(belowClimate, belowPos, seaLevel);
  if (belowPrecip != Precipitation::None && belowPos.y >= minY_ &&
      belowPos.y < maxY_) {
    const BlockState belowState = getBlock(belowPos);
    belowState.block().handlePrecipitation(*this, belowPos, belowState,
                                           belowPrecip);
  }
}

DifficultyInstance World::currentDifficultyAt(Pos pos) const noexcept {
  std::int64_t localTime = 0;
  float moon = 0.0f;
  const Chunk *chunk = chunkAt(chunkIndex(pos.x), chunkIndex(pos.z));
  if (chunk != nullptr && chunk->loaded) {
    localTime = chunk->inhabitedTime;
    moon = moonBrightness(pos);
  }
  return DifficultyInstance::create(difficulty, overworldClockTime(), localTime,
                                    moon);
}

Pos World::findLightningTargetAround(Pos pos) {
  Pos center{pos.x, getHeight(HeightmapType::MotionBlocking, pos.x, pos.z),
             pos.z};
  if (poiStorage_) {
    const std::optional<PoiPos> rodPos = poiStorage_->findClosest(
        PoiPos{center.x, center.y, center.z}, 128,
        poiTypeMask(PoiTypeId::LightningRod), PoiOccupancy::Any,
        [this](PoiPos p) {
          return p.y == getHeight(HeightmapType::WorldSurface, p.x, p.z) - 1;
        });
    if (rodPos.has_value()) {
      return Pos{rodPos->x, rodPos->y + 1, rodPos->z};
    }
  }

  const Aabb search{static_cast<double>(center.x) - 3.0,
                    static_cast<double>(center.y) - 3.0,
                    static_cast<double>(center.z) - 3.0,
                    static_cast<double>(center.x + 1) + 3.0,
                    static_cast<double>(maxY_ + 1) + 3.0,
                    static_cast<double>(center.z + 1) + 3.0};
  std::vector<LivingEntity *> entities;
  for (Entity *entity : entitiesIn(search)) {
    auto *living = dynamic_cast<LivingEntity *>(entity);
    if (!living || !living->isAlive())
      continue;
    if (!canSeeSky(living->blockPosition()))
      continue;
    entities.push_back(living);
  }
  if (!entities.empty()) {
    LivingEntity *chosen =
        entities[static_cast<std::size_t>(
            random.nextInt(static_cast<int>(entities.size())))];
    return chosen->blockPosition();
  }

  if (center.y == minY_ - 1) {
    center.y += 2;
  }
  return center;
}

void World::tickThunderAtChunk(int chunkX, int chunkZ) {
  if (!isRaining() || !isThundering() || !isChunkLoaded(chunkX, chunkZ))
    return;
  const int blockIdx = nextRandomBlockIndex();
  const Pos samplePos{chunkX * 16 + (blockIdx & 15),
                      minY_ + ((blockIdx >> 8) & 15),
                      chunkZ * 16 + ((blockIdx >> 4) & 15)};
  const Pos pos = findLightningTargetAround(samplePos);
  if (!isRainingAt(pos))
    return;

  const DifficultyInstance localDifficulty = currentDifficultyAt(pos);
  const BlockState below = getBlock(pos.relative(Direction::Down));
  const bool onLightningRod = hasTag(below, BlockTag::LightningRods);
  const bool isTrap =
      rules.spawnMobs &&
      random.nextDouble() <
          static_cast<double>(localDifficulty.getEffectiveDifficulty()) *
              0.01 &&
      !onLightningRod;
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action strike(*this, nullptr, TP_LIGHTNING);
  if (strike) {
    strike.pos = pos;
    strike.flags = unsigned(onLightningRod) | (unsigned(isTrap) << 1);
    if (!strike.allow()) return;
  }
#endif
  if (isTrap) {
    auto horse = std::make_shared<SkeletonHorse>();
    horse->setTrap(true);
    horse->setAge(0);
    horse->setPos(static_cast<double>(pos.x), static_cast<double>(pos.y),
                  static_cast<double>(pos.z));
    horse->oldPosition = horse->position;
    addEntity(std::move(horse));
  }

  auto bolt = std::make_shared<LightningBolt>();
  bolt->setPos(static_cast<double>(pos.x) + 0.5, static_cast<double>(pos.y),
               static_cast<double>(pos.z) + 0.5);
  bolt->oldPosition = bolt->position;
  bolt->setVisualOnly(isTrap);
#ifdef TUFF_PLUGIN_LOADER
  const auto added = addEntity(std::move(bolt));
  if (strike) {
    if (added) strike.uuid = added->uuid;
    strike.finish(bool(added));
  }
#else
  addEntity(std::move(bolt));
#endif
}

} // namespace tuff
