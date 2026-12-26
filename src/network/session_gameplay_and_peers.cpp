#include "tuff/world/entity/decoration/hanging.hpp"
#include "network/session_internal.hpp"
#include "tuff/network/protocol_sync.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world_border.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <numbers>
#include "tuff/world/level/world_observers.hpp"

namespace tuff::net {
using namespace session_detail;

void Session::sendTickTime(double milliseconds, std::int64_t tick, std::size_t samples) {
  if (phase_ != Phase::Play || !std::isfinite(milliseconds) || milliseconds < 0)
    return;
  try {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << "Tick " << tick << ": " << std::fixed << std::setprecision(3)
         << milliseconds << " ms (1s avg, " << samples << " ticks)";
    Writer out;
    // ComponentSerialization accepts a network NBT StringTag for literal text.
    nbtText(out, text.str());
    out.bool_(false); // Ordinary chat, as requested by the user.
    packet(data_.playClientbound.systemChat, std::move(out));
  } catch (const ProtocolError &) {
    disconnect("Tick timing packet failed");
  }
}
void Session::attachCommands(const command::Dispatcher *dispatcher,
                             const command::Context *context) {
  commands_ = dispatcher;
  commandContext_ = context;
}
void Session::sendCommandMessage(const command::Message &message) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  nbtTranslate(out, message.key, message.args);
  out.bool_(false); // ClientboundSystemChatPacket(component, overlay=false).
  packet(data_.playClientbound.systemChat, std::move(out));
}
void Session::sendSystemChat(std::string_view text) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  nbtText(out, std::string(text));
  out.bool_(false);
  packet(data_.playClientbound.systemChat, std::move(out));
}
void Session::sendDisguisedChat(std::string_view senderName,
                                std::string_view message) {
  if (phase_ != Phase::Play || closed())
    return;
  if (data_.playClientbound.disguisedChat < 0 || data_.chatTypeChatId < 0) {
    sendSystemChat("<" + std::string(senderName) + "> " +
                   std::string(message));
    return;
  }
  Writer out;
  nbtText(out, std::string(message));
  out.varInt(data_.chatTypeChatId + 1); // Holder<ChatType> inline registry id
  nbtText(out, std::string(senderName));
  out.bool_(false); // no targetName
  packet(data_.playClientbound.disguisedChat, std::move(out));
}
void Session::setCommandPermissionLevel(int level) {
  options_.commandPermissionLevel = std::clamp(level, 0, 4);
  if (phase_ == Phase::Play && !closed()) {
    sendEntityEvent(options_.playerId,
                    permissionLevelEntityEvent(options_.commandPermissionLevel),
                    EntityEventScope::SelfOnly);
    sendCommands();
  }
}
void Session::sendPlayerInfoUpdateFor(const Session &target,
                                      std::uint8_t actions) {
  if (phase_ != Phase::Play || closed() || actions == 0)
    return;
  Writer info;
  info.u8(actions);
  info.varInt(1);
  session_internal::uuid(info, target.uuid());
  if ((actions & 0x01) != 0) {
    info.string(target.username());
    const auto &props = target.loginProperties();
    info.varInt(static_cast<int>(props.size()));
    for (const auto &prop : props) {
      info.string(prop.name);
      info.string(prop.value);
      info.bool_(prop.signature.has_value());
      if (prop.signature)
        info.string(*prop.signature);
    }
    knownTabUuids_.insert(target.uuid());
    if (const auto pe = target.playerEntity())
      knownPlayerInfo_[pe->id] = target.uuid();
  }
  if ((actions & 0x04) != 0)
    info.varInt(target.gameMode());
  if ((actions & 0x08) != 0)
    info.bool_(target.allowsListing_);
  if ((actions & 0x10) != 0)
    info.varInt(target.latencyMs());
  packet(data_.playClientbound.playerInfoUpdate, std::move(info));
}
void Session::sendPlayerInfoRemoveFor(const Uuid &targetUuid) {
  if (phase_ != Phase::Play || closed())
    return;
  knownTabUuids_.erase(targetUuid);
  for (auto it = knownPlayerInfo_.begin(); it != knownPlayerInfo_.end();) {
    if (it->second == targetUuid)
      it = knownPlayerInfo_.erase(it);
    else
      ++it;
  }
  Writer infoRemove;
  infoRemove.varInt(1);
  session_internal::uuid(infoRemove, targetUuid);
  packet(data_.playClientbound.playerInfoRemove, std::move(infoRemove));
}
bool Session::shouldTrackPeers() const noexcept {
  return options_.trackPeers.value_or(options_.spawnPlayerEntity);
}
std::vector<Session *> Session::collectPeerSessions() const {
  if (options_.peerSessions) {
    std::vector<Session *> out = options_.peerSessions();
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](Session *s) {
                               return !s || s->closed() || s->worldDetached_;
                             }),
              out.end());
    return out;
  }
  if (!homeWorld_)
    return {};
  std::lock_guard<std::mutex> lock(peerRegistryMutex());
  const auto it = peerRegistryMap().find(homeWorld_);
  if (it == peerRegistryMap().end())
    return {};
  std::vector<Session *> out;
  out.reserve(it->second.size());
  for (Session *s : it->second) {
    if (s && !s->closed() && !s->worldDetached_)
      out.push_back(s);
  }
  return out;
}
Session *Session::findPeerByEntityId(int entityId) const {
  for (Session *s : collectPeerSessions()) {
    if (s && s->playerEntity_ && s->playerEntity_->id == entityId)
      return s;
  }
  return nullptr;
}
void Session::registerPeerSession() {
  if (peerRegistered_ || !shouldTrackPeers() || !homeWorld_)
    return;
  std::lock_guard<std::mutex> lock(peerRegistryMutex());
  auto &vec = peerRegistryMap()[homeWorld_];
  if (std::find(vec.begin(), vec.end(), this) == vec.end())
    vec.push_back(this);
  peerRegistered_ = true;
}
void Session::unregisterPeerSession() {
  if (!peerRegistered_)
    return;
  peerRegistered_ = false;
  if (!homeWorld_)
    return;
  std::lock_guard<std::mutex> lock(peerRegistryMutex());
  auto &reg = peerRegistryMap();
  const auto it = reg.find(homeWorld_);
  if (it == reg.end())
    return;
  auto &vec = it->second;
  vec.erase(std::remove(vec.begin(), vec.end(), this), vec.end());
  if (vec.empty())
    reg.erase(it);
}
void Session::broadcastPeerJoin() {
  if (!shouldTrackPeers() || joinedPeerNotified_)
    return;
  joinedPeerNotified_ = true;
  const std::vector<Session *> peers = collectPeerSessions();
  for (Session *peer : peers) {
    if (!peer || peer == this || peer->phase() != Phase::Play || peer->closed())
      continue;
    peer->sendPlayerInfoUpdateFor(*this, 0x1D);
    sendPlayerInfoUpdateFor(*peer, 0x1D);
  }
  nbt::Tag with = nbt::Tag::makeList(10);
  nbt::Tag nameTag = nbt::Tag::makeCompound();
  nameTag.put("text", nbt::Tag::makeString(username_));
  with.asList().push_back(std::move(nameTag));
  nbt::Tag joinMsg = nbt::Tag::makeCompound();
  joinMsg.put("translate", nbt::Tag::makeString("multiplayer.player.joined"));
  joinMsg.put("color", nbt::Tag::makeString("yellow"));
  joinMsg.put("with", std::move(with));
  if (options_.systemChatBroadcast) {
    options_.systemChatBroadcast(joinMsg, false);
  } else {
    sendSystemComponent(joinMsg, false);
    for (Session *peer : peers) {
      if (peer && peer != this && peer->phase() == Phase::Play &&
          !peer->closed()) {
        peer->sendSystemComponent(joinMsg, false);
      }
    }
  }
  if (options_.onSessionJoin)
    options_.onSessionJoin(*this);
}
void Session::broadcastPeerLeave() {
  if (!joinedPeerNotified_)
    return;
  joinedPeerNotified_ = false;
  if (!shouldTrackPeers())
    return;
  const std::vector<Session *> peers = collectPeerSessions();
  for (Session *peer : peers) {
    if (peer && peer != this && peer->phase() == Phase::Play &&
        !peer->closed()) {
      peer->sendPlayerInfoRemoveFor(uuid_);
    }
  }
  nbt::Tag with = nbt::Tag::makeList(10);
  nbt::Tag nameTag = nbt::Tag::makeCompound();
  nameTag.put("text", nbt::Tag::makeString(username_));
  with.asList().push_back(std::move(nameTag));
  nbt::Tag leaveMsg = nbt::Tag::makeCompound();
  leaveMsg.put("translate", nbt::Tag::makeString("multiplayer.player.left"));
  leaveMsg.put("color", nbt::Tag::makeString("yellow"));
  leaveMsg.put("with", std::move(with));
  if (options_.systemChatBroadcast) {
    options_.systemChatBroadcast(leaveMsg, false);
  } else {
    for (Session *peer : peers) {
      if (peer && peer != this && peer->phase() == Phase::Play &&
          !peer->closed()) {
        peer->sendSystemComponent(leaveMsg, false);
      }
    }
  }
}
void Session::broadcastPeerPlayerInfoUpdate(std::uint8_t actions) {
  if (!shouldTrackPeers() || actions == 0)
    return;
  for (Session *peer : collectPeerSessions()) {
    if (peer && peer != this && peer->phase() == Phase::Play && !peer->closed())
      peer->sendPlayerInfoUpdateFor(*this, actions);
  }
}
void Session::handleClientInformation(Reader &in) {
  const std::string language = in.string(16);
  const int rawViewDist = static_cast<int>(static_cast<std::int8_t>(in.u8()));
  const int chatVis = in.varInt();
  const bool chatColors = in.bool_();
  const std::uint8_t modelCustom = in.u8();
  const int mainHand = in.varInt();
  const bool textFilteringEnabled = in.bool_();
  const bool allowsListing = in.bool_();
  const int particleStatus = in.varInt();
  if (chatVis < 0 || chatVis > 2 || mainHand < 0 || mainHand > 1 ||
      particleStatus < 0 || particleStatus > 2 || !in.empty()) {
    throw ProtocolError("invalid client_information");
  }
  clientLanguage_ = language;
  clientViewDistance_ = std::clamp(rawViewDist, 1, 32);
  chatVisibility_ = chatVis;
  chatColors_ = chatColors;
  playerModelCustomisation_ = modelCustom;
  playerMainHand_ = mainHand;
  textFilteringEnabled_ = textFilteringEnabled;
  const bool listingChanged = (allowsListing_ != allowsListing);
  allowsListing_ = allowsListing;
  particleStatus_ = particleStatus;
  const int oldEffective = effectiveViewDistance_;
  effectiveViewDistance_ =
      std::clamp(clientViewDistance_, 1, std::max(1, options_.viewDistance));
  if (playerEntity_) {
    playerEntity_->entityData().set(ServerPlayer::kDataPlayerMainHandId,
                                    playerMainHand_);
    playerEntity_->entityData().set(
        ServerPlayer::kDataPlayerModeCustomisationId,
        static_cast<std::int8_t>(playerModelCustomisation_));
    playerEntity_->setTextFilteringEnabled(textFilteringEnabled_);
  }
  if (phase_ == Phase::Play && !closed()) {
    if (effectiveViewDistance_ != oldEffective) {
      Writer rad;
      rad.varInt(effectiveViewDistance_);
      send("set_chunk_cache_radius", std::move(rad));
      refreshChunkView(true);
    }
    if (listingChanged) {
      sendPlayerInfoUpdateFor(*this, 0x08);
      if (shouldTrackPeers())
        broadcastPeerPlayerInfoUpdate(0x08);
    }
  }
}
void Session::handleChatPacket(Reader &in) {
  const std::string message = in.string(256);
  (void)in.i64(); // timeStamp
  (void)in.i64(); // salt
  if (in.bool_())
    (void)in.raw(256); // MessageSignature
  const int offset = in.varInt();
  (void)in.raw(3); // acknowledged FixedBitSet(20)
  (void)in.u8();   // checksum
  if (offset < 0 || !in.empty())
    throw ProtocolError("invalid chat");
  for (unsigned char c : message) {
    if (c < 0x20 || c == 0x7F) {
      disconnect("Illegal characters in chat");
      return;
    }
  }
  if (options_.chatBroadcast) {
    options_.chatBroadcast(username_, message);
    return;
  }
  if (shouldTrackPeers()) {
    bool sentSelf = false;
    for (Session *peer : collectPeerSessions()) {
      if (!peer || peer->phase() != Phase::Play || peer->closed())
        continue;
      if (peer == this)
        sentSelf = true;
      if (peer->chatVisibility_ != 2)
        peer->sendDisguisedChat(username_, message);
    }
    if (!sentSelf && chatVisibility_ != 2)
      sendDisguisedChat(username_, message);
  } else if (chatVisibility_ != 2) {
    sendDisguisedChat(username_, message);
  }
}
void Session::handleSignedChatCommandPacket(Reader &in) {
  const std::string command = in.string(32767);
  (void)in.i64(); // timeStamp
  (void)in.i64(); // salt
  const int argSigCount = in.varInt();
  if (argSigCount < 0 || argSigCount > 8)
    throw ProtocolError("invalid chat_command_signed argument signatures");
  for (int i = 0; i < argSigCount; ++i) {
    (void)in.string(16);
    (void)in.raw(256);
  }
  const int offset = in.varInt();
  (void)in.raw(3); // acknowledged FixedBitSet(20)
  (void)in.u8();   // checksum
  if (offset < 0 || !in.empty())
    throw ProtocolError("invalid chat_command_signed");
  runCommand(command);
}
void Session::handleChatAckPacket(Reader &in) {
  const int offset = in.varInt();
  if (offset < 0 || !in.empty())
    throw ProtocolError("invalid chat_ack");
}
void Session::sendSystemComponent(const nbt::Tag &component, bool overlay) {
  if (phase_ != Phase::Play)
    return;
  auto writeComponent = [&](Writer &out) {
    if (component.isString()) {
      nbtText(out, component.asString());
    } else if (component.isCompound()) {
      out.raw(nbt::writeNetwork(component));
    } else {
      nbtText(out, "");
    }
  };
  Writer out;
  writeComponent(out);
  out.bool_(overlay);
  packet(data_.playClientbound.systemChat, std::move(out));
}
void Session::sendTitle(const TitleBroadcast &title) {
  if (phase_ != Phase::Play)
    return;
  auto writeComponent = [&](Writer &out) {
    if (title.component.isString()) {
      nbtText(out, title.component.asString());
    } else if (title.component.isCompound()) {
      out.raw(nbt::writeNetwork(title.component));
    } else {
      nbtText(out, "");
    }
  };
  switch (title.action) {
  case TitleAction::Clear:
  case TitleAction::Reset: {
    Writer out;
    out.bool_(title.action == TitleAction::Reset);
    send("clear_titles", std::move(out));
    break;
  }
  case TitleAction::Title: {
    Writer out;
    writeComponent(out);
    send("set_title_text", std::move(out));
    break;
  }
  case TitleAction::Subtitle: {
    Writer out;
    writeComponent(out);
    send("set_subtitle_text", std::move(out));
    break;
  }
  case TitleAction::ActionBar: {
    Writer out;
    writeComponent(out);
    send("set_action_bar_text", std::move(out));
    break;
  }
  case TitleAction::Times: {
    Writer out;
    out.i32(title.fadeIn);
    out.i32(title.stay);
    out.i32(title.fadeOut);
    send("set_titles_animation", std::move(out));
    break;
  }
  }
}
void Session::teleportPlayer(Vec3 pos, float yaw, float pitch) {
  clientIsFloating_ = false;
  aboveGroundTickCount_ = 0;
  position_ = pos;
  yaw_ = yaw;
  pitch_ = pitch;
  if (playerEntity_) {
    playerEntity_->yaw = yaw;
    playerEntity_->pitch = pitch;
    playerEntity_->setYHeadRot(yaw);
    playerEntity_->yHeadRotO = yaw;
    playerEntity_->setPos(pos);
    playerEntity_->setOldPosAndRot();
  }
  if (phase_ != Phase::Play)
    return;
  sendTeleportPosition(0);
}

