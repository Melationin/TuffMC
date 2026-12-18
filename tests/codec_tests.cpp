#include "tuff/core/codec.hpp"
#include "tuff/world/block/block_nbt_codec.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/saved_data.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace tuff;

namespace {

// 自定义测试类型：只要特化 `codec::NbtCodec<T>`，领域类型即可接入统一编解码入口。
struct Dummy {
  std::int32_t id = 0;
  std::string name;
  std::vector<double> weights;

  friend bool operator==(const Dummy &, const Dummy &) = default;
};

// 可选编码参数：用于验证 `NbtCodec<T>::encode(value, options)` 的带参重载契约。
struct DummyEncodeOptions {
  bool includeWeights = true;
};

// 未特化 `NbtCodec` 的类型不得建模为 NbtCodable。
struct NotCodable {};

} // namespace

// `codec::NbtCodec<T>` 的显式特化：验证领域类型只依赖 `redstone/core/codec.hpp` 即可接入。
namespace tuff::codec {

template <>
struct NbtCodec<Dummy> {
  static nbt::Tag encode(const Dummy &value) {
    return encode(value, DummyEncodeOptions{});
  }

  static nbt::Tag encode(const Dummy &value, const DummyEncodeOptions &options) {
    nbt::Tag tag = nbt_util::compoundTag();
    nbt_util::putTag(tag, "id", nbt_util::int32Tag(value.id));
    nbt_util::putTag(tag, "name", nbt_util::strTag(value.name));
    if (options.includeWeights) {
      nbt::Tag list = nbt::Tag::makeList(6);
      list.asList().reserve(value.weights.size());
      for (double weight : value.weights)
        list.asList().push_back(nbt_util::doubleTag(weight));
      nbt_util::putTag(tag, "weights", std::move(list));
    }
    return tag;
  }

  static CodecResult<Dummy> decode(const nbt::Tag &tag) {
    if (!tag.isCompound())
      return CodecResult<Dummy>::fail(CodecErrorCode::InvalidType,
                                      "Dummy requires a compound tag");
    Dummy out;
    const auto id = nbt_util::getInt(tag, "id");
    if (!id)
      return CodecResult<Dummy>::fail(CodecErrorCode::Missing, "missing id");
    if (*id < std::numeric_limits<std::int32_t>::min() ||
        *id > std::numeric_limits<std::int32_t>::max())
      return CodecResult<Dummy>::fail(CodecErrorCode::InvalidValue,
                                      "id is out of int32 range");
    out.id = static_cast<std::int32_t>(*id);

    const auto name = nbt_util::getString(tag, "name");
    if (!name)
      return CodecResult<Dummy>::fail(CodecErrorCode::Missing, "missing name");
    out.name = std::string(*name);

    if (const nbt::Tag *weights = nbt_util::getField(tag, "weights")) {
      if (!weights->isList() ||
          (weights->listElementType() != 6 && !weights->asList().empty()))
        return CodecResult<Dummy>::fail(CodecErrorCode::InvalidType,
                                        "weights must be a list of doubles");
      out.weights.reserve(weights->asList().size());
      for (const nbt::Tag &weight : weights->asList()) {
        if (!weight.isDouble())
          return CodecResult<Dummy>::fail(CodecErrorCode::InvalidType,
                                          "weights must be a list of doubles");
        out.weights.push_back(weight.asReal());
      }
    }
    return CodecResult<Dummy>::ok(std::move(out));
  }
};

} // namespace tuff::codec

