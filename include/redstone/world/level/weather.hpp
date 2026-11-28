#pragma once
// 对应 26.1 `WeatherData`（持久化天气计时与状态）及 `Level` 运行时平滑雨雪/雷暴强度与天空基准光等级。
namespace redstone {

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
};

} // namespace redstone
