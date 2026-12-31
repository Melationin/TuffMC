#include "codec.hpp"
#include "tasks.hpp"
#include <tuff/commands/command.hpp>

#include <tuff/network/session.hpp>
#include <tuff/network/session_progression.hpp>
#include <tuff/world/block/entity/block_entity.hpp>
#include <tuff/world/entity/entity.hpp>
#include <tuff/world/entity/entity_codec.hpp>
#include <tuff/world/level/world.hpp>
#include <tuff/world/levelgen/structure.hpp>

#include <cmath>
#include <utility>

namespace tuff::net {
using namespace tuff::servux;

// Fabric clients check this prefix before accepting a channel.
static constexpr std::string_view servuxVersion =
    "servux-fabric-26.1-tuff.0.2.1";

class ServuxConnection {
  Session &s;
  Session::ServuxState &peer;
  World &world;
  const Settings &config = settings;

public:
  bool registered(Channel c) const {
    return (peer.subscriptions & (1u << c)) &&
           (config.mode == Mode::Auto ||
            modern(c) == (config.mode == Mode::Modern));
  }

private:
  bool modern(Channel c) const { return peer.modern & (1u << c); }
  bool canRead() const {
    return config.publicNbt || s.commandPermissionLevel() >= 2;
  }

  void send(std::string_view channel, const Writer &body) {
    if (body.data.size() > 1048576 || s.closed())
      return;
    Writer out;
    out.string(channel);
    out.raw(body.data);
    s.packet(s.data_.packet("play", "clientbound", "custom_payload"),
             std::move(out));
  }

  void advertise() {
    Writer body;
    for (const auto &d : channels) {
      if (!body.data.empty())
        body.u8(0);
      body.data.insert(body.data.end(), d.id.begin(), d.id.end());
    }
    send("minecraft:register", body);
  }

  void compound(Channel c, int type, const Tag &tag) {
    Writer body;
    body.varInt(type);
    writeTag(body, tag, type != 1 && modern(c));
    send(channels[c].id, body);
  }

  void large(Channel c, const Tag &tag) {
    split(c, modern(c), tag, c == Structures ? peer.structureLimit : 16777216,
          [&](Writer &&body) { send(channels[c].id, body); });
  }

  Tag spawnData() {
    auto tag = Tag::makeCompound();
    peer.spawn = s.homeWorld_->worldSpawn;
    peer.spawnDimension = s.homeWorld_->worldSpawnDimension();
    tag.put("spawnDimension",
            Tag::makeString(peer.spawnDimension.empty() ? "minecraft:overworld"
                                                        : peer.spawnDimension));
    tag.put("spawnPosX", Tag::makeInt(peer.spawn.x));
    tag.put("spawnPosY", Tag::makeInt(peer.spawn.y));
    tag.put("spawnPosZ", Tag::makeInt(peer.spawn.z));
    return tag;
  }

  void spawnReply() {
    auto tag = spawnData();
    if (!modern(Hud)) {
      tag.put("id", Tag::makeString(channels[Hud].id));
      tag.put("servux", Tag::makeString(servuxVersion));
      tag.put("version", Tag::makeInt(channels[Hud].legacyVersion));
    }
    compound(Hud, 3, tag);
  }

  void weather(bool force) {
    const auto &w = s.homeWorld_->weather();
    const int rain = w.raining ? w.rainTime : -1;
    const int thunder = w.thundering ? w.thunderTime : -1;
    const int clear = w.clearWeatherTime;
    auto changed = [](int old, int now) {
      return (old < 0) != (now < 0) || (now != old && now != old - 1);
    };
    bool update = force || changed(peer.rain, rain) ||
                  changed(peer.thunder, thunder) ||
                  changed(peer.clear, clear) || (peer.clear > 0 && clear == 0);
    peer.rain = rain;
    peer.thunder = thunder;
    peer.clear = clear;
    if (!update)
      return;
    auto tag = Tag::makeCompound();
    if (!modern(Hud)) {
      tag.put("id", Tag::makeString(channels[Hud].id));
      tag.put("servux", Tag::makeString(servuxVersion));
    }
    tag.put("isRaining", Tag::makeByte(w.raining));
    tag.put("isThundering", Tag::makeByte(w.thundering));
    if (w.raining)
      tag.put("SetRaining", Tag::makeInt(w.rainTime));
    if (w.thundering)
      tag.put("SetThundering", Tag::makeInt(w.thunderTime));
    tag.put("SetClear", Tag::makeInt(clear));
    compound(Hud, 5, tag);
  }