void Session::sendTeleportPosition(int relativeFlags) {
  clientIsFloating_ = false;
  aboveGroundTickCount_ = 0;
  awaitingTeleportFlags_ = relativeFlags;
  awaitingTeleportTime_ = playTickCount_;
  awaitingTeleportPos_ = position_;
  teleportPending_ = true;
  if (++pendingTeleportId_ == std::numeric_limits<int>::max())
    pendingTeleportId_ = 0;
  Writer tp;
  tp.varInt(pendingTeleportId_);
  positionPacket(tp, position_, {}, relativeFlags ? 0.0f : yaw_,
                 relativeFlags ? 0.0f : pitch_, relativeFlags);
  packet(data_.playClientbound.playerPosition, std::move(tp));
}
void Session::registerAdminBroadcast() {
  if (!world_)
    return;
  world_->registerAdminBroadcastListener(
      this, [this](const World::AdminCommandBroadcast &broadcast,
                   const void *sourceOwner) {
        if (sourceOwner == this || phase_ != Phase::Play ||
            options_.commandPermissionLevel < 2 || !world_ ||
            !world_->rules.sendCommandFeedback) {
          return;
        }
        nbt::Tag senderTag = nbt::Tag::makeCompound();
        senderTag.put("text", nbt::Tag::makeString(broadcast.senderName));
        nbt::Tag msgTag = nbt::Tag::makeCompound();
        msgTag.put("translate", nbt::Tag::makeString(broadcast.key));
        if (!broadcast.args.empty()) {
          nbt::Tag argList = nbt::Tag::makeList(8);
          for (const std::string &arg : broadcast.args)
            argList.asList().push_back(nbt::Tag::makeString(arg));
          msgTag.put("with", std::move(argList));
        }
        nbt::Tag withList = nbt::Tag::makeList(10);
        withList.asList().push_back(std::move(senderTag));
        withList.asList().push_back(std::move(msgTag));
        nbt::Tag adminTag = nbt::Tag::makeCompound();
        adminTag.put("translate", nbt::Tag::makeString("chat.type.admin"));
        adminTag.put("color", nbt::Tag::makeString("gray"));
        adminTag.put("italic", nbt::Tag::makeByte(1));
        adminTag.put("with", std::move(withList));
        sendSystemComponent(adminTag, false);
      });
}

void Session::unregisterAdminBroadcast() {
  if (world_)
    world_->unregisterAdminBroadcastListener(this);
}

std::vector<ItemStack> Session::unreturnedMenuItems() const {
  std::vector<ItemStack> out;
  if (!carriedItem_.empty())
    out.push_back(carriedItem_);
  for (const ItemStack &craftSlot : craftingGrid_) {
    if (!craftSlot.empty())
      out.push_back(craftSlot);
  }
  for (const ItemStack &extra : unreturnedOverflowItems_) {
    if (!extra.empty())
      out.push_back(extra);
  }
  return out;
}

void Session::restoreUnreturnedMenuItems(const std::vector<ItemStack> &items) {
  if (items.empty())
    return;
  bool anyChanged = false;
  for (ItemStack st : items) {
    if (st.empty())
      continue;
    ItemStack rem = returnItemToInventory(std::move(st));
    anyChanged = true;
    if (!rem.empty())
      unreturnedOverflowItems_.push_back(std::move(rem));
  }
  if (anyChanged) {
    syncHeldEquipment();
    if (phase_ == Phase::Play && !closed() && !detachingFromWorld_)
      sendPlayerInventoryContent();
  }
}

void Session::closeCurrentContainer(bool notifyClient) {
  if (openContainer_) {
    if (openContainer_->isVehicleInventoryMenu)
      closeVehicleInventoryContainer(notifyClient);
    else
      closeAnyOpenContainer(notifyClient);
  }
  // Always drain player inventory (cid == 0) cursor + 2x2 crafting grid items
  // even when no external container is open (aligns with vanilla
  // InventoryMenu.removed -> AbstractContainerMenu.removed).
  // Never silently clear a slot whose remainder could neither fit in inventory
  // nor be dropped into a loaded chunk.
  const bool keepInv = world_ && world_->rules.keepInventory;
  const bool dropInsteadOfReturn =
      playerEntity_ && !playerEntity_->isAlive() && !keepInv;
  auto returnOrDrop = [&](ItemStack &s) {
    if (s.empty())
      return;
    if (dropInsteadOfReturn) {
      if (EnchantmentHelper::shouldVanishOnDeath(s)) {
        s = {};
      } else if (world_ &&
                 world_->isChunkLoaded(chunkCoord(position_.x),
                                       chunkCoord(position_.z)) &&
                 playerEntity_->drop(*world_, s, true, false) != nullptr) {
        s = {};
      }
      // If the chunk is unloaded and drop could not occur, preserve `s` so it
      // is never silently discarded.
    } else {
      s = returnItemToInventory(std::move(s));
    }
  };
  bool drainedPlayerMenu = false;
  if (!carriedItem_.empty()) {
    returnOrDrop(carriedItem_);
    drainedPlayerMenu = true;
  }
  for (ItemStack &craftSlot : craftingGrid_) {
    if (!craftSlot.empty()) {
      returnOrDrop(craftSlot);
      drainedPlayerMenu = true;
    }
  }
  craftingOutput_ = {};
  invQuickCraftMode_ = -1;
  invQuickCraftEvent_ = 0;
  invQuickCraftSlots_.clear();
  bundleSelectedItems_.clear();
  if (drainedPlayerMenu) {
    syncHeldEquipment();
    if (notifyClient && phase_ == Phase::Play && !closed() &&
        !detachingFromWorld_) {
      sendPlayerInventoryContent();
    }
  }
}

Entity *Session::findOpenVehicle() const {
  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu || !world_ ||
      !playerEntity_ || playerEntity_->isRemoved()) {
    return nullptr;
  }
  const int eid = openContainer_->vehicleEntityId;
  for (const auto &e : world_->entities) {
    if (!e || e->id != eid || e->isRemoved() || !e->isAlive())
      continue;
    if (!playerEntity_->isWithinEntityInteractionRange(*e, 4.0))
      return nullptr;
    if (openContainer_->isMountMenu) {
      const auto *horse = dynamic_cast<const AbstractHorse *>(e.get());
      if (!horse)
        return nullptr;
      const auto *chested = dynamic_cast<const AbstractChestedHorse *>(horse);
      if (2 + mountChestSlotCount(chested) != openContainer_->slotCount)
        return nullptr;
    } else if (!dynamic_cast<const ContainerEntity *>(e.get())) {
      return nullptr;
    }
    return e.get();
  }
  return nullptr;
}

