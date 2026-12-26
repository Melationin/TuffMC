#include "tuff/commands/command.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/network/crypto.hpp"
#include "tuff/network/protocol_sync.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("batch4_net_chat_auth_test failed: " + msg);
}

struct CapturedPacket {
  int id = -1;
  Bytes body; // starts right at packetId VarInt
  Bytes payload;
};

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> out;
  for (auto &raw : session.takeOutput()) {
    auto body = popFrame(raw);
    require(body.has_value() && raw.empty(), "valid framed output packet");
    Reader r(*body);
    const int id = r.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(r.pos),
                  body->end());
    out.push_back({id, std::move(*body), std::move(payload)});
  }
  return out;
}

Bytes readByteArray(Reader &in, std::size_t maxLen = 4096) {
  const int len = in.varInt();
  require(len >= 0 && static_cast<std::size_t>(len) <= maxLen,
          "valid byte array length");
  const auto span = in.raw(static_cast<std::size_t>(len));
  return Bytes(span.begin(), span.end());
}

void writeHandshake(Session &session, int next = 2, int protocol = 775) {
  Writer out;
  out.varInt(protocol);
  out.string("localhost");
  out.i16(25565);
  out.varInt(next);
  session.receive(frame(0, out.data));
}

void writeHello(Session &session, std::string_view username,
                const Uuid &uid = Uuid{}) {
  Writer out;
  out.string(username);
  out.raw(uid);
  session.receive(frame(0, out.data));
}

void joinOfflinePlay(Session &session, const ProtocolData &data,
                     std::string_view username, const Uuid &uid = Uuid{}) {
  writeHandshake(session, 2);
  writeHello(session, username, uid);
  require(session.phase() == Phase::Login, "in login phase");
  (void)drainPackets(session);

  session.receive(frame(3, {})); // login_acknowledged
  require(session.phase() == Phase::Configuration, "in configuration phase");
  (void)drainPackets(session);

  Writer kp;
  kp.varInt(0);
  session.receive(frame(
      data.packet("configuration", "serverbound", "select_known_packs"),
      kp.data));
  (void)drainPackets(session);

  session.receive(frame(3, {})); // finish_configuration
  require(session.phase() == Phase::Play, "entered play phase");
  (void)drainPackets(session);

  Writer ackTp;
  ackTp.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            ackTp.data));
  (void)drainPackets(session);
}

std::optional<std::string> readNbtStringOrTranslateKey(Reader &r,
                                                       std::vector<std::string> *args = nullptr) {
  if (r.empty())
    return std::nullopt;
  const std::uint8_t tagType = r.u8();
  auto readStr = [&]() -> std::string {
    const std::uint16_t len =
        static_cast<std::uint16_t>((r.u8() << 8) | r.u8());
    const auto bytes = r.raw(len);
    return std::string(reinterpret_cast<const char *>(bytes.data()), len);
  };
  if (tagType == 8) {
    return readStr();
  }
  if (tagType != 10)
    return std::nullopt;
  std::optional<std::string> found;
  while (!r.empty()) {
    const std::uint8_t childType = r.u8();
    if (childType == 0)
      break;
    const std::string name = readStr();
    if (childType == 8) {
      const std::string val = readStr();
      if (name == "translate" || name == "text")
        found = val;
    } else if (childType == 9) {
      const std::uint8_t elemType = r.u8();
      const std::int32_t count = r.i32();
      for (std::int32_t i = 0; i < count; ++i) {
        if (elemType == 8) {
          const std::string s = readStr();
          if (args && name == "with")
            args->push_back(s);
        } else if (elemType == 10) {
          // Read nested compound looking for "text".
          while (!r.empty()) {
            const std::uint8_t nt = r.u8();
            if (nt == 0)
              break;
            const std::string nk = readStr();
            if (nt == 8) {
              const std::string nv = readStr();
              if (args && name == "with" && nk == "text")
                args->push_back(nv);
            } else {
              return found;
            }
          }
        } else {
          return found;
        }
      }
    } else if (childType == 1) {
      (void)r.u8();
    } else {
      return found;
    }
  }
  return found;
}

