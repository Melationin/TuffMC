#include "tuff/commands/command.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/network/stream_codec.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include <bit>
#include <cassert>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <thread>

using namespace tuff;
using namespace tuff::net;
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
  assert(tag.get("progress")->asReal() == 0.5); // saves progressO, not progress
  assert(tag.get("facing")->asNumber() == 4);
  assert(tag.get("facing")->type() == 1);
  assert(tag.get("source")->asNumber() == 1);
  assert(tag.get("extending")->asNumber() == 0);
  assert(tag.get("blockState")->get("Name")->asStringView() ==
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
  if (const char *file = std::getenv("TUFF_WIRE_FIXTURE")) {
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
    auto &pc = potionComp.getOrEmplace<ComponentId::PotionContents>();
    pc.potionId = "minecraft:healing";
    pc.customColor = 0x123456;
    MobEffectInstance top(MobEffectId::Speed, 100, 1, false, true, true);
    top.hiddenEffect =
        std::make_unique<MobEffectInstance>(MobEffectId::Speed, 200, 0);
    pc.customEffects.push_back(std::move(top));
    const ItemStack potion =
        withItemComponents(itemStack("minecraft:potion", 1), potionComp);

    ItemComponentData boxComp;
    auto &boxItems = boxComp.getOrEmplace<ComponentId::Container>();
    boxItems.resize(2);
    boxItems[0] = itemStack("minecraft:diamond", 12);
    boxItems[1] = pick;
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

// 全部 22 个受 Wire 支持的组件一起编码：既验证描述表往返完全一致，也钉死
// `kComponentWireTable` 的物理顺序（协议 ID 升序）。
static void allWireComponentsRoundTrip(const std::filesystem::path &assets) {
  Registry registry(assets);
  assert(registry.instrumentId("minecraft:ponder_goat_horn") == 4);
  assert(registry.instrumentId("ponder_goat_horn") == 4);
  assert(registry.instrumentName(4) == "minecraft:ponder_goat_horn");

  ItemComponentData comp;
  comp.set<ComponentId::MaxStackSize>(16);                  // 1
  comp.set<ComponentId::MaxDamage>(250);                    // 2
  comp.set<ComponentId::Damage>(7);                         // 3
  comp.setUnbreakable(true);                                // 4
  comp.setCustomName("All Components");                     // 6
  comp.setItemName("All Components Item Name");             // 9
  comp.set<ComponentId::Enchantments>(EnchantmentMap{
      {"minecraft:efficiency", 5},
      {"minecraft:unbreaking", 3}});                        // 13
  comp.set<ComponentId::RepairCost>(12);                    // 19
  comp.set<ComponentId::StoredEnchantments>(EnchantmentMap{
      {"minecraft:sharpness", 4},
      {"minecraft:mending", 1}});                           // 42
  comp.set<ComponentId::DyedColor>(0x12345678u);            // 44
  comp.set<ComponentId::MapId>(42);                         // 46
  comp.getOrEmplace<ComponentId::ChargedProjectiles>().push_back(
      itemStack("minecraft:arrow", 64));
  comp.getOrEmplace<ComponentId::ChargedProjectiles>().push_back(
      itemStack("minecraft:spectral_arrow", 1));            // 49
  comp.getOrEmplace<ComponentId::BundleContents>().push_back(
      withItemCustomName(itemStack("minecraft:stone", 3), "Packed")); // 50
  comp.getOrEmplace<ComponentId::BundleContents>().push_back(
      itemStack("minecraft:diamond", 2));
  {
    auto &pot = comp.getOrEmplace<ComponentId::PotionContents>();
    pot.potionId = "minecraft:healing";                     // 51
    pot.customColor = 0x0A0B0C;
    pot.customName = "all_wire_brew";
    MobEffectInstance top(MobEffectId::Speed, 100, 1, false, true, true);
    top.hiddenEffect =
        std::make_unique<MobEffectInstance>(MobEffectId::Speed, 200, 0, true,
                                            false, false);
    pot.customEffects.push_back(std::move(top));
    pot.customEffects.push_back(
        MobEffectInstance(MobEffectId::Regeneration, 600, 2, true, true, false));
  }
  comp.getOrEmplace<ComponentId::WritableBookContent>().pages = {
      "Draft page 1", "Draft page 2"};                      // 54
  comp.set<ComponentId::WrittenBookContent>(WrittenBookContent{
      "Chronicle",
      "Alex",
      1,
      {"Chapter 1", "Chapter 2"},
      true,
  });                                                       // 55
  comp.set<ComponentId::Instrument>(std::string("minecraft:ponder_goat_horn")); // 61
  comp.set<ComponentId::LodestoneTracker>(LodestoneTracker{
      LodestoneTracker::GlobalPos{"minecraft:the_nether", Pos{12, 64, -34}},
      true,
  });                                                       // 67
  comp.set<ComponentId::FireworkExplosion>(FireworkExplosionData{
      2,
      {11743532, 2437522},
      {4312372},
      true,
      true,
  });                                                       // 68
  comp.set<ComponentId::Fireworks>(FireworksData{
      3,
      {FireworkExplosionData{1, {16711680}, {255}, false, true}},
  });                                                       // 69
  {
    auto &citems = comp.getOrEmplace<ComponentId::Container>(); // 75
    citems.resize(3);
    citems[0] = itemStack("minecraft:diamond", 12);
    citems[1] = itemStack("minecraft:iron_sword", 1);
    citems[2] = withItemCustomName(
        withItemDamage(itemStack("minecraft:iron_sword", 1), 7), "Blade");
  }
  comp.set<ComponentId::BlockState>(BlockStateMap{
      {"facing", "north"}, {"waterlogged", "true"}});       // 76

  const ItemStack original =
      withItemComponents(itemStack("minecraft:diamond_pickaxe", 1), comp);

  Writer encoded;
  net::writeValue(encoded, registry, original);
  Writer legacy;
  writeItemStack(legacy, registry, original);
  assert(encoded.data == legacy.data);

  // 组件 ID 必须按协议 ID 升序出现。
  {
    std::vector<std::pair<int, Writer>> parts;
    encodeItemComponents(registry, *original.components, parts);
    const std::vector<int> expected = {1,  2,  3,  4,  6,  9,  13, 19,
                                       42, 44, 46, 49, 50, 51, 54, 55,
                                       61, 67, 68, 69, 75, 76};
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
  assert(d.get<ComponentId::MaxStackSize>() && *d.get<ComponentId::MaxStackSize>() == 16);
  assert(d.get<ComponentId::MaxDamage>() && *d.get<ComponentId::MaxDamage>() == 250);
  assert(d.damageOrZero() == 7);
  assert(d.isUnbreakable());
  assert(d.customNamePlain() == "All Components");
  assert(d.itemNamePlain() == "All Components Item Name");
  assert(*d.get<ComponentId::Enchantments>() == *comp.get<ComponentId::Enchantments>());
  assert(d.get<ComponentId::RepairCost>() && *d.get<ComponentId::RepairCost>() == 12);
  assert(*d.get<ComponentId::StoredEnchantments>() == *comp.get<ComponentId::StoredEnchantments>());
  assert(d.get<ComponentId::DyedColor>() && *d.get<ComponentId::DyedColor>() == 0x12345678u);
  assert(d.get<ComponentId::MapId>() && *d.get<ComponentId::MapId>() == 42);
  assert(d.get<ComponentId::ChargedProjectiles>()->size() == 2);
  assert((*d.get<ComponentId::ChargedProjectiles>())[0].is("minecraft:arrow"));
  assert((*d.get<ComponentId::ChargedProjectiles>())[0].count == 64);
  assert(d.get<ComponentId::BundleContents>()->size() == 2);
  assert((*d.get<ComponentId::BundleContents>())[0].is("minecraft:stone"));
  assert((*d.get<ComponentId::BundleContents>())[0].components->customNamePlain() == "Packed");
  assert(d.get<ComponentId::PotionContents>()->potionId == "minecraft:healing");
  assert(d.get<ComponentId::PotionContents>()->customColor == 0x0A0B0C);
  assert(d.get<ComponentId::PotionContents>()->customName == "all_wire_brew");
  assert(d.get<ComponentId::PotionContents>()->customEffects.size() == 2);
  assert(d.get<ComponentId::PotionContents>()->customEffects[0].hiddenEffect != nullptr);
  assert(d.get<ComponentId::WritableBookContent>()->pages == comp.get<ComponentId::WritableBookContent>()->pages);
  assert(*d.get<ComponentId::WrittenBookContent>() == *comp.get<ComponentId::WrittenBookContent>());
  assert(*d.get<ComponentId::Instrument>() == "minecraft:ponder_goat_horn");
  assert(*d.get<ComponentId::LodestoneTracker>() == *comp.get<ComponentId::LodestoneTracker>());
  assert(*d.get<ComponentId::FireworkExplosion>() == *comp.get<ComponentId::FireworkExplosion>());
  assert(*d.get<ComponentId::Fireworks>() == *comp.get<ComponentId::Fireworks>());
  assert(d.get<ComponentId::Container>()->size() == 3);
  assert((*d.get<ComponentId::Container>())[0].is("minecraft:diamond"));
  assert((*d.get<ComponentId::Container>())[2].components->customNamePlain() == "Blade");
  assert(*d.get<ComponentId::BlockState>() == *comp.get<ComponentId::BlockState>());

  // 再编码一次必须与原字节完全相同（写/读完全对称）。
  Writer reencoded;
  net::writeValue(reencoded, registry, back);
  assert(reencoded.data == encoded.data);

  // 二进制往返后与原始组件完全相等。
  assert(d == comp);

  // Extra edge cases: LodestoneTracker with nullopt target & compound text page in WrittenBookContent.
  {
    ItemComponentData edge;
    edge.set<ComponentId::LodestoneTracker>(LodestoneTracker{std::nullopt, false});
    const ItemStack compass =
        withItemComponents(itemStack("minecraft:compass", 1), edge);
    Writer ew;
    writeItemStack(ew, registry, compass);
    Reader er(ew.data);
    const ItemStack backCompass = readItemStack(er, registry);
    assert(er.empty());
    assert(backCompass.components &&
           backCompass.components->get<ComponentId::LodestoneTracker>() && *backCompass.components->get<ComponentId::LodestoneTracker>() == *edge.get<ComponentId::LodestoneTracker>());

    // Manually encode written_book_content with TAG_Compound {text:"P1"} page followed by resolved=true.
    Writer bw;
    bw.varInt(1); // count
    bw.varInt(registry.itemId(&Items::WRITTEN_BOOK));
    bw.varInt(1); // added
    bw.varInt(0); // removed
    bw.varInt(55);
    bw.string("Book");
    bw.bool_(false);
    bw.string("Author");
    bw.varInt(0);
    bw.varInt(1); // 1 page
    nbt::Tag pageNbt = nbt_util::compoundTag();
    nbt_util::putTag(pageNbt, "text", nbt_util::strTag("P1"));
    const Bytes netNbt = nbt::writeNetwork(pageNbt);
    bw.raw(netNbt);
    bw.bool_(false); // no filtered page
    bw.bool_(true);  // resolved
    Reader br(bw.data);
    const ItemStack backBook = readItemStack(br, registry);
    assert(br.empty());
    assert(backBook.components && backBook.components->has(ComponentId::WrittenBookContent));
    assert(backBook.components->get<ComponentId::WrittenBookContent>()->pages ==
           std::vector<std::string>{"P1"});
    assert(backBook.components->get<ComponentId::WrittenBookContent>()->resolved == true);
  }
}

static void levelEffectsWireCodecs(const std::filesystem::path &assets) {
  Registry registry(assets);
  assert(registry.soundEventCount() >= 1900);
  assert(registry.particleTypeCount() >= 110);
  assert(registry.positionSourceTypeCount() == 2);
  assert(registry.soundEventId("minecraft:block.stone.break") >= 0);
  assert(registry.soundEventId("block.stone.break") ==
         registry.soundEventId("minecraft:block.stone.break"));
  assert(registry.particleTypeId("minecraft:smoke") >= 0);
  assert(registry.particleTypeId("smoke") ==
         registry.particleTypeId("minecraft:smoke"));
  assert(registry.positionSourceTypeId("minecraft:block") == 0);
  assert(registry.positionSourceTypeId("minecraft:entity") == 1);

  // 1. LevelEvent (plain + blockStateData resolution)
  {
    LevelEventBroadcast ev;
    ev.type = LevelEvents::PARTICLES_DESTROY_BLOCK;
    ev.pos = Pos{3, 64, -5};
    ev.blockStateData = defaultState("stone");
    const Bytes payload = encodeLevelEventPayload(ev, ev.pos, registry);
    Reader r(payload);
    assert(r.i32() == LevelEvents::PARTICLES_DESTROY_BLOCK);
    assert((r.position() == Pos{3, 64, -5}));
    assert(r.i32() == registry.stateId(defaultState("stone")));
    assert(!r.bool_());
    assert(r.empty());
  }

  // 2. Sound (registry holder + inline direct holder with fixedRange)
  {
    SoundBroadcast ev;
    ev.soundId = "minecraft:block.stone.break";
    ev.source = SoundSource::Blocks;
    ev.pos = Vec3{10.5, 65.25, -4.125};
    ev.volume = 0.8f;
    ev.pitch = 1.2f;
    ev.seed = 0x1122334455667788LL;
    const Bytes payload = encodeSoundPayload(ev, registry);
    Reader r(payload);
    assert(r.varInt() == registry.soundEventId(ev.soundId) + 1);
    assert(r.varInt() == static_cast<int>(SoundSource::Blocks));
    assert(r.i32() == static_cast<int>(10.5 * 8.0));
    assert(r.i32() == static_cast<int>(65.25 * 8.0));
    assert(r.i32() == static_cast<int>(-4.125 * 8.0));
    assert(r.f32() == 0.8f);
    assert(r.f32() == 1.2f);
    assert(r.i64() == 0x1122334455667788LL);
    assert(r.empty());

    SoundBroadcast inlineEv = ev;
    inlineEv.soundId = "tuff:custom.chime";
    inlineEv.fixedRange = 24.0f;
    const Bytes inlinePayload = encodeSoundPayload(inlineEv, registry);
    Reader ri(inlinePayload);
    assert(ri.varInt() == 0);
    assert(ri.string() == "tuff:custom.chime");
    assert(ri.bool_() == true);
    assert(ri.f32() == 24.0f);
    assert(ri.varInt() == static_cast<int>(SoundSource::Blocks));
    (void)ri.i32();
    (void)ri.i32();
    (void)ri.i32();
    assert(ri.f32() == 0.8f);
    assert(ri.f32() == 1.2f);
    assert(ri.i64() == 0x1122334455667788LL);
    assert(ri.empty());
  }

  // 3. EntitySound
  {
    EntitySoundBroadcast ev;
    ev.soundId = "minecraft:entity.zombie.ambient";
    ev.source = SoundSource::Hostile;
    ev.entityId = 42;
    ev.volume = 1.0f;
    ev.pitch = 0.95f;
    ev.seed = -987654321LL;
    const Bytes payload = encodeSoundEntityPayload(ev, registry);
    Reader r(payload);
    assert(r.varInt() == registry.soundEventId(ev.soundId) + 1);
    assert(r.varInt() == static_cast<int>(SoundSource::Hostile));
    assert(r.varInt() == 42);
    assert(r.f32() == 1.0f);
    assert(r.f32() == 0.95f);
    assert(r.i64() == -987654321LL);
    assert(r.empty());
  }

  // 4. All 12 ParticlePayload variants
  auto checkHeader = [](Reader &r, const ParticleBroadcast &ev,
                        const Registry &reg) {
    assert(r.bool_() == ev.overrideLimiter);
    assert(r.bool_() == ev.alwaysShow);
    assert(r.f64() == ev.pos.x);
    assert(r.f64() == ev.pos.y);
    assert(r.f64() == ev.pos.z);
    assert(r.f32() == static_cast<float>(ev.dist.x));
    assert(r.f32() == static_cast<float>(ev.dist.y));
    assert(r.f32() == static_cast<float>(ev.dist.z));
    assert(r.f32() == ev.maxSpeed);
    assert(r.i32() == ev.count);
    assert(r.varInt() == reg.particleTypeId(ev.particleId));
  };
  auto makeBase = [](std::string id, ParticlePayload payload) {
    ParticleBroadcast ev;
    ev.particleId = std::move(id);
    ev.payload = std::move(payload);
    ev.pos = Vec3{1.5, 64.5, 2.5};
    ev.dist = Vec3{0.25, 0.5, 0.75};
    ev.maxSpeed = 0.125f;
    ev.count = 5;
    ev.overrideLimiter = true;
    ev.alwaysShow = false;
    return ev;
  };
  {
    auto ev = makeBase("minecraft:smoke", SimpleParticlePayload{});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:block",
                       BlockParticlePayload{defaultState("oak_planks")});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.varInt() == registry.stateId(defaultState("oak_planks")));
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:item",
                       ItemParticlePayload{itemStack("minecraft:diamond", 1)});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.varInt() == registry.itemId("minecraft:diamond"));
    assert(r.varInt() == 1);
    assert(r.varInt() == 0);
    assert(r.varInt() == 0);
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:entity_effect",
                       ColorParticlePayload{static_cast<std::int32_t>(0xFF112233u)});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.i32() == static_cast<std::int32_t>(0xFF112233u));
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:dust", DustParticlePayload{0xFF0000, 1.5f});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.i32() == 0xFF0000);
    assert(r.f32() == 1.5f);
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:dust_color_transition",
                       DustColorTransitionPayload{0x39D6E0, 0xFF0000, 2.0f});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.i32() == 0x39D6E0);
    assert(r.i32() == 0xFF0000);
    assert(r.f32() == 2.0f);
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:dragon_breath", PowerParticlePayload{1.25f});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.f32() == 1.25f);
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:effect", SpellParticlePayload{0x00FFAA, 0.75f});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.i32() == 0x00FFAA);
    assert(r.f32() == 0.75f);
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:sculk_charge", SculkChargeParticlePayload{0.5f});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.f32() == 0.5f);
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:shriek", ShriekParticlePayload{20});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.varInt() == 20);
    assert(r.empty());
  }
  {
    VibrationParticlePayload vp{};
    vp.isEntity = false;
    vp.blockPos = Pos{12, 65, -3};
    vp.arrivalInTicks = 14;
    auto ev = makeBase("minecraft:vibration", vp);
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.varInt() == 0);
    assert((r.position() == Pos{12, 65, -3}));
    assert(r.varInt() == 14);
    assert(r.empty());
  }
  {
    VibrationParticlePayload vp{};
    vp.isEntity = true;
    vp.entityId = 77;
    vp.yOffset = 1.25f;
    vp.arrivalInTicks = 9;
    auto ev = makeBase("minecraft:vibration", vp);
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.varInt() == 1);
    assert(r.varInt() == 77);
    assert(r.f32() == 1.25f);
    assert(r.varInt() == 9);
    assert(r.empty());
  }
  {
    auto ev = makeBase("minecraft:trail",
                       TrailParticlePayload{Vec3{5.0, 70.0, -2.0}, 0xAABBCC, 12});
    Bytes b = encodeLevelParticlesPayload(ev, registry);
    Reader r(b);
    checkHeader(r, ev, registry);
    assert(r.f64() == 5.0 && r.f64() == 70.0 && r.f64() == -2.0);
    assert(r.i32() == 0xAABBCC);
    assert(r.varInt() == 12);
    assert(r.empty());
  }
  rejects([&] {
    auto bad = makeBase("minecraft:not_a_real_particle", SimpleParticlePayload{});
    (void)encodeLevelParticlesPayload(bad, registry);
  });
  rejects([&] {
    auto bad = makeBase("minecraft:item", ItemParticlePayload{});
    (void)encodeLevelParticlesPayload(bad, registry);
  });
}

