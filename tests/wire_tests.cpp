#include "redstone/core/nbt.hpp"
#include "redstone/network/stream_codec.hpp"
#include "redstone/network/wire.hpp"
#include "redstone/world/block/entity/piston.hpp"
#include "redstone/world/item/item_wire_codec.hpp"
#include <bit>
#include <cassert>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <thread>

using namespace redstone;
using namespace redstone::net;
template <class F> void rejects(F f) {
  bool caught = false;
  try {
    f();
  } catch (const ProtocolError &) {
    caught = true;
  }
  assert(caught);
}
static void scalarAndFraming() {
  Writer w;
  for (int n : {0, 127, 128, 2097151, std::numeric_limits<int>::max(), -1,
                std::numeric_limits<int>::min()})
    w.varInt(n);
  w.position({-33554432, -2048, 33554431});
  w.position({-1, -64, -17});
  w.f32(-0.125f);
  w.f64(123.125);
  w.string("minecraft:air");
  Reader r(w.data);
  for (int n : {0, 127, 128, 2097151, std::numeric_limits<int>::max(), -1,
                std::numeric_limits<int>::min()})
    assert(r.varInt() == n);
  assert((r.position() == Pos{-33554432, -2048, 33554431}));
  assert((r.position() == Pos{-1, -64, -17}));
  assert(r.f32() == -0.125f);
  assert(r.f64() == 123.125);
  assert(r.string() == "minecraft:air");
  assert(r.empty());
  rejects([&] { r.u8(); });
  Bytes bad{255, 255, 255, 255, 16};
  rejects([&] { Reader(bad).varInt(); });
  auto bytes = frame(300, w.data);
  Bytes input;
  for (std::size_t i = 0; i < bytes.size() - 1; ++i) {
    input.push_back(bytes[i]);
    auto old = input;
    assert(!popFrame(input));
    assert(input == old);
  }
  input.push_back(bytes.back());
  auto body = popFrame(input);
  assert(body && input.empty());
  Reader p(*body);
  assert(p.varInt() == 300);
  assert(p.raw(p.remaining()).size() == w.data.size());
  auto first = frame(1, {}), second = frame(2, {});
  first.insert(first.end(), second.begin(), second.end());
  assert(Reader(*popFrame(first)).varInt() == 1);
  assert(Reader(*popFrame(first)).varInt() == 2);
  bad = {128, 128, 128};
  rejects([&] { popFrame(bad); });
  bad = {0};
  rejects([&] { popFrame(bad); });
  bad = {128, 128, 128, 1};
  rejects([&] { popFrame(bad); });
}
static std::vector<int> readPalette(Reader &r, int count, bool blocks) {
  int bits = r.u8();
  std::vector<int> palette;
  if (!bits)
    return std::vector<int>(count, r.varInt());
  bool local = bits <= (blocks ? 8 : 3);
  if (local) {
    int n = r.varInt();
    assert(n > 0 && n <= 256);
    for (int i = 0; i < n; ++i)
      palette.push_back(r.varInt());
  }
  int perLong = 64 / bits;
  std::uint64_t mask = (std::uint64_t(1) << bits) - 1;
  std::vector<int> values;
  while (int(values.size()) < count) {
    auto word = std::bit_cast<std::uint64_t>(r.i64());
    for (int j = 0; j < perLong && int(values.size()) < count; ++j) {
      int n = int((word >> (j * bits)) & mask);
      if (local) {
        assert(n < int(palette.size()));
        n = palette[n];
      }
      values.push_back(n);
    }
  }
  return values;
}

