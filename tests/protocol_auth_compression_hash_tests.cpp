#include "tuff/network/crypto.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/item/potion.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

Bytes hexToBytes(std::string_view hex) {
  assert(hex.size() % 2 == 0);
  Bytes out;
  out.reserve(hex.size() / 2);
  auto nib = [](char c) -> std::uint8_t {
    if (c >= '0' && c <= '9')
      return static_cast<std::uint8_t>(c - '0');
    if (c >= 'a' && c <= 'f')
      return static_cast<std::uint8_t>(10 + c - 'a');
    if (c >= 'A' && c <= 'F')
      return static_cast<std::uint8_t>(10 + c - 'A');
    assert(false && "invalid hex char");
    return 0;
  };
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    out.push_back(static_cast<std::uint8_t>((nib(hex[i]) << 4) | nib(hex[i + 1])));
  }
  return out;
}

std::string bytesToHex(std::span<const std::uint8_t> bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (std::uint8_t b : bytes) {
    out.push_back(kHex[(b >> 4) & 0xF]);
    out.push_back(kHex[b & 0xF]);
  }
  return out;
}

Bytes readByteArray(Reader &in, std::size_t maxLen = 4096) {
  const int len = in.varInt();
  assert(len >= 0 && static_cast<std::size_t>(len) <= maxLen);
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

void writeHello(Session &session, std::string_view username) {
  Writer out;
  out.string(username);
  out.raw(Uuid{});
  session.receive(frame(0, out.data));
}

struct DecodedPacket {
  int id = -1;
  Bytes body;
};

std::vector<DecodedPacket> drainUncompressed(Session &session) {
  std::vector<DecodedPacket> out;
  for (auto &raw : session.takeOutput()) {
    auto body = popFrame(raw);
    assert(body && raw.empty());
    Reader r(*body);
    const int id = r.varInt();
    out.push_back({id, std::move(*body)});
  }
  return out;
}

void sendContainerClickPacket(
    Session &session, const ProtocolData &data, int cid, int stateId,
    int slotNum, int buttonNum, int mode,
    const std::vector<std::pair<int, HashedStack>> &changedSlots,
    const HashedStack &carried) {
  Writer w;
  w.varInt(cid);
  w.varInt(stateId);
  w.i16(static_cast<std::int16_t>(slotNum));
  w.u8(static_cast<std::uint8_t>(buttonNum));
  w.varInt(mode);
  w.varInt(static_cast<int>(changedSlots.size()));
  for (const auto &[slotIdx, hashed] : changedSlots) {
    w.i16(static_cast<std::int16_t>(slotIdx));
    writeHashedStack(w, hashed);
  }
  writeHashedStack(w, carried);
  session.receive(
      frame(data.packet("play", "serverbound", "container_click"), w.data));
}

void joinOfflinePlay(Session &session, const ProtocolData &data,
                     std::string_view username = "Tester") {
  writeHandshake(session);
  writeHello(session, username);
  assert(session.phase() == Phase::Login);
  assert(drainUncompressed(session).size() == 1);
  session.receive(frame(3, {}));
  assert(session.phase() == Phase::Configuration);
  assert(drainUncompressed(session).size() == 1);
  Writer kp;
  kp.varInt(0);
  session.receive(frame(
      data.packet("configuration", "serverbound", "select_known_packs"),
      kp.data));
  (void)drainUncompressed(session);
  session.receive(frame(3, {}));
  assert(session.phase() == Phase::Play);
  (void)session.takeOutput();
  Writer ackTp;
  ackTp.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            ackTp.data));
  (void)session.takeOutput();
}