void testAsyncMojangAuthNonBlocking(const ProtocolData &data) {
  auto kp = std::make_shared<const crypto::RsaKeyPair>(
      crypto::deterministicTestRsa1024KeyPair());
  const std::array<std::uint8_t, 16> sharedSecret = {
      0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
      0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};

  // 1. Successful async verification completes on tick() without stalling receive().
  {
    World world;
    std::atomic<bool> verifierFinished{false};
    ServerOptions opts;
    opts.onlineMode = true;
    opts.asyncOnlineAuth = true;
    opts.rsaKeyPair = kp;
    opts.authVerifier = [&](std::string_view user, std::string_view)
        -> std::optional<crypto::AuthProfile> {
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      crypto::AuthProfile prof;
      prof.uuid = {0x86, 0x67, 0xba, 0x71, 0xb8, 0x5a, 0x40, 0x04,
                   0xaf, 0x54, 0x45, 0x7a, 0x97, 0x34, 0xee, 0xd7};
      prof.name = std::string(user);
      prof.properties.push_back(
          {"textures", "async_skin_b64", std::string("async_sig")});
      verifierFinished.store(true, std::memory_order_release);
      return prof;
    };

    Session session(world, data, opts);
    writeHandshake(session, 2);
    writeHello(session, "AsyncUser");
    auto helloPkts = drainPackets(session);
    require(helloPkts.size() == 1, "server sent login hello");

    Reader hr(helloPkts[0].payload);
    (void)hr.string();
    const Bytes serverPubDer = readByteArray(hr);
    const Bytes challenge = readByteArray(hr, 64);
    const auto parsedPub = crypto::parseRsaPublicKeySpkiDer(serverPubDer);
    require(parsedPub.has_value(), "parsed RSA public key");

    Writer keyW;
    const Bytes encSec = crypto::rsaEncryptPkcs1v15(*parsedPub, sharedSecret);
    const Bytes encCh = crypto::rsaEncryptPkcs1v15(*parsedPub, challenge);
    keyW.varInt(static_cast<int>(encSec.size()));
    keyW.raw(encSec);
    keyW.varInt(static_cast<int>(encCh.size()));
    keyW.raw(encCh);

    const auto t0 = std::chrono::steady_clock::now();
    session.receive(frame(data.packet("login", "serverbound", "key"), keyW.data));
    const auto receiveMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    require(receiveMs < 40,
            "Session::receive did not block on async Mojang verifier");
    require(!verifierFinished.load(std::memory_order_acquire),
            "verifier still running asynchronously after receive");
    require(session.phase() == Phase::Login && !session.closed(),
            "session waits in Verifying login state");
    require(session.takeOutput().empty(),
            "login_finished not emitted before async verification completes");

    // Immediate tick must not block or close either.
    session.tick();
    require(session.phase() == Phase::Login && !session.closed(),
            "tick before completion stays non-blocking in Login");

    const auto waitStart = std::chrono::steady_clock::now();
    while (session.takeOutput().empty()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      session.tick();
      require(std::chrono::steady_clock::now() - waitStart <
                  std::chrono::seconds(2),
              "async auth did not complete in time");
    }
    require(verifierFinished.load(std::memory_order_acquire),
            "verifier completed before login_finished");
    require(!session.closed() && session.loginProperties().size() == 1,
            "async auth populated loginProperties");
    require(session.loginProperties()[0].name == "textures" &&
                session.loginProperties()[0].value == "async_skin_b64" &&
                session.loginProperties()[0].signature == "async_sig",
            "async auth preserved skin property");
  }

  // 2. Failed async auth disconnects cleanly on poll/tick.
  {
    World world;
    ServerOptions opts;
    opts.onlineMode = true;
    opts.asyncOnlineAuth = true;
    opts.rsaKeyPair = kp;
    opts.authVerifier = [](std::string_view, std::string_view)
        -> std::optional<crypto::AuthProfile> {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      return std::nullopt;
    };
    Session session(world, data, opts);
    writeHandshake(session, 2);
    writeHello(session, "FailAsync");
    auto helloPkts = drainPackets(session);
    Reader hr(helloPkts[0].payload);
    (void)hr.string();
    const Bytes serverPubDer = readByteArray(hr);
    const Bytes challenge = readByteArray(hr, 64);
    const auto parsedPub = crypto::parseRsaPublicKeySpkiDer(serverPubDer);
    Writer keyW;
    const Bytes encSec = crypto::rsaEncryptPkcs1v15(*parsedPub, sharedSecret);
    const Bytes encCh = crypto::rsaEncryptPkcs1v15(*parsedPub, challenge);
    keyW.varInt(static_cast<int>(encSec.size()));
    keyW.raw(encSec);
    keyW.varInt(static_cast<int>(encCh.size()));
    keyW.raw(encCh);
    session.receive(frame(data.packet("login", "serverbound", "key"), keyW.data));
    require(!session.closed(), "not closed while verifying");

    const auto start = std::chrono::steady_clock::now();
    while (!session.closed()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      session.pollAsyncLogin();
      require(std::chrono::steady_clock::now() - start <
                  std::chrono::seconds(2),
              "failed async auth should disconnect");
    }
    require(session.error().find("verify username") != std::string::npos,
            "disconnect reason on failed async auth");
  }

  // 3. Disconnecting/destroying Session mid-verification never blocks or crashes.
  {
    World world;
    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    {
      ServerOptions opts;
      opts.onlineMode = true;
      opts.asyncOnlineAuth = true;
      opts.rsaKeyPair = kp;
      opts.authVerifier = [&](std::string_view, std::string_view)
          -> std::optional<crypto::AuthProfile> {
        started.store(true, std::memory_order_release);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        finished.store(true, std::memory_order_release);
        return std::nullopt;
      };
      Session session(world, data, opts);
      writeHandshake(session, 2);
      writeHello(session, "CancelAsync");
      auto helloPkts = drainPackets(session);
      Reader hr(helloPkts[0].payload);
      (void)hr.string();
      const Bytes serverPubDer = readByteArray(hr);
      const Bytes challenge = readByteArray(hr, 64);
      const auto parsedPub = crypto::parseRsaPublicKeySpkiDer(serverPubDer);
      Writer keyW;
      const Bytes encSec = crypto::rsaEncryptPkcs1v15(*parsedPub, sharedSecret);
      const Bytes encCh = crypto::rsaEncryptPkcs1v15(*parsedPub, challenge);
      keyW.varInt(static_cast<int>(encSec.size()));
      keyW.raw(encSec);
      keyW.varInt(static_cast<int>(encCh.size()));
      keyW.raw(encCh);
      session.receive(frame(data.packet("login", "serverbound", "key"), keyW.data));
      for (int i = 0; i < 40 && !started.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      require(started.load(std::memory_order_acquire),
              "async verifier started on background thread");
      const auto t0 = std::chrono::steady_clock::now();
      session.disconnect("Client aborted");
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - t0).count();
      require(ms < 40, "disconnect during async verify does not block");
    }
    // Wait briefly for detached worker thread to exit cleanly without UAF.
    for (int i = 0; i < 40 && !finished.load(std::memory_order_acquire); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    require(finished.load(std::memory_order_acquire),
            "detached async verifier finished safely after Session destruction");
  }
}

void testMultiplayerTabSkinsDupeKickJoinLeaveStatus(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(20, 0);

  // 1. Status JSON checks maxPlayers, live onlineCount, and escaped motd.
  {
    ServerOptions sOpts;
    sOpts.maxPlayers = 42;
    sOpts.motd = "Line1\n\"Quoted\"";
    sOpts.onlineCount = []() { return 7; };
    Session statusSess(world, data, sOpts);
    writeHandshake(statusSess, 1);
    statusSess.receive(frame(0, {})); // status_request
    auto pkts = drainPackets(statusSess);
    require(pkts.size() == 1 &&
                pkts[0].id == data.packet("status", "clientbound", "status_response"),
            "status_response emitted");
    Reader r(pkts[0].payload);
    const std::string json = r.string();
    require(json.find("\"max\":42") != std::string::npos,
            "status JSON reflects maxPlayers");
    require(json.find("\"online\":7") != std::string::npos,
            "status JSON reflects onlineCount");
    require(json.find("Line1\\n\\\"Quoted\\\"") != std::string::npos,
            "status JSON escapes motd");
  }

  // 2. Peer Tab sync across distance, skin properties, join/leave, gamemode, dupe-UUID kick.
  auto kp = std::make_shared<const crypto::RsaKeyPair>(
      crypto::deterministicTestRsa1024KeyPair());
  const std::array<std::uint8_t, 16> sharedSecret = {
      0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
      0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};

  ServerOptions aliceOpts;
  aliceOpts.playerId = 101;
  aliceOpts.viewDistance = 2;
  aliceOpts.chunks = {{0, 0}, {20, 0}};
  aliceOpts.spawn = {8.5, 64.0, 8.5};
  aliceOpts.spawnPlayerEntity = true;
  aliceOpts.onlineMode = true;
  aliceOpts.asyncOnlineAuth = false;
  aliceOpts.rsaKeyPair = kp;
  const Uuid aliceUuid = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x40, 0x00,
                          0x80, 0x00, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  aliceOpts.authVerifier = [&](std::string_view user, std::string_view)
      -> std::optional<crypto::AuthProfile> {
    crypto::AuthProfile prof;
    prof.uuid = aliceUuid;
    prof.name = std::string(user);
    prof.properties.push_back(
        {"textures", "aliceSkinVal", std::string("aliceSkinSig")});
    return prof;
  };

  Session alice(world, data, aliceOpts);
  writeHandshake(alice, 2);
  writeHello(alice, "Alice", aliceUuid);
  auto aliceHello = drainPackets(alice);
  Reader ahr(aliceHello[0].payload);
  (void)ahr.string();
  const Bytes aPubDer = readByteArray(ahr);
  const Bytes aChallenge = readByteArray(ahr, 64);
  const auto aParsedPub = crypto::parseRsaPublicKeySpkiDer(aPubDer);
  Writer aKeyW;
  const Bytes aEncSec = crypto::rsaEncryptPkcs1v15(*aParsedPub, sharedSecret);
  const Bytes aEncCh = crypto::rsaEncryptPkcs1v15(*aParsedPub, aChallenge);
  aKeyW.varInt(static_cast<int>(aEncSec.size()));
  aKeyW.raw(aEncSec);
  aKeyW.varInt(static_cast<int>(aEncCh.size()));
  aKeyW.raw(aEncCh);
  alice.receive(frame(data.packet("login", "serverbound", "key"), aKeyW.data));
  crypto::Aes128Cfb8 aliceRx(sharedSecret);
  crypto::Aes128Cfb8 aliceTx(sharedSecret);
  auto aliceDrain = [&]() -> std::vector<CapturedPacket> {
    std::vector<CapturedPacket> out;
    for (auto &enc : alice.takeOutput()) {
      Bytes plain = aliceRx.decrypt(enc);
      auto body = popFrame(plain);
      require(body.has_value() && plain.empty(), "alice decrypted frame");
      Reader r(*body);
      const int id = r.varInt();
      Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(r.pos),
                    body->end());
      out.push_back({id, std::move(*body), std::move(payload)});
    }
    return out;
  };
  auto aliceSend = [&](int packetId, const Bytes &payload) {
    Bytes framed = frame(packetId, payload);
    alice.receive(aliceTx.encrypt(framed));
  };
  (void)aliceDrain(); // login_finished
  aliceSend(3, {});
  (void)aliceDrain(); // select_known_packs
  {
    Writer kpResp;
    kpResp.varInt(0);
    aliceSend(data.packet("configuration", "serverbound", "select_known_packs"),
              kpResp.data);
  }
  (void)aliceDrain(); // registry + finish_configuration
  aliceSend(3, {});
  require(alice.phase() == Phase::Play, "alice entered Play");
  (void)aliceDrain();
  {
    Writer ackTp;
    ackTp.varInt(1);
    aliceSend(data.packet("play", "serverbound", "accept_teleportation"),
              ackTp.data);
  }
  (void)aliceDrain();

  // Connect Bob 20 chunks away (320 blocks -> far outside viewDistance = 2!).
  ServerOptions bobOpts;
  bobOpts.playerId = 102;
  bobOpts.viewDistance = 2;
  bobOpts.spawn = {328.5, 64.0, 8.5};
  bobOpts.spawnPlayerEntity = true;
  Session bob(world, data, bobOpts);
  joinOfflinePlay(bob, data, "Bob");
  // Wait: bob.join() sent packets BEFORE drain inside joinOfflinePlay, let's check a fresh Dave or check Alice's output!
  const int infoUpdateId =
      data.packet("play", "clientbound", "player_info_update");
  const int infoRemoveId =
      data.packet("play", "clientbound", "player_info_remove");
  const int systemChatId = data.packet("play", "clientbound", "system_chat");

  const auto aliceOnBobJoin = aliceDrain();
  bool aliceGotBobTab = false;
  bool aliceGotJoinChat = false;
  for (const auto &p : aliceOnBobJoin) {
    if (p.id == infoUpdateId) {
      Reader r(p.payload);
      const std::uint8_t actions = r.u8();
      const int count = r.varInt();
      if ((actions & 0x01) != 0 && count == 1) {
        (void)r.raw(16);
        if (r.string() == "Bob")
          aliceGotBobTab = true;
      }
    } else if (p.id == systemChatId) {
      Reader r(p.payload);
      std::vector<std::string> args;
      auto key = readNbtStringOrTranslateKey(r, &args);
      if (key == "multiplayer.player.joined" && !args.empty() &&
          args[0] == "Bob") {
        aliceGotJoinChat = true;
      }
    }
  }
  require(aliceGotBobTab,
          "distant Bob added to Alice Tab list despite being outside sentChunks_");
  require(aliceGotJoinChat, "Alice received multiplayer.player.joined for Bob");

  // Join Charlie briefly just to inspect incoming player_info_update with Alice's skin properties!
  ServerOptions charlieOpts;
  charlieOpts.playerId = 103;
  charlieOpts.viewDistance = 2;
  charlieOpts.spawn = {328.5, 64.0, 8.5};
  charlieOpts.spawnPlayerEntity = true;
  Session charlie(world, data, charlieOpts);
  writeHandshake(charlie, 2);
  writeHello(charlie, "Charlie");
  (void)drainPackets(charlie);
  charlie.receive(frame(3, {}));
  (void)drainPackets(charlie);
  {
    Writer kpResp;
    kpResp.varInt(0);
    charlie.receive(frame(
        data.packet("configuration", "serverbound", "select_known_packs"),
        kpResp.data));
    (void)drainPackets(charlie);
  }
  charlie.receive(frame(3, {}));
  const auto charlieJoinPkts = drainPackets(charlie);
  bool charlieGotAliceWithSkin = false;
  for (const auto &p : charlieJoinPkts) {
    if (p.id == infoUpdateId) {
      Reader r(p.payload);
      const std::uint8_t actions = r.u8();
      const int count = r.varInt();
      if ((actions & 0x01) != 0 && count == 1) {
        const auto uidBytes = r.raw(16);
        const std::string name = r.string();
        const int propCount = r.varInt();
        if (name == "Alice" && propCount == 1) {
          require(std::equal(uidBytes.begin(), uidBytes.end(),
                             aliceUuid.begin(), aliceUuid.end()),
                  "peer Tab UUID matches Alice auth UUID");
          const std::string pname = r.string();
          const std::string pval = r.string();
          const bool hasSig = r.bool_();
          const std::string psig = hasSig ? r.string() : std::string();
          require(pname == "textures" && pval == "aliceSkinVal" &&
                      psig == "aliceSkinSig",
                  "Tab player_info_update includes real loginProperties skin");
          charlieGotAliceWithSkin = true;
        }
      }
    }
  }
  require(charlieGotAliceWithSkin,
          "new player receives existing peer Tab entry with skin properties");
  (void)aliceDrain();
  (void)drainPackets(bob);

  // Move Bob inside Alice's viewDistance, tick/broadcast, then move Bob back out -> NO player_info_remove!
  const Vec3 bobFar = bob.playerEntity()->position;
  const Vec3 bobNear{10.5, 64.0, 8.5};
  bob.playerEntity()->setPos(bobNear);
  world.synchronizeEntityAfterMove(*bob.playerEntity(), bobFar);
  alice.broadcastEntities();
  (void)aliceDrain();
  bob.playerEntity()->setPos(bobFar);
  world.synchronizeEntityAfterMove(*bob.playerEntity(), bobNear);
  alice.broadcastEntities();
  bool aliceRemovedEntities = false;
  bool aliceRemovedTab = false;
  const int removeEntId = data.packet("play", "clientbound", "remove_entities");
  for (const auto &p : aliceDrain()) {
    if (p.id == removeEntId)
      aliceRemovedEntities = true;
    if (p.id == infoRemoveId)
      aliceRemovedTab = true;
  }
  require(aliceRemovedEntities, "out-of-range Bob entity untracked");
  require(!aliceRemovedTab,
          "distant Bob MUST remain in Alice Tab list outside sentChunks_");

  // Bob game mode change broadcasts UPDATE_GAME_MODE (0x04) to Alice.
  bob.setGameMode(3);
  bool aliceSawGameModeUpdate = false;
  for (const auto &p : aliceDrain()) {
    if (p.id == infoUpdateId) {
      Reader r(p.payload);
      if (r.u8() == 0x04 && r.varInt() == 1) {
        (void)r.raw(16);
        if (r.varInt() == 3)
          aliceSawGameModeUpdate = true;
      }
    }
  }
  require(aliceSawGameModeUpdate, "Alice received UPDATE_GAME_MODE for Bob");

  // Charlie disconnects cleanly -> Bob receives player_info_remove + multiplayer.player.left.
  charlie.disconnect("bye");
  bool bobGotCharlieRemove = false;
  bool bobGotCharlieLeftChat = false;
  for (const auto &p : drainPackets(bob)) {
    if (p.id == infoRemoveId)
      bobGotCharlieRemove = true;
    if (p.id == systemChatId) {
      Reader r(p.payload);
      std::vector<std::string> args;
      auto key = readNbtStringOrTranslateKey(r, &args);
      if (key == "multiplayer.player.left" && !args.empty() &&
          args[0] == "Charlie") {
        bobGotCharlieLeftChat = true;
      }
    }
  }
  require(bobGotCharlieRemove && bobGotCharlieLeftChat,
          "Bob received player_info_remove + leave chat when Charlie disconnected");

  // Duplicate UUID login kicks original Alice.
  (void)aliceDrain();
  (void)drainPackets(bob);
  ServerOptions alice2Opts;
  alice2Opts.playerId = 104;
  alice2Opts.viewDistance = 2;
  alice2Opts.spawn = {8.5, 64.0, 8.5};
  alice2Opts.spawnPlayerEntity = true;
  alice2Opts.onlineMode = true;
  alice2Opts.asyncOnlineAuth = false;
  alice2Opts.rsaKeyPair = kp;
  alice2Opts.authVerifier = aliceOpts.authVerifier;
  Session alice2(world, data, alice2Opts);
  writeHandshake(alice2, 2);
  writeHello(alice2, "Alice", aliceUuid);
  auto a2Hello = drainPackets(alice2);
  Reader a2hr(a2Hello[0].payload);
  (void)a2hr.string();
  const Bytes a2Pub = readByteArray(a2hr);
  const Bytes a2Ch = readByteArray(a2hr, 64);
  const auto a2Parsed = crypto::parseRsaPublicKeySpkiDer(a2Pub);
  Writer a2KeyW;
  const Bytes a2EncSec = crypto::rsaEncryptPkcs1v15(*a2Parsed, sharedSecret);
  const Bytes a2EncCh = crypto::rsaEncryptPkcs1v15(*a2Parsed, a2Ch);
  a2KeyW.varInt(static_cast<int>(a2EncSec.size()));
  a2KeyW.raw(a2EncSec);
  a2KeyW.varInt(static_cast<int>(a2EncCh.size()));
  a2KeyW.raw(a2EncCh);
  alice2.receive(frame(data.packet("login", "serverbound", "key"), a2KeyW.data));

  require(alice.closed() &&
              alice.error() == "You logged in from another location",
          "duplicate UUID login kicked original session");
  require(!alice2.closed(), "new session with same UUID allowed to continue");
}