namespace {

// ---- 1.3 第 1 组：CodecResult 的成功/失败语义 ----

void testCodecResultSuccess() {
  auto result = codec::CodecResult<int>::ok(42);
  assert(result.hasValue());
  assert(static_cast<bool>(result));
  assert(result.error().message.empty());
  assert(result.value() == 42);
  assert(result.code() == codec::CodecErrorCode::Ok);
  assert(result.error().code == codec::CodecErrorCode::Ok);
  static_assert(
      std::same_as<decltype(result.toOptional()), std::optional<int>>);

  // 非 const 左值可通过 `value() &` 原地改写载荷。
  result.value() = 7;
  assert(result.value() == 7);

  const codec::CodecResult<int> &view = result;
  const std::optional<int> copied = view.toOptional();
  assert(copied.has_value());
  assert(*copied == 7);

  // `value() &&` 与 `toOptional() &&` 移动载荷，不做多余拷贝。
  auto text = codec::CodecResult<std::string>::ok(std::string(64, 'x'));
  std::string taken = std::move(text).value();
  assert(taken.size() == 64);
  assert(taken.front() == 'x');

  auto other = codec::CodecResult<std::string>::ok(std::string(8, 'y'));
  std::optional<std::string> moved = std::move(other).toOptional();
  assert(moved.has_value());
  assert(moved->size() == 8);
}

void testCodecResultFailure() {
  auto failure =
      codec::CodecResult<int>::fail(codec::CodecErrorCode::InvalidType, "bad");
  assert(!failure.hasValue());
  assert(!static_cast<bool>(failure));
  assert(failure.code() == codec::CodecErrorCode::InvalidType);
  assert(failure.error().code == codec::CodecErrorCode::InvalidType);
  assert(failure.error().message == "bad");
  assert(!failure.toOptional().has_value());

  // `fail(Ok)` 归一化为 InvalidValue：失败结果不可能伪装成成功。
  auto normalized = codec::CodecResult<int>::fail(codec::CodecErrorCode::Ok);
  assert(!normalized);
  assert(normalized.code() == codec::CodecErrorCode::InvalidValue);
  assert(normalized.error().message.empty());

  // 成功结果不会被 error 污染；默认构造的 CodecError 是 InvalidValue。
  auto success = codec::CodecResult<int>::ok(-1);
  assert(success.code() == codec::CodecErrorCode::Ok);
  assert(success.error().message.empty());
  const codec::CodecError defaultError{};
  assert(defaultError.code == codec::CodecErrorCode::InvalidValue);
  assert(defaultError.message.empty());
}

// ---- 1.3 第 2 组：putTag 维护 compoundOrder ----

void testPutTagMaintainsCompoundOrder() {
  nbt::Tag compound = nbt_util::compoundTag();
  assert(compound.isCompound());
  assert(compound.asCompound().empty());
  assert(compound.asCompound().keys().empty());

  nbt_util::putTag(compound, "first", nbt_util::int32Tag(1));
  nbt_util::putTag(compound, "second", nbt_util::strTag("two"));
  assert(compound.asCompound().size() == 2);
  assert(compound.asCompound().keys().size() == 2);
  assert(compound.asCompound().keys()[0] == "first");
  assert(compound.asCompound().keys()[1] == "second");

  // 覆盖已有键：就地替换值，绝不重复追加顺序项。
  nbt_util::putTag(compound, "first", nbt_util::longTag(99));
  assert(compound.asCompound().keys().size() == 2);
  assert(compound.asCompound().keys()[0] == "first");
  assert(compound.asCompound().keys()[1] == "second");
  assert(compound.asCompound().size() == 2);
  assert(compound.get("first") != nullptr && compound.get("first")->isLong());
  const auto overwritten = nbt_util::getInt(compound, "first");
  assert(overwritten.has_value());
  assert(*overwritten == 99);

  // 反复覆盖同一键同样不增长顺序表。
  for (int i = 0; i < 5; ++i)
    nbt_util::putTag(compound, "second", nbt_util::int32Tag(i));
  assert(compound.asCompound().keys().size() == 2);
  const auto values = nbt_util::getInt(compound, "second");
  assert(values.has_value());
  assert(*values == 4);

  // 顺序表必须覆盖全部键，否则写盘会退化为 map 序（26.1 键序保持契约）。
  assert(compound.asCompound().keys().size() == compound.asCompound().size());
  const nbt::RootTag root{std::string{}, compound};
  const std::vector<std::uint8_t> bytes = nbt::writeRoot(root);
  const nbt::RootTag reparsed = nbt::parseRoot(bytes);
  assert(nbt_util::tagsEqual(reparsed.value, compound));
  assert(reparsed.value.asCompound().keys().size() == 2);
  assert(reparsed.value.asCompound().keys()[0] == "first");
  assert(reparsed.value.asCompound().keys()[1] == "second");
}

// ---- 1.3 第 3 组：tagsEqual 的递归语义比较 ----

void testTagsEqualNestedCompound() {
  nbt::Tag innerA = nbt_util::compoundTag();
  nbt_util::putTag(innerA, "x", nbt_util::int32Tag(1));
  nbt_util::putTag(innerA, "y", nbt_util::strTag("why"));

  nbt::Tag left = nbt_util::compoundTag();
  nbt_util::putTag(left, "inner", innerA);
  nbt_util::putTag(left, "flag", nbt_util::byteTag(1));

  // 右侧刻意用相反插入顺序构造，使键序与左侧不同。
  nbt::Tag innerB = nbt_util::compoundTag();
  nbt_util::putTag(innerB, "y", nbt_util::strTag("why"));
  nbt_util::putTag(innerB, "x", nbt_util::int32Tag(1));
  nbt::Tag right = nbt_util::compoundTag();
  nbt_util::putTag(right, "flag", nbt_util::byteTag(1));
  nbt_util::putTag(right, "inner", innerB);

  assert(left.asCompound().keys()[0] == "inner");
  assert(right.asCompound().keys()[0] == "flag");
  assert(nbt_util::tagsEqual(left, right)); // 忽略键序差异

  assert(nbt_util::tagsEqual(nbt_util::compoundTag(), nbt_util::compoundTag()));

  // 嵌套成员值不同 -> 不相等。
  nbt::Tag changedInner = innerB;
  nbt_util::putTag(changedInner, "x", nbt_util::int32Tag(2));
  nbt::Tag changed = nbt_util::compoundTag();
  nbt_util::putTag(changed, "flag", nbt_util::byteTag(1));
  nbt_util::putTag(changed, "inner", changedInner);
  assert(!nbt_util::tagsEqual(left, changed));

  // 同尺寸但键名不同 -> 不相等。
  nbt::Tag renamed = nbt_util::compoundTag();
  nbt_util::putTag(renamed, "inner", innerB);
  nbt_util::putTag(renamed, "other", nbt_util::byteTag(1));
  assert(!nbt_util::tagsEqual(left, renamed));

  // 字段数量不同 -> 不相等。
  nbt::Tag fewer = nbt_util::compoundTag();
  nbt_util::putTag(fewer, "inner", innerB);
  assert(!nbt_util::tagsEqual(left, fewer));
}

void testTagsEqualLists() {
  nbt::Tag listA = nbt::Tag::makeList(3);
  for (std::int32_t value = 0; value < 3; ++value)
    listA.asList().push_back(nbt_util::int32Tag(value));

  nbt::Tag listB = listA;
  assert(nbt_util::tagsEqual(listA, listB));

  listB.asList()[2] = nbt_util::int32Tag(9);
  assert(!nbt_util::tagsEqual(listA, listB));

  listB = listA;
  listB.asList().push_back(nbt_util::int32Tag(3));
  assert(!nbt_util::tagsEqual(listA, listB));

  // 元素类型是列表签名的一部分，即使元素内容为空也不可变。
  nbt::Tag emptyInts = nbt::Tag::makeList(3);
  nbt::Tag emptyStrings = nbt::Tag::makeList(8);
  assert(!nbt_util::tagsEqual(emptyInts, emptyStrings));

  // 列表内嵌 Compound 时递归比较。
  nbt::Tag nestedList = nbt::Tag::makeList(10);
  nbt::Tag element = nbt_util::compoundTag();
  nbt_util::putTag(element, "k", nbt_util::strTag("v"));
  nestedList.asList().push_back(element);
  nbt::Tag nestedListCopy = nestedList;
  assert(nbt_util::tagsEqual(nestedList, nestedListCopy));
  nestedListCopy.asList()[0] = nbt_util::compoundTag();
  assert(!nbt_util::tagsEqual(nestedList, nestedListCopy));
}

void testTagsEqualNaN() {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const float nanF = std::numeric_limits<float>::quiet_NaN();

  // NaN 视作相等（含不同符号位/载荷的 NaN）。
  assert(nbt_util::tagsEqual(nbt_util::doubleTag(nan), nbt_util::doubleTag(nan)));
  assert(nbt_util::tagsEqual(nbt_util::floatTag(nanF), nbt_util::floatTag(-nanF)));
  assert(!nbt_util::tagsEqual(nbt_util::doubleTag(nan), nbt_util::doubleTag(1.0)));
  assert(!nbt_util::tagsEqual(nbt_util::doubleTag(1.0), nbt_util::doubleTag(nan)));

  // Tag 类型严格区分：float 与 double 即便数值相同也不相等。
  assert(!nbt_util::tagsEqual(nbt_util::floatTag(1.0F), nbt_util::doubleTag(1.0)));
  assert(!nbt_util::tagsEqual(nbt_util::byteTag(1), nbt_util::int32Tag(1)));
  assert(!nbt_util::tagsEqual(nbt_util::int32Tag(1), nbt_util::strTag("1")));

  // 含 NaN 的 Compound 仍按语义相等比较。
  nbt::Tag left = nbt_util::compoundTag();
  nbt_util::putTag(left, "nan", nbt_util::doubleTag(nan));
  nbt::Tag right = nbt_util::compoundTag();
  nbt_util::putTag(right, "nan", nbt_util::doubleTag(-nan));
  assert(nbt_util::tagsEqual(left, right));
}

void testTagsEqualArraysAndUnmodeled() {
  nbt::Tag bytesA = nbt::Tag::makeByteArray({1, 2, 3});
  nbt::Tag bytesB = bytesA;
  assert(nbt_util::tagsEqual(bytesA, bytesB));
  bytesB.asBytes().back() = 4;
  assert(!nbt_util::tagsEqual(bytesA, bytesB));

  nbt::Tag intsA = nbt::Tag::makeIntArray({1, 2});
  nbt::Tag intsB = intsA;
  assert(nbt_util::tagsEqual(intsA, intsB));
  intsB.asInts().push_back(3);
  assert(!nbt_util::tagsEqual(intsA, intsB));

  nbt::Tag longsA = nbt::Tag::makeLongArray({1LL << 33});
  nbt::Tag longsB = longsA;
  assert(nbt_util::tagsEqual(longsA, longsB));
  longsB.asLongs()[0] = 0;
  assert(!nbt_util::tagsEqual(longsA, longsB));

  assert(nbt_util::tagsEqual(nbt_util::strTag("a"), nbt_util::strTag("a")));
  assert(!nbt_util::tagsEqual(nbt_util::strTag("a"), nbt_util::strTag("b")));

  // 契约里的 default 分支：未建模的标签类型（含 type 0）按相等处理。
  assert(nbt_util::tagsEqual(nbt::Tag{}, nbt::Tag{}));
}

// ---- nbt_util 读写访问器契约 ----

void testNbtUtilAccessors() {
  nbt::Tag tag = nbt_util::compoundTag();
  nbt_util::putTag(tag, "byte", nbt_util::byteTag(-3));
  nbt_util::putTag(tag, "short", nbt_util::shortTag(300));
  nbt_util::putTag(tag, "int", nbt_util::int32Tag(70000));
  nbt_util::putTag(tag, "long", nbt_util::longTag(1LL << 40));
  nbt_util::putTag(tag, "float", nbt_util::floatTag(0.5F));
  nbt_util::putTag(tag, "double", nbt_util::doubleTag(1.5));
  nbt_util::putTag(tag, "string", nbt_util::strTag("text"));
  nbt_util::putTag(tag, "flag", nbt_util::byteTag(1));
  nbt_util::putTag(tag, "zero", nbt_util::byteTag(0));

  assert(nbt_util::getField(tag, "short") != nullptr);
  assert(nbt_util::getField(tag, "short")->type() == 2);
  assert(nbt_util::getField(tag, "missing") == nullptr);
  // 非 Compound 标签不参与字段查找。
  assert(nbt_util::getField(nbt_util::strTag("x"), "k") == nullptr);

  const auto byte = nbt_util::getInt(tag, "byte");
  assert(byte.has_value());
  assert(*byte == -3);
  const auto wide = nbt_util::getInt(tag, "long");
  assert(wide.has_value());
  assert(*wide == (1LL << 40));
  // 浮点/字符串/缺失字段都不是整型字段。
  assert(!nbt_util::getInt(tag, "float").has_value());
  assert(!nbt_util::getInt(tag, "string").has_value());
  assert(!nbt_util::getInt(tag, "missing").has_value());

  const auto real = nbt_util::getReal(tag, "double");
  assert(real.has_value());
  assert(*real == 1.5);
  // 整型字段提升为 double。
  const auto promoted = nbt_util::getReal(tag, "int");
  assert(promoted.has_value());
  assert(*promoted == 70000.0);
  assert(!nbt_util::getReal(tag, "string").has_value());
  assert(!nbt_util::getReal(tag, "missing").has_value());

  const auto text = nbt_util::getString(tag, "string");
  assert(text.has_value());
  assert(*text == "text");
  assert(!nbt_util::getString(tag, "int").has_value());

  const auto flag = nbt_util::getBool(tag, "flag");
  assert(flag.has_value());
  assert(*flag);
  // NBT 布尔语义是 `!= 0`：负数同样为真，只有 0 为假。
  const auto negative = nbt_util::getBool(tag, "byte");
  assert(negative.has_value());
  assert(*negative);
  const auto zero = nbt_util::getBool(tag, "zero");
  assert(zero.has_value());
  assert(!*zero);
  assert(!nbt_util::getBool(tag, "missing").has_value());
  assert(!nbt_util::getBool(tag, "string").has_value());
}

// ---- 1.3 第 4 组：NbtCodable 概念与 encodeNbt/decodeNbt 往返 ----

void testNbtCodableContract() {
  static_assert(codec::NbtCodable<Dummy>);
  static_assert(!codec::NbtCodable<NotCodable>);
  static_assert(!codec::NbtCodable<int>);

  const Dummy original{7, "redstone", {0.5, 1.25, -3.0}};
  const nbt::Tag encoded = codec::encodeNbt(original);
  assert(encoded.isCompound());
  assert(encoded.asCompound().keys().size() == 3);
  assert(encoded.asCompound().keys()[0] == "id");
  assert(encoded.asCompound().keys()[1] == "name");
  assert(encoded.asCompound().keys()[2] == "weights");
  assert(encoded.get("id")->type() == 3);
  assert(encoded.get("id")->asNumber() == 7);
  assert(encoded.get("name")->type() == 8);
  assert(encoded.get("name")->asStringView() == "redstone");
  const nbt::Tag *weights = encoded.get("weights");
  assert(weights != nullptr && weights->isList());
  assert(weights->listElementType() == 6);
  assert(weights->asList().size() == 3);
  assert(weights->asList()[0].asReal() == 0.5);

  // 直接往返。
  const auto decoded = codec::decodeNbt<Dummy>(encoded);
  assert(decoded.hasValue());
  assert(decoded.code() == codec::CodecErrorCode::Ok);
  assert(decoded.value() == original);

  // 经二进制 NBT 写盘再解析后仍语义等值，并可再次解码。
  const nbt::RootTag root{std::string{"dummy"}, encoded};
  const std::vector<std::uint8_t> bytes = nbt::writeRoot(root);
  const nbt::RootTag reparsed = nbt::parseRoot(bytes);
  assert(reparsed.name == "dummy");
  assert(nbt_util::tagsEqual(reparsed.value, encoded));
  assert(reparsed.value.asCompound().keys().size() == 3);
  const auto fromBinary = codec::decodeNbt<Dummy>(reparsed.value);
  assert(fromBinary.hasValue());
  assert(fromBinary.value() == original);

  // 带编码选项的重载。
  const nbt::Tag lean = codec::encodeNbt(original, DummyEncodeOptions{false});
  assert(lean.asCompound().size() == 2);
  assert(nbt_util::getField(lean, "weights") == nullptr);
  const auto leanDecoded = codec::decodeNbt<Dummy>(lean);
  assert(leanDecoded.hasValue());
  assert(leanDecoded.value() == (Dummy{7, "redstone", {}}));

  // 失败路径：Tag 类型错误 / 缺字段 / 字段类型错误 / 取值越界。
  const auto wrongRoot = codec::decodeNbt<Dummy>(nbt_util::strTag("nope"));
  assert(!wrongRoot.hasValue());
  assert(wrongRoot.code() == codec::CodecErrorCode::InvalidType);
  assert(!wrongRoot.error().message.empty());

  nbt::Tag missingName = nbt_util::compoundTag();
  nbt_util::putTag(missingName, "id", nbt_util::int32Tag(1));
  const auto missing = codec::decodeNbt<Dummy>(missingName);
  assert(!missing.hasValue());
  assert(missing.code() == codec::CodecErrorCode::Missing);
  assert(missing.error().message == "missing name");

  nbt::Tag badWeights = nbt_util::compoundTag();
  nbt_util::putTag(badWeights, "id", nbt_util::int32Tag(1));
  nbt_util::putTag(badWeights, "name", nbt_util::strTag("x"));
  nbt_util::putTag(badWeights, "weights", nbt_util::strTag("not a list"));
  const auto badWeightsResult = codec::decodeNbt<Dummy>(badWeights);
  assert(!badWeightsResult.hasValue());
  assert(badWeightsResult.code() == codec::CodecErrorCode::InvalidType);

  nbt::Tag outOfRange = nbt_util::compoundTag();
  nbt_util::putTag(outOfRange, "id", nbt_util::longTag(1LL << 40));
  nbt_util::putTag(outOfRange, "name", nbt_util::strTag("x"));
  const auto outOfRangeResult = codec::decodeNbt<Dummy>(outOfRange);
  assert(!outOfRangeResult.hasValue());
  assert(outOfRangeResult.code() == codec::CodecErrorCode::InvalidValue);
}

// ---- 1.3 第 5 组：领域类型 ItemStack / MobEffectInstance 的 NbtCodec 往返 ----

void testItemStackNbtCodec() {
  static_assert(codec::NbtCodable<ItemStack>);
  static_assert(codec::NbtCodable<MobEffectInstance>);

  // 空栈编码为**空** Compound（没有 id / count），因此不再满足 decode 的最低契约：
  // 「空标签」按计划归为 InvalidType，既有 decodeItemStackNbt 也随之返回 nullopt。
  const nbt::Tag emptyTag = codec::encodeNbt(ItemStack{});
  assert(emptyTag.isCompound());
  assert(emptyTag.asCompound().empty());
  const auto emptyDecoded = codec::decodeNbt<ItemStack>(emptyTag);
  assert(!emptyDecoded.hasValue());
  assert(emptyDecoded.code() == codec::CodecErrorCode::InvalidType);
  assert(!decodeItemStackNbt(emptyTag).has_value());

  // 26.1 键名/类型：id(String) + count(Int) + components(Compound)。
  ItemStack plain = itemStack("minecraft:diamond_pickaxe", 1);
  const nbt::Tag plainTag = codec::encodeNbt(plain);
  assert(plainTag.get("id")->type() == 8);
  assert(plainTag.get("id")->asStringView() == "minecraft:diamond_pickaxe");
  assert(plainTag.get("count")->type() == 3);
  assert(plainTag.get("count")->asNumber() == 1);
  assert(nbt_util::getField(plainTag, "components") == nullptr);

  // 旧存档口径：Count(Byte) 键。
  const nbt::Tag legacyTag = codec::encodeNbt(plain, ItemStackNbtOptions{false});
  assert(legacyTag.get("Count")->type() == 1);
  assert(nbt_util::getField(legacyTag, "count") == nullptr);
  const auto legacyDecoded = codec::decodeNbt<ItemStack>(legacyTag);
  assert(legacyDecoded.hasValue());
  assert(legacyDecoded.value() == plain);

  // --- 耐久 + 附魔 + 自定义名往返 ---
  ItemStack pick = withItemCustomName(
      withItemDamage(itemStack("minecraft:diamond_pickaxe", 1), 42), "Miner");
  pick = withItemEnchantment(pick, "minecraft:efficiency", 5);
  pick = withItemEnchantment(pick, "minecraft:unbreaking", 3);
  const nbt::Tag pickTag = codec::encodeNbt(pick);
  const nbt::Tag *pickComp = pickTag.get("components");
  assert(pickComp != nullptr && pickComp->isCompound());
  assert(pickComp->get("minecraft:damage")->type() == 3);
  assert(pickComp->get("minecraft:damage")->asNumber() == 42);
  assert(pickComp->get("minecraft:custom_name")->asStringView() == "Miner");
  const nbt::Tag *enchants = pickComp->get("minecraft:enchantments");
  assert(enchants != nullptr && enchants->isCompound());
  assert(enchants->get("minecraft:efficiency")->asNumber() == 5);
  assert(enchants->get("minecraft:unbreaking")->asNumber() == 3);
  const auto pickDecoded = codec::decodeNbt<ItemStack>(pickTag);
  assert(pickDecoded.hasValue());
  assert(pickDecoded.value() == pick);
  assert(pickDecoded.value().damageValue() == 42);
  assert(pickDecoded.value().enchantmentLevel("minecraft:efficiency") == 5);

  // --- 药水内容（含递归 hidden_effect）往返 ---
  ItemComponentData potionComp;
  PotionContentsData pc;
  pc.potionId = "minecraft:healing";
  pc.customColor = 0x123456;
  pc.customName = "custom_elixir";
  MobEffectInstance hidden(MobEffectId::Speed, 200, 0, true, false, false);
  MobEffectInstance top(MobEffectId::Speed, 100, 1, false, true, true);
  top.hiddenEffect = std::make_unique<MobEffectInstance>(hidden);
  pc.customEffects.push_back(std::move(top));
  potionComp.set<ComponentId::PotionContents>(std::move(pc));
  ItemStack potion =
      withItemComponents(itemStack("minecraft:potion", 1), potionComp);
  const nbt::Tag potionTag = codec::encodeNbt(potion);
  const nbt::Tag *contents =
      potionTag.get("components")->get("minecraft:potion_contents");
  assert(contents != nullptr && contents->isCompound());
  assert(contents->get("potion")->asStringView() == "minecraft:healing");
  assert(contents->get("custom_color")->asNumber() == 0x123456);
  assert(contents->get("custom_name")->asStringView() == "custom_elixir");
  const nbt::Tag *effects = contents->get("custom_effects");
  assert(effects != nullptr && effects->isList() &&
         effects->listElementType() == 10);
  assert(effects->asList().size() == 1);
  assert(effects->asList()[0].get("id")->asStringView() == "minecraft:speed");
  assert(effects->asList()[0].get("amplifier")->type() == 1);
  const auto potionDecoded = codec::decodeNbt<ItemStack>(potionTag);
  assert(potionDecoded.hasValue());
  assert(potionDecoded.value() == potion);
  const auto *decodedPc =
      potionDecoded.value().components->get<ComponentId::PotionContents>();
  assert(decodedPc != nullptr);
  const auto &decodedEffects = decodedPc->customEffects;
  assert(decodedEffects.size() == 1);
  assert(decodedEffects[0].hiddenEffect != nullptr);
  assert(decodedEffects[0].hiddenEffect->duration == 200);
  assert(decodedEffects[0].hiddenEffect->ambient);
  assert(!decodedEffects[0].hiddenEffect->visible);
  assert(!decodedEffects[0].hiddenEffect->showIcon);

  // --- 潜影盒容器（含嵌套物品与其自身组件）往返 ---
  ItemComponentData boxComp;
  auto &boxSlots = boxComp.getOrEmplace<ComponentId::Container>();
  boxSlots.resize(3);
  boxSlots[0] = itemStack("minecraft:diamond", 12);
  boxSlots[2] = withItemCustomName(
      withItemDamage(itemStack("minecraft:iron_sword", 1), 7), "Blade");
  ItemStack shulker =
      withItemComponents(itemStack("minecraft:shulker_box", 1), boxComp);
  const nbt::Tag shulkerTag = codec::encodeNbt(shulker);
  const nbt::Tag *container =
      shulkerTag.get("components")->get("minecraft:container");
  assert(container != nullptr && container->isList() &&
         container->listElementType() == 10);
  // 空槽位（index 1）不写入，只有两个条目。
  assert(container->asList().size() == 2);
  assert(container->asList()[0].get("slot")->asNumber() == 0);
  assert(container->asList()[0].get("item")->get("count")->asNumber() == 12);
  assert(container->asList()[1].get("slot")->asNumber() == 2);
  const auto shulkerDecoded = codec::decodeNbt<ItemStack>(shulkerTag);
  assert(shulkerDecoded.hasValue());
  assert(shulkerDecoded.value() == shulker);
  const auto *slotsPtr =
      shulkerDecoded.value().components->get<ComponentId::Container>();
  assert(slotsPtr != nullptr);
  const auto &slots = *slotsPtr;
  assert(slots.size() == 3);
  assert(slots[0].is("minecraft:diamond") && slots[0].count == 12);
  assert(slots[1].empty());
  assert(slots[2].components->customNamePlain() == "Blade");
  assert(slots[2].components->damageOrZero() == 7);

  // --- 未知组件原样保留并回写（不丢失 26.1 未来组件） ---
  ItemComponentData extra;
  nbt::Tag future = nbt_util::compoundTag();
  nbt_util::putTag(future, "level", nbt_util::int32Tag(9));
  extra.setExtra("minecraft:future_component", future);
  ItemStack withExtra =
      withItemComponents(itemStack("minecraft:stone", 4), extra);
  const auto extraDecoded = codec::decodeNbt<ItemStack>(codec::encodeNbt(withExtra));
  assert(extraDecoded.hasValue());
  assert(extraDecoded.value().components->extraCount() == 1);
  const nbt::Tag reencoded = codec::encodeNbt(extraDecoded.value());
  const nbt::Tag *rewritten =
      reencoded.get("components")->get("minecraft:future_component");
  assert(rewritten != nullptr && rewritten->get("level")->asNumber() == 9);

  // --- 错误语义：非 Compound / 缺 id / 空 id ---
  const auto notCompound = codec::decodeNbt<ItemStack>(nbt_util::strTag("nope"));
  assert(!notCompound.hasValue());
  assert(notCompound.code() == codec::CodecErrorCode::InvalidType);
  const nbt::Tag listRoot = nbt::Tag::makeList(10);
  assert(codec::decodeNbt<ItemStack>(listRoot).code() ==
         codec::CodecErrorCode::InvalidType);

  nbt::Tag noId = nbt_util::compoundTag();
  nbt_util::putTag(noId, "count", nbt_util::int32Tag(1));
  const auto missingId = codec::decodeNbt<ItemStack>(noId);
  assert(!missingId.hasValue());
  assert(missingId.code() == codec::CodecErrorCode::Missing);
  assert(!missingId.error().message.empty());

  nbt::Tag nonStringId = nbt_util::compoundTag();
  nbt_util::putTag(nonStringId, "id", nbt_util::int32Tag(3));
  assert(codec::decodeNbt<ItemStack>(nonStringId).code() ==
         codec::CodecErrorCode::InvalidType);

  nbt::Tag emptyId = nbt_util::compoundTag();
  nbt_util::putTag(emptyId, "id", nbt_util::strTag(""));
  assert(codec::decodeNbt<ItemStack>(emptyId).code() ==
         codec::CodecErrorCode::InvalidValue);

  // 默认 count 缺省为 1。
  nbt::Tag noCount = nbt_util::compoundTag();
  nbt_util::putTag(noCount, "id", nbt_util::strTag("minecraft:stone"));
  const auto noCountDecoded = codec::decodeNbt<ItemStack>(noCount);
  assert(noCountDecoded.hasValue());
  assert(noCountDecoded.value().is("minecraft:stone"));
  assert(noCountDecoded.value().count == 1);

  // --- 兼容入口与 NbtCodec 完全一致 ---
  assert(nbt_util::tagsEqual(encodeItemStackNbt(pick, true),
                             codec::NbtCodec<ItemStack>::encode(pick)));
  assert(nbt_util::tagsEqual(encodeItemStackNbt(plain, false), legacyTag));
  assert(decodeItemStackNbt(pickTag).has_value());
  assert(*decodeItemStackNbt(pickTag) == pick);
  assert(!decodeItemStackNbt(nbt_util::strTag("nope")).has_value());

  // 编码后再写盘、解析，仍语义等值（保持 compoundOrder 与键类型）。
  const nbt::RootTag root{std::string{"stack"}, codec::encodeNbt(shulker)};
  const nbt::RootTag reparsed = nbt::parseRoot(nbt::writeRoot(root));
  assert(nbt_util::tagsEqual(reparsed.value, codec::encodeNbt(shulker)));
  const auto fromBinary = codec::decodeNbt<ItemStack>(reparsed.value);
  assert(fromBinary.hasValue());
  assert(fromBinary.value() == shulker);

  // --- MobEffectInstance 独立编解码 ---
  MobEffectInstance solo(MobEffectId::Regeneration, 600, 2, true, true, false);
  solo.hiddenEffect =
      std::make_unique<MobEffectInstance>(MobEffectId::Regeneration, 300, 1);
  const nbt::Tag soloTag = codec::encodeNbt(solo);
  assert(soloTag.get("id")->asStringView() == "minecraft:regeneration");
  assert(soloTag.get("duration")->type() == 3);
  assert(soloTag.get("duration")->asNumber() == 600);
  assert(soloTag.get("amplifier")->type() == 1);
  assert(soloTag.get("show_icon")->asNumber() == 0);
  const auto soloDecoded = codec::decodeNbt<MobEffectInstance>(soloTag);
  assert(soloDecoded.hasValue());
  assert(soloDecoded.value() == solo);

  // 缺省值：无 amplifier / duration / ambient / show_particles / show_icon。
  nbt::Tag minimalEffect = nbt_util::compoundTag();
  nbt_util::putTag(minimalEffect, "id", nbt_util::strTag("minecraft:speed"));
  const auto minimalDecoded = codec::decodeNbt<MobEffectInstance>(minimalEffect);
  assert(minimalDecoded.hasValue());
  assert(minimalDecoded.value().effect == MobEffectId::Speed);
  assert(minimalDecoded.value().duration == 0);
  assert(minimalDecoded.value().amplifier == 0);
  assert(!minimalDecoded.value().ambient);
  assert(minimalDecoded.value().visible);
  assert(minimalDecoded.value().showIcon);

  // 错误语义：非 Compound / 缺 id / 未知 id / 隐藏效果损坏。
  assert(codec::decodeNbt<MobEffectInstance>(nbt_util::strTag("x")).code() ==
         codec::CodecErrorCode::InvalidType);
  const auto missingEffectId =
      codec::decodeNbt<MobEffectInstance>(nbt_util::compoundTag());
  assert(!missingEffectId.hasValue());
  assert(missingEffectId.code() == codec::CodecErrorCode::Missing);
  nbt::Tag unknownEffect = nbt_util::compoundTag();
  nbt_util::putTag(unknownEffect, "id", nbt_util::strTag("minecraft:no_effect"));
  assert(codec::decodeNbt<MobEffectInstance>(unknownEffect).code() ==
         codec::CodecErrorCode::InvalidValue);
  // 嵌套 hidden_effect 损坏时只丢弃嵌套效果（保持迁移前的解码语义）。
  nbt::Tag brokenHidden = nbt_util::compoundTag();
  nbt_util::putTag(brokenHidden, "id", nbt_util::strTag("minecraft:speed"));
  nbt_util::putTag(brokenHidden, "hidden_effect", nbt_util::strTag("bad"));
  const auto brokenHiddenDecoded = codec::decodeNbt<MobEffectInstance>(brokenHidden);
  assert(brokenHiddenDecoded.hasValue());
  assert(brokenHiddenDecoded.value().effect == MobEffectId::Speed);
  assert(brokenHiddenDecoded.value().hiddenEffect == nullptr);

  // 同一语义也适用于物品组件内的 custom_effects。
  nbt::Tag pot = nbt_util::compoundTag();
  nbt::Tag effList = nbt::Tag::makeList(10);
  effList.asList().push_back(brokenHidden);
  nbt_util::putTag(pot, "custom_effects", std::move(effList));
  nbt::Tag stackTag = nbt_util::compoundTag();
  nbt_util::putTag(stackTag, "id", nbt_util::strTag("minecraft:potion"));
  nbt_util::putTag(stackTag, "count", nbt_util::int32Tag(1));
  nbt::Tag compTag = nbt_util::compoundTag();
  nbt_util::putTag(compTag, "minecraft:potion_contents", std::move(pot));
  nbt_util::putTag(stackTag, "components", std::move(compTag));
  const auto lenientPotion = codec::decodeNbt<ItemStack>(stackTag);
  assert(lenientPotion.hasValue());
  assert(lenientPotion.value().components != nullptr);
  const auto *lpc =
      lenientPotion.value().components->get<ComponentId::PotionContents>();
  assert(lpc != nullptr && lpc->customEffects.size() == 1);
  assert(lpc->customEffects[0].hiddenEffect == nullptr);
}

void testModernItemStackEnvelope() {
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("id", nbt_util::strTag("minecraft:stone"));
  using codec::CodecErrorCode;
  for (int count : {-1, 0, 100}) {
    tag.put("count", nbt::Tag::makeInt(count));
    assert(codec::decodeNbt<ItemStack>(tag).code() == CodecErrorCode::InvalidValue);
  }
  tag.put("count", nbt::Tag::makeInt(99));
  assert(codec::decodeNbt<ItemStack>(tag).value().count == 99);
  tag.put("count", nbt_util::strTag("1"));
  assert(codec::decodeNbt<ItemStack>(tag).code() == CodecErrorCode::InvalidType);
  tag.erase("count");
  tag.put("components", nbt::Tag::makeList());
  assert(codec::decodeNbt<ItemStack>(tag).code() == CodecErrorCode::InvalidType);
  tag.erase("components");
  for (const char *id : {"minecraft:no_such_item", "minecraft:air"}) {
    tag.put("id", nbt_util::strTag(id));
    assert(codec::decodeNbt<ItemStack>(tag).code() == CodecErrorCode::InvalidValue);
  }
  tag.put("tag", nbt::Tag::makeCompound());
  tag.put("Count", nbt_util::byteTag(1));
  assert(codec::decodeNbt<ItemStack>(tag).value().empty());
  tag.put("id", nbt_util::strTag("minecraft:stone"));
  tag.put("Count", nbt_util::byteTag(100));
  assert(codec::decodeNbt<ItemStack>(tag).value().count == 100);
}

void testItemPrototypePatches() {
  const auto decode = [](std::string_view item, nbt::Tag components) {
    auto stack = nbt::Tag::makeCompound();
    stack.put("id", nbt_util::strTag(item));
    stack.put("components", std::move(components));
    return codec::decodeNbt<ItemStack>(stack).value();
  };
  auto defaults = nbt::Tag::makeCompound();
  defaults.put("minecraft:max_stack_size", nbt::Tag::makeInt(64));
  defaults.put("minecraft:rarity", nbt_util::strTag("common"));
  defaults.put("minecraft:repair_cost", nbt::Tag::makeInt(0));
  defaults.put("minecraft:enchantments", nbt::Tag::makeCompound());
  auto name = nbt::Tag::makeCompound();
  name.put("translate", nbt_util::strTag("block.minecraft.cobblestone"));
  defaults.put("minecraft:item_name", std::move(name));
  const auto cobble = itemStack(Items::COBBLESTONE);
  const auto normalized = decode(cobble.id(), std::move(defaults));
  assert(cobble.isSameItemSameComponents(normalized));
  assert(!codec::encodeNbt(normalized).contains("components"));

  // ItemStack exposes its patch publicly, so comparisons and saving must also
  // handle patches attached without passing through the normalizing setter.
  auto raw = cobble;
  auto rawData = std::make_shared<ItemComponentData>();
  rawData->set<ComponentId::MaxStackSize>(64);
  rawData->setExtra(ComponentId::Rarity, nbt_util::strTag("common"));
  raw.components = std::move(rawData);
  assert(raw.isSameItemSameComponents(cobble));
  assert(!codec::encodeNbt(raw).contains("components"));

  auto maceDefaults = nbt::Tag::makeCompound();
  auto tool = nbt::Tag::makeCompound();
  tool.put("rules", nbt::Tag::makeList(10));
  tool.put("default_mining_speed", nbt_util::floatTag(1.0f));
  tool.put("damage_per_block", nbt::Tag::makeInt(2));
  tool.put("can_destroy_blocks_in_creative", nbt_util::byteTag(0));
  maceDefaults.put("minecraft:tool", std::move(tool));
  auto weapon = nbt::Tag::makeCompound();
  weapon.put("item_damage_per_attack", nbt::Tag::makeInt(1));
  maceDefaults.put("minecraft:weapon", std::move(weapon));
  assert(decode("mace", std::move(maceDefaults)) == itemStack(Items::MACE));

  auto zero = nbt::Tag::makeCompound();
  zero.put("minecraft:ominous_bottle_amplifier", nbt::Tag::makeInt(0));
  assert(decode("ominous_bottle", zero) == itemStack(Items::OMINOUS_BOTTLE));
  assert(itemHasComponent(decode("stone", std::move(zero)),
                          "ominous_bottle_amplifier"));

  const std::pair<std::string_view, std::string_view> removals[] = {
      {"white_shulker_box", "container"}, {"oak_shelf", "container"},
      {"bee_nest", "bees"}, {"beehive", "block_state"},
      {"music_disc_13", "jukebox_playable"}, {"tipped_arrow", "potion_duration_scale"},
      {"lingering_potion", "potion_duration_scale"}, {"bundle", "bundle_contents"},
      {"crossbow", "charged_projectiles"}, {"goat_horn", "instrument"},
      {"saddle", "equippable"}, {"milk_bucket", "consumable"},
      {"shield", "blocks_attacks"}, {"mace", "tool"}, {"trident", "weapon"},
      {"diamond_pickaxe", "enchantable"}, {"stick", "enchantments"},
      {"enchanted_book", "stored_enchantments"}, {"diamond", "provides_trim_material"},
  };
  for (const auto &[item, component] : removals) {
    const auto plain = itemStack(item);
    const std::string removed = "!minecraft:" + std::string(component);
    auto patch = nbt::Tag::makeCompound();
    patch.put(removed, nbt::Tag::makeCompound());
    const auto stripped = decode(plain.id(), std::move(patch));
    assert(itemHasComponent(plain, component));
    assert(itemIsComponentRemoved(stripped, component));
    assert(!itemHasComponent(stripped, component));
    assert(!plain.isSameItemSameComponents(stripped));
    const auto tag = codec::encodeNbt(stripped);
    assert(tag.get("components") && tag.get("components")->contains(removed));
  }

  const auto checkEmpty = [&](std::string_view key, nbt::Tag value,
                              std::string_view prototypeItem) {
    auto patch = nbt::Tag::makeCompound();
    patch.put(std::string(key), std::move(value));
    const auto explicitEmpty = decode("stone", patch);
    assert(itemHasComponent(explicitEmpty, key));
    assert(!explicitEmpty.isSameItemSameComponents(itemStack(Items::STONE)));
    const auto encoded = codec::encodeNbt(explicitEmpty);
    assert(encoded.get("components") && encoded.get("components")->contains(key));
    assert(codec::decodeNbt<ItemStack>(encoded).value() == explicitEmpty);
    const auto defaultEmpty = decode(prototypeItem, std::move(patch));
    assert(defaultEmpty.isSameItemSameComponents(itemStack(prototypeItem)));
    assert(!codec::encodeNbt(defaultEmpty).contains("components"));
  };
  checkEmpty("minecraft:potion_contents", nbt::Tag::makeCompound(), "potion");
  checkEmpty("minecraft:stored_enchantments", nbt::Tag::makeCompound(), "enchanted_book");
  checkEmpty("minecraft:bundle_contents", nbt::Tag::makeList(), "bundle");
  checkEmpty("minecraft:charged_projectiles", nbt::Tag::makeList(), "crossbow");
  checkEmpty("minecraft:container", nbt::Tag::makeList(), "shulker_box");

  auto hornPatch = nbt::Tag::makeCompound();
  hornPatch.put("minecraft:instrument", nbt_util::strTag("ponder_goat_horn"));
  assert(decode("goat_horn", hornPatch) == itemStack(Items::GOAT_HORN));
  auto instrument = nbt::Tag::makeCompound();
  instrument.put("sound_event", nbt_util::strTag("minecraft:item.goat_horn.sound.0"));
  instrument.put("range", nbt_util::floatTag(128.0f));
  instrument.put("use_duration", nbt_util::floatTag(7.0f));
  instrument.put("description", nbt_util::strTag("Custom instrument"));
  hornPatch.put("minecraft:instrument", instrument);
  const auto inlineHorn = decode("goat_horn", std::move(hornPatch));
  const auto reencoded = codec::encodeNbt(inlineHorn);
  const auto *components = reencoded.get("components");
  assert(components);
  const auto *encodedInstrument = components->get("minecraft:instrument");
  assert(encodedInstrument && nbt_util::tagsEqual(*encodedInstrument, instrument));
  assert(codec::decodeNbt<ItemStack>(reencoded).value() == inlineHorn);
  // Single-slot sparse patch: setting typed Instrument replaces the prior inline NBT compound.
  ItemComponentData replacedHorn = *inlineHorn.components;
  replacedHorn.set<ComponentId::Instrument>("minecraft:seek_goat_horn");
  const auto normalizedHorn =
      withItemComponents(itemStack(Items::GOAT_HORN), std::move(replacedHorn));
  assert(normalizedHorn.components &&
         normalizedHorn.components->get<ComponentId::Instrument>() &&
         *normalizedHorn.components->get<ComponentId::Instrument>() == "minecraft:seek_goat_horn" &&
         !normalizedHorn.components->getExtra(ComponentId::Instrument));

  const auto rocket = itemStack(Items::FIREWORK_ROCKET);
  assert(withItemFireworks(rocket, FireworksData{1, {}}) == rocket);
  const auto zeroFlight = withItemFireworks(rocket, FireworksData{0, {}});
  assert(zeroFlight != rocket);
  assert(codec::decodeNbt<ItemStack>(codec::encodeNbt(zeroFlight)).value() ==
         zeroFlight);
}

// ---- 1.4 Phase 3：15 个已建模组件的 NBT 描述表整体往返 ----

// 构造含**全部 15 个组件 + 1 个未知 extraComponents** 的物品栈，验证静态描述表
// (`kComponentNbtTable`) 的往返不丢字段，且组件写盘顺序与重构前逐字节一致。
void testAllComponentsNbtRoundTrip() {
  MobEffectInstance hidden(MobEffectId::Speed, 200, 0, true, false, false);
  MobEffectInstance top(MobEffectId::Speed, 100, 1, false, true, true);
  top.hiddenEffect = std::make_unique<MobEffectInstance>(hidden);

  ItemComponentData comp;
  comp.set<ComponentId::MaxStackSize>(16);                       // 1
  comp.set<ComponentId::MaxDamage>(250);                         // 2
  comp.set<ComponentId::Damage>(7);                              // 3
  comp.setUnbreakable(true);                                     // 4
  comp.setCustomName("All Components");                          // 6
  comp.setItemName("All Components Item Name");                  // 9
  comp.set<ComponentId::Enchantments>(
      EnchantmentMap{{"minecraft:efficiency", 5},
                     {"minecraft:unbreaking", 3}});              // 13
  comp.set<ComponentId::RepairCost>(12);                         // 19
  comp.set<ComponentId::StoredEnchantments>(
      EnchantmentMap{{"minecraft:sharpness", 4},
                     {"minecraft:mending", 1}});                 // 42
  comp.set<ComponentId::DyedColor>(0x12345678u);                 // 44
  {
    auto &cp = comp.getOrEmplace<ComponentId::ChargedProjectiles>();
    cp.push_back(itemStack("minecraft:arrow", 64));
    cp.push_back(itemStack("minecraft:spectral_arrow", 1));      // 49
  }
  {
    PotionContentsData pc;
    pc.potionId = "minecraft:healing";                           // 51
    pc.customColor = 0x0A0B0C;
    pc.customName = "all_components_brew";
    pc.customEffects.push_back(top);
    pc.customEffects.push_back(
        MobEffectInstance(MobEffectId::Regeneration, 600, 2, true, true, false));
    comp.set<ComponentId::PotionContents>(std::move(pc));
  }
  // 空槽位不写盘，因此槽位列表以最后一个非空槽位结尾（中间空槽位照常保留）。
  {
    auto &ci = comp.getOrEmplace<ComponentId::Container>();
    ci.resize(3);                                                // 75
    ci[0] = itemStack("minecraft:diamond", 12);
    ci[2] = withItemCustomName(
        withItemDamage(itemStack("minecraft:iron_sword", 1), 7), "Blade");
  }
  {
    auto &bc = comp.getOrEmplace<ComponentId::BundleContents>();
    bc.push_back(itemStack("minecraft:stone", 3));
    bc.push_back(itemStack("minecraft:dirt", 1));
  }
  comp.set<ComponentId::BlockState>(
      BlockStateMap{{"facing", "north"},
                    {"waterlogged", "true"}});                   // 76
  nbt::Tag future = nbt_util::compoundTag();
  nbt_util::putTag(future, "level", nbt_util::int32Tag(9));
  nbt_util::putTag(future, "tags", nbt_util::strTag("abc"));
  comp.setExtra("custom:foo", future);

  const ItemStack original =
      withItemComponents(itemStack("minecraft:diamond_pickaxe", 1), comp);

  // 15 个 26.1 组件键必须全部出现，且不产生重复。
  const nbt::Tag encoded = codec::encodeNbt(original);
  const nbt::Tag *comps = encoded.get("components");
  assert(comps != nullptr && comps->isCompound());
  const std::vector<std::string_view> expectedKeys = {
      "minecraft:max_stack_size",   "minecraft:max_damage",
      "minecraft:damage",           "minecraft:unbreakable",
      "minecraft:custom_name",      "minecraft:item_name",
      "minecraft:repair_cost",      "minecraft:enchantments",
      "minecraft:stored_enchantments", "minecraft:block_state",
      "minecraft:potion_contents",  "minecraft:dyed_color",
      "minecraft:container",        "minecraft:bundle_contents",
      "minecraft:charged_projectiles"};
  assert(expectedKeys.size() == 15);
  for (std::string_view key : expectedKeys)
    assert(comps->contains(key));
  // 未知组件必须原样回写。
  assert(comps->contains("custom:foo"));
  assert(comps->get("custom:foo")->get("level")->asNumber() == 9);
  // 组件写盘顺序 = 描述表物理顺序（与重构前逐字节一致），未知组件追加在末尾。
  const std::vector<std::string> expectedOrder = [&] {
    std::vector<std::string> order;
    order.reserve(16);
    for (std::string_view key : expectedKeys)
      order.emplace_back(key);
    order.emplace_back("custom:foo");
    return order;
  }();
  assert(comps->asCompound().keys() == expectedOrder);

  // NBT 往返：语义相等 + 每个字段逐一核对。
  const auto decoded = codec::decodeNbt<ItemStack>(encoded);
  assert(decoded.hasValue());
  const ItemStack &back = decoded.value();
  assert(back == original);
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
  const auto &cp = *d.get<ComponentId::ChargedProjectiles>();
  assert(cp.size() == 2);
  assert(cp[0].is("minecraft:arrow") && cp[0].count == 64);
  assert(cp[1].is("minecraft:spectral_arrow"));
  const auto &dpc = *d.get<ComponentId::PotionContents>();
  assert(dpc.potionId == "minecraft:healing");
  assert(dpc.customColor == 0x0A0B0C);
  assert(dpc.customName == "all_components_brew");
  assert(dpc.customEffects.size() == 2);
  assert(dpc.customEffects[0].hiddenEffect != nullptr);
  assert(dpc.customEffects[0].hiddenEffect->duration == 200);
  const auto &ci = *d.get<ComponentId::Container>();
  assert(ci.size() == 3);
  assert(ci[0].is("minecraft:diamond"));
  assert(ci[1].empty());
  assert(ci[2].components->customNamePlain() == "Blade");
  assert(ci[2].components->damageOrZero() == 7);
  const auto &bc = *d.get<ComponentId::BundleContents>();
  assert(bc.size() == 2);
  assert(bc[0].is("minecraft:stone") && bc[0].count == 3);
  assert(*d.get<ComponentId::BlockState>() == *comp.get<ComponentId::BlockState>());
  assert(d.extraCount() == 1);
  assert(d.getExtra("custom:foo")->get("level")->asNumber() == 9);

  // 二进制写盘再解析，仍然逐字节一致（键序与 Tag 类型都被保留）。
  const nbt::RootTag root{std::string{"stack"}, encoded};
  const nbt::RootTag reparsed = nbt::parseRoot(nbt::writeRoot(root));
  assert(reparsed.value.get("components")->asCompound().keys() ==
         comps->asCompound().keys());
  assert(nbt_util::tagsEqual(reparsed.value, encoded));
}

// 未建模组件与「Tag 类型与该组件不匹配」的组件都必须原样落到 extraComponents，
// 保持重构前「类型不符则走 else 分支」的宽容行为。
void testComponentNbtTypeMismatchFallsBackToExtra() {
  nbt::Tag comps = nbt_util::compoundTag();
  nbt_util::putTag(comps, "minecraft:custom_name", nbt_util::int32Tag(1));
  nbt_util::putTag(comps, "minecraft:enchantments", nbt_util::strTag("nope"));
  nbt::Tag stackTag = nbt_util::compoundTag();
  nbt_util::putTag(stackTag, "id", nbt_util::strTag("minecraft:stone"));
  nbt_util::putTag(stackTag, "count", nbt_util::int32Tag(1));
  nbt_util::putTag(stackTag, "components", std::move(comps));

  const auto decoded = codec::decodeNbt<ItemStack>(stackTag);
  assert(decoded.hasValue());
  const ItemComponentData &d = *decoded.value().components;
  assert(!d.customNamePlain().has_value());
  assert(!d.get<ComponentId::Enchantments>());
  assert(d.getExtra("minecraft:custom_name") &&
         d.getExtra("minecraft:custom_name")->type() == 3);
  assert(d.getExtra("minecraft:enchantments") &&
         d.getExtra("minecraft:enchantments")->type() == 8);

  // unbreakable 在迁移前不校验类型，任何 Tag 都置位（保持现状，不引入行为变化）。
  nbt::Tag comps2 = nbt_util::compoundTag();
  nbt_util::putTag(comps2, "minecraft:unbreakable", nbt_util::strTag("anything"));
  nbt::Tag stackTag2 = nbt_util::compoundTag();
  nbt_util::putTag(stackTag2, "id", nbt_util::strTag("minecraft:stone"));
  nbt_util::putTag(stackTag2, "count", nbt_util::int32Tag(1));
  nbt_util::putTag(stackTag2, "components", std::move(comps2));
  const auto decoded2 = codec::decodeNbt<ItemStack>(stackTag2);
  assert(decoded2.hasValue());
  assert(decoded2.value().components->isUnbreakable());
  assert(!decoded2.value().components->hasAnyExtra());
}

// 旧存档的 `enchantments:{levels:{...}}` 嵌套写法必须继续被识别。
void testLegacyNestedEnchantmentLevels() {
  nbt::Tag levels = nbt_util::compoundTag();
  nbt_util::putTag(levels, "efficiency", nbt_util::int32Tag(4));
  nbt_util::putTag(levels, "unbreaking", nbt_util::shortTag(2));
  nbt::Tag ench = nbt_util::compoundTag();
  nbt_util::putTag(ench, "levels", levels);
  nbt::Tag comps = nbt_util::compoundTag();
  nbt_util::putTag(comps, "minecraft:enchantments", ench);

  nbt::Tag stackTag = nbt_util::compoundTag();
  nbt_util::putTag(stackTag, "id", nbt_util::strTag("minecraft:stone"));
  nbt_util::putTag(stackTag, "count", nbt_util::int32Tag(1));
  nbt_util::putTag(stackTag, "components", std::move(comps));

  const auto decoded = codec::decodeNbt<ItemStack>(stackTag);
  assert(decoded.hasValue());
  const ItemComponentData &d = *decoded.value().components;
  const auto *enchMap = d.get<ComponentId::Enchantments>();
  assert(enchMap && enchMap->size() == 2);
  assert(enchMap->at("minecraft:efficiency") == 4);
  assert(enchMap->at("minecraft:unbreaking") == 2);
  assert(!d.hasAnyExtra());
}

// 各解码宽容分支：clamp、max(0,..)、`{rgb}` 复合色、纯字符串药水、
// 坏效果/越界槽位/坏物品的「跳过而非整体失败」。
void testComponentNbtLenientDecode() {
  auto decodeWith = [](nbt::Tag comps) {
    nbt::Tag stackTag = nbt_util::compoundTag();
    nbt_util::putTag(stackTag, "id", nbt_util::strTag("minecraft:stone"));
    nbt_util::putTag(stackTag, "count", nbt_util::int32Tag(1));
    nbt_util::putTag(stackTag, "components", std::move(comps));
    return codec::decodeNbt<ItemStack>(stackTag);
  };

  { // max_stack_size 夹到 [1, 99]
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "minecraft:max_stack_size", nbt_util::int32Tag(500));
    const auto r = decodeWith(std::move(c));
    assert(r.hasValue() && r.value().components->get<ComponentId::MaxStackSize>() &&
           *r.value().components->get<ComponentId::MaxStackSize>() == 99);
  }
  { // max_damage / damage 取非负
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "minecraft:max_damage", nbt_util::int32Tag(-9));
    nbt_util::putTag(c, "minecraft:damage", nbt_util::int32Tag(-3));
    const auto r = decodeWith(std::move(c));
    assert(r.hasValue() && r.value().components->get<ComponentId::MaxDamage>() &&
           *r.value().components->get<ComponentId::MaxDamage>() == 0);
    assert(r.value().components->damageOrZero() == 0);
  }
  { // dyed_color 复合 {rgb:Int}
    nbt::Tag rgb = nbt_util::compoundTag();
    nbt_util::putTag(rgb, "rgb", nbt_util::int32Tag(0x00FF00));
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "minecraft:dyed_color", std::move(rgb));
    const auto r = decodeWith(std::move(c));
    assert(r.hasValue() && r.value().components->get<ComponentId::DyedColor>() &&
           *r.value().components->get<ComponentId::DyedColor>() == 0x00FF00u);
  }
  { // dyed_color 整数
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "minecraft:dyed_color", nbt_util::int32Tag(0x0000FF));
    const auto r = decodeWith(std::move(c));
    assert(r.hasValue() && r.value().components->get<ComponentId::DyedColor>() &&
           *r.value().components->get<ComponentId::DyedColor>() == 0x0000FFu);
  }
  { // potion_contents 纯字符串老格式
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "minecraft:potion_contents",
                     nbt_util::strTag("minecraft:healing"));
    const auto r = decodeWith(std::move(c));
    assert(r.hasValue());
    assert(r.value().components->get<ComponentId::PotionContents>() &&
           r.value().components->get<ComponentId::PotionContents>()->potionId == "minecraft:healing");
  }
  { // custom_effects 中坏条目跳过，好条目保留
    nbt::Tag good = nbt_util::compoundTag();
    nbt_util::putTag(good, "id", nbt_util::strTag("minecraft:speed"));
    nbt_util::putTag(good, "duration", nbt_util::int32Tag(50));
    nbt::Tag broken = nbt_util::compoundTag();
    nbt_util::putTag(broken, "id", nbt_util::strTag("minecraft:no_such_effect"));
    nbt::Tag effects = nbt::Tag::makeList(10);
    effects.asList().push_back(good);
    effects.asList().push_back(broken);
    nbt::Tag pot = nbt_util::compoundTag();
    nbt_util::putTag(pot, "custom_effects", std::move(effects));
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "minecraft:potion_contents", std::move(pot));
    const auto r = decodeWith(std::move(c));
    assert(r.hasValue());
    const auto *pc = r.value().components->get<ComponentId::PotionContents>();
    assert(pc && pc->customEffects.size() == 1);
    assert(pc->customEffects[0].duration == 50);
  }
  { // container 越界槽位（>255 / <0）与坏物品条目都要跳过
    nbt::Tag list = nbt::Tag::makeList(10);
    for (int slot : {0, 300, -1, 2}) {
      nbt::Tag entry = nbt_util::compoundTag();
      nbt_util::putTag(entry, "slot", nbt_util::int32Tag(slot));
      nbt::Tag item = nbt_util::compoundTag();
      nbt_util::putTag(item, "id", nbt_util::strTag("minecraft:apple"));
      nbt_util::putTag(item, "count", nbt_util::int32Tag(1));
      nbt_util::putTag(entry, "item", std::move(item));
      list.asList().push_back(std::move(entry));
    }
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "minecraft:container", std::move(list));
    const auto r = decodeWith(std::move(c));
    assert(r.hasValue());
    const auto &slots = *r.value().components->get<ComponentId::Container>();
    assert(slots.size() == 3);
    assert(slots[0].is("minecraft:apple"));
    assert(slots[1].empty());
    assert(slots[2].is("minecraft:apple"));
  }
  { // bundle_contents / charged_projectiles：26.1 ItemStackTemplate 遇到未知物品 ID 必须解码失败
    // （不再静默保留空条目，对齐 BundleContents.CODEC / ChargedProjectiles.CODEC）。
    nbt::Tag badList = nbt::Tag::makeList(10);
    nbt::Tag bad = nbt_util::compoundTag();
    nbt_util::putTag(bad, "id", nbt_util::strTag("minecraft:no_such_item"));
    nbt_util::putTag(bad, "count", nbt_util::int32Tag(1));
    badList.asList().push_back(std::move(bad));
    nbt::Tag good = nbt_util::compoundTag();
    nbt_util::putTag(good, "id", nbt_util::strTag("minecraft:apple"));
    nbt_util::putTag(good, "count", nbt_util::int32Tag(2));
    badList.asList().push_back(good);
    {
      nbt::Tag c = nbt_util::compoundTag();
      nbt_util::putTag(c, "minecraft:bundle_contents", badList);
      assert(!decodeWith(std::move(c)).hasValue());
    }
    {
      nbt::Tag c = nbt_util::compoundTag();
      nbt_util::putTag(c, "minecraft:charged_projectiles", std::move(badList));
      assert(!decodeWith(std::move(c)).hasValue());
    }
    nbt::Tag validList = nbt::Tag::makeList(10);
    validList.asList().push_back(std::move(good));
    nbt::Tag c = nbt_util::compoundTag();
    nbt_util::putTag(c, "minecraft:bundle_contents", validList);
    nbt_util::putTag(c, "minecraft:charged_projectiles", std::move(validList));
    const auto r = decodeWith(std::move(c));
    assert(r.hasValue());
    const auto &bundle = *r.value().components->get<ComponentId::BundleContents>();
    assert(bundle.size() == 1);
    assert(bundle[0].is("minecraft:apple") && bundle[0].count == 2);
    const auto &proj = *r.value().components->get<ComponentId::ChargedProjectiles>();
    assert(proj.size() == 1);
    assert(proj[0].is("minecraft:apple") && proj[0].count == 2);
  }
}