static void commandTreeAllArgumentsAndRedirect(const std::filesystem::path &assets) {
  // Load official exported command_argument_types.tsv to verify parser IDs.
  std::map<std::string, int> officialArgIds;
  {
    std::ifstream in(assets / "command_argument_types.tsv");
    assert(in.is_open());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty())
        continue;
      if (line.back() == '\r')
        line.pop_back();
      const auto tab = line.find('\t');
      assert(tab != std::string::npos);
      const int id = std::stoi(line.substr(0, tab));
      const std::string name = line.substr(tab + 1);
      officialArgIds.emplace(name, id);
    }
  }
  assert(officialArgIds.size() == 57);

  using AK = tuff::command::Node::ArgumentKind;
  tuff::command::Dispatcher dispatcher;

  // Register a target literal command and an alias literal redirecting to it.
  auto &targetCmd = dispatcher.registerCommand(
      tuff::command::literal("all_args")
          .requiresPermission(2)
          .then(tuff::command::argument("b", AK::Bool))
          .then(tuff::command::argument("f", AK::Float).bounds(-1.5, 2.5))
          .then(tuff::command::argument("d", AK::Double).min(0.0))
          .then(tuff::command::argument("i", AK::Integer).max(100))
          .then(tuff::command::argument("l", AK::Long))
          .then(tuff::command::argument("sw", AK::StringWord))
          .then(tuff::command::argument("sq", AK::StringQuotable))
          .then(tuff::command::argument("sg", AK::StringGreedy))
          .then(tuff::command::argument("es", AK::EntitySingle))
          .then(tuff::command::argument("ee", AK::Entities))
          .then(tuff::command::argument("ps", AK::PlayerSingle))
          .then(tuff::command::argument("pp", AK::Players))
          .then(tuff::command::argument("bp", AK::BlockPos))
          .then(tuff::command::argument("cp", AK::ColumnPos))
          .then(tuff::command::argument("v3", AK::Vec3))
          .then(tuff::command::argument("v2", AK::Vec2))
          .then(tuff::command::argument("bs", AK::BlockState))
          .then(tuff::command::argument("bpr", AK::BlockPredicate))
          .then(tuff::command::argument("is", AK::ItemStack))
          .then(tuff::command::argument("ipr", AK::ItemPredicate))
          .then(tuff::command::argument("col", AK::Color))
          .then(tuff::command::argument("msg", AK::Message))
          .then(tuff::command::argument("nbtc", AK::NbtCompoundTag))
          .then(tuff::command::argument("nbtt", AK::NbtTag))
          .then(tuff::command::argument("swz", AK::Swizzle))
          .then(tuff::command::argument("rot", AK::Rotation))
          .then(tuff::command::argument("anc", AK::EntityAnchor))
          .then(tuff::command::argument("ir", AK::IntRange))
          .then(tuff::command::argument("fr", AK::FloatRange))
          .then(tuff::command::argument("dim", AK::Dimension))
          .then(tuff::command::argument("gm", AK::GameMode))
          .then(tuff::command::argument("tm", AK::Time).min(1))
          .then(tuff::command::argument("id", AK::Identifier))
          .then(tuff::command::argument("pt", AK::Particle))
          .then(tuff::command::argument("res", AK::Resource).registry("minecraft:item"))
          .then(tuff::command::argument("rotg", AK::ResourceOrTag).registry("minecraft:block"))
          .then(tuff::command::argument("rkey", AK::ResourceKey).registry("minecraft:worldgen/biome"))
          .then(tuff::command::argument("uid", AK::Uuid))
          .then(tuff::command::argument("ang", AK::Angle))
          .then(tuff::command::argument("trot", AK::TemplateRotation))
          .then(tuff::command::argument("tmir", AK::TemplateMirror)));

  dispatcher.registerCommand(
      tuff::command::literal("alias_args")
          .redirect(targetCmd)
          .executes([](const tuff::command::Context &, tuff::command::Source &,
                       const tuff::command::CommandContext &) { return 0; }));

  const Bytes body = encodeCommandTree(dispatcher.root());
  Reader r(body);
  const int count = r.varInt();
  assert(count == 44); // root + all_args + 41 args + alias_args

  struct WireNode {
    std::uint8_t flags = 0;
    std::vector<int> children;
    int redirect = -1;
    std::string name;
    int parserId = -1;
  };
  std::vector<WireNode> nodes(static_cast<std::size_t>(count));
  std::map<std::string, int> parsedParsers;
  for (int i = 0; i < count; ++i) {
    WireNode &wn = nodes[static_cast<std::size_t>(i)];
    wn.flags = r.u8();
    const int cc = r.varInt();
    for (int c = 0; c < cc; ++c)
      wn.children.push_back(r.varInt());
    if ((wn.flags & 8) != 0)
      wn.redirect = r.varInt();
    if ((wn.flags & 3) == 1) {
      wn.name = r.string();
    } else if ((wn.flags & 3) == 2) {
      wn.name = r.string();
      wn.parserId = r.varInt();
      parsedParsers[wn.name] = wn.parserId;
      // Consume parser-specific wire properties.
      if (wn.parserId == officialArgIds.at("brigadier:float")) {
        const std::uint8_t nf = r.u8();
        if (nf & 1) (void)r.f32();
        if (nf & 2) (void)r.f32();
      } else if (wn.parserId == officialArgIds.at("brigadier:double")) {
        const std::uint8_t nf = r.u8();
        if (nf & 1) (void)r.f64();
        if (nf & 2) (void)r.f64();
      } else if (wn.parserId == officialArgIds.at("brigadier:integer")) {
        const std::uint8_t nf = r.u8();
        if (nf & 1) (void)r.i32();
        if (nf & 2) (void)r.i32();
      } else if (wn.parserId == officialArgIds.at("brigadier:long")) {
        const std::uint8_t nf = r.u8();
        if (nf & 1) (void)r.i64();
        if (nf & 2) (void)r.i64();
      } else if (wn.parserId == officialArgIds.at("brigadier:string")) {
        (void)r.varInt();
      } else if (wn.parserId == officialArgIds.at("minecraft:entity")) {
        (void)r.u8();
      } else if (wn.parserId == officialArgIds.at("minecraft:time")) {
        assert(r.i32() == 1);
      } else if (wn.parserId == officialArgIds.at("minecraft:resource") ||
                 wn.parserId == officialArgIds.at("minecraft:resource_or_tag") ||
                 wn.parserId == officialArgIds.at("minecraft:resource_key")) {
        assert(!r.string().empty());
      }
      if ((wn.flags & 16) != 0)
        (void)r.string();
    }
  }
  assert(r.varInt() == 0);
  assert(r.empty());

  assert(parsedParsers.at("b") == officialArgIds.at("brigadier:bool"));
  assert(parsedParsers.at("f") == officialArgIds.at("brigadier:float"));
  assert(parsedParsers.at("d") == officialArgIds.at("brigadier:double"));
  assert(parsedParsers.at("i") == officialArgIds.at("brigadier:integer"));
  assert(parsedParsers.at("l") == officialArgIds.at("brigadier:long"));
  assert(parsedParsers.at("sw") == officialArgIds.at("brigadier:string"));
  assert(parsedParsers.at("es") == officialArgIds.at("minecraft:entity"));
  assert(parsedParsers.at("bp") == officialArgIds.at("minecraft:block_pos"));
  assert(parsedParsers.at("cp") == officialArgIds.at("minecraft:column_pos"));
  assert(parsedParsers.at("v3") == officialArgIds.at("minecraft:vec3"));
  assert(parsedParsers.at("v2") == officialArgIds.at("minecraft:vec2"));
  assert(parsedParsers.at("bs") == officialArgIds.at("minecraft:block_state"));
  assert(parsedParsers.at("bpr") == officialArgIds.at("minecraft:block_predicate"));
  assert(parsedParsers.at("is") == officialArgIds.at("minecraft:item_stack"));
  assert(parsedParsers.at("ipr") == officialArgIds.at("minecraft:item_predicate"));
  assert(parsedParsers.at("col") == officialArgIds.at("minecraft:color"));
  assert(parsedParsers.at("msg") == officialArgIds.at("minecraft:message"));
  assert(parsedParsers.at("nbtc") == officialArgIds.at("minecraft:nbt_compound_tag"));
  assert(parsedParsers.at("nbtt") == officialArgIds.at("minecraft:nbt_tag"));
  assert(parsedParsers.at("swz") == officialArgIds.at("minecraft:swizzle"));
  assert(parsedParsers.at("rot") == officialArgIds.at("minecraft:rotation"));
  assert(parsedParsers.at("anc") == officialArgIds.at("minecraft:entity_anchor"));
  assert(parsedParsers.at("ir") == officialArgIds.at("minecraft:int_range"));
  assert(parsedParsers.at("fr") == officialArgIds.at("minecraft:float_range"));
  assert(parsedParsers.at("dim") == officialArgIds.at("minecraft:dimension"));
  assert(parsedParsers.at("gm") == officialArgIds.at("minecraft:gamemode"));
  assert(parsedParsers.at("tm") == officialArgIds.at("minecraft:time"));
  assert(parsedParsers.at("id") == officialArgIds.at("minecraft:resource_location"));
  assert(parsedParsers.at("pt") == officialArgIds.at("minecraft:particle"));
  assert(parsedParsers.at("res") == officialArgIds.at("minecraft:resource"));
  assert(parsedParsers.at("rotg") == officialArgIds.at("minecraft:resource_or_tag"));
  assert(parsedParsers.at("rkey") == officialArgIds.at("minecraft:resource_key"));
  assert(parsedParsers.at("uid") == officialArgIds.at("minecraft:uuid"));
  assert(parsedParsers.at("ang") == officialArgIds.at("minecraft:angle"));
  assert(parsedParsers.at("trot") == officialArgIds.at("minecraft:template_rotation"));
  assert(parsedParsers.at("tmir") == officialArgIds.at("minecraft:template_mirror"));

  // Verify redirect flag & target index
  int allArgsIdx = -1, aliasIdx = -1;
  for (int i = 0; i < count; ++i) {
    if (nodes[static_cast<std::size_t>(i)].name == "all_args")
      allArgsIdx = i;
    if (nodes[static_cast<std::size_t>(i)].name == "alias_args")
      aliasIdx = i;
  }
  assert(allArgsIdx > 0 && aliasIdx > 0);
  assert((nodes[static_cast<std::size_t>(aliasIdx)].flags & 8) != 0);
  assert(nodes[static_cast<std::size_t>(aliasIdx)].redirect == allArgsIdx);
}