void testChatAndSignedCommands(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);

  command::Dispatcher dispatcher;
  std::string lastCmdArg;
  dispatcher.registerCommand(
      command::literal("ping")
          .then(command::argument("msg",
                                  command::Node::ArgumentKind::StringGreedy)
                    .executes([&](const command::Context &,
                                  command::Source &source,
                                  const command::CommandContext &ctx) {
                      lastCmdArg = ctx.getString("msg");
                      source.success("commands.say.ok", {lastCmdArg});
                      return 1;
                    })));
  command::Context cmdCtx{};
  cmdCtx.world = &world;
  cmdCtx.gameRules = &world.rules;

  ServerOptions optsA;
  optsA.playerId = 201;
  optsA.spawnPlayerEntity = true;
  optsA.spawn = {8.5, 64.0, 8.5};
  Session a(world, data, optsA);
  a.attachCommands(&dispatcher, &cmdCtx);
  joinOfflinePlay(a, data, "Sender");

  ServerOptions optsB;
  optsB.playerId = 202;
  optsB.spawnPlayerEntity = true;
  optsB.spawn = {8.5, 64.0, 8.5};
  Session b(world, data, optsB);
  b.attachCommands(&dispatcher, &cmdCtx);
  joinOfflinePlay(b, data, "Listener");
  (void)drainPackets(a);
  (void)drainPackets(b);

  // 1. Serverbound chat -> disguised_chat broadcast to both sessions.
  {
    Writer cw;
    cw.string("hello swarm");
    cw.i64(1000);
    cw.i64(2000);
    cw.bool_(false);
    cw.varInt(0);
    cw.u8(0);
    cw.u8(0);
    cw.u8(0);
    cw.u8(0);
    a.receive(frame(data.packet("play", "serverbound", "chat"), cw.data));
  }
  const int disguisedId = data.packet("play", "clientbound", "disguised_chat");
  auto checkDisguised = [&](std::vector<CapturedPacket> pkts,
                            std::string_view who) {
    bool found = false;
    for (const auto &p : pkts) {
      if (p.id == disguisedId) {
        Reader r(p.payload);
        auto msg = readNbtStringOrTranslateKey(r);
        const int chatTypeHolder = r.varInt();
        auto sender = readNbtStringOrTranslateKey(r);
        const bool hasTarget = r.bool_();
        require(msg == "hello swarm", std::string(who) + " got chat text");
        require(chatTypeHolder == data.chatTypeChatId + 1,
                "disguised_chat chatType holder id");
        require(sender == "Sender", "disguised_chat sender name");
        require(!hasTarget, "disguised_chat has no target");
        found = true;
      }
    }
    require(found, std::string(who) + " received disguised_chat");
  };
  checkDisguised(drainPackets(a), "Sender");
  checkDisguised(drainPackets(b), "Listener");

  // 2. chat_command_signed -> routes cleanly through dispatcher.
  {
    Writer scw;
    scw.string("ping signed world");
    scw.i64(1001);
    scw.i64(2001);
    scw.varInt(1); // 1 arg signature
    scw.string("msg");
    for (int i = 0; i < 256; ++i)
      scw.u8(0xAA);
    scw.varInt(0);
    scw.u8(0);
    scw.u8(0);
    scw.u8(0);
    scw.u8(0);
    a.receive(frame(
        data.packet("play", "serverbound", "chat_command_signed"), scw.data));
  }
  require(lastCmdArg == "signed world",
          "chat_command_signed routed command arguments cleanly");
  require(!a.closed(), "chat_command_signed did not disconnect session");
  (void)drainPackets(a);

  // 3. chat_ack -> accepted cleanly without disconnect.
  {
    Writer ack;
    ack.varInt(4);
    a.receive(frame(data.packet("play", "serverbound", "chat_ack"), ack.data));
    require(!a.closed() && a.phase() == Phase::Play,
            "chat_ack accepted cleanly");
  }

  // 4. Custom chatBroadcast hook overrides default broadcast cleanly.
  {
    std::string hookedSender, hookedMsg;
    ServerOptions optsC;
    optsC.playerId = 203;
    optsC.spawnPlayerEntity = false;
    optsC.chatBroadcast = [&](std::string_view sender, std::string_view msg) {
      hookedSender = std::string(sender);
      hookedMsg = std::string(msg);
    };
    Session c(world, data, optsC);
    joinOfflinePlay(c, data, "Hooked");
    Writer cw;
    cw.string("custom hook");
    cw.i64(0);
    cw.i64(0);
    cw.bool_(false);
    cw.varInt(0);
    cw.u8(0);
    cw.u8(0);
    cw.u8(0);
    cw.u8(0);
    c.receive(frame(data.packet("play", "serverbound", "chat"), cw.data));
    require(hookedSender == "Hooked" && hookedMsg == "custom hook",
            "chatBroadcast hook invoked cleanly");
  }
}