bool Session::openVehicleInventory(std::shared_ptr<Entity> veh) {
  if (phase_ != Phase::Play || !world_ || !playerEntity_ ||
      playerEntity_->isRemoved()) {
    return false;
  }
  if (!veh || veh->isRemoved() || !veh->isAlive())
    return false;

  if (auto *horse = dynamic_cast<AbstractHorse *>(veh.get())) {
    if (!horse->isTamed() && dynamic_cast<CamelHusk *>(horse) == nullptr)
      return false;
    closeCurrentContainer(false);
    const int cid = nextContainerId_;
    nextContainerId_ = (nextContainerId_ % 100) + 1;
    const auto *chested = dynamic_cast<const AbstractChestedHorse *>(horse);
    const int chestSlots = mountChestSlotCount(chested);

    OpenContainer opened;
    opened.containerId = cid;
    opened.menuTypeId = -1;
    opened.slotCount = 2 + chestSlots;
    opened.stateId = 1;
    opened.isVehicleInventoryMenu = true;
    opened.isMountMenu = true;
    opened.vehicleEntityId = horse->id;
    opened.mountInventoryColumns = chestSlots / 3;
    openContainer_ = std::move(opened);

    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(openContainer_->mountInventoryColumns);
    openOut.i32(horse->id);
    send("mount_screen_open", std::move(openOut));
    sendVehicleInventoryContent();
    return true;
  }

  if (auto *ce = dynamic_cast<ContainerEntity *>(veh.get());
      ce && (dynamic_cast<ChestBoat *>(veh.get()) ||
             dynamic_cast<AbstractMinecartContainer *>(veh.get()))) {
    closeCurrentContainer(false);
    const int cid = nextContainerId_;
    nextContainerId_ = (nextContainerId_ % 100) + 1;

    OpenContainer opened;
    opened.containerId = cid;
    const bool hopper = dynamic_cast<MinecartHopper *>(veh.get()) != nullptr;
    opened.type = hopper ? BlockEntityType::Hopper : BlockEntityType::Chest;
    opened.menuTypeId =
        blockEntityTypeDesc(opened.type).menuTypeId(ce->containerSize());
    opened.slotCount = ce->containerSize();
    opened.stateId = 1;
    opened.isVehicleInventoryMenu = true;
    opened.isMountMenu = false;
    opened.vehicleEntityId = veh->id;
    openContainer_ = std::move(opened);

    std::string title = "Chest Boat";
    if (dynamic_cast<const ChestRaft *>(veh.get()))
      title = "Chest Raft";
    else if (dynamic_cast<const MinecartChest *>(veh.get()))
      title = "Minecart with Chest";
    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(openContainer_->menuTypeId);
    nbtText(openOut, hopper ? "Minecart with Hopper" : title);
    send("open_screen", std::move(openOut));
    sendVehicleInventoryContent();
    if (!hopper) {
      world_->gameEvent(GameEventId::ContainerOpen, veh->position,
                        GameEventContext::of(playerEntity_.get()));
      PiglinAi::angerNearbyPiglins(*world_, *playerEntity_, true);
    }
    return true;
  }
  return false;
}

void Session::sendVehicleInventoryContent() {
  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu ||
      phase_ != Phase::Play) {
    return;
  }
  Entity *veh = findOpenVehicle();
  if (!veh) {
    closeVehicleInventoryContainer(true);
    return;
  }
  const int ext = openContainer_->slotCount;
  Writer out;
  out.varInt(openContainer_->containerId);
  out.varInt(openContainer_->stateId);
  out.varInt(ext + 36);
  if (openContainer_->isMountMenu) {
    const auto *horse = static_cast<const AbstractHorse *>(veh);
    const auto *chested = dynamic_cast<const AbstractChestedHorse *>(horse);
    stack(out, horse->getItemBySlot(EquipmentSlot::Saddle));
    stack(out, horse->getItemBySlot(EquipmentSlot::Body));
    for (int i = 2; i < ext; ++i) {
      const int idx = i - 2;
      if (chested && idx < static_cast<int>(chested->chestInventory().size()))
        stack(out, chested->chestInventory()[static_cast<std::size_t>(idx)]);
      else
        stack(out, ItemStack{});
    }
  } else {
    const auto *ce = dynamic_cast<const ContainerEntity *>(veh);
    auto &snapshot = openContainer_->vehicleContents;
    snapshot.resize(ext);
    for (int i = 0; i < ext; ++i) {
      snapshot[i] = ce->getContainerItem(i);
      stack(out, snapshot[i]);
    }
  }
  for (int i = 9; i <= 35; ++i)
    stack(out, inventory_[i]);
  for (int i = 0; i <= 8; ++i)
    stack(out, inventory_[i]);
  stack(out, carriedItem_);
  send("container_set_content", std::move(out));
}

void Session::syncVehicleInventoryContainer() {
  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu ||
      phase_ != Phase::Play) {
    return;
  }
  auto *vehicle = findOpenVehicle();
  if (!vehicle) {
    closeVehicleInventoryContainer(true);
    return;
  }
  // Hoppers and other players can mutate an open cart between clicks.
  if (auto *cargo = dynamic_cast<ContainerEntity *>(vehicle)) {
    const auto &sent = openContainer_->vehicleContents;
    for (int i = 0; i < cargo->containerSize(); ++i) {
      if (sent[i] != cargo->getContainerItem(i)) {
        ++openContainer_->stateId;
        sendVehicleInventoryContent();
        break;
      }
    }
  }
}

void Session::closeVehicleInventoryContainer(bool notifyClient) {
  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu)
    return;
  // Do not reapply the menu's reach check here: walking away closes it too.
  if (world_ && playerEntity_ && !openContainer_->isMountMenu &&
      openContainer_->type == BlockEntityType::Chest) {
    for (const auto &e : world_->entities) {
      if (e && e->id == openContainer_->vehicleEntityId) {
        world_->gameEvent(GameEventId::ContainerClose, e->position,
                          GameEventContext::of(playerEntity_.get()));
        break;
      }
    }
  }
  const int cid = openContainer_->containerId;
  openContainer_.reset();
  bundleSelectedItems_.clear();
  if (!carriedItem_.empty()) {
    if (playerEntity_ && !playerEntity_->isAlive() && world_ &&
        !world_->rules.keepInventory) {
      if (EnchantmentHelper::shouldVanishOnDeath(carriedItem_)) {
        carriedItem_ = {};
      } else if (world_->isChunkLoaded(chunkCoord(position_.x),
                                       chunkCoord(position_.z)) &&
                 playerEntity_->drop(*world_, carriedItem_, true, false) !=
                     nullptr) {
        carriedItem_ = {};
      }
    } else {
      carriedItem_ = returnItemToInventory(std::move(carriedItem_));
    }
  }
  if (notifyClient && phase_ == Phase::Play && !closed() &&
      !detachingFromWorld_) {
    Writer out;
    out.varInt(cid);
    send("container_close", std::move(out));
  }
  if (detachingFromWorld_ || closed()) {
    syncHeldEquipment();
  } else {
    for (int i = 0; i <= 35; ++i)
      setSlot(i, inventory_[i]);
  }
}

void Session::handleVehicleInventoryContainerClose(Reader &in) {
  const int cid = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid container close");
  if (openContainer_ && openContainer_->isVehicleInventoryMenu &&
      cid == openContainer_->containerId) {
    closeVehicleInventoryContainer(false);
  }
}

