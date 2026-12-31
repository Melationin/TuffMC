#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "rules.hpp"
#include <tuff/network/protocol_sync.hpp>
#include <tuff/network/session.hpp>

namespace tuff::net {
using nbt::Tag;

void Session::sendCarpetPayload(const Tag &data) {
  Writer out;
  out.string("carpet:hello");
  out.raw(nbt::writeNetwork(data));
  packet(data_.packet("play", "clientbound", "custom_payload"), std::move(out));
}

void Session::sendCarpetFooter(const Tag &footer) {
  sendSyncedPacket(encodeTabList(Tag::makeString(), footer, data_));
}

void Session::syncCarpetSettings(int view, int simulation) {
  if (options_.viewDistance != view) {
    options_.viewDistance = view;
    const int effective = std::min(clientViewDistance_, view);
    if (effectiveViewDistance_ != effective) {
      effectiveViewDistance_ = effective;
      Writer radius;
      radius.varInt(effective);
      send("set_chunk_cache_radius", std::move(radius));
      refreshChunkView(true);
    }
  }
  if (options_.simulationDistance != simulation) {
    options_.simulationDistance = simulation;
    sendSyncedPacket(encodeSetSimulationDistance(simulation, data_));
  }
  if (playerEntity_ && playerEntity_->creative && !playerEntity_->isRemoved() &&
      playerEntity_->noPhysics != (playerEntity_->isSpectator() || carpet::phases(*playerEntity_)))
    carpet::syncPhysics(*playerEntity_);
  if (commandRevision_ != carpet::commandsRevision) {
    commandRevision_ = carpet::commandsRevision;
    sendCommands();
  }
  if (carpetRevision_ && carpetRevision_ != carpet::rulesRevision && !carpet::superSecretSetting) {
    sendCarpetPayload(carpet::rulePacket(carpetRevision_));
    carpetRevision_ = carpet::rulesRevision;
  }
}

void Session::handleCarpetPayload(std::string_view channel, Reader &in) {
  if (channel != "carpet:hello" || in.remaining() > 32767)
    return;
  Tag data;
  try {
    data = nbt::readNetworkAny(in.raw(in.remaining()), nullptr, 131072, 8);
  } catch (const nbt::Error &) {
    return;
  }
  if (auto hello = data.get("420"); hello && hello->isString() && !carpetRevision_) {
    sendCarpetPayload(carpet::rulePacket(0));
    carpetRevision_ = carpet::rulesRevision;
  }
  const auto *request = data.get("clientCommand");
  if (!request || !carpetRevision_ || !playerEntity_ || !commands_ || !commandContext_)
    return;
  const auto *id = request->get("id");
  const auto *line = request->get("command");
  if (!id || !id->isString() || !line || !line->isString())
    return;
  auto text = line->asStringView();
  if (text.empty() || text.find_first_of("\r\n\0", 0, 3) != std::string_view::npos)
    return;

  // Same identity, permissions, world and dispatcher as ordinary player commands.
  command::Source source;
  int rc = executePlayerCommand(text, source);
  auto result = Tag::makeCompound();
  result.put("id", *id);
  result.put("return", Tag::makeInt(std::max(rc, 0)));
  if (rc < 0)
    result.put("error", Tag::makeString("Unknown or incomplete command"));
  std::vector<Tag> output;
  size_t bytes = 0;
  for (const auto &msg : source.messages) {
    std::string plain = msg.key;
    for (const auto &arg : msg.args)
      plain += " " + arg;
    bytes += plain.size() + 4;
    if (plain.size() > 20000 || bytes > 256 * 1024) {
      result.put("error", Tag::makeString("Command output too large"));
      break;
    }
    if (msg.failure)
      result.put("error", Tag::makeString(plain));
    else
      output.push_back(Tag::makeString(plain));
  }
  if (!output.empty())
    result.put("output", Tag::makeList(8, std::move(output)));
  auto response = Tag::makeCompound();
  response.put("clientCommand", std::move(result));
  sendCarpetPayload(response);
}
} // namespace tuff::net