void testClientInfoPlayerInputKeepAliveDeath(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);

  ServerOptions opts;
  opts.playerId = 301;
  opts.viewDistance = 6;
  opts.spawn = {8.5, 64.0, 8.5};
  opts.spawnPlayerEntity = true;
  opts.keepAliveIntervalMs = 25;
  opts.keepAliveTimeoutMs = 90;
  Session session(world, data, opts);
  joinOfflinePlay(session, data, "InputTester");
  (void)drainPackets(session);

  // 1. client_information -> viewDistance clamped + main hand + model customisation.
  {
    Writer ci;
    ci.string("zh_cn");
    ci.u8(4);      // viewDistance = 4 (< max 6)
    ci.varInt(0);  // FULL
    ci.bool_(true);
    ci.u8(0x7F);   // all skin layers
    ci.varInt(0);  // LEFT main hand
    ci.bool_(false);
    ci.bool_(true);
    ci.varInt(1);  // DECREASED
    session.receive(frame(
        data.packet("play", "serverbound", "client_information"), ci.data));
    require(session.effectiveViewDistance() == 4,
            "client_information updated effectiveViewDistance");
    bool gotRadius4 = false;
    const int radiusId =
        data.packet("play", "clientbound", "set_chunk_cache_radius");
    for (const auto &p : drainPackets(session)) {
      if (p.id == radiusId) {
        Reader r(p.payload);
        if (r.varInt() == 4)
          gotRadius4 = true;
      }
    }
    require(gotRadius4, "client_information emitted set_chunk_cache_radius(4)");
    const auto &ed = session.playerEntity()->entityData();
    require(ed.get<int>(ServerPlayer::kDataPlayerMainHandId) == 0,
            "client_information updated player main hand");
    require(ed.get<std::int8_t>(ServerPlayer::kDataPlayerModeCustomisationId) ==
                0x7F,
            "client_information updated skin customization");

    // View distance above server max gets clamped to options_.viewDistance (6).
    Writer ci2;
    ci2.string("en_us");
    ci2.u8(20);
    ci2.varInt(0);
    ci2.bool_(true);
    ci2.u8(0x01);
    ci2.varInt(1);
    ci2.bool_(false);
    ci2.bool_(true);
    ci2.varInt(0);
    session.receive(frame(
        data.packet("play", "serverbound", "client_information"), ci2.data));
    require(session.effectiveViewDistance() == 6,
            "client_information viewDistance clamped to server max");
    (void)drainPackets(session);
  }

  // 2. player_input -> forward/backward/left/right/jump/shift/sprint bits.
  {
    Writer pi;
    pi.u8(0x01 | 0x08 | 0x10 | 0x40); // forward + right + jump + sprint
    session.receive(
        frame(data.packet("play", "serverbound", "player_input"), pi.data));
    const auto pe = session.playerEntity();
    require(pe->zza > 0.9f, "player_input forward sets zza > 0");
    require(pe->xxa < -0.9f, "player_input right sets xxa < 0");
    require(pe->jumping, "player_input sets jumping");
    require(!pe->isSprinting(), "sprint key alone must not start sprinting");
    auto sprintCommand = [&](int action) {
      Writer cmd;
      cmd.varInt(pe->id);
      cmd.varInt(action);
      cmd.varInt(0);
      session.receive(frame(data.packet("play", "serverbound", "player_command"),
                            cmd.data));
    };
    sprintCommand(1);
    require(pe->isSprinting(), "START_SPRINTING starts sprinting");
    require(!pe->isShiftKeyDown(), "player_input shift cleared");

    Writer pi2;
    pi2.u8(0x02 | 0x04 | 0x20); // backward + left + shift
    session.receive(
        frame(data.packet("play", "serverbound", "player_input"), pi2.data));
    require(pe->zza < -0.9f, "player_input backward sets zza < 0");
    require(pe->xxa > 0.9f, "player_input left sets xxa > 0");
    require(!pe->jumping, "player_input clears jumping");
    require(pe->isShiftKeyDown(), "player_input sets shift");
    require(pe->isSprinting(), "input without sprint key preserves command state");
    sprintCommand(2);
    require(!pe->isSprinting(), "STOP_SPRINTING stops sprinting");
  }

  // 3. Death message translation keys from DamageSource.
  {
    session.setGameMode(0); // survival so non-void damage kinds actually kill the player
    (void)drainPackets(session);
    const int killId = data.packet("play", "clientbound", "player_combat_kill");
    auto assertDeathKey = [&](DamageKind kind, std::string_view expectedKey) {
      const auto pe = session.playerEntity();
      require(pe != nullptr && pe->isAlive(), "player alive before death check");
      pe->hurtServer(world, DamageSource::fromKind(kind), 100.0f);
      bool matched = false;
      for (const auto &p : drainPackets(session)) {
        if (p.id == killId) {
          Reader r(p.payload);
          (void)r.varInt();
          auto key = readNbtStringOrTranslateKey(r);
          if (key == expectedKey)
            matched = true;
        }
      }
      require(matched,
              std::string("death message translation key ") +
                  std::string(expectedKey));
      Writer cc;
      cc.varInt(0); // PERFORM_RESPAWN
      session.receive(
          frame(data.packet("play", "serverbound", "client_command"), cc.data));
      (void)drainPackets(session);
    };
    assertDeathKey(DamageKind::Fall, "death.attack.fall");
    assertDeathKey(DamageKind::Drown, "death.attack.drown");
    assertDeathKey(DamageKind::OutOfBorder, "death.attack.outsideBorder");
  }

  // 4. Wall-clock KeepAlive interval + RTT UPDATE_LATENCY + timeout.
  {
    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    session.tick();
    const int keepAliveId = data.packet("play", "clientbound", "keep_alive");
    const int infoUpdateId =
        data.packet("play", "clientbound", "player_info_update");
    std::optional<std::int64_t> sentToken;
    for (const auto &p : drainPackets(session)) {
      if (p.id == keepAliveId) {
        Reader r(p.payload);
        sentToken = r.i64();
      }
    }
    require(sentToken.has_value(), "wall-clock keep_alive packet sent");

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Writer kaReply;
    kaReply.i64(*sentToken);
    session.receive(
        frame(data.packet("play", "serverbound", "keep_alive"), kaReply.data));
    require(session.latencyMs() >= 15, "keep_alive updated RTT latencyMs");
    bool gotLatencyUpdate = false;
    for (const auto &p : drainPackets(session)) {
      if (p.id == infoUpdateId) {
        Reader r(p.payload);
        if (r.u8() == 0x10)
          gotLatencyUpdate = true;
      }
    }
    require(gotLatencyUpdate, "keep_alive broadcast UPDATE_LATENCY");

    // Next KeepAlive with no reply must time out after keepAliveTimeoutMs (90ms).
    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    session.tick();
    (void)drainPackets(session);
    std::this_thread::sleep_for(std::chrono::milliseconds(105));
    session.tick();
    require(session.closed() && session.error() == "Keepalive timed out",
            "wall-clock KeepAlive timeout disconnected session");
  }
}