void Session::handleVehicleInventoryContainerClick(Reader &in) {
  const int cid = in.varInt();
  const int clientStateId = in.varInt();
  const int slotNum = in.i16();
  const int buttonNum = static_cast<int>(static_cast<std::int8_t>(in.u8()));
  const int input = in.varInt();
  const int changedCount = in.varInt();
  if (changedCount < 0 || changedCount > 128)
    throw ProtocolError("invalid container_click slot count");
  std::vector<std::pair<int, HashedStack>> changedSlots;
  changedSlots.reserve(static_cast<std::size_t>(changedCount));
  for (int i = 0; i < changedCount; ++i) {
    const int changedSlot = in.i16();
    changedSlots.emplace_back(changedSlot, readHashedStack(in));
  }
  const HashedStack clientCarried = readHashedStack(in);
  if (!in.empty())
    throw ProtocolError("trailing container_click data");

  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu ||
      cid != openContainer_->containerId) {
    return;
  }
  Entity *veh = findOpenVehicle();
  if (!veh || !world_) {
    closeVehicleInventoryContainer(true);
    return;
  }

  if (playerEntity_->isSpectator()) {
    sendVehicleInventoryContent();
    return;
  }
  const bool isMount = openContainer_->isMountMenu;
  auto *horse = isMount ? static_cast<AbstractHorse *>(veh) : nullptr;
  auto *chested =
      isMount ? dynamic_cast<AbstractChestedHorse *>(horse) : nullptr;
  auto *ce = isMount ? nullptr : dynamic_cast<ContainerEntity *>(veh);
  const int ext = openContainer_->slotCount;
  const int totalSlots = ext + 36;
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);

  auto toPlayerIdx = [ext](int menuSlot) -> int {
    const int rel = menuSlot - ext;
    if (rel >= 0 && rel < 27)
      return rel + 9;
    if (rel >= 27 && rel < 36)
      return rel - 27;
    return -1;
  };
  auto hasSlot = [&](int menuSlot) -> bool {
    if (menuSlot < 0 || menuSlot >= totalSlots)
      return false;
    if (isMount && menuSlot >= 2 && menuSlot < ext) {
      const auto chestIdx = static_cast<std::size_t>(menuSlot - 2);
      return chested && chested->hasChest() &&
             chestIdx < chested->chestInventory().size();
    }
    return true;
  };
  auto getSlot = [&](int menuSlot) -> ItemStack {
    if (!hasSlot(menuSlot))
      return {};
    if (menuSlot < ext) {
      if (isMount) {
        if (menuSlot == 0)
          return horse->getItemBySlot(EquipmentSlot::Saddle);
        if (menuSlot == 1)
          return horse->getItemBySlot(EquipmentSlot::Body);
        return chested->chestInventory()[static_cast<std::size_t>(menuSlot - 2)];
      }
      return ce ? ce->getContainerItem(menuSlot) : ItemStack{};
    }
    const int pIdx = toPlayerIdx(menuSlot);
    return pIdx >= 0 ? inventory_[static_cast<std::size_t>(pIdx)] : ItemStack{};
  };
  auto canPlace = [&](int menuSlot, const ItemStack &st) -> bool {
    if (!hasSlot(menuSlot))
      return false;
    if (st.empty())
      return true;
    if (isMount) {
      if (menuSlot == 0)
        return itemEquipmentSlot(st) == EquipSlotKind::Saddle &&
               itemCanEquipOn(st, *horse, *world_);
      if (menuSlot == 1)
        return itemEquipmentSlot(st) == EquipSlotKind::Body &&
               (horse->typeName() == "minecraft:llama" ||
                horse->typeName() == "minecraft:trader_llama" ||
                world_->hasEntityTypeTag(horse->typeName(), "minecraft:can_wear_horse_armor")
                    .value_or(false)) &&
               itemCanEquipOn(st, *horse, *world_);
    }
    return true;
  };
  auto slotMaxStack = [&](int menuSlot, const ItemStack &st) -> int {
    if (isMount && (menuSlot == 0 || menuSlot == 1))
      return 1;
    return st.empty() ? 64 : std::max(1, st.maxStackSize());
  };
  auto setSlotVal = [&](int menuSlot, ItemStack val) {
    if (!hasSlot(menuSlot))
      return;
    if (menuSlot < ext) {
      if (isMount) {
        if (menuSlot == 0) {
          horse->setItemSlot(EquipmentSlot::Saddle, std::move(val));
        } else if (menuSlot == 1) {
          horse->setItemSlot(EquipmentSlot::Body, std::move(val));
        } else {
          chested->chestInventory()[static_cast<std::size_t>(menuSlot - 2)] =
              std::move(val);
        }
      } else if (ce) {
        ce->setContainerItem(menuSlot, std::move(val));
        ce->setContainerChanged(*world_);
      }
      return;
    }
    const int pIdx = toPlayerIdx(menuSlot);
    if (pIdx >= 0) {
      inventory_[static_cast<std::size_t>(pIdx)] = val;
      if (playerEntity_ && !syncingPlayerEquipment_) {
        syncingPlayerEquipment_ = true;
        playerEntity_->setInventoryItem(pIdx, val);
        syncingPlayerEquipment_ = false;
      }
    }
  };
  auto canMerge = [](const ItemStack &a, const ItemStack &b) {
    return !a.empty() && !b.empty() && a.isSameItemSameComponents(b) &&
           a.count < a.maxStackSize();
  };
  auto insertRange = [&](ItemStack &moving, int startSlot, int endExcl,
                         bool reverse) {
    if (moving.empty())
      return;
    const int first = reverse ? (endExcl - 1) : startSlot;
    const int stop = reverse ? (startSlot - 1) : endExcl;
    const int step = reverse ? -1 : 1;
    if (moving.maxStackSize() > 1) {
      for (int s = first; s != stop && !moving.empty(); s += step) {
        ItemStack cur = getSlot(s);
        if (canPlace(s, moving) && !cur.empty() &&
            cur.isSameItemSameComponents(moving)) {
          const int limit = slotMaxStack(s, moving);
          if (cur.count < limit) {
            const int add = std::min(moving.count, limit - cur.count);
            cur.count += add;
            setSlotVal(s, std::move(cur));
            moving.count -= add;
          }
        }
      }
    }
    for (int s = first; s != stop && !moving.empty(); s += step) {
      if (canPlace(s, moving) && getSlot(s).empty()) {
        const int put = std::min(moving.count, slotMaxStack(s, moving));
        ItemStack placed = moving;
        placed.count = put;
        setSlotVal(s, std::move(placed));
        moving.count -= put;
      }
    }
    if (moving.count <= 0)
      moving = {};
  };

  if (input != 5) {
    openContainer_->quickCraftMode = -1;
    openContainer_->quickCraftSlots.clear();
  }

  switch (input) {
  case 0: { // PICKUP
    if (slotNum == -999) {
      if (!carriedItem_.empty() &&
          world_->isChunkLoaded(chunkCoord(position_.x),
                                chunkCoord(position_.z))) {
        if (buttonNum == 0) {
          world_->spawnItemAt(position_ + Vec3{0, 1.3, 0},
                              std::move(carriedItem_));
          carriedItem_ = {};
        } else if (buttonNum == 1) {
          ItemStack drop = carriedItem_;
          drop.count = 1;
          world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
          if (--carriedItem_.count <= 0)
            carriedItem_ = {};
        }
      }
      break;
    }
    if (!hasSlot(slotNum))
      break;
    ItemStack slotStack = getSlot(slotNum);
    const bool cursorBundle = isBundleItem(carriedItem_) &&
        itemHasComponent(carriedItem_, "minecraft:bundle_contents");
    const bool slotBundle = isBundleItem(slotStack) &&
        itemHasComponent(slotStack, "minecraft:bundle_contents");
    const auto selected = bundleSelectedItems_.find(slotNum);
    const int index = selected == bundleSelectedItems_.end() ? -1 : selected->second;
    const bool mayModify = !isMount || slotNum >= 2 || creativeMode ||
                           !EnchantmentHelper::hasBindingCurse(slotStack);
    if (buttonNum == 1 && cursorBundle && slotStack.empty()) {
      const auto cursorSelection = bundleSelectedItems_.find(kCursorBundleSelection);
      const int cursorIndex = cursorSelection == bundleSelectedItems_.end()
                                  ? -1 : cursorSelection->second;
      ItemStack extracted = bundleRemoveOne(carriedItem_, cursorIndex);
      bundleSelectedItems_.erase(kCursorBundleSelection);
      if (!extracted.empty() && canPlace(slotNum, extracted)) {
        ItemStack placed = extracted;
        placed.count = std::min(extracted.count, slotMaxStack(slotNum, extracted));
        extracted.count -= placed.count;
        setSlotVal(slotNum, std::move(placed));
      }
      if (!extracted.empty())
        bundleTryInsert(carriedItem_, extracted);
      break;
    }
    if (buttonNum == 0 && cursorBundle && !slotStack.empty()) {
      if (mayModify) {
        if (bundleTryInsert(carriedItem_, slotStack) > 0) {
          setSlotVal(slotNum, std::move(slotStack));
          bundleSelectedItems_.erase(kCursorBundleSelection);
        }
      }
      bundleSelectedItems_.erase(slotNum);
      break;
    }
    if (buttonNum == 0 && slotBundle && !carriedItem_.empty()) {
      if (mayModify && bundleTryInsert(slotStack, carriedItem_) > 0)
        setSlotVal(slotNum, std::move(slotStack));
      bundleSelectedItems_.erase(slotNum);
      break;
    }
    if (buttonNum == 1 && slotBundle && carriedItem_.empty()) {
      if (mayModify) {
        carriedItem_ = bundleRemoveOne(slotStack, index);
        if (!carriedItem_.empty())
          setSlotVal(slotNum, std::move(slotStack));
      }
      bundleSelectedItems_.erase(slotNum);
      break;
    }
    if (slotBundle)
      bundleSelectedItems_.erase(slotNum);
    if (buttonNum == 0) {
      if (carriedItem_.empty()) {
        if (!slotStack.empty()) {
          carriedItem_ = slotStack;
          setSlotVal(slotNum, {});
        }
      } else if (slotStack.empty()) {
        if (canPlace(slotNum, carriedItem_)) {
          const int maxS = slotMaxStack(slotNum, carriedItem_);
          const int put = std::min(carriedItem_.count, maxS);
          ItemStack placed = carriedItem_;
          placed.count = put;
          carriedItem_.count -= put;
          if (carriedItem_.count <= 0)
            carriedItem_ = {};
          if (cursorBundle && carriedItem_.empty() &&
              bundleSelectedItems_.contains(kCursorBundleSelection)) {
            const int carriedIndex = bundleSelectedItems_.at(kCursorBundleSelection);
            bundleSelectedItems_.erase(kCursorBundleSelection);
            bundleSelectedItems_[slotNum] = carriedIndex;
          }
          setSlotVal(slotNum, std::move(placed));
        }
      } else if (canPlace(slotNum, carriedItem_) &&
                 canMerge(slotStack, carriedItem_) &&
                 slotStack.count < slotMaxStack(slotNum, carriedItem_)) {
        const int maxS = slotMaxStack(slotNum, carriedItem_);
        const int add = std::min(carriedItem_.count, maxS - slotStack.count);
        slotStack.count += add;
        carriedItem_.count -= add;
        if (carriedItem_.count <= 0)
          carriedItem_ = {};
        setSlotVal(slotNum, slotStack);
      } else if (canPlace(slotNum, carriedItem_) &&
                 carriedItem_.count <= slotMaxStack(slotNum, carriedItem_)) {
        setSlotVal(slotNum, carriedItem_);
        carriedItem_ = slotStack;
      }
    } else if (buttonNum == 1) {
      if (carriedItem_.empty() && !slotStack.empty()) {
        const int take = (slotStack.count + 1) / 2;
        ItemStack split = slotStack;
        split.count = take;
        carriedItem_ = std::move(split);
        slotStack.count -= take;
        setSlotVal(slotNum, slotStack.count > 0 ? slotStack : ItemStack{});
      } else if (!carriedItem_.empty() && canPlace(slotNum, carriedItem_)) {
        if (slotStack.empty()) {
          ItemStack single = carriedItem_;
          single.count = 1;
          setSlotVal(slotNum, std::move(single));
          if (--carriedItem_.count <= 0)
            carriedItem_ = {};
        } else if (canMerge(slotStack, carriedItem_) &&
                   slotStack.count < slotMaxStack(slotNum, carriedItem_)) {
          slotStack.count += 1;
          setSlotVal(slotNum, slotStack);
          if (--carriedItem_.count <= 0)
            carriedItem_ = {};
        } else if (carriedItem_.count <= slotMaxStack(slotNum, carriedItem_)) {
          setSlotVal(slotNum, carriedItem_);
          carriedItem_ = slotStack;
          bundleSelectedItems_.erase(kCursorBundleSelection);
        }
      }
    }
    break;
  }
  case 1: { // QUICK_MOVE
    if (!hasSlot(slotNum))
      break;
    ItemStack moving = getSlot(slotNum);
    if (moving.empty())
      break;
    if (slotNum < ext) {
      insertRange(moving, ext, totalSlots, true);
    } else if (isMount) {
      if (canPlace(1, moving) && getSlot(1).empty()) {
        insertRange(moving, 1, 2, false);
      } else if (canPlace(0, moving) && getSlot(0).empty()) {
        insertRange(moving, 0, 1, false);
      } else if (ext > 2) {
        insertRange(moving, 2, ext, false);
      }
    } else {
      insertRange(moving, 0, ext, false);
    }
    setSlotVal(slotNum, std::move(moving));
    break;
  }
  case 2: { // SWAP
    if (!hasSlot(slotNum))
      break;
    const int invIdx = (buttonNum >= 0 && buttonNum <= 8)
                           ? buttonNum
                           : (buttonNum == 40 ? 40 : -1);
    if (invIdx < 0)
      break;
    const int hotbarMenuSlot = (invIdx <= 8) ? (ext + 27 + invIdx) : -1;
    if (hotbarMenuSlot != slotNum) {
      ItemStack a = getSlot(slotNum);
      ItemStack b = inventory_[static_cast<std::size_t>(invIdx)];
      if (canPlace(slotNum, b) &&
          b.count <= slotMaxStack(slotNum, b)) {
        setSlot(invIdx, std::move(a));
        setSlotVal(slotNum, std::move(b));
      }
    }
    break;
  }
  case 3: { // CLONE
    if (!creativeMode || !hasSlot(slotNum) || !carriedItem_.empty()) {
      break;
    }
    ItemStack s = getSlot(slotNum);
    if (!s.empty()) {
      const auto selected = bundleSelectedItems_.find(slotNum);
      if (isBundleItem(s) && selected != bundleSelectedItems_.end())
        bundleSelectedItems_[kCursorBundleSelection] = selected->second;
      s.count = s.maxStackSize();
      carriedItem_ = std::move(s);
    }
    break;
  }
  case 4: { // THROW
    if (!hasSlot(slotNum) || !carriedItem_.empty())
      break;
    ItemStack s = getSlot(slotNum);
    if (!s.empty() &&
        world_->isChunkLoaded(chunkCoord(position_.x), chunkCoord(position_.z))) {
      const int dropCount = (buttonNum == 1) ? s.count : 1;
      ItemStack drop = s;
      drop.count = dropCount;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
      s.count -= dropCount;
      setSlotVal(slotNum, s.count > 0 ? s : ItemStack{});
    }
    break;
  }
  case 5: { // QUICK_CRAFT
    const int header = buttonNum & 3;
    int &qcMode = openContainer_->quickCraftMode;
    int &qcEvent = openContainer_->quickCraftEvent;
    std::vector<int> &qcSlots = openContainer_->quickCraftSlots;
    if (header == 0) {
      qcMode = 1;
      qcEvent = (buttonNum >> 2) & 3;
      qcSlots.clear();
    } else if (header == 1 && qcMode == 1 && hasSlot(slotNum)) {
      if (std::find(qcSlots.begin(), qcSlots.end(), slotNum) == qcSlots.end())
        qcSlots.push_back(slotNum);
    } else if (header == 2 && qcMode == 1) {
      const bool allowQuickCraft = (qcEvent != 2) || creativeMode;
      if (allowQuickCraft && !carriedItem_.empty() && !qcSlots.empty()) {
        std::vector<int> eligible;
        for (int s : qcSlots) {
          if (!canPlace(s, carriedItem_))
            continue;
          ItemStack cur = getSlot(s);
          if (cur.empty() ||
              (canMerge(cur, carriedItem_) &&
               cur.count < slotMaxStack(s, carriedItem_))) {
            eligible.push_back(s);
          }
        }
        if (!eligible.empty()) {
          const int count = static_cast<int>(eligible.size());
          for (int s : eligible) {
            if (carriedItem_.empty())
              break;
            int add = 0;
            if (qcEvent == 0)
              add = std::max(1, carriedItem_.count / count);
            else if (qcEvent == 1)
              add = 1;
            else
              add = slotMaxStack(s, carriedItem_);
            ItemStack cur = getSlot(s);
            const int maxS = slotMaxStack(s, carriedItem_);
            const int cap = cur.empty() ? maxS : maxS - cur.count;
            const int place =
                (qcEvent == 2) ? cap : std::min({add, cap, carriedItem_.count});
            if (place > 0) {
              ItemStack placed = carriedItem_;
              placed.count = (cur.empty() ? 0 : cur.count) + place;
              setSlotVal(s, std::move(placed));
              if (qcEvent != 2)
                carriedItem_.count -= place;
            }
          }
          if (qcEvent == 2 || carriedItem_.count <= 0)
            carriedItem_ = {};
        }
      }
      qcMode = -1;
      qcSlots.clear();
    }
    break;
  }
  case 6: { // PICKUP_ALL
    if (carriedItem_.empty() || !hasSlot(slotNum))
      break;
    const ItemStack clicked = getSlot(slotNum);
    if (!clicked.empty())
      break;
    const int start = (buttonNum == 0) ? 0 : (totalSlots - 1);
    const int step = (buttonNum == 0) ? 1 : -1;
    for (int pass = 0; pass < 2; ++pass) {
      for (int s = start;
           s >= 0 && s < totalSlots &&
           carriedItem_.count < carriedItem_.maxStackSize();
           s += step) {
        ItemStack cur = getSlot(s);
        if (cur.empty() || !cur.isSameItemSameComponents(carriedItem_))
          continue;
        if (pass == 0 && cur.count == cur.maxStackSize())
          continue;
        const int take =
            std::min(cur.count, carriedItem_.maxStackSize() - carriedItem_.count);
        carriedItem_.count += take;
        cur.count -= take;
        setSlotVal(s, cur.count > 0 ? cur : ItemStack{});
      }
    }
    break;
  }
  default:
    break;
  }

  if (!isBundleItem(carriedItem_))
    bundleSelectedItems_.erase(kCursorBundleSelection);
  syncHeldEquipment();

  const bool hasClientHashes = !changedSlots.empty() || clientCarried.present;
  bool hashMismatch = (clientStateId != openContainer_->stateId);
  for (const auto &[changedSlotIdx, hashed] : changedSlots) {
    if (!hasSlot(changedSlotIdx) ||
        !hashedStackMatches(data_.registry, hashed, getSlot(changedSlotIdx))) {
      hashMismatch = true;
      break;
    }
  }
  if (!hashMismatch &&
      !hashedStackMatches(data_.registry, clientCarried, carriedItem_)) {
    hashMismatch = true;
  }
  if (!hasClientHashes || hashMismatch) {
    ++openContainer_->stateId;
    sendVehicleInventoryContent();
  }
}