void testWireCompression(const ProtocolData &data) {
  // 1. Below threshold -> uncompressed marker (dataLength == 0).
  {
    const Bytes payload = {0x01, 0x02, 0x03, 0x04, 0x05};
    const Bytes wire = frameCompressed(7, payload, 64);
    std::size_t off = 0;
    const auto outer = popFrameView(wire, off);
    assert(outer && off == wire.size());
    Reader r(*outer);
    assert(r.varInt() == 0); // uncompressed dataLength
    assert(r.varInt() == 7); // packetId
    const auto rest = r.raw(r.remaining());
    assert(std::equal(rest.begin(), rest.end(), payload.begin(), payload.end()));
    const Bytes decoded = decodeCompressedFrame(wire, 64);
    Reader dr(decoded);
    assert(dr.varInt() == 7);
    assert(dr.remaining() == payload.size());
  }

  // 2. Above threshold -> compressed stream smaller than raw + round-trip.
  {
    Bytes payload(1024, 0xAB);
    const Bytes wire = frameCompressed(42, payload, 64);
    assert(wire.size() < 200);
    std::size_t off = 0;
    const auto outer = popFrameView(wire, off);
    assert(outer && off == wire.size());
    Reader r(*outer);
    const int uncompLen = r.varInt();
    assert(uncompLen > 0 && static_cast<std::size_t>(uncompLen) == 1 + payload.size());

    // Streamed chunk-by-chunk popCompressedFrameView.
    std::size_t streamOff = 0;
    assert(!popCompressedFrameView(
                std::span<const std::uint8_t>(wire.data(), wire.size() - 1),
                streamOff, 64)
                .has_value());
    assert(streamOff == 0);
    const auto popped = popCompressedFrameView(wire, streamOff, 64);
    assert(popped && streamOff == wire.size());
    Reader dr(*popped);
    assert(dr.varInt() == 42);
    const auto outSpan = dr.raw(dr.remaining());
    assert(outSpan.size() == payload.size());
    assert(std::equal(outSpan.begin(), outSpan.end(), payload.begin(), payload.end()));
  }

  // 3. Threshold == 0 compresses even tiny packets.
  {
    const Bytes payload = {0x99};
    const Bytes wire = frameCompressed(3, payload, 0);
    std::size_t off = 0;
    const auto outer = popFrameView(wire, off);
    assert(outer);
    Reader r(*outer);
    assert(r.varInt() == 2); // dataLength > 0 even for 2 bytes
    Bytes rawCopy = wire;
    const auto popped = popCompressedFrame(rawCopy, 0);
    assert(popped && rawCopy.empty());
    Reader dr(*popped);
    assert(dr.varInt() == 3);
    assert(dr.u8() == 0x99);
    assert(dr.empty());
  }

  // 4. Malformed frames rejected with ProtocolError.
  {
    auto expectError = [](auto &&fn) {
      bool threw = false;
      try {
        fn();
      } catch (const ProtocolError &) {
        threw = true;
      }
      assert(threw);
    };

    // dataLength > 8 MiB
    Writer tooBig;
    tooBig.varInt(static_cast<std::int32_t>(maxUncompressedFrameSize + 1));
    tooBig.u8(0x78);
    expectError([&] { (void)decodeCompressedBody(tooBig.data, 64); });

    // 0 < dataLength < threshold
    Writer belowThresh;
    belowThresh.varInt(10);
    belowThresh.raw(Bytes(10, 0x00));
    expectError([&] { (void)decodeCompressedBody(belowThresh.data, 64); });

    // Corrupt deflate bytes
    Writer corrupt;
    corrupt.varInt(100);
    corrupt.raw(Bytes{0xFF, 0x00, 0xAA, 0x55});
    expectError([&] { (void)decodeCompressedBody(corrupt.data, 64); });

    // Declared uncompressed length mismatch
    const Bytes validWire = frameCompressed(1, Bytes(200, 0x41), 64);
    std::size_t off = 0;
    const auto validOuter = popFrameView(validWire, off);
    assert(validOuter);
    Reader vr(*validOuter);
    const int realLen = vr.varInt();
    assert(realLen == 201);
    Writer badLen;
    badLen.varInt(realLen + 5);
    badLen.raw(vr.raw(vr.remaining()));
    expectError([&] { (void)decodeCompressedBody(badLen.data, 64); });
  }

  // 5. Session offline login compression flow (threshold = 64).
  {
    World world;
    ServerOptions opts;
    opts.compressionThreshold = 64;
    Session session(world, data, opts);
    writeHandshake(session);
    writeHello(session, "CompUser");

    auto loginOut = session.takeOutput();
    assert(loginOut.size() == 2);

    // First packet: login_compression (ID 3) MUST be uncompressed.
    {
      auto body0 = popFrame(loginOut[0]);
      assert(body0 && loginOut[0].empty());
      Reader r(*body0);
      assert(r.varInt() ==
             data.packet("login", "clientbound", "login_compression"));
      assert(r.varInt() == 64);
      assert(r.empty());
    }

    // Second packet: login_finished (ID 2) MUST use compressed framing.
    {
      const Bytes body1 = decodeCompressedFrame(loginOut[1], 64);
      Reader r(body1);
      assert(r.varInt() ==
             data.packet("login", "clientbound", "login_finished"));
      (void)r.raw(16);
      assert(r.string() == "CompUser");
    }

    // Client sends compressed login_acknowledged (ID 3).
    session.receive(frameCompressed(3, {}, 64));
    assert(session.phase() == Phase::Configuration);
    auto cfg1 = session.takeOutput();
    assert(cfg1.size() == 1);
    {
      const Bytes body = decodeCompressedFrame(cfg1[0], 64);
      Reader r(body);
      assert(r.varInt() ==
             data.packet("configuration", "clientbound", "select_known_packs"));
    }

    // Client sends compressed select_known_packs reply.
    Writer kp;
    kp.varInt(0);
    session.receive(frameCompressed(
        data.packet("configuration", "serverbound", "select_known_packs"),
        kp.data, 64));
    auto cfg2 = session.takeOutput();
    assert(cfg2.size() == data.configuration.size() + 1);
    for (const auto &pkt : cfg2) {
      const Bytes body = decodeCompressedFrame(pkt, 64);
      assert(!body.empty());
    }
    Reader finR(decodeCompressedFrame(cfg2.back(), 64));
    assert(finR.varInt() ==
           data.packet("configuration", "clientbound", "finish_configuration"));

    // Client sends compressed finish_configuration -> Play compressed login.
    session.receive(frameCompressed(3, {}, 64));
    assert(session.phase() == Phase::Play);
    auto playOut = session.takeOutput();
    assert(!playOut.empty());
    const Bytes firstPlay = decodeCompressedFrame(playOut.front(), 64);
    Reader pr(firstPlay);
    assert(pr.varInt() == data.packet("play", "clientbound", "login"));
  }
}