void testWorldBorderDamageAndClamping() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.worldBorder().setCenter(0.0, 0.0);
  world.worldBorder().setSize(20.0); // [-10, 10] x [-10, 10]
  world.worldBorder().setSafeZone(2.0);
  world.worldBorder().setDamagePerBlock(1.0);

  // 1. Tiny border size clamp helper must stay safe (no assert/NaN).
  {
    WorldBorder tiny;
    tiny.setCenter(0.0, 0.0);
    tiny.setSize(1.0e-7);
    const Vec3 clamped = tiny.clampVec3ToBound({5.0, 64.0, -5.0});
    require(std::isfinite(clamped.x) && std::isfinite(clamped.z),
            "clampVec3ToBound safe on tiny border size");
  }

  // 2. Survival player outside safeZone receives OutOfBorder damage; creative player skipped.
  auto surv = std::make_shared<ServerPlayer>(world, Vec3{15.5, 64.0, 0.5}, "Surv");
  surv->creative = false;
  world.addEntity(surv);

  auto crea = std::make_shared<ServerPlayer>(world, Vec3{15.5, 64.0, 0.5}, "Crea");
  crea->creative = true;
  world.addEntity(crea);

  // Also test entity inside border crossing outward gets clamped.
  auto mob = std::make_shared<Zombie>("minecraft:zombie");
  mob->setPos({9.5, 64.0, 0.5});
  world.addEntity(mob);

  world.tick();
  require(surv->health() < 20.0f && std::abs(surv->health() - 17.0f) < 0.01f,
          "OutOfBorder damaged survival player outside safeZone");
  require(crea->health() == 20.0f,
          "OutOfBorder skipped creative player");

  // Push mob outside border during next tick via deltaMovement.
  mob->deltaMovement = {3.0, 0.0, 0.0};
  world.tick();
  require(mob->position.x <= 10.0,
          "entity crossing outward clamped at world border");
}