void Session::runCommand(std::string_view line) {
  if (!commands_ || !commandContext_)
    return;
  if (!line.empty() && line.front() == '/')
    line.remove_prefix(1);
  command::Source source;
  source.permissionLevel = options_.commandPermissionLevel;
  source.name = username_;
  source.world = world_;
  source.position = position_;
  source.yaw = yaw_;
  source.pitch = pitch_;
  source.entity = playerEntity_.get();
  source.setGameMode = [this](int mode) { setGameMode(mode); };
  command::Context runCtx = *commandContext_;
  if (!runCtx.setPlayerGameMode) {
    runCtx.setPlayerGameMode = [this](std::string_view target, int mode) -> int {
      if (target == username_) {
        setGameMode(mode);
        return 1;
      }
      return 0;
    };
  }
  const int rc = commands_->run(line, source, runCtx);
  if (rc < 0 && source.messages.empty() && !source.hadFailure) {
    // The client parses against the exported tree before sending, so this is a
    // malformed or unknown line: brigadier would answer with a syntax error.
    Writer out;
    nbtText(out, "Unknown or incomplete command");
    out.bool_(false);
    packet(data_.playClientbound.systemChat, std::move(out));
    return;
  }
  for (const auto &message : source.messages) {
    sendCommandMessage(message);
    if (!source.hadFailure && message.broadcast && !source.silent &&
        (!world_ || world_->rules.sendCommandFeedback)) {
      const std::string senderName =
          source.name.empty() ? std::string("Server") : source.name;
      if (onCommandBroadcast)
        onCommandBroadcast(senderName, message);
      if (world_) {
        world_->notifyAdminCommandBroadcast(
            World::AdminCommandBroadcast{senderName, message.key, message.args},
            this);
      }
    }
  }
}
void Session::sendBlockTagUpdate() {
  if (phase_ != Phase::Play || !world_->customBlockTags()) return;
  for (const auto &bytes : data_.configuration) {
    std::size_t off = 0;
    const auto body = popFrameView(bytes, off);
    if (!body) throw ProtocolError("invalid configuration frame");
    Reader packet(*body);
    if (packet.varInt() == data_.packet("configuration", "clientbound", "update_tags")) {
      queue(replaceBlockTagPacket(bytes, data_, *world_->customBlockTags(),
                                  data_.packet("play", "clientbound", "update_tags")));
      return;
    }
  }
  throw ProtocolError("missing configuration update_tags");
}
void Session::sendSuggestions(int requestId, std::string_view line) {
  if (!commands_ || !commandContext_ || phase_ != Phase::Play)
    return;
  try {
    // ServerGamePacketListenerImpl.handleCustomCommandSuggestions skips a leading
    // slash with StringReader.skip, which leaves the string intact, so every
    // replacement offset is still relative to the text the client sent.
    const bool slash = !line.empty() && line.front() == '/';
    const std::string_view body = slash ? line.substr(1) : line;
    command::Source source;
    source.permissionLevel = options_.commandPermissionLevel;
    source.name = username_;
    source.world = world_;
    source.position = position_;
    source.yaw = yaw_;
    source.pitch = pitch_;
    source.entity = playerEntity_.get();
    auto completion = commands_->suggestions(body, source);
    if (slash)
      ++completion.start;
    Writer out;
    out.varInt(requestId);
    out.varInt(completion.start);
    out.varInt(completion.length);
    out.varInt(static_cast<std::int32_t>(completion.texts.size()));
    for (const auto &text : completion.texts) {
      out.string(text);
      out.bool_(false); // Optional<Component> tooltip: none.
    }
    send("command_suggestions", out);
  } catch (const ProtocolError &) {
    disconnect("Command suggestion packet failed");
  }
}
void Session::sendCommands() {
  if (!commands_ || phase_ != Phase::Play)
    return;
  try {
    command::Source source;
    source.permissionLevel = options_.commandPermissionLevel;
    source.name = username_;
    source.world = world_;
    source.position = position_;
    source.yaw = yaw_;
    source.pitch = pitch_;
    source.entity = playerEntity_.get();
    Writer out;
    const auto tree = encodeCommandTree(commands_->root(), &source);
    out.raw(tree);
    send("commands", out);
  } catch (const ProtocolError &) {
    disconnect("Command tree packet failed");
  }
}
void Session::sendTickingState(const TickRateManager &ticks) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.f32(ticks.tickrate());
  out.bool_(ticks.isFrozen());
  packet(data_.playClientbound.tickingState, std::move(out));
}
void Session::sendTickingStep(const TickRateManager &ticks) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.varInt(ticks.frozenTicksToRun());
  packet(data_.playClientbound.tickingStep, std::move(out));
}
void Session::sendDifficulty(Difficulty difficulty, bool locked) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.varInt(static_cast<int>(difficulty));
  out.bool_(locked);
  packet(data_.playClientbound.changeDifficulty, std::move(out));
}
void Session::sendGameEvent(std::uint8_t event, float param) {
  if (phase_ != Phase::Play || closed())
    return;
  Writer out;
  out.u8(event);
  out.f32(param);
  packet(data_.playClientbound.gameEvent, std::move(out));
}
void Session::tryPickItem(const ItemStack &wanted) {
  if (wanted.empty())
    return;
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
  // Search existing inventory 0..35 first (ServerGamePacketListenerImpl.tryPickItem).
  int foundSlot = -1;
  for (int i = 0; i <= 35; ++i) {
    if (!inventory_[i].empty() &&
        inventory_[i].isSameItemSameComponents(wanted)) {
      foundSlot = i;
      break;
    }
  }
  if (foundSlot >= 0 && foundSlot <= 8) {
    if (foundSlot != selectedSlot_) {
      selectedSlot_ = foundSlot;
      syncHeldEquipment();
      Writer out;
      out.varInt(selectedSlot_);
      send("set_held_slot", out);
    }
  } else if (foundSlot >= 9 && foundSlot <= 35) {
    int dstSlot = -1;
    for (int i = 0; i <= 8; ++i) {
      if (inventory_[i].empty()) {
        dstSlot = i;
        break;
      }
    }
    if (dstSlot < 0)
      dstSlot = selectedSlot_;
    ItemStack picked = inventory_[foundSlot];
    setSlot(foundSlot, inventory_[dstSlot]);
    setSlot(dstSlot, std::move(picked));
    if (dstSlot != selectedSlot_) {
      selectedSlot_ = dstSlot;
      syncHeldEquipment();
      Writer out;
      out.varInt(selectedSlot_);
      send("set_held_slot", out);
    }
  } else if (creativeMode) {
    int dstSlot = selectedSlot_;
    if (!inventory_[dstSlot].empty()) {
      for (int i = 0; i <= 8; ++i) {
        if (inventory_[i].empty()) {
          dstSlot = i;
          break;
        }
      }
    }
    setSlot(dstSlot, wanted);
    if (dstSlot != selectedSlot_) {
      selectedSlot_ = dstSlot;
      syncHeldEquipment();
      Writer out;
      out.varInt(selectedSlot_);
      send("set_held_slot", out);
    }
  }
}

