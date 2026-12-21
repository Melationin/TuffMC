#include "tuff/simulation/random_tick_access.hpp"

namespace tuff {

std::optional<bool> RandomTickAccess::canSpreadGrassSurvive(BlockState state,
                                                            Pos above) const {
  const BlockState aboveState = getBlock(above);
  if (aboveState.is(Blocks::SNOW)) {
    if (!aboveState.hasProperty("layers"))
      return std::nullopt;
    if (aboveState.getView("layers") == "1")
      return true;
  }
  const auto full = isFullFluid(above);
  if (!full)
    return std::nullopt;
  if (*full)
    return false;
  const auto blocked = lightBlockIntoUp(state, above);
  if (!blocked)
    return std::nullopt;
  return *blocked < 15;
}

RandomTickAccess::SpreadTargetResult
RandomTickAccess::canSpreadGrassTarget(BlockState spreadDefault,
                                       Pos targetAbove) const {
  const auto survives = canSpreadGrassSurvive(spreadDefault, targetAbove);
  if (!survives)
    return SpreadTargetResult::Unsupported;
  if (!*survives)
    return SpreadTargetResult::CannotSpread;
  const auto water = isWaterFluid(targetAbove);
  if (!water)
    return SpreadTargetResult::Unsupported;
  if (*water)
    return SpreadTargetResult::CannotSpread;
  const auto snowy = isSnowySetting(targetAbove);
  if (!snowy)
    return SpreadTargetResult::Unsupported;
  return *snowy ? SpreadTargetResult::SpreadSnowy
                : SpreadTargetResult::SpreadClear;
}

} // namespace tuff