  void metadata(Channel c) {
    const auto &d = channels[c];
    auto tag = c == Hud ? spawnData() : Tag::makeCompound();
    tag.put("name", Tag::makeString(d.name));
    tag.put("id", Tag::makeString(d.id));
    tag.put("version", Tag::makeInt(d.version(modern(c))));
    tag.put("servux", Tag::makeString(servuxVersion));
    if (c == Structures)
      tag.put("timeout", Tag::makeInt(600));
    if (c == Tweaks) {
      tag.put("stackingShulkers", Tag::makeByte(0));
      tag.put("stackingShulkersMax", Tag::makeInt(1));
    }
    compound(c, 1, tag);
    if (c == Hud)
      weather(true);
    if (c == Structures)
      peer.nextStructures = 0;
  }

  void structures() {
    // Use only the starts of chunks already sent to this client. Never load
    // neighbouring chunks or run generation in response to a play payload.
    auto list = Tag::makeList(10);
    for (auto key : s.sentChunks_) {
      auto [cx, cz] = unpackChunkPosKey(key);
      const WorldChunk *chunk = nullptr;
      if (!world.isLoaded({cx * 16, world.minY(), cz * 16}, chunk) || !chunk)
        continue;
      const auto *data = worldgen::findChunkStructureData(*chunk);
      if (!data || data->starts.empty())
        continue;
      auto encoded = worldgen::encodeChunkStructureDataTag(data);
      auto *starts = encoded.get("starts");
      if (!starts || !starts->isCompound())
        continue;
      for (auto &[keyName, tag] : starts->asCompound()) {
        auto it = data->starts.find(std::string_view(keyName));
        if (it == data->starts.end() || !it->second.isValid())
          continue;
        tag.put("ExpandBox", Tag::makeByte(it->second.terrainAdjustment !=
                                           worldgen::TerrainAdjustment::None));
        list.asList().push_back(std::move(tag));
      }
    }
    auto tag = Tag::makeCompound();
    tag.put("Structures", std::move(list));
    large(Structures, tag);
  }

  static Tag entityTag(const Entity &entity) {
    if (entity.isRemoved() || entity.isPlayer())
      return {};
    std::string error;
    auto tag = entity_codec::encodeEntityNbt(entity, error);
    if (!error.empty() || !tag.isCompound())
      return {};
    return tag;
  }

  void simple(Channel c, int type, Reader &in) {
    if (!modern(c))
      (void)in
          .varInt(); // 0.10.3 consumes the transaction id but does not echo it.
    Writer body;
    body.varInt(type + 2);
    Tag tag;
    if (type == 3) {
      auto pos = in.position();
      if (!in.empty() || !s.hasChunk(pos))
        return;
      auto be = world.getBlockEntity(pos);
      if (!be || be->removed)
        return;
      tag = saveBlockEntityWithId(*be);
      body.position(pos);
    } else {
      int id = in.varInt();
      if (!in.empty() || !s.trackedEntities_.contains(id))
        return;
      for (const auto &entity : world.entities) {
        if (entity && entity->id == id) {
          tag = entityTag(*entity);
          break;
        }
      }
      body.varInt(id);
    }
    if (!tag.isCompound())
      return;
    if (c == Litematics)
      markActivity();
    writeTag(body, tag, modern(c));
    send(channels[c].id, body);
  }