// ---- 第 4 组：Phase 5.3 —— NbtCodec<MerchantOffer> 往返与非法输入 ----

// `MerchantOffer::save` / `load` 的签名与语义保持不变，`NbtCodec<MerchantOffer>`
// 只是它们的薄包装：编码结果必须与 `save()` 完全等值，解码必须与 `load()` 同源。
void testMerchantOfferNbtCodec() {
  static_assert(codec::NbtCodable<MerchantOffer>);

  MerchantOffer offer;
  offer.baseCostA = itemStack("minecraft:emerald", 3);
  offer.costB = itemStack("minecraft:book", 1);
  offer.result = itemStack("minecraft:enchanted_book", 1);
  offer.uses = 2;
  offer.maxUses = 16;
  offer.rewardExp = false;
  offer.specialPriceDiff = -3;
  offer.demand = 7;
  offer.priceMultiplier = 0.125f;
  offer.xp = 5;

  // --- 26.1 键名 / Tag 类型 / 写出顺序 ---
  const nbt::Tag encoded = codec::encodeNbt(offer);
  assert(encoded.isCompound());
  const std::vector<std::string> expectedOrder = {
      "buy",    "buyB",        "sell",  "uses",   "maxUses",
      "rewardExp", "specialPrice", "demand", "priceMultiplier", "xp"};
  assert(encoded.asCompound().keys() == expectedOrder);
  assert(encoded.get("buy")->type() == 10);
  assert(encoded.get("buyB")->type() == 10);
  assert(encoded.get("sell")->type() == 10);
  assert(encoded.get("uses")->type() == 3);
  assert(encoded.get("uses")->asNumber() == 2);
  assert(encoded.get("maxUses")->type() == 3);
  assert(encoded.get("maxUses")->asNumber() == 16);
  assert(encoded.get("rewardExp")->type() == 1);
  assert(encoded.get("rewardExp")->asNumber() == 0);
  assert(encoded.get("specialPrice")->type() == 3);
  assert(encoded.get("specialPrice")->asNumber() == -3);
  assert(encoded.get("demand")->type() == 3);
  assert(encoded.get("demand")->asNumber() == 7);
  assert(encoded.get("priceMultiplier")->type() == 5);
  assert(encoded.get("priceMultiplier")->asReal() == 0.125);
  assert(encoded.get("xp")->type() == 3);
  assert(encoded.get("xp")->asNumber() == 5);

  // 薄转发：编码结果与 `MerchantOffer::save()` 语义完全一致。
  assert(nbt_util::tagsEqual(encoded, offer.save()));

  // --- 往返 ---
  const auto decoded = codec::decodeNbt<MerchantOffer>(encoded);
  assert(decoded.hasValue());
  assert(decoded.code() == codec::CodecErrorCode::Ok);
  const MerchantOffer &back = decoded.value();
  assert(back.baseCostA == offer.baseCostA);
  assert(back.costB == offer.costB);
  assert(back.result == offer.result);
  assert(back.uses == 2);
  assert(back.maxUses == 16);
  assert(!back.rewardExp);
  assert(back.specialPriceDiff == -3);
  assert(back.demand == 7);
  assert(back.priceMultiplier == 0.125f);
  assert(back.xp == 5);
  // 解码结果与 `MerchantOffer::load()` 同源（逐字段等价）。
  const auto viaLegacy = MerchantOffer::load(encoded);
  assert(viaLegacy.has_value());
  assert(viaLegacy->uses == back.uses && viaLegacy->maxUses == back.maxUses &&
         viaLegacy->rewardExp == back.rewardExp &&
         viaLegacy->specialPriceDiff == back.specialPriceDiff &&
         viaLegacy->demand == back.demand &&
         viaLegacy->priceMultiplier == back.priceMultiplier &&
         viaLegacy->xp == back.xp);

  // --- 可选字段缺省的既定语义（由 `MerchantOffer::load` 决定，编码器不参与）---
  nbt::Tag minimal = nbt_util::compoundTag();
  nbt_util::putTag(minimal, "buy", encodeItemStackNbt(offer.baseCostA, true));
  nbt_util::putTag(minimal, "sell", encodeItemStackNbt(offer.result, true));
  const auto minimalDecoded = codec::decodeNbt<MerchantOffer>(minimal);
  assert(minimalDecoded.hasValue());
  assert(minimalDecoded.value().costB.empty());
  assert(minimalDecoded.value().uses == 0);
  assert(minimalDecoded.value().maxUses == 4); // 缺省 maxUses 的既有默认值
  assert(minimalDecoded.value().rewardExp);    // 缺省 rewardExp 为 true
  assert(minimalDecoded.value().specialPriceDiff == 0);
  assert(minimalDecoded.value().demand == 0);
  assert(minimalDecoded.value().priceMultiplier == 0.0f);
  assert(minimalDecoded.value().xp == 1);

  // 没有 costB 时编码不得凭空写出 `buyB`。
  MerchantOffer noB;
  noB.baseCostA = itemStack("minecraft:emerald", 1);
  noB.result = itemStack("minecraft:stone", 2);
  const nbt::Tag noBTag = codec::encodeNbt(noB);
  assert(nbt_util::getField(noBTag, "buyB") == nullptr);
  assert(noBTag.asCompound().keys().size() == 9);
  const auto noBDecoded = codec::decodeNbt<MerchantOffer>(noBTag);
  assert(noBDecoded.hasValue());
  assert(noBDecoded.value().costB.empty());
  assert(noBDecoded.value().baseCostA.is("minecraft:emerald") &&
         noBDecoded.value().baseCostA.count == 1);

  // --- 非法输入：`MerchantOffer::load` 返回 nullopt 一律映射为 InvalidValue ---
  // 非 Compound。
  assert(codec::decodeNbt<MerchantOffer>(nbt_util::strTag("nope")).code() ==
         codec::CodecErrorCode::InvalidValue);
  // 空 Compound（缺 buy/sell）。
  assert(codec::decodeNbt<MerchantOffer>(nbt_util::compoundTag()).code() ==
         codec::CodecErrorCode::InvalidValue);
  // 缺 sell。
  nbt::Tag missingSell = nbt_util::compoundTag();
  nbt_util::putTag(missingSell, "buy", encodeItemStackNbt(offer.baseCostA, true));
  assert(codec::decodeNbt<MerchantOffer>(missingSell).code() ==
         codec::CodecErrorCode::InvalidValue);
  // buy 不是可解码的物品栈。
  nbt::Tag badBuy = nbt_util::compoundTag();
  nbt_util::putTag(badBuy, "buy", nbt_util::strTag("not an item"));
  nbt_util::putTag(badBuy, "sell", encodeItemStackNbt(offer.result, true));
  assert(codec::decodeNbt<MerchantOffer>(badBuy).code() ==
         codec::CodecErrorCode::InvalidValue);
  // 相同输入在旧入口下同样是 nullopt，说明两者判据一致。
  assert(!MerchantOffer::load(badBuy).has_value());

  // --- 二进制 NBT 写盘再解析后仍可解码 ---
  const nbt::RootTag root{std::string{"offer"}, encoded};
  const nbt::RootTag reparsed = nbt::parseRoot(nbt::writeRoot(root));
  assert(nbt_util::tagsEqual(reparsed.value, encoded));
  const auto fromBinary = codec::decodeNbt<MerchantOffer>(reparsed.value);
  assert(fromBinary.hasValue());
  assert(fromBinary.value().baseCostA == offer.baseCostA);
  assert(fromBinary.value().priceMultiplier == 0.125f);
}

