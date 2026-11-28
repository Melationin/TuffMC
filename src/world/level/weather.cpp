#include "world/level/internal.hpp"

#include "redstone/world/level/weather.hpp"
#include "redstone/world/level/world_observers.hpp"
#include "redstone/world/level/spawning/natural_spawner.hpp"
#include "redstone/world/levelgen/climate.hpp"

#include <algorithm>
#include <string_view>

namespace redstone {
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

void World::setWeatherParameters(int clearTime, int rainTimeVal,
                                 bool isRainingVal,
                                 bool isThunderingVal) noexcept {
  weather_.clearWeatherTime = clearTime;
  weather_.rainTime = rainTimeVal;
  weather_.thunderTime = rainTimeVal; // MinecraftServer.setWeatherParameters sets both.
  weather_.raining = isRainingVal;
  weather_.thundering = isThunderingVal;
}

void World::prepareWeather() noexcept {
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
  weather_.rainTime = 0;
  weather_.raining = false;
  weather_.thunderTime = 0;
  weather_.thundering = false;
}

void World::advanceWeatherCycle() {
  const bool wasRaining = isRaining();
  if (canHaveWeather()) {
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
      weather_.thunderTime = tTime;
      weather_.rainTime = rTime;
      weather_.clearWeatherTime = clearTime;
      weather_.thundering = isThunderingFlag;
      weather_.raining = isRainingFlag;
    }

    weather_.oThunderLevel = weather_.thunderLevel;
    weather_.thunderLevel += weather_.thundering ? 0.01f : -0.01f;
    weather_.thunderLevel = std::clamp(weather_.thunderLevel, 0.0f, 1.0f);

    weather_.oRainLevel = weather_.rainLevel;
    weather_.rainLevel += weather_.raining ? 0.01f : -0.01f;
    weather_.rainLevel = std::clamp(weather_.rainLevel, 0.0f, 1.0f);
  }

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
            setBlock(topPos, topState.with("layers", digit), 3);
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

} // namespace redstone