  void bulk(Reader &in) {
    // Minecraft's ChunkPos.asLong stores X in the low half, unlike TUFF.
    auto packed = static_cast<std::uint64_t>(in.i64());
    int cx = std::int32_t(packed), cz = std::int32_t(packed >> 32);
    if (!s.sentChunks_.contains(packChunkPosKey(cx, cz)))
      return;
    auto request = readTag(in, modern(Litematics));
    auto *task = request.get("Task");
    if (task ? (!task->isString() || task->asString() != "BulkEntityRequest")
             : modern(Litematics))
      return;
    int low = std::max(world.minY(), integer(request, "minY", world.minY()));
    int high =
        std::min(world.maxY() - 1, integer(request, "maxY", world.maxY() - 1));
    if (high < low)
      return;
    auto tiles = Tag::makeList(10);
    auto entities = Tag::makeList(10);
    world.forEachBlockEntityInChunk(
        cx, cz, [&](Pos pos, const std::shared_ptr<BlockEntity> &be) {
          if (pos.y >= low && pos.y <= high)
            tiles.asList().push_back(saveBlockEntityWithId(*be));
        });
    double x = cx * 16.0, z = cz * 16.0;
    for (auto *e :
         world.entitiesIn({x, double(low), z, x + 16, high + 1.0, z + 16})) {
      if (!s.trackedEntities_.contains(e->id))
        continue;
      auto tag = entityTag(*e);
      if (tag.isCompound()) {
        tag.put("entityId", Tag::makeInt(e->id));
        entities.asList().push_back(std::move(tag));
      }
    }
    auto result = Tag::makeCompound();
    result.put("Task", Tag::makeString("BulkEntityReply"));
    result.put("chunkX", Tag::makeInt(cx));
    result.put("chunkZ", Tag::makeInt(cz));
    result.put("TileEntities", std::move(tiles));
    result.put("Entities", std::move(entities));
    markActivity();
    large(Litematics, result);
  }

  void recipes() {
    if (!s.progression_ || std::uint64_t(s.connectionTicks_) < peer.nextRecipes)
      return;
    peer.nextRecipes = s.connectionTicks_ + 100;
    auto list = Tag::makeList(10);
    for (const auto &recipe : s.progression_->recipeCatalog().servuxRecipes()) {
      if (!recipe.servuxRecipe.isCompound())
        continue;
      auto entry = Tag::makeCompound();
      entry.put("id_reg", Tag::makeString("minecraft:recipe"));
      entry.put("id_value", Tag::makeString(recipe.recipeId));
      entry.put("recipe", recipe.servuxRecipe);
      list.asList().push_back(std::move(entry));
    }
    auto tag = Tag::makeCompound();
    tag.put("RecipeManager", std::move(list));
    large(Hud, tag);
  }

  bool canEdit() const {
    return s.commandPermissionLevel() >= 2 && s.gameMode() == 1;
  }

  void report(const TaskNotice &notice) {
    if (notice.text.empty())
      return;
    if (registered(Litematics) && modern(Litematics)) {
      auto data = Tag::makeCompound();
      data.put("InfoHudComplete", Tag::makeByte(notice.finished));
      if (!notice.finished) {
        auto line = Tag::makeCompound();
        line.put("Type", Tag::makeString("STRING"));
        line.put("Data", Tag::makeList(8, {Tag::makeString(notice.text)}));
        data.put("InfoHudSync", Tag::makeList(10, {std::move(line)}));
      }
      compound(Litematics, 16, data);
    }
    if (notice.finished || !modern(Litematics))
      s.sendSystemComponent(Tag::makeString("Servux | " + notice.text));
  }

  bool projectionOffered() const {
    const auto &link = *peer.litematica;
    return link.stage == LitematicaLink::Offered &&
           (config.mode == Mode::Auto || link.codec == config.mode);
  }

  void unregisterProjection() {
    auto &link = *peer.litematica;
    link.stage = LitematicaLink::Waiting;
    link.declined = true;
    link.retry = link.codec = Mode::Auto;
    link.offerAt = 0;
    peer.subscriptions &= ~(1u << Litematics);
  }

  void markActivity() {
    auto &link = *peer.litematica;
    link.stage = LitematicaLink::Active;
    peer.subscriptions |= 1u << Litematics;
  }