// ---- 第 4 组：Phase 5.3 —— NbtCodec<BlockState> 往返与非法输入 ----

void testBlockStateNbtCodec() {
  static_assert(codec::NbtCodable<BlockState>);

  // --- 带属性的方块状态：{Name, Properties} 逐字段核对 ---
  const BlockState stairs("minecraft:oak_stairs",
                          {{"facing", "east"},
                           {"half", "top"},
                           {"shape", "straight"},
                           {"waterlogged", "true"}});
  const nbt::Tag stairsTag = codec::encodeNbt(stairs);
  assert(stairsTag.isCompound());
  assert(stairsTag.asCompound().keys() ==
         (std::vector<std::string>{"Name", "Properties"}));
  assert(stairsTag.get("Name")->type() == 8);
  assert(stairsTag.get("Name")->asStringView() == "minecraft:oak_stairs");
  const nbt::Tag *props = stairsTag.get("Properties");
  assert(props != nullptr && props->isCompound());
  // 属性一律写成 String，且顺序为 std::map 的键序（与迁移前实现一致）。
  assert(props->asCompound().keys() ==
         (std::vector<std::string>{"facing", "half", "shape", "waterlogged"}));
  assert(props->get("facing")->type() == 8 &&
         props->get("facing")->asStringView() == "east");
  assert(props->get("half")->type() == 8 &&
         props->get("half")->asStringView() == "top");
  assert(props->get("shape")->type() == 8 &&
         props->get("shape")->asStringView() == "straight");
  assert(props->get("waterlogged")->type() == 8 &&
         props->get("waterlogged")->asStringView() == "true");

  // --- 往返：状态身份（注册表 id）原样恢复 ---
  const auto stairsDecoded = codec::decodeNbt<BlockState>(stairsTag);
  assert(stairsDecoded.hasValue());
  assert(stairsDecoded.code() == codec::CodecErrorCode::Ok);
  assert(stairsDecoded.value() == stairs);
  assert(stairsDecoded.value().id() == stairs.id());
  assert(nbt_util::tagsEqual(codec::encodeNbt(stairsDecoded.value()), stairsTag));

  // --- 无属性方块：只写 Name，不写空的 Properties ---
  const BlockState stone("minecraft:stone");
  const nbt::Tag stoneTag = codec::encodeNbt(stone);
  assert(stoneTag.asCompound().size() == 1);
  assert(stoneTag.asCompound().keys() == (std::vector<std::string>{"Name"}));
  assert(nbt_util::getField(stoneTag, "Properties") == nullptr);
  const auto stoneDecoded = codec::decodeNbt<BlockState>(stoneTag);
  assert(stoneDecoded.hasValue());
  assert(stoneDecoded.value() == stone);
  assert(!stoneDecoded.value().isAir());

  // --- 空气规范化：`minecraft:air` 且无 Properties ---
  const nbt::Tag airTag = codec::encodeNbt(BlockState{});
  assert(airTag.asCompound().size() == 1);
  assert(airTag.get("Name")->asStringView() == "minecraft:air");
  const auto airDecoded = codec::decodeNbt<BlockState>(airTag);
  assert(airDecoded.hasValue());
  assert(airDecoded.value().isAir());
  // cave_air / void_air 保留真实方块名（对齐 NbtUtils.writeBlockState，S3A-R-P0-3）。
  const nbt::Tag caveAirTag =
      codec::encodeNbt(BlockState("minecraft:cave_air"));
  assert(caveAirTag.get("Name")->asStringView() == "minecraft:cave_air");
  const auto caveAirDecoded = codec::decodeNbt<BlockState>(caveAirTag);
  assert(caveAirDecoded.hasValue());
  assert(caveAirDecoded.value().is(Blocks::CAVE_AIR));

  // --- 缺省属性取 StateDefinition 默认值（与迁移前解码一致）---
  nbt::Tag partial = nbt_util::compoundTag();
  nbt_util::putTag(partial, "Name", nbt_util::strTag("minecraft:oak_stairs"));
  nbt::Tag partialProps = nbt_util::compoundTag();
  nbt_util::putTag(partialProps, "facing", nbt_util::strTag("east"));
  nbt_util::putTag(partial, "Properties", std::move(partialProps));
  const auto partialDecoded = codec::decodeNbt<BlockState>(partial);
  assert(partialDecoded.hasValue());
  const BlockState &partialState = partialDecoded.value();
  assert(partialState.get("facing") == "east");
  assert(partialState.get("half") == "bottom");
  assert(partialState.get("shape") == "straight");
  assert(partialState.get("waterlogged") == "false");
  // 重新编码会把缺省属性补齐（properties() 返回完整属性表）。
  const nbt::Tag partialReencoded = codec::encodeNbt(partialState);
  assert(partialReencoded.get("Properties")->asCompound().size() == 4);

  // --- 非法输入 ---
  // 非 Compound。
  assert(codec::decodeNbt<BlockState>(nbt_util::strTag("stone")).code() ==
         codec::CodecErrorCode::InvalidType);
  // 缺 Name。
  assert(codec::decodeNbt<BlockState>(nbt_util::compoundTag()).code() ==
         codec::CodecErrorCode::Missing);
  // Name 类型错误。
  nbt::Tag badNameType = nbt_util::compoundTag();
  nbt_util::putTag(badNameType, "Name", nbt_util::int32Tag(1));
  assert(codec::decodeNbt<BlockState>(badNameType).code() ==
         codec::CodecErrorCode::InvalidType);
  // 空 Name。
  nbt::Tag emptyName = nbt_util::compoundTag();
  nbt_util::putTag(emptyName, "Name", nbt_util::strTag(""));
  assert(codec::decodeNbt<BlockState>(emptyName).code() ==
         codec::CodecErrorCode::InvalidValue);
  // 未注册的方块名。
  nbt::Tag unknownBlock = nbt_util::compoundTag();
  nbt_util::putTag(unknownBlock, "Name",
                   nbt_util::strTag("minecraft:not_a_real_block"));
  assert(codec::decodeNbt<BlockState>(unknownBlock).code() ==
         codec::CodecErrorCode::InvalidValue);
  // Properties 不是 Compound。
  nbt::Tag badPropsType = nbt_util::compoundTag();
  nbt_util::putTag(badPropsType, "Name",
                   nbt_util::strTag("minecraft:oak_stairs"));
  nbt_util::putTag(badPropsType, "Properties", nbt_util::strTag("east"));
  assert(codec::decodeNbt<BlockState>(badPropsType).code() ==
         codec::CodecErrorCode::InvalidType);
  // 属性值不是 String：宽松跳过该项并保留其他合法属性（对齐 NbtUtils.readBlockState，S3A-R-P0-4）。
  nbt::Tag badPropValue = nbt_util::compoundTag();
  nbt_util::putTag(badPropValue, "Name",
                   nbt_util::strTag("minecraft:oak_stairs"));
  nbt::Tag badPropValueProps = nbt_util::compoundTag();
  nbt_util::putTag(badPropValueProps, "facing", nbt_util::int32Tag(0));
  nbt_util::putTag(badPropValueProps, "half", nbt_util::strTag("top"));
  nbt_util::putTag(badPropValue, "Properties", std::move(badPropValueProps));
  const auto badPropValueDecoded = codec::decodeNbt<BlockState>(badPropValue);
  assert(badPropValueDecoded.hasValue());
  assert(badPropValueDecoded.value().get("facing") == "north");
  assert(badPropValueDecoded.value().get("half") == "top");
  // 属性名不属于该方块的 StateDefinition：宽松忽略未知属性。
  nbt::Tag unknownProp = nbt_util::compoundTag();
  nbt_util::putTag(unknownProp, "Name", nbt_util::strTag("minecraft:stone"));
  nbt::Tag unknownPropProps = nbt_util::compoundTag();
  nbt_util::putTag(unknownPropProps, "facing", nbt_util::strTag("east"));
  nbt_util::putTag(unknownProp, "Properties", std::move(unknownPropProps));
  const auto unknownPropDecoded = codec::decodeNbt<BlockState>(unknownProp);
  assert(unknownPropDecoded.hasValue());
  assert(unknownPropDecoded.value().is(Blocks::STONE));
  // 属性值不属于该方块的 StateDefinition：宽松跳过非法枚举值并保留其他合法属性。
  nbt::Tag badPropEnum = nbt_util::compoundTag();
  nbt_util::putTag(badPropEnum, "Name",
                   nbt_util::strTag("minecraft:oak_stairs"));
  nbt::Tag badPropEnumProps = nbt_util::compoundTag();
  nbt_util::putTag(badPropEnumProps, "facing", nbt_util::strTag("up"));
  nbt_util::putTag(badPropEnumProps, "waterlogged", nbt_util::strTag("true"));
  nbt_util::putTag(badPropEnum, "Properties", std::move(badPropEnumProps));
  const auto badPropEnumDecoded = codec::decodeNbt<BlockState>(badPropEnum);
  assert(badPropEnumDecoded.hasValue());
  assert(badPropEnumDecoded.value().get("facing") == "north");
  assert(badPropEnumDecoded.value().get("waterlogged") == "true");

  // --- 二进制 NBT 写盘再解析后仍可解码 ---
  const nbt::RootTag root{std::string{"block_state"}, stairsTag};
  const nbt::RootTag reparsed = nbt::parseRoot(nbt::writeRoot(root));
  assert(nbt_util::tagsEqual(reparsed.value, stairsTag));
  const auto fromBinary = codec::decodeNbt<BlockState>(reparsed.value);
  assert(fromBinary.hasValue());
  assert(fromBinary.value() == stairs);
}

