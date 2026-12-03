#include "network/container_menu/menu_internal.hpp"
#include "tuff/network/beacon_menu.hpp"
#include "tuff/world/item/item_tags.hpp"

namespace tuff::net {

bool BeaconMenu::isPaymentItem(const ItemStack &stack) {
  const Item *item = stack.item();
  if (!item)
    return false;
  return itemHasTag(*item, kPaymentTag).value_or(false);
}

bool BeaconMenu::updateEffects(std::optional<MobEffectId> primary,
                               std::optional<MobEffectId> secondary,
                               BeaconBlockEntity &beacon, World &world) {
  // `if (this.paymentSlot.hasItem())`
  if (!hasPayment())
    return false;
  const int levels = beacon.levels;
  // `BeaconBlockEntity.VALID_EFFECTS` + 等级门槛：primary 只能来自
  // BEACON_EFFECTS[0..levels-1]，secondary 只在 4 级时可选。
  auto tier = [](MobEffectId effect) noexcept {
    switch (effect) {
    case MobEffectId::Speed:
    case MobEffectId::Haste:
      return 0;
    case MobEffectId::Resistance:
    case MobEffectId::JumpBoost:
      return 1;
    case MobEffectId::Strength:
      return 2;
    case MobEffectId::Regeneration:
      return 3;
    default:
      return 99;
    }
  };
  if (primary) {
    if (!BeaconBlockEntity::isValidEffect(*primary) || tier(*primary) >= levels)
      return false;
  }
  if (secondary) {
    if (levels < BeaconBlockEntity::kMaxLevels ||
        !BeaconBlockEntity::isValidEffect(*secondary))
      return false;
  }
  beacon.setDataValue(kDataPrimary, encodeEffect(primary), &world);
  beacon.setDataValue(kDataSecondary, encodeEffect(secondary), &world);
  // `this.paymentSlot.remove(1)`；PaymentSlot 最大堆叠为 1。
  if (payment.count > 0)
    --payment.count;
  if (payment.count <= 0)
    payment = {};
  // `this.access.execute(Level::blockEntityChanged)`
  storageSetChanged(world, beacon.pos, BlockEntityType::Beacon);
  return true;
}

void Session::sendBeaconMenuData(bool force) {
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