  // A client may lock its metadata request loop after four seconds.
  // Never infer its codec from MiniHUD. Only offer a pinned version or a
  // version explicitly requested by the player. No request means no ACK.
  void offerMetadata() {
    auto &link = *peer.litematica;
    if (link.cooldown)
      --link.cooldown;
    Mode mode = std::exchange(link.retry, Mode::Auto);
    if (mode == Mode::Auto) {
      if (!link.offerAt || s.connectionTicks_ < link.offerAt)
        return;
      link.offerAt = 0;
      if (!link.advertised || link.declined ||
          link.stage != LitematicaLink::Waiting)
        return;
      mode = config.mode;
    }
    if (mode == Mode::Auto || link.stage == LitematicaLink::Unsupported ||
        (link.codec != Mode::Auto && link.codec != mode) ||
        (config.mode != Mode::Auto && mode != config.mode))
      return;
    link.cooldown = 40;
    link.offerAt = 0;
    if (link.stage == LitematicaLink::Waiting) {
      link.stage = LitematicaLink::Offered;
      link.codec = mode;
      link.declined = false;
      peer.modern = (peer.modern & ~(1u << Litematics)) |
                    (unsigned(mode == Mode::Modern) << Litematics);
    }
    metadata(Litematics);
  }

  void updateMode() {
    if (peer.litematica->advertised)
      peer.litematica->offerAt = s.connectionTicks_ + 1;
    peer.nextRecipes = 0;
    peer.revision = config.revision;
    for (unsigned i = 0; i < Count; ++i) {
      auto c = Channel(i);
      // A forced mode suspends incompatible subscriptions. Resume them
      // when an operator selects the matching codec again.
      if (registered(c))
        metadata(c);
    }
  }

public:
  explicit ServuxConnection(Session &session)
      : s(session), peer(session.servux_), world(session.world()) {}

  void tick(bool join) {
    peer.budget = 64;
    peer.bulkBudget = 2;
    if (join) {
      if (!peer.litematica)
        peer.litematica = std::make_shared<LitematicaLink>();
      peer.litematica->owner = s.username();
      std::erase_if(links, [](auto &p) { return p.expired(); });
      links.push_back(peer.litematica);
      if (peer.litematica->advertised)
        peer.litematica->offerAt = s.connectionTicks_ + 20;
      peer.revision = config.revision;
      peer.dimension = s.currentDimensionId_;
      advertise();
      return;
    }
    if (peer.revision != config.revision)
      updateMode();
    offerMetadata();
    if (peer.job) {
      auto *ctx = s.commandContext_;
      auto *manager = ctx && ctx->chunkManagerForWorld
                          ? ctx->chunkManagerForWorld(&world)
                          : nullptr;
      report(
          advance(peer.job, world, manager,
                  (registered(Litematics) || projectionOffered()) && canEdit(),
                  modern(Litematics), s.connectionTicks_));
    }
    if (!peer.subscriptions)
      return;
    bool moved = peer.dimension != s.currentDimensionId_;
    if (moved)
      peer.dimension = s.currentDimensionId_;
    if (registered(Hud)) {
      if (moved || peer.spawn != s.homeWorld_->worldSpawn ||
          peer.spawnDimension != s.homeWorld_->worldSpawnDimension())
        spawnReply();
      weather(moved);
    }
    if (registered(Structures)) {
      int cx = int(std::floor(s.playerPosition().x / 16));
      int cz = int(std::floor(s.playerPosition().z / 16));
      auto now = std::uint64_t(s.connectionTicks_);
      if ((moved || cx != peer.chunkX || cz != peer.chunkZ) &&
          peer.nextStructures > now + 20)
        peer.nextStructures = now + 20;
      if (now >= peer.nextStructures && !s.sentChunks_.empty()) {
        peer.chunkX = cx;
        peer.chunkZ = cz;
        peer.nextStructures = now + 200;
        structures();
      }
    }
  }