void Session::setGameMode(int mode) {
  if (mode < 0 || mode > 3)
    return;
  if (mode != 0)
    clearBlockDestructionProgress();
  if (mode != 3)
    cameraEntityId_ = 0;
  gameMode_ = mode;
  if (playerEntity_) {
    playerEntity_->creative = (mode == 1);
    {
      auto &reachAttr =
          playerEntity_->attributes().ensure(AttributeId::BlockInteractionRange);
      if (playerEntity_->creative) {
        reachAttr.addOrUpdateTransientModifier(AttributeModifier{
            "minecraft:creative_mode_block_range", 0.5, AttributeOp::AddValue});
      } else {
        reachAttr.removeModifier("minecraft:creative_mode_block_range");
      }
    }
    playerEntity_->adventure = (mode == 2);
    playerEntity_->setSpectator(mode == 3);
    playerEntity_->noPhysics = (mode == 3);
    playerEntity_->mayBuild = (mode == 0 || mode == 1);
    if (mode != 1 && mode != 3)
      playerEntity_->flying = false;
    else if (mode == 3)
      playerEntity_->flying = true;
  }
  if (mode == 1 || mode == 3) {
    clientIsFloating_ = false;
    aboveGroundTickCount_ = 0;
  }
  if (phase_ != Phase::Play)
    return;
  Writer event;
  event.u8(3);
  event.f32(static_cast<float>(mode));
  packet(data_.playClientbound.gameEvent, std::move(event));
  sendPlayerInfoUpdateFor(*this, 0x04);
  broadcastPeerPlayerInfoUpdate(0x04);
  Writer abilities;
  std::uint8_t flags = (mode == 1) ? 0x0D : ((mode == 3) ? 0x07 : 0x00);
  if ((mode == 1 || mode == 3) && (!playerEntity_ || playerEntity_->flying))
    flags |= 0x02;
  abilities.u8(flags);
  abilities.f32(0.05f);
  abilities.f32(0.1f);
  send("player_abilities", abilities);
}

void Session::handlePlayerDied(const DamageSource &source) {
  if (!playerEntity_ || !world_)
    return;
  // Matches 26.1 ServerPlayer.die (ServerPlayer.java:934):
  // record lastDeathLocation before potential immediateRespawn.
  lastDeathLocation_ = LastDeathLocation{
      currentDimensionId_,
      Pos{static_cast<int>(std::floor(playerEntity_->position.x)),
          static_cast<int>(std::floor(playerEntity_->position.y)),
          static_cast<int>(std::floor(playerEntity_->position.z))}};
  cancelActiveUse();
  if (openContainer_) {
    if (!world_->rules.keepInventory) {
      auto dropTransientSlot = [&](ItemStack &ts) {
        if (!ts.empty() && !EnchantmentHelper::shouldVanishOnDeath(ts)) {
          playerEntity_->drop(*world_, ts, true, false);
        }
        ts = {};
      };
      for (ItemStack &ts : openContainer_->transientSlots)
        dropTransientSlot(ts);
      for (std::size_t i = 1; i < openContainer_->craftingSlots.size(); ++i)
        dropTransientSlot(openContainer_->craftingSlots[i]);
      for (std::size_t i = 0; i < 2; ++i)
        dropTransientSlot(openContainer_->merchantSlots[i]);
      if (openContainer_->isBeaconMenu) {
        dropTransientSlot(openContainer_->stationSlots[0]);
      } else if (openContainer_->stationKind == StationMenuKind::Anvil ||
                 openContainer_->stationKind == StationMenuKind::Grindstone ||
                 openContainer_->stationKind == StationMenuKind::Cartography) {
        for (std::size_t i = 0; i < 2; ++i)
          dropTransientSlot(openContainer_->stationSlots[i]);
      } else if (openContainer_->stationKind == StationMenuKind::Stonecutter) {
        dropTransientSlot(openContainer_->stationSlots[0]);
      } else if (openContainer_->stationKind == StationMenuKind::Smithing ||
                 openContainer_->stationKind == StationMenuKind::Loom) {
        for (std::size_t i = 0; i < 3; ++i)
          dropTransientSlot(openContainer_->stationSlots[i]);
      }
      if (!carriedItem_.empty())
        dropTransientSlot(carriedItem_);
    }
    closeCurrentContainer(true);
  }
  if (!world_->rules.keepInventory) {
    for (int i = 0; i < static_cast<int>(inventory_.size()); ++i) {
      if (!inventory_[i].empty()) {
        if (!EnchantmentHelper::shouldVanishOnDeath(inventory_[i]))
          playerEntity_->drop(*world_, inventory_[i], true, false);
        inventory_[i] = {};
      }
    }
    if (!carriedItem_.empty()) {
      if (!EnchantmentHelper::shouldVanishOnDeath(carriedItem_))
        playerEntity_->drop(*world_, carriedItem_, true, false);
      carriedItem_ = {};
    }
    for (ItemStack &craft : craftingGrid_) {
      if (!craft.empty()) {
        if (!EnchantmentHelper::shouldVanishOnDeath(craft))
          playerEntity_->drop(*world_, craft, true, false);
        craft = {};
      }
    }
    craftingOutput_ = {};
    syncHeldEquipment();
    sendPlayerInventoryContent();

    // ExperienceOrb::award already ran inside ServerPlayer::die -> LivingEntity::dropExperience.
    playerEntity_->experienceLevel = 0;
    playerEntity_->experienceProgress = 0.0f;
    playerEntity_->totalExperience = 0;
    sendExperience();
  }
  sendSetHealth();
  if (phase_ == Phase::Play && !closed()) {
    const auto [deathKey, deathArgs] =
        buildDeathMessage(source, *playerEntity_, *world_);
    Writer kill;
    kill.varInt(playerEntity_->id);
    nbtTranslate(kill, deathKey, deathArgs);
    send("player_combat_kill", std::move(kill));
    const bool immediateRespawn = [](const auto &rules) {
      if constexpr (requires { rules.immediateRespawn; }) {
        return static_cast<bool>(rules.immediateRespawn);
      } else {
        return false;
      }
    }(world_->rules);
    if (immediateRespawn)
      performRespawn();
  }
}