void testCryptoAndOnlineAuth(const ProtocolData &data) {
  // 1. AES-128-CFB8 NIST SP 800-38A F.3.13 known-answer test.
  {
    const Bytes keyBytes = hexToBytes("2b7e151628aed2a6abf7158809cf4f3c");
    const Bytes ivBytes = hexToBytes("000102030405060708090a0b0c0d0e0f");
    const Bytes pt = hexToBytes("6bc1bee22e409f96e93d7e117393172a");
    std::array<std::uint8_t, 16> k{}, iv{};
    std::copy_n(keyBytes.begin(), 16, k.begin());
    std::copy_n(ivBytes.begin(), 16, iv.begin());

    crypto::Aes128Cfb8 enc(k, iv);
    const Bytes ct = enc.encrypt(pt);
    assert(bytesToHex(ct) == "3b79424c9c0dd436bace9e0ed4586a4f");

    crypto::Aes128Cfb8 dec(k, iv);
    const Bytes rt = dec.decrypt(ct);
    assert(rt == pt);
  }

  // 2. Minecraft key==iv AES-128-CFB8 OpenSSL reference + arbitrary stream chunks.
  {
    const Bytes sec = hexToBytes("00112233445566778899aabbccddeeff");
    std::array<std::uint8_t, 16> key{};
    std::copy_n(sec.begin(), 16, key.begin());
    const std::string_view msg = "Hello Minecraft Protocol 775 AES-128-CFB8!";
    const std::span<const std::uint8_t> pt(
        reinterpret_cast<const std::uint8_t *>(msg.data()), msg.size());

    crypto::Aes128Cfb8 enc1(key);
    const Bytes ctFull = enc1.encrypt(pt);
    assert(bytesToHex(ctFull) ==
           "2a4b5df90ddaeb5be864b34647964dc5301f090efe676863ffb014b8f5316644c"
           "f1fbcea8bd0fb8ec48f");

    // Chunked encryption must match single-shot output identically.
    crypto::Aes128Cfb8 encChunk(key);
    Bytes ctChunks;
    for (std::size_t off = 0, step = 1; off < pt.size();
         off += step, step = (step % 7) + 1) {
      const std::size_t take = std::min(step, pt.size() - off);
      Bytes part = encChunk.encrypt(pt.subspan(off, take));
      ctChunks.insert(ctChunks.end(), part.begin(), part.end());
    }
    assert(ctChunks == ctFull);

    crypto::Aes128Cfb8 decChunk(key);
    Bytes rtChunks;
    for (std::size_t off = 0, step = 3; off < ctChunks.size();
         off += step, step = (step % 5) + 1) {
      const std::size_t take = std::min(step, ctChunks.size() - off);
      Bytes part = decChunk.decrypt(
          std::span<const std::uint8_t>(ctChunks).subspan(off, take));
      rtChunks.insert(rtChunks.end(), part.begin(), part.end());
    }
    assert(std::equal(rtChunks.begin(), rtChunks.end(), pt.begin(), pt.end()));
  }

  // 3. SHA-1 + official Mojang signed two's-complement hex digests.
  {
    const auto abcHash = crypto::sha1(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t *>("abc"), 3));
    assert(bytesToHex(abcHash) == "a9993e364706816aba3e25717850c26c9cd0d89d");

    auto mojHash = [](std::string_view text) {
      const auto h = crypto::sha1(std::span<const std::uint8_t>(
          reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
      return crypto::minecraftSignedHexDigest(h);
    };
    assert(mojHash("Notch") == "4ed1f46bbe04bc756bcb17c0c7ce3e4632f06a48");
    assert(mojHash("jeb_") == "-7c9d5b0044c130109a5d7b5fb5c317c02b4e28c1");
    assert(mojHash("simon") == "88e16a1019277b15d58faf0541e11910eb756f6");

    const Bytes sec = hexToBytes("000102030405060708090a0b0c0d0e0f");
    const auto &kp = crypto::deterministicTestRsa1024KeyPair();
    const std::string serverHash =
        crypto::digestData("", sec, kp.publicKey.spkiDer);
    assert(!serverHash.empty());
    // Must differ from reversed secret/key order.
    Bytes combinedReordered;
    combinedReordered.insert(combinedReordered.end(),
                             kp.publicKey.spkiDer.begin(),
                             kp.publicKey.spkiDer.end());
    combinedReordered.insert(combinedReordered.end(), sec.begin(), sec.end());
    assert(serverHash !=
           crypto::minecraftSignedHexDigest(crypto::sha1(combinedReordered)));
  }

  // 4. RSA-1024 keypair (deterministic + live generated), SPKI DER & PKCS#1 v1.5.
  {
    const auto testRsaPair = [](const crypto::RsaKeyPair &kp) {
      const auto parsed = crypto::parseRsaPublicKeySpkiDer(kp.publicKey.spkiDer);
      assert(parsed.has_value());
      assert(parsed->modulusBe == kp.publicKey.modulusBe);
      assert(parsed->exponentBe == kp.publicKey.exponentBe);

      const Bytes secret = hexToBytes("102030405060708090a0b0c0d0e0f001");
      const Bytes challenge = {0xDE, 0xAD, 0xBE, 0xEF};
      const Bytes encSec = crypto::rsaEncryptPkcs1v15(*parsed, secret);
      const Bytes encCh = crypto::rsaEncryptPkcs1v15(*parsed, challenge);
      assert(encSec.size() == 128 && encCh.size() == 128);

      const auto decSec = crypto::rsaDecryptPkcs1v15(kp, encSec);
      const auto decCh = crypto::rsaDecryptPkcs1v15(kp, encCh);
      assert(decSec && *decSec == secret);
      assert(decCh && *decCh == challenge);

      // Tampered ciphertext fails cleanly.
      Bytes tampered = encSec;
      tampered[60] ^= 0x01;
      assert(!crypto::rsaDecryptPkcs1v15(kp, tampered).has_value());
    };
    testRsaPair(crypto::deterministicTestRsa1024KeyPair());
    testRsaPair(crypto::generateRsa1024KeyPair());
  }

  // 5. Mojang hasJoined JSON parser.
  {
    const std::string_view json = R"({
      "id": "069a79f444e94726a5befca90e38aaf5",
      "name": "Notch",
      "properties": [
        {
          "name": "textures",
          "value": "eyJ0ZXh0dXJlcyI6e319",
          "signature": "sig123"
        }
      ]
    })";
    const auto prof = crypto::parseMojangHasJoinedJson(json);
    assert(prof.has_value());
    assert(prof->name == "Notch");
    assert(bytesToHex(prof->uuid) == "069a79f444e94726a5befca90e38aaf5");
    assert(prof->properties.size() == 1);
    assert(prof->properties[0].name == "textures");
    assert(prof->properties[0].value == "eyJ0ZXh0dXJlcyI6e319");
    assert(prof->properties[0].signature == "sig123");
    assert(!crypto::parseMojangHasJoinedJson("not json").has_value());
    assert(!crypto::parseMojangHasJoinedJson(R"({"id":"bad","name":"x"})")
                .has_value());
  }

  // 6. Online Login Handshake (encryption + compression + mock authVerifier).
  {
    auto kp = std::make_shared<const crypto::RsaKeyPair>(
        crypto::deterministicTestRsa1024KeyPair());
    const std::array<std::uint8_t, 16> sharedSecret = {
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
        0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};
    const std::string expectedServerHash =
        crypto::digestData("", sharedSecret, kp->publicKey.spkiDer);

    bool verifierCalled = false;
    World world;
    ServerOptions opts;
    opts.onlineMode = true;
    opts.compressionThreshold = 32;
    opts.rsaKeyPair = kp;
    opts.authVerifier = [&](std::string_view user,
                            std::string_view serverHash)
        -> std::optional<crypto::AuthProfile> {
      verifierCalled = true;
      assert(user == "Steve");
      assert(serverHash == expectedServerHash);
      crypto::AuthProfile prof;
      const Bytes uid = hexToBytes("8667ba71b85a4004af54457a9734eed7");
      std::copy_n(uid.begin(), 16, prof.uuid.begin());
      prof.name = "Steve";
      prof.properties.push_back(
          {"textures", "c2tpbl92YWx1ZQ==", std::string("c2ln")});
      return prof;
    };

    Session session(world, data, opts);
    writeHandshake(session);
    writeHello(session, "Steve");
    assert(session.phase() == Phase::Login);

    // Server sends unencrypted ClientboundHello (ID 1).
    auto outHello = drainUncompressed(session);
    assert(outHello.size() == 1);
    assert(outHello[0].id == data.packet("login", "clientbound", "hello"));
    Bytes serverPubDer, challenge;
    {
      Reader hr(outHello[0].body);
      assert(hr.varInt() == data.packet("login", "clientbound", "hello"));
      assert(hr.string() == "");
      serverPubDer = readByteArray(hr);
      challenge = readByteArray(hr, 64);
      assert(hr.bool_() == true);
      assert(hr.empty());
      assert(serverPubDer == kp->publicKey.spkiDer);
      assert(challenge.size() == 4);
    }

    // Client responds with ServerboundKey (ID 1), unencrypted.
    const auto parsedPub = crypto::parseRsaPublicKeySpkiDer(serverPubDer);
    assert(parsedPub.has_value());
    Writer keyW;
    const Bytes encSec = crypto::rsaEncryptPkcs1v15(*parsedPub, sharedSecret);
    const Bytes encCh = crypto::rsaEncryptPkcs1v15(*parsedPub, challenge);
    keyW.varInt(static_cast<int>(encSec.size()));
    keyW.raw(encSec);
    keyW.varInt(static_cast<int>(encCh.size()));
    keyW.raw(encCh);
    session.receive(frame(data.packet("login", "serverbound", "key"), keyW.data));
    assert(verifierCalled);
    assert(!session.closed());

    // Client decrypts server packets with sharedSecret.
    crypto::Aes128Cfb8 clientRx(sharedSecret);
    crypto::Aes128Cfb8 clientTx(sharedSecret);

    auto outPostKey = session.takeOutput();
    assert(outPostKey.size() == 2);

    // 1st post-key packet: encrypted, uncompressed login_compression(32).
    {
      Bytes plain = clientRx.decrypt(outPostKey[0]);
      auto body = popFrame(plain);
      assert(body && plain.empty());
      Reader r(*body);
      assert(r.varInt() ==
             data.packet("login", "clientbound", "login_compression"));
      assert(r.varInt() == 32);
      assert(r.empty());
    }

    // 2nd post-key packet: encrypted + compressed login_finished with UUID + textures.
    {
      Bytes plain = clientRx.decrypt(outPostKey[1]);
      const Bytes body = decodeCompressedFrame(plain, 32);
      Reader r(body);
      assert(r.varInt() ==
             data.packet("login", "clientbound", "login_finished"));
      const auto uid = r.raw(16);
      assert(bytesToHex(uid) == "8667ba71b85a4004af54457a9734eed7");
      assert(r.string() == "Steve");
      assert(r.varInt() == 1);
      assert(r.string() == "textures");
      assert(r.string() == "c2tpbl92YWx1ZQ==");
      assert(r.bool_() == true);
      assert(r.string() == "c2ln");
      assert(r.empty());
    }

    // Continue through encrypted+compressed Configuration -> Play!
    session.receive(clientTx.encrypt(frameCompressed(3, {}, 32)));
    assert(session.phase() == Phase::Configuration);
    auto cfg1 = session.takeOutput();
    assert(cfg1.size() == 1);
    {
      Bytes plain = clientRx.decrypt(cfg1[0]);
      const Bytes body = decodeCompressedFrame(plain, 32);
      Reader r(body);
      assert(r.varInt() ==
             data.packet("configuration", "clientbound", "select_known_packs"));
    }
    Writer kpReply;
    kpReply.varInt(0);
    session.receive(clientTx.encrypt(frameCompressed(
        data.packet("configuration", "serverbound", "select_known_packs"),
        kpReply.data, 32)));
    auto cfg2 = session.takeOutput();
    assert(cfg2.size() == data.configuration.size() + 1);
    for (const auto &encPkt : cfg2) {
      Bytes plain = clientRx.decrypt(encPkt);
      const Bytes body = decodeCompressedFrame(plain, 32);
      assert(!body.empty());
    }
    session.receive(clientTx.encrypt(frameCompressed(3, {}, 32)));
    assert(session.phase() == Phase::Play);
    auto playOut = session.takeOutput();
    assert(!playOut.empty());
    Bytes firstPlayPlain = clientRx.decrypt(playOut.front());
    const Bytes firstPlayBody = decodeCompressedFrame(firstPlayPlain, 32);
    Reader pr(firstPlayBody);
    assert(pr.varInt() == data.packet("play", "clientbound", "login"));
  }

  // 7. Pipelined ServerboundKey + encrypted packet & auth rejection.
  {
    auto kp = std::make_shared<const crypto::RsaKeyPair>(
        crypto::deterministicTestRsa1024KeyPair());
    const std::array<std::uint8_t, 16> sharedSecret = {
        0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x07, 0x18,
        0x29, 0x3A, 0x4B, 0x5C, 0x6D, 0x7E, 0x8F, 0x90};
    World world;
    ServerOptions opts;
    opts.onlineMode = true;
    opts.compressionThreshold = 32;
    opts.rsaKeyPair = kp;
    opts.authVerifier = [](std::string_view, std::string_view)
        -> std::optional<crypto::AuthProfile> {
      crypto::AuthProfile p;
      p.uuid = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
      p.name = "PipeUser";
      return p;
    };
    Session session(world, data, opts);
    writeHandshake(session);
    writeHello(session, "PipeUser");
    auto outHello = drainUncompressed(session);
    Reader hr(outHello[0].body);
    (void)hr.varInt();
    (void)hr.string();
    const Bytes pubDer = readByteArray(hr);
    const Bytes challenge = readByteArray(hr, 64);

    const Bytes encSec =
        crypto::rsaEncryptPkcs1v15(kp->publicKey, sharedSecret);
    const Bytes encCh = crypto::rsaEncryptPkcs1v15(kp->publicKey, challenge);
    Writer keyW;
    keyW.varInt(static_cast<int>(encSec.size()));
    keyW.raw(encSec);
    keyW.varInt(static_cast<int>(encCh.size()));
    keyW.raw(encCh);
    Bytes batch = frame(data.packet("login", "serverbound", "key"), keyW.data);
    crypto::Aes128Cfb8 clientTx(sharedSecret);
    // Pipelined encrypted+compressed login_acknowledged immediately after key packet.
    const Bytes encAck = clientTx.encrypt(frameCompressed(3, {}, 32));
    batch.insert(batch.end(), encAck.begin(), encAck.end());
    session.receive(batch);
    assert(session.phase() == Phase::Configuration);
    (void)session.takeOutput();
  }

  // 8. Online Auth Rejection -> encrypted login_disconnect & closed().
  {
    auto kp = std::make_shared<const crypto::RsaKeyPair>(
        crypto::deterministicTestRsa1024KeyPair());
    const std::array<std::uint8_t, 16> sharedSecret = {
        0x55, 0x44, 0x33, 0x22, 0x11, 0x00, 0xFF, 0xEE,
        0xDD, 0xCC, 0xBB, 0xAA, 0x99, 0x88, 0x77, 0x66};
    World world;
    ServerOptions opts;
    opts.onlineMode = true;
    opts.rsaKeyPair = kp;
    opts.authVerifier = [](std::string_view, std::string_view)
        -> std::optional<crypto::AuthProfile> { return std::nullopt; };

    Session session(world, data, opts);
    writeHandshake(session);
    writeHello(session, "FakeUser");
    auto outHello = drainUncompressed(session);
    Reader hr(outHello[0].body);
    (void)hr.varInt();
    (void)hr.string();
    (void)readByteArray(hr);
    const Bytes challenge = readByteArray(hr, 64);

    Writer keyW;
    const Bytes encSec =
        crypto::rsaEncryptPkcs1v15(kp->publicKey, sharedSecret);
    const Bytes encCh = crypto::rsaEncryptPkcs1v15(kp->publicKey, challenge);
    keyW.varInt(static_cast<int>(encSec.size()));
    keyW.raw(encSec);
    keyW.varInt(static_cast<int>(encCh.size()));
    keyW.raw(encCh);
    session.receive(frame(data.packet("login", "serverbound", "key"), keyW.data));
    assert(session.closed());
    auto discOut = session.takeOutput();
    assert(discOut.size() == 1);
    crypto::Aes128Cfb8 clientRx(sharedSecret);
    Bytes plain = clientRx.decrypt(discOut[0]);
    auto body = popFrame(plain);
    assert(body && plain.empty());
    Reader r(*body);
    assert(r.varInt() ==
           data.packet("login", "clientbound", "login_disconnect"));
    assert(r.string().find("Failed to verify username!") != std::string::npos);
  }
}