// ---- 第 3 组：SavedData 统一持久化契约（Phase 4.3）----

// 最小 SavedData 实现：document 里的 data.counter 是唯一已建模字段，
// 其余顶层与嵌套字段都属于“未知扩展字段”，必须在回写时原样保留。
class TestSavedData : public SavedData {
public:
  TestSavedData() : SavedData(emptyDocument()) {}

  std::int32_t counter = 0;

  // 基类保留的原始根文档（用于断言未知字段/键序无损）。
  const nbt::RootTag &document() const noexcept { return document_; }

  void loadFromDocument(const nbt::RootTag &root) override {
    const nbt::Tag *data = root.value.get("data");
    if (!data || !data->isCompound())
      throw nbt::Error("missing or invalid data");
    const nbt::Tag *counterTag = data->get("counter");
    if (!counterTag || !counterTag->isInt())
      throw nbt::Error("missing or invalid counter");
    counter = static_cast<std::int32_t>(counterTag->asNumber());
  }

  void saveToDocument(nbt::RootTag &document) const override {
    nbt::Tag *data = document.value.get("data");
    if (!data || !data->isCompound())
      throw nbt::Error("missing or invalid data");
    nbt_util::putTag(*data, "counter", nbt_util::int32Tag(counter));
  }

  // 26.1 SavedDataStorage 的最小合法封包：DataVersion + 空的 data 复合标签。
  static nbt::RootTag emptyDocument() {
    nbt::RootTag root;
    root.value = nbt_util::compoundTag();
    nbt_util::putTag(root.value, "DataVersion", nbt_util::int32Tag(4786));
    nbt_util::putTag(root.value, "data", nbt_util::compoundTag());
    return root;
  }
};