// F-7: the fixed 26.1 export carries exactly 32 complete fluid states -- 16
// water levels (protocol ids 86..101) and 16 lava levels (102..117). Pin both
// directions of the mapping so a reordering of the palette cannot slip through.
static void fluidStateTable(const std::filesystem::path &assets) {
  Registry registry(assets);
  std::vector<int> waterIds, lavaIds;
  for (int level = 0; level < 16; ++level) {
    const auto levelText = std::to_string(level);
    const auto water =
        defaultState("water").with("level", levelText);
    const auto lava = defaultState("lava").with("level", levelText);
    const int waterId = registry.stateId(water);
    const int lavaId = registry.stateId(lava);
    assert(registry.stateById(waterId) == water);
    assert(registry.stateById(lavaId) == lava);
    waterIds.push_back(waterId);
    lavaIds.push_back(lavaId);
  }
  // Exact contiguous ranges from the official export.
  for (int level = 0; level < 16; ++level) {
    assert(waterIds[level] == 86 + level);
    assert(lavaIds[level] == 102 + level);
  }
  // Water and lava never alias: the two 16-entry ranges are disjoint, and each
  // level maps to exactly one id in each direction.
  std::set<int> all;
  for (int id : waterIds) assert(all.insert(id).second);
  for (int id : lavaIds) assert(all.insert(id).second);
  assert(all.size() == 32);
  // An id outside the export must be rejected, not guessed. The lava range is
  // NOT the top of the table (lava_cauldron and thousands of other states come
  // after it), so the probe has to clear the highest id in the whole export.
  int highest = 0;
  for (int candidate = 0; candidate < 40000; ++candidate) {
    try {
      (void)registry.stateById(candidate);
      highest = candidate;
    } catch (const std::exception &) {
      break;
    }
  }
  assert(highest > 0);
  rejects([&] { registry.stateById(highest + 1); });
  rejects([&] { registry.stateById(-1); });
  // Sanity: the water/lava ranges sit well below that ceiling.
  assert(waterIds.back() < highest && lavaIds.back() < highest);
}
static void chunks(const std::filesystem::path &assets) {
  Registry registry(assets);
  assert(registry.stateById(registry.stateId(defaultState("air"))) ==
         defaultState("air"));
  assert(registry.itemName(registry.itemId("minecraft:white_carpet")) ==
         "minecraft:white_carpet");
  rejects([&] { registry.stateById(-1); });
  rejects([&] { registry.stateId(BlockState("minecraft:missing")); });
  World world;
  world.loadChunk(-1, -2);
  // Exercise a 5-bit palette (not a divisor of 64) and negative chunk coords.
  std::vector<int> expected;
  for (int x = 0; x < 16; ++x) {
    auto s = defaultState("white_terracotta");
    world.rawSetBlock({-16 + x, -64, -32}, s);
    expected.push_back(registry.stateId(s));
  }
  for (int x = 0; x < 16; ++x) {
    auto s = defaultState("observer")
                 .with("facing", directionName(static_cast<Direction>(x % 6)))
                 .with("powered", x < 6 ? "true" : "false");
    world.rawSetBlock({-16 + x, -63, -32}, s);
  }
  for (int x = 0; x < 16; ++x) {
    auto s = defaultState("piston")
                 .with("facing", directionName(static_cast<Direction>(x % 6)))
                 .with("extended", x < 6 ? "true" : "false");
    world.rawSetBlock({-16 + x, -62, -32}, s);
  }
  auto bytes = encodeChunk(world.snapshotChunk(-1, -2), -1, -2, registry);
  Reader r(bytes);
  assert(r.i32() == -1);
  assert(r.i32() == -2);
  assert(r.varInt() == 3);
  for (int type : {1, 4, 5}) {
    assert(r.varInt() == type);
    int n = r.varInt();
    assert(n == 37);
    for (int i = 0; i < n; ++i)
      r.i64();
  }
  auto sectionBytes = r.raw(r.varInt());
  Reader sections(sectionBytes);
  for (int sy = -64; sy < 320; sy += 16) {
    auto start = sections.pos;
    int count = sections.i16();
    assert(count == (sy == -64 ? 48 : 0));
    assert(sections.i16() == 0);
    auto states = readPalette(sections, 4096, true);
    auto biomes = readPalette(sections, 64, false);
    for (int y = 0; y < 16; ++y)
      for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x)
          assert(states[(y * 16 + z) * 16 + x] ==
                 registry.stateId(world.getBlock({-16 + x, sy + y, -32 + z})));
    for (int b : biomes)
      assert(b == registry.biomeId("minecraft:plains"));
    if (sy != -64) {
      std::ifstream fixture(assets / "empty_section.bin", std::ios::binary);
      Bytes expectedBytes((std::istreambuf_iterator<char>(fixture)), {});
      assert(!expectedBytes.empty());
      assert(Bytes(sectionBytes.begin() + start,
                   sectionBytes.begin() + sections.pos) == expectedBytes);
    }
  }
  assert(sections.empty());
  assert(r.varInt() == 0); // block entities
  assert(r.varInt() == 1);
  assert(r.i64() == ((1LL << 26) - 1));
  assert(r.varInt() == 0);
  assert(r.varInt() == 0);
  assert(r.varInt() == 1);
  assert(r.i64() == ((1LL << 26) - 1));
  assert(r.varInt() == 26);
  for (int i = 0; i < 26; ++i) {
    assert(r.varInt() == 2048);
    for (auto b : r.raw(2048))
      assert(b == 255);
  }
  assert(r.varInt() == 0);
  assert(r.empty());
  World heightWorld;
  heightWorld.loadChunk(0, 0);
  heightWorld.rawSetBlock({0, 5, 0}, defaultState("water"));
  heightWorld.rawSetBlock({0, 10, 0}, BlockState("minecraft:oak_leaves",
                                                 {{"distance", "7"},
                                                  {"persistent", "false"},
                                                  {"waterlogged", "false"}}));
  auto heightChunk =
      encodeChunk(heightWorld.snapshotChunk(0, 0), 0, 0, registry);
  Reader hr(heightChunk);
  hr.raw(8);
  assert(hr.varInt() == 3);
  for (int i = 0; i < 3; ++i) {
    assert(hr.varInt() == (i == 0 ? 1 : i + 3));
    int longs = hr.varInt();
    // WORLD_SURFACE/MOTION_BLOCKING include leaves; NO_LEAVES sees water.
    assert((hr.i64() & 511) == (i == 2 ? 70 : 75));
    hr.raw((longs - 1) * 8);
  }
  Reader hs(hr.raw(hr.varInt()));
  for (int i = 0; i < 24; ++i) {
    assert(hs.i16() == (i == 4 ? 2 : 0));
    assert(hs.i16() == (i == 4 ? 1 : 0));
    readPalette(hs, 4096, true);
    readPalette(hs, 64, false);
  }
  assert(hs.empty());
  auto piston = std::make_shared<PistonMovingBlockEntity>();
  piston->pos = {-1, 0, -31};
  piston->movedState = defaultState("white_terracotta");
  piston->direction = Direction::West;
  piston->extending = false;
  piston->source = true;
  piston->progress = 1.0f;
  piston->progressO = 0.5f;
  world.rawSetBlock(piston->pos,
                    defaultState("moving_piston").with("facing", "west"));
  world.setPistonEntity(piston->pos, piston);
  auto movingNbt = encodeMovingPistonNbt(
      PistonSnapshot{piston->pos, piston->movedState, piston->direction,
                     piston->progressO, piston->extending, piston->source});
  Bytes namedNbt{10, 0, 0};
  namedNbt.insert(namedNbt.end(), movingNbt.begin() + 1, movingNbt.end());
  auto tag = nbt::parse(namedNbt);
  assert(tag.get("progress")->real == 0.5); // saves progressO, not progress
  assert(tag.get("facing")->number == 4);
  assert(tag.get("facing")->type == 1);
  assert(tag.get("source")->number == 1);
  assert(tag.get("extending")->number == 0);
  assert(tag.get("blockState")->get("Name")->text ==
         "minecraft:white_terracotta");
  auto movingChunk = encodeChunk(world.snapshotChunk(-1, -2), -1, -2, registry);
  auto frozen = prepareChunkSnapshot(world.snapshotChunk(-1, -2), registry);
  assert(encodeChunk(frozen, -1, -2, registry) == movingChunk);
  world.rawSetBlock(piston->pos, defaultState("air"));
  piston->movedState = BlockState("minecraft:outside_schema_state");
  // The encoder may run while the world thread grows the state/extension
  // registry. It must consume only frozen protocol IDs and owned NBT bytes.
  std::thread encoder([&] {
    for (int i = 0; i < 8; ++i)
      assert(encodeChunk(frozen, -1, -2, registry) == movingChunk);
  });
  for (int i = 0; i < 1024; ++i)
    BlockState("minecraft:registry_growth_" + std::to_string(i));
  encoder.join();
  // Optional binary fixture, decoded by the actual Java 26.1 PLAY codec.
  if (const char *file = std::getenv("REDSTONE_WIRE_FIXTURE")) {
    Writer record, packet;
    packet.varInt(45);
    packet.raw(bytes);
    record.i32(static_cast<std::int32_t>(packet.data.size()));
    record.raw(packet.data);
    packet.data.clear();
    packet.varInt(45);
    packet.raw(movingChunk);
    record.i32(static_cast<std::int32_t>(packet.data.size()));
    record.raw(packet.data);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char *>(record.data.data()),
              static_cast<std::streamsize>(record.data.size()));
  }
}
// 协议 775 `ItemStack.OPTIONAL_STREAM_CODEC`：`StreamCodec<ItemStack>` 与
// `writeItemStack` 必须字节一致，且 `readValue` 能无损还原（含组件补丁）。
static void itemStackStreamCodec(const std::filesystem::path &assets) {
  Registry registry(assets);

  // 空栈：仅一个 count=0 的 VarInt，字节必须完全一致。
  {
    const ItemStack empty{};
    assert(net::readValue<ItemStack>(*(new Reader({})), registry).hasValue() ==
           false); // 空输入应归类为 Corrupt 而不是崩溃
  }
  {
    Writer viaCodec;
    net::writeValue(viaCodec, registry, ItemStack{});
    Writer viaLegacy;
    writeItemStack(viaLegacy, registry, ItemStack{});
    assert(viaCodec.data == viaLegacy.data);
    assert(viaCodec.data == Bytes{0});
    Reader in(viaCodec.data);
    const auto decoded = net::readValue<ItemStack>(in, registry);
    assert(decoded.hasValue());
    assert(decoded.value().empty());
    assert(in.empty());
  }

  // 无组件物品：count + item id + 空补丁。
  {
    const ItemStack plain = itemStack("minecraft:diamond_pickaxe", 3);
    Writer viaCodec;
    net::writeValue(viaCodec, registry, plain);
    Writer viaLegacy;
    writeItemStack(viaLegacy, registry, plain);
    assert(viaCodec.data == viaLegacy.data);
    Reader in(viaCodec.data);
    const auto decoded = net::readValue<ItemStack>(in, registry);
    assert(decoded.hasValue());
    assert(decoded.value() == plain);
    assert(decoded.value().count == 3);
    assert(in.empty());
  }

  // 带组件物品：耐久 + 附魔 + 自定义名 + 药水（含 hidden_effect）+ 容器内容。
  {
    ItemStack pick = withItemDamage(itemStack("minecraft:diamond_pickaxe", 1), 42);
    pick = withItemCustomName(pick, "Miner");
    pick = withItemEnchantment(pick, "minecraft:efficiency", 5);

    ItemComponentData potionComp;
    potionComp.potionId = "minecraft:healing";
    potionComp.potionCustomColor = 0x123456;
    MobEffectInstance top(MobEffectId::Speed, 100, 1, false, true, true);
    top.hiddenEffect =
        std::make_unique<MobEffectInstance>(MobEffectId::Speed, 200, 0);
    potionComp.potionCustomEffects.push_back(std::move(top));
    const ItemStack potion =
        withItemComponents(itemStack("minecraft:potion", 1), potionComp);

    ItemComponentData boxComp;
    boxComp.containerItems.resize(2);
    boxComp.containerItems[0] = itemStack("minecraft:diamond", 12);
    boxComp.containerItems[1] = pick;
    const ItemStack shulker =
        withItemComponents(itemStack("minecraft:shulker_box", 1), boxComp);

    for (const ItemStack &original : {pick, potion, shulker}) {
      Writer viaCodec;
      net::writeValue(viaCodec, registry, original);
      Writer viaLegacy;
      writeItemStack(viaLegacy, registry, original);
      assert(viaCodec.data == viaLegacy.data);
      Reader in(viaCodec.data);
      const auto decoded = net::readValue<ItemStack>(in, registry);
      assert(decoded.hasValue());
      assert(in.empty());
      // 组件补丁的写/读对称：再编码一次必须与原始字节完全相同。
      Writer reencoded;
      net::writeValue(reencoded, registry, decoded.value());
      assert(reencoded.data == viaCodec.data);
    }
  }

  // 损坏载荷必须归类为 Corrupt（而不是抛异常穿透到调用方）。
  {
    const Bytes truncated{1, 200, 100}; // count=1, itemId=72，之后组件数缺失
    Reader in(truncated);
    const auto decoded = net::readValue<ItemStack>(in, registry);
    assert(!decoded.hasValue());
    assert(decoded.code() == codec::CodecErrorCode::Corrupt);
    assert(!decoded.error().message.empty());
  }
  {
    const Bytes negativeCount{0xff, 0xff, 0xff, 0xff, 0x0f}; // -1 -> 空栈
    Reader in(negativeCount);
    const auto decoded = net::readValue<ItemStack>(in, registry);
    assert(decoded.hasValue());
    assert(decoded.value().empty());
  }
  {
    // 不存在的物品数字 ID：Registry::itemName 抛 ProtocolError -> Corrupt。
    Writer w;
    w.varInt(1);
    w.varInt(999999);
    Reader in(w.data);
    const auto decoded = net::readValue<ItemStack>(in, registry);
    assert(!decoded.hasValue());
    assert(decoded.code() == codec::CodecErrorCode::Corrupt);
  }
}