void testCrc32cAndHashedStack(const ProtocolData &data) {
  // 1. Standard Castagnoli CRC-32C check value for "123456789".
  {
    const std::string_view s = "123456789";
    const auto c = crc32c(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t *>(s.data()), s.size()));
    assert(c == 0xE3069283u);
  }

  // 2. HashOps map sorting & UTF-16LE encoding invariants.
  {
    const std::int32_t kA = hash_ops::stringVal("a");
    const std::int32_t kB = hash_ops::stringVal("b");
    const std::int32_t v1 = hash_ops::intVal(1);
    const std::int32_t v2 = hash_ops::intVal(2);
    assert(hash_ops::map({{kA, v1}, {kB, v2}}) ==
           hash_ops::map({{kB, v2}, {kA, v1}}));
    assert(hash_ops::stringVal("§6Gold") != hash_ops::stringVal("6Gold"));
    assert(hash_ops::boolean(true) != hash_ops::byteVal(1));
  }

  // 3. HashedStack wire round-trip & component matching.
  {
    ItemComponentData comp;
    comp.set<ComponentId::Damage>(12);
    comp.setUnbreakable(true);
    comp.setCustomName("§bBlade");
    comp.getOrEmplace<ComponentId::Enchantments>()["minecraft:sharpness"] = 3;
    comp.set<ComponentId::UseCooldown>(UseCooldownData{1.5f, "minecraft:ender_pearl"});
    comp.set<ComponentId::FireworkExplosion>(
        FireworkExplosionData{2, {0xFF0000}, {0x00FF00}, true, false});
    auto &pot = comp.getOrEmplace<ComponentId::PotionContents>();
    pot.potionId = "minecraft:healing";
    pot.customEffects.emplace_back(MobEffectId::Speed, 100, 1, false,
                                          true, false);
    const ItemStack sword =
        withItemComponents(itemStack("diamond_sword", 1), comp);

    const HashedStack hashed = hashItemStack(data.registry, sword);
    assert(hashed.present);
    assert(hashed.itemId == data.registry.itemId("minecraft:diamond_sword"));
    assert(hashed.count == 1);
    assert(hashed.components.addedComponents.contains(3));  // damage
    assert(hashed.components.addedComponents.contains(4));  // unbreakable
    assert(hashed.components.addedComponents.contains(6));  // custom_name
    assert(hashed.components.addedComponents.contains(13)); // enchantments
    assert(hashed.components.addedComponents.contains(26)); // use_cooldown
    assert(hashed.components.addedComponents.contains(51)); // potion_contents
    assert(hashed.components.addedComponents.contains(68)); // firework_explosion

    Writer w;
    writeHashedStack(w, hashed);
    HashedStack wireCopy = hashed;
    wireCopy.components.removedComponents = {19, 3, 19}; // duplicates/unsorted
    Writer wNorm;
    writeHashedStack(wNorm, wireCopy);

    Reader r1(w.data);
    const HashedStack decoded = readHashedStack(r1);
    assert(r1.empty() && decoded == hashed);
    assert(hashedStackMatches(data.registry, decoded, sword));

    Reader rNorm(wNorm.data);
    const HashedStack decodedNorm = readHashedStack(rNorm);
    assert(decodedNorm.components.removedComponents ==
           (std::vector<int>{3, 19}));
    assert(!hashedStackMatches(data.registry, decodedNorm, sword));

    // Mutate count, item, and component value -> mismatch.
    HashedStack badCount = decoded;
    badCount.count = 2;
    assert(!hashedStackMatches(data.registry, badCount, sword));

    HashedStack badItem = decoded;
    badItem.itemId = data.registry.itemId("minecraft:iron_sword");
    assert(!hashedStackMatches(data.registry, badItem, sword));

    HashedStack badHash = decoded;
    badHash.components.addedComponents[13] ^= 1;
    assert(!hashedStackMatches(data.registry, badHash, sword));

    HashedStack emptyHashed;
    assert(hashedStackMatches(data.registry, emptyHashed, ItemStack{}));
    assert(!hashedStackMatches(data.registry, emptyHashed, sword));
  }

  // 4. Container components nested ItemStackTemplate hashing.
  {
    ItemComponentData innerComp;
    innerComp.set<ComponentId::Damage>(5);
    ItemComponentData boxComp;
    auto &boxItems = boxComp.getOrEmplace<ComponentId::Container>();
    boxItems.resize(2);
    boxItems[0] =
        withItemComponents(itemStack("iron_pickaxe", 1), innerComp);
    const ItemStack shulker =
        withItemComponents(itemStack("shulker_box", 1), boxComp);
    const HashedStack h = hashItemStack(data.registry, shulker);
    assert(h.components.addedComponents.contains(75));

    ItemComponentData boxComp2;
    ItemComponentData innerComp2 = innerComp;
    innerComp2.set<ComponentId::Damage>(6);
    auto &boxItems2 = boxComp2.getOrEmplace<ComponentId::Container>();
    boxItems2.resize(2);
    boxItems2[0] =
        withItemComponents(itemStack("iron_pickaxe", 1), innerComp2);
    const ItemStack shulker2 =
        withItemComponents(itemStack("shulker_box", 1), boxComp2);
    assert(!hashedStackMatches(data.registry, h, shulker2));
  }

  // 5. End-to-end Session::containerClick HashedStack validation & resync.
  {
    World world;
    world.loadChunk(0, 0);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        world.rawSetBlock({x, 64, z}, defaultState("smooth_stone"));
    const Pos chestPos{8, 65, 9};
    world.setBlock(chestPos, defaultState("chest"));
    auto chest = world.getBlockEntity<ChestBlockEntity>(chestPos);
    assert(chest != nullptr);

    ItemComponentData swordComp;
    swordComp.set<ComponentId::Damage>(7);
    swordComp.setCustomName("§eSunblade");
    swordComp.getOrEmplace<ComponentId::Enchantments>()["minecraft:sharpness"] = 4;
    const ItemStack sword =
        withItemComponents(itemStack("diamond_sword", 1), swordComp);
    chest->items[0] = sword;

    ServerOptions opts;
    opts.chunks = {{0, 0}};
    opts.spawn = {8.5, 65.0, 8.5};
    opts.spawnPlayerEntity = true;
    opts.grantDebugRedstoneKit = true;
    Session session(world, data, opts);
    joinOfflinePlay(session, data);

    // Open chest with use_item_on.
    Writer useOut;
    useOut.varInt(0);
    useOut.position(chestPos);
    useOut.varInt(int(Direction::Up));
    useOut.f32(0.5f);
    useOut.f32(0.5f);
    useOut.f32(0.5f);
    useOut.bool_(false);
    useOut.bool_(false);
    useOut.varInt(1);
    session.receive(
        frame(data.packet("play", "serverbound", "use_item_on"), useOut.data));

    int openCid = -1;
    int initialStateId = -1;
    const int openScreenId = data.packet("play", "clientbound", "open_screen");
    const int setContentId =
        data.packet("play", "clientbound", "container_set_content");
    for (const auto &pkt : drainUncompressed(session)) {
      Reader r(pkt.body);
      const int pid = r.varInt();
      if (pid == openScreenId) {
        openCid = r.varInt();
      } else if (pid == setContentId) {
        (void)r.varInt(); // cid
        initialStateId = r.varInt();
      }
    }
    assert(openCid > 0 && initialStateId == 1);

    // Case A: Client sends accurate HashedStacks when picking up slot 0 -> cursor.
    // Matching hashes must NOT trigger a container_set_content full resync!
    const HashedStack swordHash = hashItemStack(data.registry, sword);
    sendContainerClickPacket(session, data, openCid, initialStateId, 0, 0, 0,
                             {{0, HashedStack{}}}, swordHash);
    assert(chest->items[0].empty());
    assert(session.carriedItem().id() == "minecraft:diamond_sword");
    bool sawResyncOnMatch = false;
    for (const auto &pkt : drainUncompressed(session)) {
      if (pkt.id == setContentId)
        sawResyncOnMatch = true;
    }
    assert(!sawResyncOnMatch);

    // Case B: Client places cursor into slot 1, but sends a forged/mismatched
    // component hash in changedSlots -> MUST trigger full resync!
    HashedStack badSlot1Hash = swordHash;
    badSlot1Hash.components.addedComponents[3] = 0x12345678; // wrong damage hash
    sendContainerClickPacket(session, data, openCid, initialStateId, 1, 0, 0,
                             {{1, badSlot1Hash}}, HashedStack{});
    assert(chest->items[1].id() == "minecraft:diamond_sword");
    assert(session.carriedItem().empty());

    int resyncCount = 0;
    int newStateId = -1;
    for (const auto &pkt : drainUncompressed(session)) {
      if (pkt.id == setContentId) {
        ++resyncCount;
        Reader r(pkt.body);
        (void)r.varInt(); // packet id
        assert(r.varInt() == openCid);
        newStateId = r.varInt();
      }
    }
    assert(resyncCount == 1 && newStateId == 2);

    // Case C: Mismatched stateId triggers full resync too even when empty/matching stack.
    sendContainerClickPacket(session, data, openCid, /*stale stateId=*/1, 1, 0,
                             0, {{1, HashedStack{}}}, swordHash);
    bool sawResyncOnStaleState = false;
    for (const auto &pkt : drainUncompressed(session)) {
      if (pkt.id == setContentId)
        sawResyncOnStaleState = true;
    }
    assert(sawResyncOnStaleState);

    // Case D: Close chest and validate player inventory (cid=0, stateId=0)
    // matching vs mismatched HashedStack resync.
    Writer closeW;
    closeW.varInt(openCid);
    session.receive(frame(
        data.packet("play", "serverbound", "container_close"), closeW.data));
    (void)drainUncompressed(session);

    // container_close returned carried sword into first free slot: inventory_[9] (player menu slot 9,
    // since join() populates starter items into hotbar inventory_[0..8]).
    assert(session.carriedItem().empty());
    assert(session.inventory()[9].id() == "minecraft:diamond_sword");

    // Pick up slot 9 onto cursor with matching hashes -> no full resync.
    sendContainerClickPacket(session, data, 0, 0, 9, 0, 0,
                             {{9, HashedStack{}}}, swordHash);
    assert(session.inventory()[9].empty());
    assert(session.carriedItem().id() == "minecraft:diamond_sword");
    bool sawPlayerResyncOnMatch = false;
    for (const auto &pkt : drainUncompressed(session)) {
      if (pkt.id == setContentId)
        sawPlayerResyncOnMatch = true;
    }
    assert(!sawPlayerResyncOnMatch);

    // Place cursor into slot 9 with tampered changedSlots HashedStack -> must resync cid=0.
    HashedStack badSlot = swordHash;
    badSlot.count = 64;
    sendContainerClickPacket(session, data, 0, 0, 9, 0, 0,
                             {{9, badSlot}}, HashedStack{});
    assert(session.carriedItem().empty());
    assert(session.inventory()[9].id() == "minecraft:diamond_sword");
    bool sawPlayerResyncOnMismatch = false;
    for (const auto &pkt : drainUncompressed(session)) {
      if (pkt.id == setContentId) {
        Reader r(pkt.body);
        (void)r.varInt();
        assert(r.varInt() == 0);
        sawPlayerResyncOnMismatch = true;
      }
    }
    assert(sawPlayerResyncOnMismatch);
  }
}

} // namespace

int main(int argc, char **argv) {
  assert(argc == 2);
  ProtocolData data(argv[1]);
  testWireCompression(data);
  testCryptoAndOnlineAuth(data);
  testCrc32cAndHashedStack(data);
  std::cout << "protocol_auth_compression_hash_tests passed\n";
  return 0;
}