void Session::performRespawn() {
  if (!playerEntity_)
    return;
  const bool endExitRespawn = playerEntity_->wonGame;
  if (!endExitRespawn && playerEntity_->isAlive())
    return;
  if (endExitRespawn)
    playerEntity_->wonGame = false;
  World *targetWorld = world_;
  DimensionStem fallbackStem;
  fallbackStem.id = currentDimensionId_;
  fallbackStem.typeId = currentDimensionTypeId_;
  fallbackStem.type = world_->dimension();
  const DimensionStem *targetStem = &fallbackStem;
  std::function<void(Vec3)> ticketTransfer;
  Vec3 spawnPos = options_.spawn;
  float spawnYaw = 0.0f;
  float spawnPitch = 0.0f;
  bool foundValidRespawn = false;

  if (playerEntity_->respawnPos) {
    World *respawnWorld = nullptr;
    if (playerEntity_->respawnDimensionId == currentDimensionId_) {
      respawnWorld = world_;
    } else if (respawnDimensionResolver_) {
      if (auto resolved =
              respawnDimensionResolver_(playerEntity_->respawnDimensionId)) {
        respawnWorld = resolved->world;
        if (resolved->stem)
          targetStem = resolved->stem;
        ticketTransfer = std::move(resolved->transferPlayerTicket);
      }
    }
    const auto calculateLookAtYaw = [](const Vec3 &standUp, Pos blockPos,
                                       float fallbackYaw) -> float {
      // Matches 26.1 ServerPlayer.RespawnPosAngle.calculateLookAtYaw (ServerPlayer.java:2285-2288).
      const Vec3 lookDir{
          static_cast<double>(blockPos.x) + 0.5 - standUp.x,
          static_cast<double>(blockPos.y) - standUp.y,
          static_cast<double>(blockPos.z) + 0.5 - standUp.z};
      if (lookDir.x * lookDir.x + lookDir.z * lookDir.z > 1.0e-12) {
        double deg = std::atan2(lookDir.z, lookDir.x) *
                         (180.0 / 3.14159265358979323846) -
                     90.0;
        while (deg >= 180.0)
          deg -= 360.0;
        while (deg < -180.0)
          deg += 360.0;
        return static_cast<float>(deg);
      }
      return fallbackYaw;
    };
    const auto isPossibleToRespawnInThis = [](const BlockState &s) -> bool {
      // Matches 26.1 Block.isPossibleToRespawnInThis (Block.java:474-476) plus
      // overrides on AbstractBannerBlock, BasePressurePlateBlock, and SignBlock.
      if (s.isAir())
        return true;
      const Block &b = s.block();
      if (b.isBanner() || b.isPressurePlate() || b.isSign())
        return true;
      return !blocksMotion(s) && !isLiquidBlock(s);
    };
    const Pos respawnBlockPos = *playerEntity_->respawnPos;
    if (respawnWorld && respawnWorld->isLoaded(respawnBlockPos)) {
      const BlockState state = respawnWorld->getBlock(respawnBlockPos);
      const bool forced = playerEntity_->respawnForced;
      if (state.is(Blocks::RESPAWN_ANCHOR)) {
        const int charges =
            static_cast<int>(propertyValue(state, PropertyKind::Charges, 0));
        const bool anchorWorks =
            respawnWorld->dimensionId() == "minecraft:the_nether" ||
            respawnWorld->dimension().id == "minecraft:the_nether" ||
            (respawnWorld->dimension().waterEvaporates &&
             !respawnWorld->dimension().bedWorks);
        if ((forced || charges > 0) && anchorWorks) {
          if (auto standUp = findRespawnAnchorStandUpPosition(
                  playerEntity_->type(), *respawnWorld, respawnBlockPos)) {
            if (!forced) {
              respawnWorld->setBlock(
                  respawnBlockPos,
                  state.with(PropertyKind::Charges,
                             static_cast<std::uint8_t>(charges - 1)),
                  3);
              respawnWorld->playSound("minecraft:block.respawn_anchor.deplete",
                                      SoundSource::Blocks, respawnBlockPos,
                                      1.0f, 1.0f);
            }
            targetWorld = respawnWorld;
            spawnPos = *standUp;
            spawnYaw = calculateLookAtYaw(*standUp, respawnBlockPos,
                                          playerEntity_->respawnYaw);
            spawnPitch = 0.0f;
            foundValidRespawn = true;
          }
        }
      } else if (respawnWorld->dimension().bedWorks && state.block().isBed()) {
        const Direction facing =
            directionFromString(state.getView("facing", "north"));
        if (auto standUp = findBedStandUpPosition(
                playerEntity_->type(), *respawnWorld, respawnBlockPos, facing,
                playerEntity_->respawnYaw)) {
          // Matches 26.1 ServerPlayer.findRespawnAndUseSpawnBlock (ServerPlayer.java:1058-1059):
          // bed respawn faces the bed block with pitch = 0.0f.
          targetWorld = respawnWorld;
          spawnPos = *standUp;
          spawnYaw = calculateLookAtYaw(*standUp, respawnBlockPos,
                                        playerEntity_->respawnYaw);
          spawnPitch = 0.0f;
          foundValidRespawn = true;
        }
      } else if (forced) {
        // Matches 26.1 ServerPlayer.findRespawnAndUseSpawnBlock (ServerPlayer.java:1062-1068):
        // forced respawn (/spawnpoint) allows respawning in a valid 2-block stand-up space
        // with the saved respawn yaw & pitch even when no bed or anchor block is present.
        const BlockState topState =
            respawnWorld->getBlock(respawnBlockPos.relative(Direction::Up));
        if (isPossibleToRespawnInThis(state) &&
            isPossibleToRespawnInThis(topState)) {
          targetWorld = respawnWorld;
          spawnPos = Vec3{static_cast<double>(respawnBlockPos.x) + 0.5,
                          static_cast<double>(respawnBlockPos.y) + 0.1,
                          static_cast<double>(respawnBlockPos.z) + 0.5};
          spawnYaw = playerEntity_->respawnYaw;
          spawnPitch = playerEntity_->respawnPitch;
          foundValidRespawn = true;
        }
      }
    }
  }

  if (!foundValidRespawn) {
    if (playerEntity_->respawnPos)
      sendGameEvent(0, 0.0f); // NO_RESPAWN_BLOCK_AVAILABLE
    ticketTransfer = {};
    // Matches 26.1 TeleportTransition.createDefault / missingRespawnBlock
    // (TeleportTransition.java:61-75): resolve worldSpawnDimension (fallback Overworld)
    // and apply the target level's saved world spawn yaw/pitch.
    const std::string fallbackDim =
        (world_ && !world_->worldSpawnDimension().empty())
            ? world_->worldSpawnDimension()
            : std::string("minecraft:overworld");
    if (currentDimensionId_ != fallbackDim && respawnDimensionResolver_) {
      if (auto resolved = respawnDimensionResolver_(fallbackDim);
          resolved && resolved->world && resolved->stem) {
        targetWorld = resolved->world;
        targetStem = resolved->stem;
        ticketTransfer = std::move(resolved->transferPlayerTicket);
      } else if (fallbackDim != "minecraft:overworld") {
        if (auto ow = respawnDimensionResolver_("minecraft:overworld");
            ow && ow->world && ow->stem) {
          targetWorld = ow->world;
          targetStem = ow->stem;
          ticketTransfer = std::move(ow->transferPlayerTicket);
        }
      }
    } else {
      targetWorld = world_;
      targetStem = &fallbackStem;
    }
    const Pos defaultWorldSpawn{0, 64, 0};
    const Vec3 defaultOptionSpawn = ServerOptions{}.spawn;
    const bool usesDefaultOptionSpawn =
        (options_.spawn - defaultOptionSpawn).lengthSqr() < 1.0e-12;
    if (targetWorld &&
        (targetWorld != world_ ||
         targetWorld->worldSpawn != defaultWorldSpawn ||
         usesDefaultOptionSpawn)) {
      const Pos ws = targetWorld->worldSpawn;
      spawnPos = Vec3{static_cast<double>(ws.x) + 0.5,
                      static_cast<double>(ws.y),
                      static_cast<double>(ws.z) + 0.5};
    }
    if (targetWorld) {
      spawnYaw = [](const auto &w) -> float {
        if constexpr (requires { w.worldSpawnYaw; }) {
          return w.worldSpawnYaw;
        } else if constexpr (requires { w.spawnAngle(); }) {
          return w.spawnAngle();
        } else {
          (void)w;
          return 0.0f;
        }
      }(*targetWorld);
      spawnPitch = [](const auto &w) -> float {
        if constexpr (requires { w.worldSpawnPitch; }) {
          return w.worldSpawnPitch;
        } else {
          (void)w;
          return 0.0f;
        }
      }(*targetWorld);
    }
  }

  // Matches 26.1 PlayerList.respawn (PlayerList.java:412) and
  // ServerGamePacketListenerImpl.handleClientCommand (1848-1865):
  // keepData is derived from respawn reason (End exit / keepAllPlayerData = 0x03,
  // death respawn = 0x00), NOT keepInventory.
  const std::uint8_t dataToKeep = endExitRespawn ? 0x03 : 0x00;
  if (!endExitRespawn && world_ && playerEntity_->isDeadOrDying())
    playerEntity_->triggerOnDeathMobEffects(*world_);
  if (ticketTransfer && targetWorld != world_)
    ticketTransfer(spawnPos);
  if (!endExitRespawn) {
    playerEntity_->resetForRespawn(spawnPos, spawnYaw, spawnPitch);
  } else {
    // Matches 26.1 ServerPlayer.restoreFrom(oldPlayer, restoreAll=true)
    // (ServerPlayer.java:1578-1595) + ServerGamePacketListenerImpl.java:1847-1853:
    // End credits exit keeps living player health, foodData, and active effects.
    playerEntity_->resetFallDistance();
    playerEntity_->clearFire();
    playerEntity_->clearFreeze();
    if (world_)
      playerEntity_->stopFallFlying(*world_);
    playerEntity_->setSprinting(false);
    playerEntity_->setPose(Pose::Standing);
    playerEntity_->yBodyRot = spawnYaw;
    playerEntity_->yBodyRotO = spawnYaw;
  }
  switchOrRespawnDimension(*targetWorld, *targetStem, spawnPos, spawnYaw,
                           spawnPitch, {}, dataToKeep);
  resetMovePosition();
  if (!endExitRespawn && options_.hardcore) {
    // Matches 26.1 ServerGamePacketListenerImpl.handleClientCommand (1862-1865):
    // hardcore death respawn switches to Spectator and disables spectator chunk generation.
    setGameMode(3);
    if (world_)
      world_->rules.spectatorsGenerateChunks = false;
  }
}