// 每个测试进程使用独立 scratch 目录，避免与并发运行的其它测试互相删除。
std::filesystem::path makeSavedDataScratch() {
  static std::atomic<unsigned> serial{0};
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() /
                   ("redstone-codec-saveddata-" + std::to_string(stamp) + "-" +
                    std::to_string(serial.fetch_add(1)));
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
  std::filesystem::create_directories(dir);
  return dir;
}

std::vector<std::uint8_t> readSavedBytes(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  assert(static_cast<bool>(in));
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

void writeSavedBytes(const std::filesystem::path &path,
                     const std::vector<std::uint8_t> &bytes) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  assert(static_cast<bool>(out));
  if (!bytes.empty())
    out.write(reinterpret_cast<const char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

// 写盘路径不得留下任何 <name>.tmp.<serial> 中间文件。
bool savedDataHasNoTemporaries(const std::filesystem::path &directory) {
  for (const auto &entry : std::filesystem::directory_iterator(directory))
    if (entry.path().filename().string().find(".tmp.") != std::string::npos)
      return false;
  return true;
}

void testSavedDataCleanSaveIsNoOp() {
  const auto scratch = makeSavedDataScratch();
  const auto path = scratch / "data" / "minecraft" / "clean.dat";
  TestSavedData clean;
  assert(!clean.dirty());
  // 未 setDirty() 时既不写盘也不创建文件（连父目录都不创建）。
  assert(!clean.saveIfDirty(path));
  assert(!std::filesystem::exists(path));
  assert(!std::filesystem::exists(path.parent_path()));
  clean.counter = 9;
  assert(!clean.saveIfDirty(path));
  assert(!std::filesystem::exists(path));
  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
}

void testSavedDataDirtySaveWritesGzip() {
  const auto scratch = makeSavedDataScratch();
  const auto path = scratch / "data" / "minecraft" / "dirty.dat";
  TestSavedData data;
  data.counter = 7;
  assert(!data.saveIfDirty(path));
  data.setDirty();
  assert(data.dirty());
  assert(data.saveIfDirty(path));
  // 成功后自动清除 dirty，第二次调用不再写盘。
  assert(!data.dirty());
  assert(std::filesystem::exists(path));
  assert(savedDataHasNoTemporaries(path.parent_path()));
  const auto bytes = readSavedBytes(path);
  assert(bytes.size() > 2 && bytes[0] == 0x1f && bytes[1] == 0x8b);

  const auto document = saved_data::readGzipNbt(path);
  assert(document.has_value());
  const nbt::Tag *version = document->value.get("DataVersion");
  assert(version && version->type() == 3 && version->asNumber() == 4786);
  const nbt::Tag *savedData = document->value.get("data");
  assert(savedData && savedData->isCompound());
  assert(savedData->get("counter") &&
         savedData->get("counter")->asNumber() == 7);

  const auto beforeBytes = readSavedBytes(path);
  assert(!data.saveIfDirty(path));
  assert(readSavedBytes(path) == beforeBytes);
  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
}

void testSavedDataUnknownFieldsSurviveRoundTrip() {
  const auto scratch = makeSavedDataScratch();
  const auto path = scratch / "data" / "minecraft" / "extended.dat";

  // 磁盘文档：已建模的 data.counter + 未知顶层/嵌套字段（含未知数组与嵌套复合）。
  nbt::RootTag root;
  root.name = "custom_root_name";
  root.value = nbt_util::compoundTag();
  nbt_util::putTag(root.value, "DataVersion", nbt_util::int32Tag(4786));
  nbt_util::putTag(root.value, "future_root", nbt_util::strTag("keep-me"));
  nbt::Tag futureIntArray = nbt::Tag::makeIntArray({1, 2, 3});
  nbt_util::putTag(root.value, "future_array", std::move(futureIntArray));
  nbt::Tag data = nbt_util::compoundTag();
  nbt_util::putTag(data, "counter", nbt_util::int32Tag(1));
  nbt::Tag nested = nbt_util::compoundTag();
  nbt_util::putTag(nested, "inner", nbt_util::longTag(1234567890123LL));
  nbt_util::putTag(data, "future_nested", std::move(nested));
  nbt_util::putTag(root.value, "data", std::move(data));
  const auto originalOrder = root.value.asCompound().keys();
  saved_data::writeGzipNbtAtomic(path, root);

  TestSavedData loaded;
  assert(loaded.loadFile(path));
  assert(!loaded.dirty());
  assert(loaded.counter == 1);

  loaded.counter = 2;
  loaded.setDirty();
  assert(loaded.saveIfDirty(path));
  assert(!loaded.dirty());

  const auto document = saved_data::readGzipNbt(path);
  assert(document.has_value());
  // 根标签名、未知顶层字段与键序都保持原样。
  assert(document->name == "custom_root_name");
  assert(document->value.asCompound().keys() == originalOrder);
  const nbt::Tag *futureRoot = document->value.get("future_root");
  assert(futureRoot && futureRoot->type() == 8 &&
         futureRoot->asStringView() == "keep-me");
  const nbt::Tag *futureArray = document->value.get("future_array");
  assert(futureArray && futureArray->type() == 11 &&
         futureArray->asInts() == std::vector<std::int32_t>({1, 2, 3}));
  const nbt::Tag *savedData = document->value.get("data");
  assert(savedData && savedData->type() == 10);
  assert(savedData->get("counter")->asNumber() == 2);
  const nbt::Tag *savedNested = savedData->get("future_nested");
  assert(savedNested && savedNested->type() == 10);
  assert(savedNested->get("inner") &&
         savedNested->get("inner")->asNumber() == 1234567890123LL);

  // 重新加载后运行时状态同样是更新后的值，未知字段仍可再次回写。
  TestSavedData reloaded;
  assert(reloaded.loadFile(path));
  assert(reloaded.counter == 2);
  assert(reloaded.document().value.get("future_root") != nullptr);

  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
}

void testSavedDataMissingFileKeepsDefaults() {
  const auto scratch = makeSavedDataScratch();
  TestSavedData missing;
  missing.counter = 42;
  assert(!missing.loadFile(scratch / "missing" / "absent.dat"));
  // 文件缺失是“返回 false”而不是异常，且不覆盖调用方已有的运行时状态。
  assert(missing.counter == 42);
  assert(!missing.dirty());
  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
}

void testSavedDataRejectsBadInput() {
  const auto scratch = makeSavedDataScratch();

  // DataVersion 不匹配必须抛 nbt::Error，且原文件不被改写。
  nbt::RootTag oldVersion = TestSavedData::emptyDocument();
  oldVersion.value.get("DataVersion")->numberRef() = 4785;
  const auto versionPath = scratch / "old-version.dat";
  saved_data::writeGzipNbtAtomic(versionPath, oldVersion);
  const auto versionBytes = readSavedBytes(versionPath);
  bool rejected = false;
  try {
    TestSavedData data;
    (void)data.loadFile(versionPath);
  } catch (const nbt::Error &) {
    rejected = true;
  }
  assert(rejected);
  assert(readSavedBytes(versionPath) == versionBytes);

  // 损坏的 gzip/NBT 载荷同样抛 nbt::Error，且不触碰文件。
  const auto corruptPath = scratch / "corrupt.dat";
  writeSavedBytes(corruptPath, {'n', 'o', 't', ' ', 'n', 'b', 't'});
  const auto corruptBytes = readSavedBytes(corruptPath);
  rejected = false;
  try {
    TestSavedData data;
    (void)data.loadFile(corruptPath);
  } catch (const nbt::Error &) {
    rejected = true;
  }
  assert(rejected);
  assert(readSavedBytes(corruptPath) == corruptBytes);

  // 写盘失败必须传播异常、保留 dirty，并且不触碰目标路径。
  const auto blockedParent = scratch / "not-a-directory";
  writeSavedBytes(blockedParent, {'x'});
  TestSavedData failing;
  failing.counter = 5;
  failing.setDirty();
  rejected = false;
  try {
    (void)failing.saveIfDirty(blockedParent / "value.dat");
  } catch (const nbt::Error &) {
    rejected = true;
  }
  assert(rejected);
  assert(failing.dirty());
  assert(!std::filesystem::exists(blockedParent / "value.dat"));

  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
}

void testSavedDataAcceptsUncompressedNbt() {
  // SavedDataStorage 兼容未压缩的裸 NBT 流；新写入仍然一律 gzip。
  const auto scratch = makeSavedDataScratch();
  nbt::RootTag root = TestSavedData::emptyDocument();
  nbt_util::putTag(*root.value.get("data"), "counter", nbt_util::int32Tag(11));
  const auto rawPath = scratch / "raw.dat";
  writeSavedBytes(rawPath, nbt::writeRoot(root));
  TestSavedData data;
  assert(data.loadFile(rawPath));
  assert(data.counter == 11);
  data.counter = 12;
  data.setDirty();
  assert(data.saveIfDirty(rawPath));
  const auto bytes = readSavedBytes(rawPath);
  assert(bytes.size() > 2 && bytes[0] == 0x1f && bytes[1] == 0x8b);
  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
}

void testSavedDataKeepOldBackup() {
  const auto scratch = makeSavedDataScratch();
  const auto path = scratch / "level.dat";
  nbt::RootTag first = TestSavedData::emptyDocument();
  nbt_util::putTag(*first.value.get("data"), "counter", nbt_util::int32Tag(1));
  saved_data::writeGzipNbtAtomic(path, first, /*keepOldBackup=*/true);
  // 首次写入没有旧档，不应凭空产生 <name>_old。
  assert(!std::filesystem::exists(scratch / "level.dat_old"));

  nbt::RootTag second = TestSavedData::emptyDocument();
  nbt_util::putTag(*second.value.get("data"), "counter", nbt_util::int32Tag(2));
  saved_data::writeGzipNbtAtomic(path, second, /*keepOldBackup=*/true);
  assert(std::filesystem::exists(scratch / "level.dat_old"));
  const auto current = saved_data::readGzipNbt(path);
  const auto backup = saved_data::readGzipNbt(scratch / "level.dat_old");
  assert(current.has_value() && backup.has_value());
  assert(current->value.get("data")->get("counter")->asNumber() == 2);
  // 备份是替换前那份完整可读的旧档，而不是半截临时文件。
  assert(backup->value.get("data")->get("counter")->asNumber() == 1);
  assert(savedDataHasNoTemporaries(scratch));

  // keepOldBackup=false 时不产生/不更新 <name>_old。
  const auto plain = scratch / "tickets.dat";
  saved_data::writeGzipNbtAtomic(plain, first);
  saved_data::writeGzipNbtAtomic(plain, second);
  assert(!std::filesystem::exists(scratch / "tickets.dat_old"));
  assert(savedDataHasNoTemporaries(scratch));

  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
}

void testSavedDataContract() {
  testSavedDataCleanSaveIsNoOp();
  testSavedDataDirtySaveWritesGzip();
  testSavedDataUnknownFieldsSurviveRoundTrip();
  testSavedDataMissingFileKeepsDefaults();
  testSavedDataRejectsBadInput();
  testSavedDataAcceptsUncompressedNbt();
  testSavedDataKeepOldBackup();
}

void testCompactNbtLayoutAndRuleOfFive() {
#if defined(__LP64__) && !defined(_MSC_VER)
  static_assert(sizeof(tuff::nbt::Tag) == 32);
  static_assert(sizeof(tuff::nbt::CompactString) == 24);
#endif

  // CompactString: SSO (<=22) & Heap (>22) copy/move/self-assign transitions
  {
    nbt::CompactString empty;
    assert(empty.empty());
    assert(empty.size() == 0);
    assert(empty.view().empty());

    nbt::CompactString sso("hello_sso_22_chars_ok!");
    assert(sso.size() == 22);
    assert(sso == "hello_sso_22_chars_ok!");

    nbt::CompactString ssoCopy(sso);
    assert(ssoCopy == sso);
    nbt::CompactString ssoMoved(std::move(ssoCopy));
    assert(ssoMoved == "hello_sso_22_chars_ok!");
    assert(ssoCopy.empty());

    nbt::CompactString heap("this_is_a_heap_string_longer_than_22_bytes");
    assert(heap.size() == 42);
    nbt::CompactString heapCopy(heap);
    assert(heapCopy == heap);
    nbt::CompactString heapMoved(std::move(heapCopy));
    assert(heapMoved == heap);
    assert(heapCopy.empty());

    // Self-assignment and cross-state assignments (SSO <-> Heap)
    auto &selfRef = heapMoved;
    heapMoved = selfRef;
    assert(heapMoved == heap);

    ssoMoved = heapMoved; // SSO -> Heap copy assign
    assert(ssoMoved == heap);
    ssoMoved = "tiny"; // Heap -> SSO assign
    assert(ssoMoved == "tiny");

    nbt::CompactString target("another_heap_string_over_twenty_two_bytes");
    target = std::move(heapMoved); // Heap -> Heap move assign
    assert(target == heap);
    assert(heapMoved.empty());

    target.clear();
    assert(target.empty());
  }

  // Compound: insertion order, overwrite, erase, and >16 index threshold
  {
    nbt::Compound c;
    for (int i = 0; i < 24; ++i) {
      c.put("k_" + std::to_string(i), nbt::Tag::makeInt(i));
    }
    assert(c.size() == 24);
    assert(c.contains("k_0") && c.contains("k_23"));
    assert(c.get("k_17")->asNumber() == 17);

    // Overwrite keeps insertion order
    c.put("k_5", nbt::Tag::makeLong(500));
    assert(c.keys()[5] == "k_5");
    assert(c.get("k_5")->asNumber() == 500);

    // Erase updates order & index cleanly
    assert(c.erase("k_10"));
    assert(!c.erase("k_10"));
    assert(!c.contains("k_10"));
    assert(c.size() == 23);
    assert(c.keys()[10] == "k_11");

    nbt::Compound cCopy(c);
    assert(cCopy == c);
    cCopy.put("k_0", nbt::Tag::makeInt(999));
    assert(c.get("k_0")->asNumber() == 0);

    nbt::Compound cMoved(std::move(cCopy));
    assert(cMoved.get("k_0")->asNumber() == 999);
    assert(cCopy.empty());

    nbt::Compound cAssigned;
    cAssigned = c;
    assert(cAssigned == c);
    cAssigned = std::move(cMoved);
    assert(cAssigned.get("k_0")->asNumber() == 999);
    assert(cMoved.empty());

    // Order-independent Compound::operator==
    nbt::Compound cRev;
    for (int i = 23; i >= 0; --i) {
      if (i == 10)
        continue;
      if (i == 5)
        cRev.put("k_5", nbt::Tag::makeLong(500));
      else
        cRev.put("k_" + std::to_string(i), nbt::Tag::makeInt(i));
    }
    assert(c == cRev);
    assert(c.keys() != cRev.keys());
  }

  // Tag: Rule-of-Five across all active payload types + binary/network round-trip
  {
    nbt::Tag root = nbt::Tag::makeCompound();
    root.put("byte", nbt::Tag::makeByte(-7));
    root.put("short", nbt::Tag::makeShort(-321));
    root.put("int", nbt::Tag::makeInt(42));
    root.put("num", nbt::Tag::makeLong(-42));
    root.put("flt_f", nbt::Tag::makeFloat(1.5f));
    root.put("flt", nbt::Tag::makeDouble(3.25));
    root.put("str_sso", nbt::Tag::makeString("short"));
    root.put("str_heap",
             nbt::Tag::makeString("long_heap_string_exceeding_22_characters"));
    root.put("bytes", nbt::Tag::makeByteArray({1, -2, 3}));
    root.put("ints", nbt::Tag::makeIntArray({10, 20}));
    root.put("longs", nbt::Tag::makeLongArray({100LL, 200LL}));
    nbt::Tag lst = nbt::Tag::makeList(8);
    lst.asList().push_back(nbt::Tag::makeString("elem"));
    root.put("list", std::move(lst));
    root.put("empty_list", nbt::Tag::makeList(10));

    // Binary RootTag round-trip & network writeNetwork check
    const std::vector<std::uint8_t> rootBytes =
        nbt::writeRoot(nbt::RootTag{"nbt_root", root});
    const nbt::RootTag parsedRoot = nbt::parseRoot(rootBytes);
    assert(parsedRoot.name == "nbt_root");
    assert(parsedRoot.value == root);
    assert(parsedRoot.value.asCompound().keys() == root.asCompound().keys());
    const std::vector<std::uint8_t> netBytes = nbt::writeNetwork(root);
    assert(!netBytes.empty() && netBytes.front() == 10);
    assert(nbt::writeNetwork(nbt::Tag::makeEnd()) == std::vector<std::uint8_t>{0});

    nbt::Tag copyCtor(root);
    assert(copyCtor == root);
    copyCtor.put("num", nbt::Tag::makeInt(1));
    assert(root.get("num")->asNumber() == -42);

    nbt::Tag moveCtor(std::move(copyCtor));
    assert(copyCtor.isEnd());
    assert(moveCtor.get("num")->asNumber() == 1);
    assert(moveCtor.get("list")->listElementType() == 8);

    // Cross-type copy & move assignments
    nbt::Tag slot = nbt::Tag::makeByteArray({9, 8, 7});
    slot = root; // ByteArray -> Compound copy assign
    assert(slot == root);
    slot = nbt::Tag::makeInt(77); // Compound -> Int move assign
    assert(slot.isInt() && slot.asNumber() == 77);
    slot = moveCtor; // Int -> Compound copy assign
    assert(slot.get("str_heap")->asStringView() ==
           "long_heap_string_exceeding_22_characters");
    slot = std::move(moveCtor); // Compound -> Compound move assign
    assert(moveCtor.isEnd());
    assert(slot.get("longs")->asLongs() == std::vector<std::int64_t>({100LL, 200LL}));
  }
}

void testNbtArenaLifecycleAndEscapeSafety() {
  // 构造含多层嵌套 Compound、List<Compound> 与 >16 键 Compound 的测试文档。
  nbt::Tag doc = nbt::Tag::makeCompound();
  nbt::Tag nested = nbt::Tag::makeCompound();
  nested.put("name", nbt::Tag::makeString("escaped_child_with_long_heap_string_value"));
  nested.put("val", nbt::Tag::makeInt(12345));
  nested.put("arr", nbt::Tag::makeLongArray({1LL, -2LL, 0x0102030405060708LL}));
  doc.put("child", std::move(nested));

  nbt::Tag items = nbt::Tag::makeList(10);
  for (int i = 0; i < 64; ++i) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("id", nbt::Tag::makeInt(i));
    entry.put("label", nbt::Tag::makeString("item_" + std::to_string(i)));
    nbt::Tag sub = nbt::Tag::makeCompound();
    sub.put("flag", nbt::Tag::makeByte(static_cast<std::int8_t>(i & 1)));
    entry.put("sub", std::move(sub));
    items.asList().push_back(std::move(entry));
  }
  doc.put("items", std::move(items));

  nbt::Tag big = nbt::Tag::makeCompound();
  for (int i = 0; i < 24; ++i)
    big.put("k_" + std::to_string(i), nbt::Tag::makeInt(i * 10));
  doc.put("big", std::move(big));

  const auto bytes = nbt::writeRoot(nbt::RootTag{"arena_doc", doc});

  // 1. parse() 直接返回 Tag（RootTag 临时对象立即析构）。
  {
    nbt::Tag parsed = nbt::parse(bytes);
    assert(parsed == doc);
    assert(parsed.get("big")->asCompound().size() == 24);
    assert(parsed.get("big")->get("k_23")->asNumber() == 230);
  }

  // 2. 移出子 Compound 与 List<Compound>（甚至绕过 Tag::moveFrom 直接 move vector）后先销毁 RootTag。
  {
    nbt::Tag escapedChild;
    std::vector<nbt::Tag> escapedList;
    {
      nbt::RootTag root = nbt::parseRoot(bytes);
      escapedChild = std::move(*root.value.get("child"));
      escapedList = std::move(root.value.get("items")->asList());
    } // root 在此处析构，但 Arena 必须继续存活以支撑 escapedChild 与 escapedList！
    assert(escapedChild.get("val")->asNumber() == 12345);
    assert(escapedChild.get("name")->asStringView() ==
           "escaped_child_with_long_heap_string_value");
    assert(escapedList.size() == 64);
    assert(escapedList[63].get("id")->asNumber() == 63);
    assert(escapedList[63].get("sub")->get("flag")->asNumber() == 1);

    // 对逃逸的 Arena Compound 执行扩容写时升级、删除与清空。
    escapedChild.put("extra_1", nbt::Tag::makeInt(1));
    escapedChild.put("extra_2", nbt::Tag::makeString("promoted_to_heap_entries"));
    assert(escapedChild.asCompound().size() == 5);
    assert(escapedChild.erase("val"));
    assert(!escapedChild.contains("val"));
    escapedChild.asCompound().clear();
    assert(escapedChild.asCompound().empty());
    escapedChild.put("reused", nbt::Tag::makeInt(99));
    assert(escapedChild.get("reused")->asNumber() == 99);
  }

  // 3. 直接移动 Compound 对象本身离开 Arena（Compound(Compound&&) 必须安全拷贝到堆）。
  {
    nbt::Compound standalone;
    {
      nbt::RootTag root = nbt::parseRoot(bytes);
      standalone = std::move(root.value.asCompound());
    }
    assert(standalone.get("child")->get("val")->asNumber() == 12345);
    assert(standalone.get("big")->get("k_19")->asNumber() == 190);
  }

  // 4. 跨 Arena 混装（把 docB 的子树移进 docA），先销毁 docB 再销毁 docA。
  {
    nbt::RootTag docA = nbt::parseRoot(bytes);
    {
      nbt::RootTag docB = nbt::parseRoot(bytes);
      docA.value.put("from_b", std::move(*docB.value.get("child")));
    }
    assert(docA.value.get("from_b")->get("val")->asNumber() == 12345);
    assert(docA.value.get("child")->get("val")->asNumber() == 12345);
  }

  // 5. 解析异常安全：截断流 / 尾部冗余字节 / 重复键，均不得泄漏 Arena 或下溢引用计数。
  {
    bool threwTrunc = false;
    try {
      (void)nbt::parseRoot(std::span<const std::uint8_t>(bytes.data(), bytes.size() / 2));
    } catch (const nbt::Error &) {
      threwTrunc = true;
    }
    assert(threwTrunc);

    auto withTrailing = bytes;
    withTrailing.push_back(0x42);
    bool threwTrailing = false;
    try {
      (void)nbt::parseRoot(withTrailing);
    } catch (const nbt::Error &) {
      threwTrailing = true;
    }
    assert(threwTrailing);

    // 手工构造含重复键 "a" 的最小 NBT 字节流
    const std::vector<std::uint8_t> dupBytes = {
        0x0A, 0x00, 0x00,                   // root ""
        0x01, 0x00, 0x01, 'a', 0x01,        // Byte "a" = 1
        0x01, 0x00, 0x01, 'a', 0x02,        // duplicate Byte "a" = 2
        0x00
    };
    // S5D-P2-2: disk NBT duplicate keys keep the last value (CompoundTag.java:57-70).
    const nbt::RootTag dupParsed = nbt::parseRoot(dupBytes);
    assert(dupParsed.value.isCompound() &&
           dupParsed.value.get("a") != nullptr &&
           dupParsed.value.get("a")->asNumber() == 2);
  }
}

} // namespace

int main() {
  testCodecResultSuccess();
  testCodecResultFailure();
  testPutTagMaintainsCompoundOrder();
  testTagsEqualNestedCompound();
  testTagsEqualLists();
  testTagsEqualNaN();
  testTagsEqualArraysAndUnmodeled();
  testNbtUtilAccessors();
  testNbtCodableContract();
  testItemStackNbtCodec();
  testModernItemStackEnvelope();
  testItemPrototypePatches();
  testAllComponentsNbtRoundTrip();
  testComponentNbtTypeMismatchFallsBackToExtra();
  testLegacyNestedEnchantmentLevels();
  testComponentNbtLenientDecode();
  testMerchantOfferNbtCodec();
  testBlockStateNbtCodec();
  testSavedDataContract();
  testCompactNbtLayoutAndRuleOfFive();
  testNbtArenaLifecycleAndEscapeSafety();
  std::cout << "codec_tests passed\n";
  return 0;
}