static void commandTreeFullVanilla(const std::filesystem::path &assets) {
  std::map<std::string, int> officialArgIds;
  std::map<int, std::string> idToName;
  {
    std::ifstream in(assets / "command_argument_types.tsv");
    assert(in.is_open());
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty())
        continue;
      if (line.back() == '\r')
        line.pop_back();
      const auto tab = line.find('\t');
      assert(tab != std::string::npos);
      const int id = std::stoi(line.substr(0, tab));
      const std::string name = line.substr(tab + 1);
      officialArgIds.emplace(name, id);
      idToName.emplace(id, name);
    }
  }
  assert(officialArgIds.size() == 57);

  tuff::command::Dispatcher fullDispatcher;
  tuff::command::registerVanillaCommands(fullDispatcher);

  const Bytes body = encodeCommandTree(fullDispatcher.root());
  Reader r(body);
  const int count = r.varInt();
  assert(count > 50);

  struct WireNode {
    std::uint8_t flags = 0;
    std::vector<int> children;
    int redirect = -1;
    std::string name;
    int parserId = -1;
    std::string suggestionProvider;
  };
  std::vector<WireNode> nodes(static_cast<std::size_t>(count));

  for (int i = 0; i < count; ++i) {
    WireNode &wn = nodes[static_cast<std::size_t>(i)];
    wn.flags = r.u8();
    assert((wn.flags & ~0x3f) == 0);
    const std::uint8_t kind = wn.flags & 3;
    if (i == 0) {
      assert(kind == 0);
    } else {
      assert(kind == 1 || kind == 2);
    }

    const int cc = r.varInt();
    assert(cc >= 0 && cc <= count);
    for (int c = 0; c < cc; ++c) {
      const int childIdx = r.varInt();
      assert(childIdx > 0 && childIdx < count);
      wn.children.push_back(childIdx);
    }

    if ((wn.flags & 8) != 0) {
      wn.redirect = r.varInt();
      assert(wn.redirect >= 0 && wn.redirect < count);
    }

    if (kind == 1) {
      wn.name = r.string();
      assert(!wn.name.empty());
    } else if (kind == 2) {
      wn.name = r.string();
      assert(!wn.name.empty());
      wn.parserId = r.varInt();
      assert(idToName.contains(wn.parserId));
      const std::string &parserName = idToName.at(wn.parserId);

      if (parserName == "brigadier:float") {
        const std::uint8_t nf = r.u8();
        assert((nf & ~3) == 0);
        float mn = 0.0f, mx = 0.0f;
        if (nf & 1) mn = r.f32();
        if (nf & 2) mx = r.f32();
        if ((nf & 3) == 3) assert(mn <= mx);
      } else if (parserName == "brigadier:double") {
        const std::uint8_t nf = r.u8();
        assert((nf & ~3) == 0);
        double mn = 0.0, mx = 0.0;
        if (nf & 1) mn = r.f64();
        if (nf & 2) mx = r.f64();
        if ((nf & 3) == 3) assert(mn <= mx);
      } else if (parserName == "brigadier:integer") {
        const std::uint8_t nf = r.u8();
        assert((nf & ~3) == 0);
        std::int32_t mn = 0, mx = 0;
        if (nf & 1) mn = r.i32();
        if (nf & 2) mx = r.i32();
        if ((nf & 3) == 3) assert(mn <= mx);
      } else if (parserName == "brigadier:long") {
        const std::uint8_t nf = r.u8();
        assert((nf & ~3) == 0);
        std::int64_t mn = 0, mx = 0;
        if (nf & 1) mn = r.i64();
        if (nf & 2) mx = r.i64();
        if ((nf & 3) == 3) assert(mn <= mx);
      } else if (parserName == "brigadier:string") {
        const int mode = r.varInt();
        assert(mode >= 0 && mode <= 2);
      } else if (parserName == "minecraft:entity") {
        const std::uint8_t ef = r.u8();
        assert((ef & ~3) == 0);
      } else if (parserName == "minecraft:score_holder") {
        const std::uint8_t sf = r.u8();
        assert((sf & ~1) == 0);
      } else if (parserName == "minecraft:time") {
        (void)r.i32();
      } else if (parserName == "minecraft:resource" ||
                 parserName == "minecraft:resource_or_tag" ||
                 parserName == "minecraft:resource_or_tag_key" ||
                 parserName == "minecraft:resource_key" ||
                 parserName == "minecraft:resource_selector") {
        assert(!r.string().empty());
      } else if (parserName == "minecraft:hex_color" ||
                 parserName == "minecraft:bool") {
        // no extra payload
      }

      if ((wn.flags & 16) != 0) {
        wn.suggestionProvider = r.string();
        assert(!wn.suggestionProvider.empty());
      }
    }
  }

  assert(r.varInt() == 0); // root index == 0
  assert(r.empty());

  // Verify root children contain all vanilla commands and check tp/xp/execute redirects.
  std::map<std::string, int> topLevel;
  for (int childIdx : nodes[0].children) {
    const WireNode &child = nodes[static_cast<std::size_t>(childIdx)];
    assert((child.flags & 3) == 1);
    topLevel[child.name] = childIdx;
  }

  for (const char *cmdName :
       {"tick",       "time",       "difficulty", "gamerule",      "gamemode",
        "summon",     "weather",    "loot",       "enchant",       "effect",
        "setblock",   "fill",       "clone",      "forceload",     "seed",
        "particle",   "playsound",  "setworldspawn", "defaultgamemode", "help",
        "teleport",   "tp",         "kill",       "damage",        "give",
        "clear",      "experience", "xp",         "tag",           "ride",
        "say",        "list",       "execute"}) {
    assert(topLevel.contains(cmdName));
  }

  const int teleportIdx = topLevel.at("teleport");
  const int tpIdx = topLevel.at("tp");
  assert((nodes[static_cast<std::size_t>(tpIdx)].flags & 8) != 0);
  assert(nodes[static_cast<std::size_t>(tpIdx)].redirect == teleportIdx);

  const int experienceIdx = topLevel.at("experience");
  const int xpIdx = topLevel.at("xp");
  assert((nodes[static_cast<std::size_t>(xpIdx)].flags & 8) != 0);
  assert(nodes[static_cast<std::size_t>(xpIdx)].redirect == experienceIdx);

  const int executeIdx = topLevel.at("execute");
  int executeRunIdx = -1;
  int executeSubRedirectsToExec = 0;
  std::vector<int> stack{executeIdx};
  std::set<int> visited;
  while (!stack.empty()) {
    const int cur = stack.back();
    stack.pop_back();
    if (!visited.insert(cur).second)
      continue;
    const WireNode &wn = nodes[static_cast<std::size_t>(cur)];
    if (cur != executeIdx && (wn.flags & 8) != 0) {
      if (wn.name == "run" && (wn.flags & 3) == 1) {
        executeRunIdx = cur;
        assert(wn.redirect == 0);
      } else {
        assert(wn.redirect == executeIdx);
        ++executeSubRedirectsToExec;
      }
    }
    for (int ch : wn.children)
      stack.push_back(ch);
  }
  assert(executeRunIdx > 0);
  assert(executeSubRedirectsToExec >= 15);
}

int main(int argc, char **argv) {
  scalarAndFraming();
  const auto assets = argc > 1 ? std::filesystem::path(argv[1])
                               : std::filesystem::path("assets/protocol775");
  chunks(assets);
  fluidStateTable(assets);
  itemStackStreamCodec(assets);
  allWireComponentsRoundTrip(assets);
  levelEffectsWireCodecs(assets);
  commandTreeAllArgumentsAndRedirect(assets);
  commandTreeFullVanilla(assets);
  std::cout << "wire tests passed\n";
}