void Session::tick() {
  assertWorldThread("Session::tick");
  if (closed())
    return;
  try {
    ++connectionTicks_;
    if (dropSpam_ > 0)
      --dropSpam_;
    pollAsyncLogin();
    if (closed())
      return;
    if (phase_ == Phase::Handshake || phase_ == Phase::Status)
      return;
    if (phase_ == Phase::Login) {
      // Matches 26.1 ServerLoginPacketListenerImpl.tick (77-89): 600-tick login timeout.
      if (++loginTicks_ > 600)
        disconnect("Login timed out");
      return;
    }
    // Matches 26.1 ServerConfigurationPacketListenerImpl.tick (195-211) and
    // ServerGamePacketListenerImpl.tick (307): KeepAlive runs in both Configuration and Play.
    if (!keepConnectionAlive())
      return;
    if (phase_ == Phase::Configuration)
      return;
    resetMovePosition();
    ++playTickCount_;
    knownMovePackets_ = receivedMovePackets_;
    if (connectionTicks_ % 20 == 0)
      sendSetTime();
    if (progression_ && playerEntity_ && world_) {
      progression_->onTick(*playerEntity_, world_);
      for (const Bytes &frameBytes : progression_->flushDirtyFrames(
               data_, world_->rules.showAdvancementMessages)) {
        sendSyncedPacket(frameBytes);
      }
    }
    if (activeUse_) {
      const bool validSlot = (activeUse_->handSlot == selectedSlot_ ||
                              activeUse_->handSlot == 40);
      const ItemStack held =
          validSlot ? inventory_[activeUse_->handSlot] : ItemStack{};
      if (!playerEntity_ || !playerEntity_->isAlive() || teleportPending_ ||
          !validSlot || held.empty() || held.id() != activeUse_->itemId) {
        cancelActiveUse();
      } else {
        const std::int64_t elapsed64 = std::max<std::int64_t>(
            0, connectionTicks_ - activeUse_->startTick);
        if (activeUse_->isConsumable) {
          if (elapsed64 >= activeUse_->useDurationTicks) {
            const ActiveItemUse active = *activeUse_;
            cancelActiveUse();
            ItemUseParams params;
            params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
            params.yaw = yaw_;
            params.pitch = pitch_;
            params.creative = playerEntity_->creative;
            params.sneaking = sneaking_;
            params.mainHand = (active.handSlot != 40);
            params.reach = 5.0;
            params.player = playerEntity_.get();
            ItemStack updated = held;
            const ItemUseResult res = finishUsingItem(*world_, updated, params);
            if (res.consumesAction()) {
              if (updated != held)
                setSlot(active.handSlot, std::move(updated));
              if (world_->observers().entityEventSelfOnlyObserver) {
                world_->sendEntityEventToSelf(*playerEntity_,
                                              EntityEvent::UseItemComplete);
              } else {
                sendEntityEvent(playerEntity_->id, EntityEvent::UseItemComplete,
                                EntityEventScope::SelfOnly);
              }
            }
          }
        } else {
          const Item *heldDef = held.item();
          ItemUseParams params;
          params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
          params.yaw = yaw_;
          params.pitch = pitch_;
          params.creative = playerEntity_->creative;
          params.sneaking = sneaking_;
          params.mainHand = (activeUse_->handSlot != 40);
          params.reach = 5.0;
          params.player = playerEntity_.get();
          params.canVisitBlock = [&](Pos p) {
            return world_->isLoaded(p) && hasChunk(p);
          };
          params.canInteract = [&](Pos p) { return canInteract(p); };
          const auto kind = heldDef->behavior();
          if (kind == ItemBehaviorKind::Brush || kind == ItemBehaviorKind::Bundle ||
              kind == ItemBehaviorKind::Crossbow) {
            const int handSlot = activeUse_->handSlot;
            const std::int64_t useTick = kind == ItemBehaviorKind::Crossbow
                                            ? elapsed64
                                            : std::max<std::int64_t>(0, elapsed64 - 1);
            const int remainingTicks = static_cast<int>(std::max<std::int64_t>(
                0, activeUse_->useDurationTicks - useTick));
            params.eyePos = playerEntity_->eyePosition();
            params.reach = playerEntity_->blockInteractionRange();
            params.stopUsing = [this]() { cancelActiveUse(); };
            params.findOrConsumeProjectile = [&](bool consume) {
              return findOrConsumeArrow(consume);
            };
            int bundleMenuSlot = -1;
            if (kind == ItemBehaviorKind::Bundle &&
                (!openContainer_ || handSlot != 40)) {
              bundleMenuSlot = openContainer_
                                   ? activeMenuSlotCount() - 9 + handSlot
                                   : (handSlot == 40 ? 45 : 36 + handSlot);
              if (const auto selected = bundleSelectedItems_.find(bundleMenuSlot);
                  selected != bundleSelectedItems_.end())
                params.bundleSelectedIndex = selected->second;
            }
            ItemStack updated = held;
            onUseTickItem(*world_, updated, params, remainingTicks);
            if (updated != held) {
              if (bundleMenuSlot >= 0)
                bundleSelectedItems_.erase(bundleMenuSlot);
              setSlot(handSlot, std::move(updated));
            }
          }

          if (activeUse_ && kind != ItemBehaviorKind::Crossbow &&
              activeUse_->useDurationTicks > 0 &&
              elapsed64 >= activeUse_->useDurationTicks) {
            const ActiveItemUse active = *activeUse_;
            const bool alreadyStoppedInWorldTick = !playerEntity_->isUsingItem();
            cancelActiveUse();
            if (!alreadyStoppedInWorldTick ||
                (heldDef && heldDef->behavior() != ItemBehaviorKind::Spyglass)) {
              ItemStack updated = inventory_[active.handSlot];
              if (!updated.empty() && updated.id() == active.itemId) {
                const ItemUseResult res =
                    finishUsingItem(*world_, updated, params);
                if (res.consumesAction()) {
                  if (updated != inventory_[active.handSlot])
                    setSlot(active.handSlot, std::move(updated));
                  if (world_->observers().entityEventSelfOnlyObserver) {
                    world_->sendEntityEventToSelf(*playerEntity_,
                                                  EntityEvent::UseItemComplete);
                  } else {
                    sendEntityEvent(playerEntity_->id,
                                    EntityEvent::UseItemComplete,
                                    EntityEventScope::SelfOnly);
                  }
                }
              }
            }
          }
        }
      }
    }
    if (playerEntity_ && !playerEntity_->isRemoved() && !teleportPending_ &&
        world_->gameTime() % 10 == 0) {
      for (int handSlot : {selectedSlot_, 40}) {
        ItemStack mapStack = inventory_[handSlot];
        if (mapStack.is(Items::FILLED_MAP) &&
            updateHeldMap(*world_, *playerEntity_, mapStack) &&
            mapStack.components) {
          if (const auto *mid = mapStack.components->get<ComponentId::MapId>()) {
            if (const MapItemSavedData *mapData = world_->getMapData(*mid)) {
              sendMapItemData(*mid, *mapData);
            }
          }
        }
      }
    }
    for (int slot = 0; slot < static_cast<int>(inventory_.size()); ++slot) {
      if (!inventory_[slot].is(Items::COMPASS))
        continue;
      ItemStack updated = inventory_[slot];
      tickLodestoneCompass(*world_, updated);
      if (updated != inventory_[slot])
        setSlot(slot, std::move(updated));
    }
    if (playerEntity_ && !playerEntity_->isRemoved()) {
      if (playerEntity_->hurtMarked) {
        Writer out;
        out.varInt(playerEntity_->id);
        lpVector(out, playerEntity_->deltaMovement);
        packet(data_.playClientbound.setEntityMotion, std::move(out));
        playerEntity_->hurtMarked = false;
      }
      if (wasSleeping_ && !playerEntity_->isSleeping()) {
        wasSleeping_ = false;
        if (!teleportPending_ &&
            (playerEntity_->position - position_).lengthSqr() > 1.0e-6) {
          position_ = playerEntity_->position;
          yaw_ = playerEntity_->yaw;
          pitch_ = playerEntity_->pitch;
          teleportPending_ = true;
          ++pendingTeleportId_;
          Writer tp;
          tp.varInt(pendingTeleportId_);
          positionPacket(tp, position_, {}, yaw_, pitch_);
          packet(data_.playClientbound.playerPosition, std::move(tp));
        }
      } else {
        wasSleeping_ = playerEntity_->isSleeping();
      }
      if (!teleportPending_ &&
          (playerEntity_->position - position_).lengthSqr() > 1.0e-6) {
        position_ = playerEntity_->position;
      }
      if (!hasSentHealth_ ||
          playerEntity_->health() != lastSentHealth_ ||
          playerEntity_->foodData.foodLevel != lastSentFoodLevel_ ||
          playerEntity_->foodData.saturationLevel != lastSentSaturation_) {
        sendSetHealth();
      }
      syncSelfEntityData();
      if (const auto dirtyAttrs =
              encodeDirtyLivingAttributes(*playerEntity_, data_)) {
        sendSyncedPacket(*dirtyAttrs);
      }
      if (clientIsFloating_ && !playerEntity_->isSleeping() &&
          !playerEntity_->isPassenger() && playerEntity_->isAlive() &&
          !playerEntity_->isSpectator() && !playerEntity_->creative &&
          !options_.allowFlight && !playerEntity_->flying &&
          !playerEntity_->isFallFlying() &&
          !playerEntity_->hasEffect(MobEffectId::Levitation) &&
          !playerEntity_->hasEffect(MobEffectId::SlowFalling)) {
        const double gravity =
            playerEntity_->attributeValue(AttributeId::Gravity);
        const int maxFlyingTicks =
            (gravity < 1.0e-5)
                ? std::numeric_limits<int>::max()
                : static_cast<int>(
                      std::ceil(80.0 * std::max(0.08 / gravity, 1.0)));
        if (++aboveGroundTickCount_ > maxFlyingTicks) {
          disconnect("Kicked for flying (or related)");
          return;
        }
      } else {
        clientIsFloating_ = false;
        aboveGroundTickCount_ = 0;
      }
    } else {
      clientIsFloating_ = false;
      aboveGroundTickCount_ = 0;
    }
    if (hasDelayedDestroy_) {
      if (!world_->isLoaded(delayedDestroyPos_)) {
        hasDelayedDestroy_ = false;
        lastSentDestroyState_ = -1;
        broadcastBlockDestruction(breakerEntityId(), delayedDestroyPos_, -1);
      } else {
        const BlockState blockState = world_->getBlock(delayedDestroyPos_);
        if (blockState.isAir() ||
            blockState.block().metadata().hardness < 0.0f) {
          hasDelayedDestroy_ = false;
          lastSentDestroyState_ = -1;
          broadcastBlockDestruction(breakerEntityId(), delayedDestroyPos_, -1);
        } else {
          ItemStack held = inventory_[selectedSlot_];
          if (held.empty() && playerEntity_)
            held = playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
          const std::int64_t ticksSpent = std::max<std::int64_t>(
              0, world_->gameTime() - delayedTickStart_);
          const float destroyProgress =
              blockDestroyProgress(blockState, held) *
              static_cast<float>(ticksSpent + 1);
          const int state = static_cast<int>(destroyProgress * 10.0f);
          if (state != lastSentDestroyState_) {
            broadcastBlockDestruction(breakerEntityId(), delayedDestroyPos_,
                                      state);
            lastSentDestroyState_ = state;
          }
          if (destroyProgress >= 1.0f) {
            hasDelayedDestroy_ = false;
            lastSentDestroyState_ = -1;
            broadcastBlockDestruction(breakerEntityId(), delayedDestroyPos_,
                                      -1);
            tryDestroyBlock(delayedDestroyPos_);
          }
        }
      }
    } else if (isDestroyingBlock_) {
      if (!world_->isLoaded(destroyPos_)) {
        clearBlockDestructionProgress();
      } else {
        const BlockState blockState = world_->getBlock(destroyPos_);
        if (blockState.isAir() ||
            blockState.block().metadata().hardness < 0.0f) {
          clearBlockDestructionProgress();
        } else {
          ItemStack held = inventory_[selectedSlot_];
          if (held.empty() && playerEntity_)
            held = playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
          const std::int64_t ticksSpent = std::max<std::int64_t>(
              0, world_->gameTime() - destroyStartTick_);
          const float destroyProgress =
              blockDestroyProgress(blockState, held) *
              static_cast<float>(ticksSpent + 1);
          const int state = static_cast<int>(destroyProgress * 10.0f);
          if (state != lastSentDestroyState_) {
            broadcastBlockDestruction(breakerEntityId(), destroyPos_, state);
            lastSentDestroyState_ = state;
          }
        }
      }
    }
    refreshChunkView();
    if (openContainer_ && openContainer_->isVehicleInventoryMenu)
      syncVehicleInventoryContainer();
    else
      syncAnyOpenContainer();
    sendChunkBatch();
    if (joinPositionPending_ && !sentChunks_.empty()) {
      if (respawning_)
        finishRespawn();
      else
        finishJoin();
    }
  } catch (const ProtocolError &) {
    disconnect("Unsupported entity state for protocol 775");
  }
}

bool Session::noBlocksAroundPlayer() const {
  if (!world_ || !playerEntity_)
    return false;
  Aabb box = playerEntity_->boundingBox().inflate(0.0625);
  box.minY -= 0.55;
  const int minX = static_cast<int>(std::floor(box.minX));
  const int minY = static_cast<int>(std::floor(box.minY));
  const int minZ = static_cast<int>(std::floor(box.minZ));
  const int maxX = static_cast<int>(std::floor(box.maxX));
  const int maxY = static_cast<int>(std::floor(box.maxY));
  const int maxZ = static_cast<int>(std::floor(box.maxZ));
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      for (int y = minY; y <= maxY; ++y) {
        const Pos p{x, y, z};
        if (!world_->isLoaded(p) || !world_->getBlock(p).isAir())
          return false;
      }
    }
  }
  return true;
}

void Session::handleTeleportToEntityPacket(Reader &in) {
  const auto rawUuid = in.raw(16);
  if (!in.empty())
    throw ProtocolError("invalid teleport_to_entity");
  if (!world_ || !playerEntity_ || playerEntity_->isRemoved() ||
      !playerEntity_->isSpectator() || teleportPending_) {
    return;
  }
  Uuid targetUuid{};
  std::copy(rawUuid.begin(), rawUuid.end(), targetUuid.begin());
  for (const auto &ptr : world_->entities) {
    if (!ptr || ptr->isRemoved() || ptr.get() == playerEntity_.get())
      continue;
    if (uuidFromWords(ptr->uuid) == targetUuid) {
      teleportPlayer(ptr->position, ptr->yaw, ptr->pitch);
      return;
    }
  }
  for (Session *peer : collectPeerSessions()) {
    if (peer && peer != this && peer->uuid() == targetUuid &&
        peer->playerEntity() && !peer->playerEntity()->isRemoved()) {
      const auto &pe = *peer->playerEntity();
      teleportPlayer(pe.position, pe.yaw, pe.pitch);
      return;
    }
  }
}

void Session::handleSetCommandMinecartPacket(Reader &in) {
  const int entityId = in.varInt();
  const std::string command = in.string(32767);
  const bool trackOutput = in.bool_();
  if (!in.empty())
    throw ProtocolError("invalid set_command_minecart");
  if (!canUseGameMasterBlocks()) {
    sendCommandMessage(command::Message{"advMode.notAllowed", {}});
    return;
  }
  if (!world_)
    return;
  for (const auto &ptr : world_->entities) {
    if (!ptr || ptr->id != entityId || ptr->isRemoved())
      continue;
    if (auto *cart = dynamic_cast<MinecartCommandBlock *>(ptr.get())) {
      cart->command = command;
      cart->successCount = 0;
      cart->trackOutput = trackOutput;
      if (!trackOutput)
        cart->lastOutput.reset();
      cart->syncDataFields();
      if (!command.empty()) {
        const char *key = world_->rules.commandBlocksWork
                              ? "advMode.setCommand.success"
                              : "advMode.setCommand.disabled";
        sendCommandMessage(command::Message{key, {command}});
      }
    }
    return;
  }
}

} // namespace tuff::net
