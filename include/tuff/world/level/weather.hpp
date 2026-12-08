#pragma once
// 对应 26.1 `WeatherData`（持久化天气计时与状态）及 `Level` 运行时平滑雨雪/雷暴强度与天空基准光等级。
#include <memory>

namespace tuff {

// 对应 26.1 `MinecraftServer.weatherData`（`WeatherData`）：
// 多维度服务端共享一份持久化天气标记与倒计时，而 `rainLevel`/`thunderLevel` 保持在各维度本地平滑插值。
struct SharedWeatherData {
  int clearWeatherTime = 0;
  bool raining = false;
  int rainTime = 0;
  bool thundering = false;
  int thunderTime = 0;
};

struct WeatherState {
  int clearWeatherTime = 0;
  bool raining = false;
  int rainTime = 0;
  // 对应 Level.isThundering() / WeatherData.isThundering()。
  bool thundering = false;
  int thunderTime = 0;
  float oRainLevel = 0.0f;
  float rainLevel = 0.0f;
  float oThunderLevel = 0.0f;
  float thunderLevel = 0.0f;
  float baseSkyLightLevel = 15.0f;
  int lastUpdatedSkyDarken = 0;
  // 由 ServerWorldSet 注入的跨维度共享持久化天气状态；独立单 World 下为空，读写本地字段。
  std::shared_ptr<SharedWeatherData> sharedData;
  // 未绑定共享状态时为 true；多维度模式下仅主天气推进维度（Overworld）为 true，
  // 防止多个带天空光的维度在同刻重复递减共享天气计时器。
  bool ownsSharedWeatherCycle = true;
};

} // namespace tuff