// 全部 14 个受 Wire 支持的组件一起编码：既验证描述表往返完全一致，也钉死
// `kComponentWireTable` 的物理顺序（协议 ID 升序）与重构前逐字节相同。
static void allWireComponentsRoundTrip(const std::filesystem::path &assets) {
  Registry registry(assets);

  ItemComponentData comp;
  comp.maxStackSize = 16;                                   // 1
  comp.maxDamage = 250;                                     // 2
  comp.damage = 7;                                          // 3
  comp.unbreakable = true;                                  // 4
  comp.customName = "All Components";                       // 6
  comp.itemName = "All Components Item Name";               // 9
  comp.enchantments = {{"minecraft:efficiency", 5},
                       {"minecraft:unbreaking", 3}};        // 13
  comp.repairCost = 12;                                     // 19
  comp.storedEnchantments = {{"minecraft:sharpness", 4},
                             {"minecraft:mending", 1}};     // 42
  comp.dyedColor = 0x12345678u;                             // 44
  comp.chargedProjectiles.push_back(itemStack("minecraft:arrow", 64));
  comp.chargedProjectiles.push_back(
      itemStack("minecraft:spectral_arrow", 1));            // 49
  comp.potionId = "minecraft:healing";                      // 51
  comp.potionCustomColor = 0x0A0B0C;
  comp.potionCustomName = "all_wire_brew";
  {
    MobEffectInstance top(MobEffectId::Speed, 100, 1, false, true, true);
    top.hiddenEffect =
        std::make_unique<MobEffectInstance>(MobEffectId::Speed, 200, 0, true,
                                            false, false);
    comp.potionCustomEffects.push_back(std::move(top));
    comp.potionCustomEffects.push_back(
        MobEffectInstance(MobEffectId::Regeneration, 600, 2, true, true, false));
  }
  comp.containerItems.resize(3);                            // 75
  comp.containerItems[0] = itemStack("minecraft:diamond", 12);
  comp.containerItems[1] = itemStack("minecraft:iron_sword", 1);
  comp.containerItems[2] = withItemCustomName(
      withItemDamage(itemStack("minecraft:iron_sword", 1), 7), "Blade");
  comp.blockState = {{"facing", "north"}, {"waterlogged", "true"}}; // 76
  // 未建模的 bundle_contents 不属于 14 个 Wire 组件（计划标 // TODO），
  // 它只会写 NBT，不会出现在协议载荷里。
  comp.bundleContents.push_back(itemStack("minecraft:stone", 3));

  const ItemStack original =
      withItemComponents(itemStack("minecraft:diamond_pickaxe", 1), comp);

  Writer encoded;
  net::writeValue(encoded, registry, original);
  Writer legacy;
  writeItemStack(legacy, registry, original);
  assert(encoded.data == legacy.data);

  // 组件 ID 必须按协议 ID 升序出现（与重构前一致）。
  {
    std::vector<std::pair<int, Writer>> parts;
    encodeItemComponents(registry, *original.components, parts);
    const std::vector<int> expected = {1, 2, 3, 4, 6, 9, 13, 19, 42, 44, 49,
                                       51, 75, 76};
    assert(parts.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i)
      assert(parts[i].first == expected[i]);
  }

  Reader in(encoded.data);
  const auto decoded = net::readValue<ItemStack>(in, registry);
  assert(decoded.hasValue());
  assert(in.empty());
  const ItemStack &back = decoded.value();
  assert(back.count == original.count);
  assert(back.item() == original.item());
  assert(back.components);
  const ItemComponentData &d = *back.components;
  assert(d.maxStackSize == 16);
  assert(d.maxDamage == 250);
  assert(d.damage == 7);
  assert(d.unbreakable);
  assert(d.customName == "All Components");
  assert(d.itemName == "All Components Item Name");
  assert(d.enchantments == comp.enchantments);
  assert(d.repairCost == 12);
  assert(d.storedEnchantments == comp.storedEnchantments);
  assert(d.dyedColor == 0x12345678u);
  assert(d.chargedProjectiles.size() == 2);
  assert(d.chargedProjectiles[0].is("minecraft:arrow"));
  assert(d.chargedProjectiles[0].count == 64);
  assert(d.potionId == "minecraft:healing");
  assert(d.potionCustomColor == 0x0A0B0C);
  assert(d.potionCustomName == "all_wire_brew");
  assert(d.potionCustomEffects.size() == 2);
  assert(d.potionCustomEffects[0].hiddenEffect != nullptr);
  assert(d.containerItems.size() == 3);
  assert(d.containerItems[0].is("minecraft:diamond"));
  assert(d.containerItems[2].components->customName == "Blade");
  assert(d.blockState == comp.blockState);
  // Wire 侧不支持 bundle_contents：往返后不得凭空出现该组件。
  assert(d.bundleContents.empty());

  // 再编码一次必须与原字节完全相同（写/读完全对称）。
  Writer reencoded;
  net::writeValue(reencoded, registry, back);
  assert(reencoded.data == encoded.data);

  // 二进制往返后仍与原始组件语义相等（bundle_contents 不在 Wire 上）。
  ItemComponentData wireOnly = comp;
  wireOnly.bundleContents.clear();
  assert(d == wireOnly);
}

int main(int argc, char **argv) {
  scalarAndFraming();
  const auto assets = argc > 1 ? std::filesystem::path(argv[1])
                               : std::filesystem::path("assets/protocol775");
  chunks(assets);
  fluidStateTable(assets);
  itemStackStreamCodec(assets);
  allWireComponentsRoundTrip(assets);
  std::cout << "wire tests passed\n";
}