void testUtf8StringLimitsAndModifiedUtf8Nbt(const ProtocolData &data) {
  // S5A-P0-2: Utf8String.read semantics (UTF-16 code units <= maxChars,
  // encoded bytes <= maxChars * 3, invalid UTF-8 rejected).
  {
    auto encodeWireStr = [](std::string_view s) {
      Writer w;
      w.varInt(static_cast<std::int32_t>(s.size()));
      w.raw({reinterpret_cast<const std::uint8_t *>(s.data()), s.size()});
      return w.data;
    };
    auto mustReject = [&](std::string_view raw, std::size_t maxChars,
                          const std::string &label) {
      const Bytes buf = encodeWireStr(raw);
      Reader r(buf);
      bool threw = false;
      try {
        (void)r.string(maxChars);
      } catch (const ProtocolError &) {
        threw = true;
      }
      require(threw, label);
    };

    // 256 Chinese characters = 768 UTF-8 bytes, 256 UTF-16 code units -> accepted.
    std::string zh256;
    for (int i = 0; i < 256; ++i)
      zh256.append("\xE4\xB8\xAD"); // U+4E2D '中'
    {
      const Bytes buf = encodeWireStr(zh256);
      Reader r(buf);
      require(r.string(256) == zh256 && r.empty(),
              "256 Chinese chars (768 bytes) must be accepted for maxChars=256");
    }

    // 128 supplementary 4-byte emoji = 512 bytes, 256 UTF-16 code units -> accepted.
    std::string emoji128;
    for (int i = 0; i < 128; ++i)
      emoji128.append("\xF0\x9F\x98\x80"); // U+1F600 😀
    {
      const Bytes buf = encodeWireStr(emoji128);
      Reader r(buf);
      require(r.string(256) == emoji128 && r.empty(),
              "128 supplementary emoji (256 UTF-16 units) must be accepted");
    }

    // 129 emoji = 516 bytes (<= 768) but 258 UTF-16 code units (> 256) -> rejected!
    std::string emoji129 = emoji128 + "\xF0\x9F\x98\x80";
    mustReject(emoji129, 256,
               "129 emoji (258 UTF-16 units) must be rejected for maxChars=256");

    // 257 ASCII chars -> rejected!
    mustReject(std::string(257, 'a'), 256,
               "257 ASCII chars must be rejected for maxChars=256");

    // Invalid UTF-8 bytes -> rejected!
    mustReject(std::string("\xFF\xFE", 2), 256, "invalid UTF-8 must be rejected");

    // End-to-end chat packet with 256 Chinese characters + emoji must NOT disconnect.
    World world;
    world.loadChunk(0, 0);
    std::string lastChat;
    ServerOptions opts;
    opts.chatBroadcast = [&](std::string_view, std::string_view msg) {
      lastChat = std::string(msg);
    };
    Session session(world, data, opts);
    joinOfflinePlay(session, data, "Utf8Chatter");

    auto sendChat = [&](std::string_view msg) {
      Writer chatW;
      chatW.string(msg);
      chatW.i64(1700000000000LL);
      chatW.i64(0);
      chatW.bool_(false);
      chatW.varInt(0);
      std::array<std::uint8_t, 3> ack{0, 0, 0};
      chatW.raw(ack);
      chatW.u8(0);
      session.receive(frame(data.packet("play", "serverbound", "chat"),
                            chatW.data));
    };

    sendChat(zh256);
    require(!session.closed() && lastChat == zh256,
            "256 Chinese char chat must succeed without disconnecting");

    sendChat(emoji128);
    require(!session.closed() && lastChat == emoji128,
            "128 emoji chat must succeed without disconnecting");
  }

  // S5A-P0-3: Modified UTF-8 (Java CESU-8 / DataOutput.writeUTF) for NBT strings.
  {
    // U+1F600 (😀) encodes as surrogate pair D83D DE00 -> ED A0 BD ED B8 80 (6 bytes).
    // U+0000 encodes as C0 80 (2 bytes).
    std::string sample("A");
    sample.push_back('\0');
    sample.append("\xF0\x9F\x98\x80"); // 😀
    sample.append("\xE4\xB8\xAD");     // 中

    const std::string encoded = encodeModifiedUtf8(sample);
    require(encoded.size() == 1 + 2 + 6 + 3,
            "Modified UTF-8 encoded length mismatch: " +
                std::to_string(encoded.size()));
    require(static_cast<std::uint8_t>(encoded[1]) == 0xC0 &&
                static_cast<std::uint8_t>(encoded[2]) == 0x80,
            "U+0000 must encode as 0xC0 0x80");
    require(static_cast<std::uint8_t>(encoded[3]) == 0xED &&
                static_cast<std::uint8_t>(encoded[4]) == 0xA0 &&
                static_cast<std::uint8_t>(encoded[5]) == 0xBD &&
                static_cast<std::uint8_t>(encoded[6]) == 0xED &&
                static_cast<std::uint8_t>(encoded[7]) == 0xB8 &&
                static_cast<std::uint8_t>(encoded[8]) == 0x80,
            "U+1F600 must encode as 6-byte CESU-8 surrogate pair");

    // System chat & protocol_sync tab_list must emit valid Modified UTF-8 NBT strings
    // decodable by nbt::readNetworkAny without corrupting supplementary code points.
    World world;
    world.loadChunk(0, 0);
    Session session(world, data, ServerOptions{});
    joinOfflinePlay(session, data, "EmojiChatUser");
    const std::string emojiMsg = "Hello \xF0\x9F\x98\x80 \xE4\xB8\xAD!";
    session.sendSystemChat(emojiMsg);
    auto pkts = drainPackets(session);
    require(pkts.size() == 1 &&
                pkts[0].id == data.packet("play", "clientbound", "system_chat"),
            "expected system_chat packet");
    std::size_t consumed = 0;
    const nbt::Tag decodedChat =
        nbt::readNetworkAny(pkts[0].payload, &consumed);
    require(decodedChat.isString() && decodedChat.asString() == emojiMsg,
            "system_chat NBT string must round-trip emoji via Modified UTF-8");
    // Raw wire length prefix inside TAG_String must equal Modified UTF-8 byte count (not raw UTF-8!).
    require(pkts[0].payload.size() >= 3 && pkts[0].payload[0] == 8,
            "system_chat component starts with TAG_String");
    const std::uint16_t wireLen = static_cast<std::uint16_t>(
        (pkts[0].payload[1] << 8) | pkts[0].payload[2]);
    require(wireLen == encodeModifiedUtf8(emojiMsg).size() &&
                wireLen == emojiMsg.size() + 2,
            "system_chat TAG_String uint16 length must be Modified UTF-8 byte length");

    // protocol_sync::encodeTabListText (uses writeComponentText)
    Bytes tabFrame = encodeTabListText(emojiMsg, "Footer \xF0\x9F\x8E\x89", data);
    auto tabBody = popFrame(tabFrame);
    require(tabBody.has_value(), "valid tab_list frame");
    Reader tr(*tabBody);
    require(tr.varInt() == data.packet("play", "clientbound", "tab_list"),
            "tab_list packet id mismatch");
    std::size_t c1 = 0, c2 = 0;
    const nbt::Tag headerTag = nbt::readNetworkAny(tr.data.subspan(tr.pos), &c1);
    tr.pos += c1;
    const nbt::Tag footerTag = nbt::readNetworkAny(tr.data.subspan(tr.pos), &c2);
    tr.pos += c2;
    require(headerTag.isString() && headerTag.asString() == emojiMsg &&
                footerTag.isString() &&
                footerTag.asString() == "Footer \xF0\x9F\x8E\x89" && tr.empty(),
            "protocol_sync tab_list components must round-trip Modified UTF-8");
  }
}