  void receive(std::string_view id, Reader &in) {
    if (id.size() > 128) return;
    if (id == "minecraft:register" || id == "minecraft:unregister") {
      if (in.remaining() > 32767)
        return;
      const bool adding = id == "minecraft:register";
      auto raw = in.raw(in.remaining());
      std::string_view names(reinterpret_cast<const char *>(raw.data()),
                             raw.size());
      while (!names.empty()) {
        auto end = names.find('\0');
        auto channel = names.substr(0, end);
        if (channel == channels[Litematics].id) {
          if (!peer.litematica)
            peer.litematica = std::make_shared<LitematicaLink>();
          auto &link = *peer.litematica;
          if (adding && !link.advertised) {
            link.advertised = true;
            link.declined = false;
            link.offerAt = s.connectionTicks_ + 20;
          } else if (!adding) {
            link.advertised = false;
            unregisterProjection();
          }
        }
        if (!adding)
          for (unsigned i = 0; i < Count; ++i)
            if (channels[i].id == channel)
              peer.subscriptions &= ~(1u << i);
        if (end == std::string_view::npos)
          break;
        names.remove_prefix(end + 1);
      }
      return;
    }
    if (!peer.litematica || s.phase_ != Phase::Play)
      return;
    auto it = std::find_if(channels.begin(), channels.end(),
                           [&](auto &d) { return d.id == id; });
    if (it == channels.end() || in.remaining() > 32767)
      return;
    if (peer.revision != config.revision)
      updateMode();
    auto c = Channel(it - channels.begin());
    int type = in.varInt();
    auto &link = *peer.litematica;
    const bool offered = c == Litematics && projectionOffered();
    if (c == Litematics && (registered(c) || offered) &&
        (type == 13 || (modern(c) && (type == 14 || type == 17)))) {
      // PacketSplitter may deliver more than 64 contiguous slices in one tick.
      if (type != 13 || !peer.job) {
        if (!peer.budget)
          return;
        --peer.budget;
      }
      if (!canEdit()) {
        report({"editing requires creative mode and permission level 2", true});
        return;
      }
      auto notice = upload(peer.job, world, s.username(), modern(c), type, in,
                           s.connectionTicks_);
      if (notice.accepted)
        markActivity();
      report(notice);
      return;
    }
    if (!peer.budget)
      return;
    --peer.budget;
    if (type == (c == Structures ? 3 : 2)) {
      auto request = readTag(in, false);
      auto codec = negotiate(c, Mode::Auto, request);
      peer.subscriptions &= ~(1u << c);
      if (c == Litematics) {
        link.retry = Mode::Auto;
        link.offerAt = 0;
        link.declined = false;
        link.codec = !codec ? Mode::Auto : *codec ? Mode::Modern : Mode::Legacy;
        link.stage =
            codec ? LitematicaLink::Requested : LitematicaLink::Unsupported;
      }
      if (!codec)
        return;
      peer.subscriptions |= 1u << c;
      peer.modern = (peer.modern & ~(1u << c)) | (unsigned(*codec) << c);
      if (c == Structures)
        peer.structureLimit = std::clamp(
            integer(request, "max_receive_s2c", 16777216), 1, 16777216);
      if (registered(c))
        metadata(c);
      return;
    }
    if ((c == Structures && type == 4) || (c != Structures && modern(c) &&
                                           type == (c == Hud          ? 9
                                                    : c == Litematics ? 8
                                                                      : 7))) {
      peer.subscriptions &= ~(1u << c);
      if (c == Litematics)
        unregisterProjection();
      return;
    }
    if (!registered(c) && !offered)
      return;
    if (c == Hud) {
      if (type == 4) {
        readTag(in, modern(c));
        spawnReply();
        weather(true);
      } else if (type == 6) {
        readTag(in, modern(c));
        recipes();
      }
      // TODO: HUD logger requests need the corresponding server-side counters.
    } else if (c == Structures) {
      // The legacy Structures handler delegates this request to the HUD
      // provider.
      if (!modern(c) && type == 11 && (!modern(Hud) || registered(Hud)))
        spawnReply();
    } else if (canRead()) {
      if (type == 3 || type == 4)
        simple(c, type, in);
      else if (c == Litematics && type == 7 && peer.bulkBudget) {
        --peer.bulkBudget;
        bulk(in);
      }
    }
  }
};

bool Session::servuxPlacementEnabled() {
  ServuxConnection connection(*this);
  return connection.registered(Litematics) || connection.registered(Tweaks);
}

void Session::syncServux(bool join) { ServuxConnection(*this).tick(join); }

void Session::handleServuxPayload(std::string_view channel, Reader &in) {
  try {
    ServuxConnection(*this).receive(channel, in);
  } catch (const ProtocolError &) {
    // Invalid custom payloads must not disconnect a healthy play session.
  } catch (const nbt::Error &) {
  }
}
} // namespace tuff::net
