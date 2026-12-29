#include "network/container_menu/menu_internal.hpp"
#include "tuff/network/beacon_menu.hpp"
#include "tuff/world/item/item_tags.hpp"

namespace tuff::net {

bool BeaconMenu::isPaymentItem(const ItemStack &stack) {
  if (stack.empty())
    return false;
  const Item *item = stack.item();
  if (!item)
    return false;
  return itemHasTag(*item, kPaymentTag).value_or(false);
}

bool BeaconMenu::updateEffects(std::optional<MobEffectId> primary,
                               std::optional<MobEffectId> secondary,
                               BeaconBlockEntity &beacon, World &world) {
  // 严格对齐 26.1 `BeaconMenu.updateEffects`（BeaconMenu.java:150-157）：
  // 只要付款槽非空，就依次写入 data 1/2（交由 `BeaconBlockEntity::setDataValue`
  // / `filterEffect` 按 `VALID_EFFECTS` 过滤）、扣减 1 个付款物并标记变更。
  // 服务端不在菜单层附加金字塔等级门槛，等级相关的次级效果与增幅逻辑保留在
  // `BeaconBlockEntity` 刻的 `applyEffects` 中。
  if (!hasPayment())
    return false;
  beacon.setDataValue(kDataPrimary, encodeEffect(primary), &world);
  beacon.setDataValue(kDataSecondary, encodeEffect(secondary), &world);
  data[kDataLevels] = beacon.dataValue(kDataLevels);
  data[kDataPrimary] = beacon.dataValue(kDataPrimary);
  data[kDataSecondary] = beacon.dataValue(kDataSecondary);
  // `this.paymentSlot.remove(1)`；PaymentSlot 最大堆叠为 1。
  if (payment.count > 0)
    --payment.count;
  if (payment.count <= 0)
    payment = {};
  // `this.access.execute(Level::blockEntityChanged)`
  storageSetChanged(world, beacon.pos, BlockEntityType::Beacon);
  return true;
}

void MenuController::sendBeaconMenuData(bool force) {
  if (!openContainer_ || !openContainer_->isBeaconMenu ||
      phase_ != Phase::Play || !world_)
    return;
  auto beacon = beaconEntityAt(*world_, openContainer_->pos);
  if (!beacon)
    return;
  auto sendData = [&](int propId, int val) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(static_cast<std::int16_t>(propId));
    out.i16(static_cast<std::int16_t>(val));
    send("container_set_data", std::move(out));
  };
  for (int id = 0; id < BeaconMenu::kDataCount; ++id) {
    const int value = beacon->dataValue(id);
    if (!force && openContainer_->lastBeaconData[static_cast<std::size_t>(id)] ==
                      value)
      continue;
    openContainer_->lastBeaconData[static_cast<std::size_t>(id)] = value;
    sendData(id, value);
  }
}

void Session::handleSetBeaconPacket(Reader &in) {
  // ServerboundSetBeaconPacket：Optional<VarInt> primary + Optional<VarInt> secondary。
  const bool hasPrimary = in.bool_();
  std::optional<int> primaryId;
  if (hasPrimary)
    primaryId = in.varInt();
  const bool hasSecondary = in.bool_();
  std::optional<int> secondaryId;
  if (hasSecondary)
    secondaryId = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid set_beacon");
  configureBeacon(primaryId, secondaryId);
}

void MenuController::configureBeacon(std::optional<int> primaryId, std::optional<int> secondaryId) {

  if (!openContainer_ || !openContainer_->isBeaconMenu || !world_ ||
      phase_ != Phase::Play)
    return;
  const Pos pos = openContainer_->pos;
  if (!world_->isLoaded(pos) || !hasChunk(pos) ||
      !isWithinBlockInteractionRange(pos, 4.0)) {
    closeOpenContainer(true);
    return;
  }
  const BlockState state = world_->getBlock(pos);
  if (!state.is(Blocks::BEACON)) {
    closeOpenContainer(true);
    return;
  }
  auto beacon = beaconEntityAt(*world_, pos);
  if (!beacon)
    return;

  BeaconMenu menu;
  menu.payment = openContainer_->stationSlots[0];
  menu.data = {beacon->levels, beacon->dataValue(BeaconMenu::kDataPrimary),
               beacon->dataValue(BeaconMenu::kDataSecondary)};
  // 数据包里的 VarInt 是 `BuiltInRegistries.MOB_EFFECT` 的注册表 ID（不是容器
  // data 的 +1 编码）；`BeaconMenu.decodeEffect` 只用于 ContainerData。
  const auto primary =
      primaryId ? mobEffectByRegistryId(*primaryId) : std::nullopt;
  const auto secondary =
      secondaryId ? mobEffectByRegistryId(*secondaryId) : std::nullopt;
  if ((primaryId && !primary) || (secondaryId && !secondary))
    return;
  if (!menu.updateEffects(primary, secondary, *beacon, *world_))
    return;
  openContainer_->stationSlots[0] = menu.payment;
  sendBeaconMenuData(true);
  sendContainerContent();
}

} // namespace tuff::net