void testTransferConfigKeepAliveDifficultyAndCommandFilter(
    const ProtocolData &data) {
  // 1. S5A-P1-1: handshake intention=3 (TRANSFER) rejected when acceptsTransfers=false,
  // accepted when acceptsTransfers=true (recording isTransfer() == true).
  {
    World world;
    world.loadChunk(0, 0);
    ServerOptions disabledOpts;
    disabledOpts.acceptsTransfers = false;
    Session rejected(world, data, disabledOpts);
    writeHandshake(rejected, 3);
    require(rejected.closed(),
            "S5A-P1-1: transfer handshake closes when acceptsTransfers=false");
    const auto pkts = drainPackets(rejected);
    require(pkts.size() == 1 &&
                pkts[0].id == data.packet("login", "clientbound", "login_disconnect"),
            "S5A-P1-1: sends login_disconnect on rejected transfer");
    Reader r(pkts[0].payload);
    const std::string reasonJson = r.string();
    require(reasonJson.find("multiplayer.disconnect.transfers_disabled") !=
                std::string::npos,
            "S5A-P1-1: login_disconnect contains transfers_disabled key");

    ServerOptions enabledOpts;
    enabledOpts.acceptsTransfers = true;
    Session accepted(world, data, enabledOpts);
    writeHandshake(accepted, 3);
    require(!accepted.closed() && accepted.phase() == Phase::Login &&
                accepted.isTransfer(),
            "S5A-P1-1: transfer handshake enters Login with isTransfer=true");
    writeHello(accepted, "TransferredUser");
    require(!accepted.closed(), "S5A-P1-1: transferred login hello succeeds");
  }

  // 2. S5A-P1-2: 600-tick login timeout applies ONLY in Login; Configuration runs
  // KeepAlive and stays open past 650 ticks when replies arrive.
  {
    World world;
    world.loadChunk(0, 0);
    Session loginSlow(world, data, ServerOptions{});
    writeHandshake(loginSlow, 2);
    for (int i = 0; i < 600; ++i) {
      loginSlow.tick();
      require(!loginSlow.closed(), "S5A-P1-2: login <= 600 ticks stays open");
    }
    loginSlow.tick();
    require(loginSlow.closed() && loginSlow.error() == "Login timed out",
            "S5A-P1-2: login > 600 ticks disconnects");

    ServerOptions cfgOpts;
    cfgOpts.keepAliveIntervalMs = 60000;
    cfgOpts.keepAliveTimeoutMs = 60000;
    Session cfgSession(world, data, cfgOpts);
    writeHandshake(cfgSession, 2);
    writeHello(cfgSession, "SlowConfigUser");
    (void)drainPackets(cfgSession);
    cfgSession.receive(frame(3, {})); // login_acknowledged -> Configuration
    require(cfgSession.phase() == Phase::Configuration,
            "S5A-P1-2: entered Configuration phase");
    (void)drainPackets(cfgSession);

    const int cfgKaClient =
        data.packet("configuration", "clientbound", "keep_alive");
    const int cfgKaServer =
        data.packet("configuration", "serverbound", "keep_alive");
    int configKeepAlivesHandled = 0;
    for (int t = 0; t < 650; ++t) {
      cfgSession.tick();
      require(!cfgSession.closed(),
              "S5A-P1-2: Configuration must not hit 600-tick login timeout");
      for (const auto &p : drainPackets(cfgSession)) {
        if (p.id == cfgKaClient) {
          Reader r(p.payload);
          const std::int64_t token = r.i64();
          Writer reply;
          reply.i64(token);
          cfgSession.receive(frame(cfgKaServer, reply.data));
          ++configKeepAlivesHandled;
        }
      }
    }
    require(configKeepAlivesHandled >= 2,
            "S5A-P1-2: Configuration sent and accepted keep_alive packets");
  }

  // 3. S5A-P1-5: initial join sends change_difficulty immediately after login.
  {
    World world;
    world.loadChunk(0, 0);
    world.setDifficulty(Difficulty::Hard);
    ServerOptions opts;
    opts.chunks = {{0, 0}};
    Session session(world, data, opts);
    writeHandshake(session, 2);
    writeHello(session, "DiffJoiner");
    (void)drainPackets(session);
    session.receive(frame(3, {}));
    (void)drainPackets(session);
    Writer kp;
    kp.varInt(0);
    session.receive(frame(
        data.packet("configuration", "serverbound", "select_known_packs"),
        kp.data));
    (void)drainPackets(session);
    session.receive(frame(
        data.packet("configuration", "serverbound", "finish_configuration"),
        {}));
    const auto joinPkts = drainPackets(session);
    const int loginId = data.packet("play", "clientbound", "login");
    const int diffId = data.packet("play", "clientbound", "change_difficulty");
    require(joinPkts.size() >= 2 && joinPkts[0].id == loginId &&
                joinPkts[1].id == diffId,
            "S5A-P1-5: change_difficulty must be sent immediately after login");
    Reader dr(joinPkts[1].payload);
    require(dr.varInt() == static_cast<int>(Difficulty::Hard) && !dr.bool_(),
            "S5A-P1-5: change_difficulty carries world difficulty and lock bit");
  }

  // 4. S5A-P1-21: encodeCommandTree filters by command::Source requirement and
  // remaps redirect targets (omitting redirects to filtered-out nodes).
  {
    command::Node root;
    root.kind = command::Node::Kind::Root;

    auto pubNode = std::make_unique<command::Node>();
    pubNode->kind = command::Node::Kind::Literal;
    pubNode->name = "pub";
    const command::Node *pubPtr = pubNode.get();
    root.children.push_back(std::move(pubNode));

    auto opNode = std::make_unique<command::Node>();
    opNode->kind = command::Node::Kind::Literal;
    opNode->name = "oponly";
    opNode->requirement = [](const command::Source &s) {
      return s.permissionLevel >= 2;
    };
    const command::Node *opPtr = opNode.get();
    root.children.push_back(std::move(opNode));

    auto aliasPub = std::make_unique<command::Node>();
    aliasPub->kind = command::Node::Kind::Literal;
    aliasPub->name = "alias_pub";
    aliasPub->redirectTarget = pubPtr;
    root.children.push_back(std::move(aliasPub));

    auto aliasOp = std::make_unique<command::Node>();
    aliasOp->kind = command::Node::Kind::Literal;
    aliasOp->name = "alias_op";
    aliasOp->redirectTarget = opPtr;
    root.children.push_back(std::move(aliasOp));

    struct DecodedNode {
      std::uint8_t flags = 0;
      std::string name;
      int redirect = -1;
    };
    auto decodeNodes = [](const Bytes &buf) {
      Reader r(buf);
      const int n = r.varInt();
      std::vector<DecodedNode> nodes(static_cast<std::size_t>(n));
      for (int i = 0; i < n; ++i) {
        auto &dn = nodes[static_cast<std::size_t>(i)];
        dn.flags = r.u8();
        const int childCount = r.varInt();
        for (int c = 0; c < childCount; ++c)
          (void)r.varInt();
        if ((dn.flags & 8) != 0)
          dn.redirect = r.varInt();
        if ((dn.flags & 3) == 1)
          dn.name = r.string();
      }
      (void)r.varInt(); // root index
      require(r.empty(), "command tree decoded cleanly");
      return nodes;
    };

    command::Source perm0;
    perm0.permissionLevel = 0;
    const auto nodes0 = decodeNodes(encodeCommandTree(root, &perm0));
    require(nodes0.size() == 4,
            "S5A-P1-21: perm 0 tree has root + 3 visible nodes (oponly filtered out)");
    int pubIdx = -1;
    bool foundOp = false;
    bool foundAliasPubRedirectOk = false;
    bool foundAliasOpDroppedRedirect = false;
    for (int i = 0; i < static_cast<int>(nodes0.size()); ++i) {
      if (nodes0[i].name == "pub")
        pubIdx = i;
      if (nodes0[i].name == "oponly")
        foundOp = true;
    }
    for (const auto &dn : nodes0) {
      if (dn.name == "alias_pub")
        foundAliasPubRedirectOk = ((dn.flags & 8) != 0 && dn.redirect == pubIdx);
      if (dn.name == "alias_op")
        foundAliasOpDroppedRedirect = ((dn.flags & 8) == 0 && dn.redirect == -1);
    }
    require(!foundOp && pubIdx >= 0 && foundAliasPubRedirectOk &&
                foundAliasOpDroppedRedirect,
            "S5A-P1-21: filtered tree excludes restricted nodes and remaps/drops redirects");

    command::Source perm2;
    perm2.permissionLevel = 2;
    const auto nodes2 = decodeNodes(encodeCommandTree(root, &perm2));
    require(nodes2.size() == 5,
            "S5A-P1-21: perm 2 tree includes all 5 nodes including oponly");
    int opIdx2 = -1;
    bool aliasOpValid2 = false;
    for (int i = 0; i < static_cast<int>(nodes2.size()); ++i) {
      if (nodes2[i].name == "oponly")
        opIdx2 = i;
    }
    for (const auto &dn : nodes2) {
      if (dn.name == "alias_op")
        aliasOpValid2 = ((dn.flags & 8) != 0 && dn.redirect == opIdx2);
    }
    require(opIdx2 >= 0 && aliasOpValid2,
            "S5A-P1-21: perm 2 tree remaps alias_op redirect to oponly index");
  }
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "Usage: batch4_net_chat_auth_test <protocol775_dir>\n";
    return 2;
  }
  const ProtocolData data{std::filesystem::path(argv[1])};
  testAsyncMojangAuthNonBlocking(data);
  testMultiplayerTabSkinsDupeKickJoinLeaveStatus(data);
  testChatAndSignedCommands(data);
  testClientInfoPlayerInputKeepAliveDeath(data);
  testWorldBorderDamageAndClamping();
  testUtf8StringLimitsAndModifiedUtf8Nbt(data);
  testTransferConfigKeepAliveDifficultyAndCommandFilter(data);
  std::cout << "batch4_net_chat_auth_test PASSED\n";
  return 0;
}
