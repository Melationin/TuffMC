#include "redstone/core/codec.hpp"

#include <cassert>
#include <concepts>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace redstone;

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
namespace redstone::codec {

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
      nbt::Tag list;
      list.type = 9;
      list.listElementType = 6;
      list.list.reserve(value.weights.size());
      for (double weight : value.weights)
        list.list.push_back(nbt_util::doubleTag(weight));
      nbt_util::putTag(tag, "weights", std::move(list));
    }
    return tag;
  }

  static CodecResult<Dummy> decode(const nbt::Tag &tag) {
    if (tag.type != 10)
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
      if (weights->type != 9 ||
          (weights->listElementType != 6 && !weights->list.empty()))
        return CodecResult<Dummy>::fail(CodecErrorCode::InvalidType,
                                        "weights must be a list of doubles");
      out.weights.reserve(weights->list.size());
      for (const nbt::Tag &weight : weights->list) {
        if (weight.type != 6)
          return CodecResult<Dummy>::fail(CodecErrorCode::InvalidType,
                                          "weights must be a list of doubles");
        out.weights.push_back(weight.real);
      }
    }
    return CodecResult<Dummy>::ok(std::move(out));
  }
};

} // namespace redstone::codec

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
  assert(compound.type == 10);
  assert(compound.compound.empty());
  assert(compound.compoundOrder.empty());

  nbt_util::putTag(compound, "first", nbt_util::int32Tag(1));
  nbt_util::putTag(compound, "second", nbt_util::strTag("two"));
  assert(compound.compound.size() == 2);
  assert(compound.compoundOrder.size() == 2);
  assert(compound.compoundOrder[0] == "first");
  assert(compound.compoundOrder[1] == "second");

  // 覆盖已有键：就地替换值，绝不重复追加顺序项。
  nbt_util::putTag(compound, "first", nbt_util::longTag(99));
  assert(compound.compoundOrder.size() == 2);
  assert(compound.compoundOrder[0] == "first");
  assert(compound.compoundOrder[1] == "second");
  assert(compound.compound.size() == 2);
  assert(compound.compound.at("first").type == 4);
  const auto overwritten = nbt_util::getInt(compound, "first");
  assert(overwritten.has_value());
  assert(*overwritten == 99);

  // 反复覆盖同一键同样不增长顺序表。
  for (int i = 0; i < 5; ++i)
    nbt_util::putTag(compound, "second", nbt_util::int32Tag(i));
  assert(compound.compoundOrder.size() == 2);
  const auto values = nbt_util::getInt(compound, "second");
  assert(values.has_value());
  assert(*values == 4);

  // 顺序表必须覆盖全部键，否则写盘会退化为 map 序（26.1 键序保持契约）。
  assert(compound.compoundOrder.size() == compound.compound.size());
  const nbt::RootTag root{std::string{}, compound};
  const std::vector<std::uint8_t> bytes = nbt::writeRoot(root);
  const nbt::RootTag reparsed = nbt::parseRoot(bytes);
  assert(nbt_util::tagsEqual(reparsed.value, compound));
  assert(reparsed.value.compoundOrder.size() == 2);
  assert(reparsed.value.compoundOrder[0] == "first");
  assert(reparsed.value.compoundOrder[1] == "second");
}

// ---- 1.3 第 3 组：tagsEqual 的递归语义比较 ----

void testTagsEqualNestedCompound() {
  nbt::Tag innerA = nbt_util::compoundTag();
  nbt_util::putTag(innerA, "x", nbt_util::int32Tag(1));
  nbt_util::putTag(innerA, "y", nbt_util::strTag("why"));

  nbt::Tag left = nbt_util::compoundTag();
  nbt_util::putTag(left, "inner", innerA);
  nbt_util::putTag(left, "flag", nbt_util::byteTag(1));

  // 右侧刻意用相反插入顺序构造，使 compoundOrder 与左侧不同。
  nbt::Tag innerB = nbt_util::compoundTag();
  nbt_util::putTag(innerB, "y", nbt_util::strTag("why"));
  nbt_util::putTag(innerB, "x", nbt_util::int32Tag(1));
  nbt::Tag right = nbt_util::compoundTag();
  nbt_util::putTag(right, "flag", nbt_util::byteTag(1));
  nbt_util::putTag(right, "inner", innerB);

  assert(left.compoundOrder[0] == "inner");
  assert(right.compoundOrder[0] == "flag");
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
  nbt::Tag listA;
  listA.type = 9;
  listA.listElementType = 3;
  for (std::int32_t value = 0; value < 3; ++value)
    listA.list.push_back(nbt_util::int32Tag(value));

  nbt::Tag listB = listA;
  assert(nbt_util::tagsEqual(listA, listB));

  listB.list[2] = nbt_util::int32Tag(9);
  assert(!nbt_util::tagsEqual(listA, listB));

  listB = listA;
  listB.list.push_back(nbt_util::int32Tag(3));
  assert(!nbt_util::tagsEqual(listA, listB));

  // 元素类型是列表签名的一部分，即使元素内容为空也不可变。
  nbt::Tag emptyInts;
  emptyInts.type = 9;
  emptyInts.listElementType = 3;
  nbt::Tag emptyStrings;
  emptyStrings.type = 9;
  emptyStrings.listElementType = 8;
  assert(!nbt_util::tagsEqual(emptyInts, emptyStrings));

  // 列表内嵌 Compound 时递归比较。
  nbt::Tag nestedList;
  nestedList.type = 9;
  nestedList.listElementType = 10;
  nbt::Tag element = nbt_util::compoundTag();
  nbt_util::putTag(element, "k", nbt_util::strTag("v"));
  nestedList.list.push_back(element);
  nbt::Tag nestedListCopy = nestedList;
  assert(nbt_util::tagsEqual(nestedList, nestedListCopy));
  nestedListCopy.list[0] = nbt_util::compoundTag();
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
  nbt::Tag bytesA;
  bytesA.type = 7;
  bytesA.bytes = {1, 2, 3};
  nbt::Tag bytesB = bytesA;
  assert(nbt_util::tagsEqual(bytesA, bytesB));
  bytesB.bytes.back() = 4;
  assert(!nbt_util::tagsEqual(bytesA, bytesB));

  nbt::Tag intsA;
  intsA.type = 11;
  intsA.ints = {1, 2};
  nbt::Tag intsB = intsA;
  assert(nbt_util::tagsEqual(intsA, intsB));
  intsB.ints.push_back(3);
  assert(!nbt_util::tagsEqual(intsA, intsB));

  nbt::Tag longsA;
  longsA.type = 12;
  longsA.longs = {1LL << 33};
  nbt::Tag longsB = longsA;
  assert(nbt_util::tagsEqual(longsA, longsB));
  longsB.longs[0] = 0;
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
  assert(nbt_util::getField(tag, "short")->type == 2);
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
  assert(encoded.type == 10);
  assert(encoded.compoundOrder.size() == 3);
  assert(encoded.compoundOrder[0] == "id");
  assert(encoded.compoundOrder[1] == "name");
  assert(encoded.compoundOrder[2] == "weights");
  assert(encoded.compound.at("id").type == 3);
  assert(encoded.compound.at("id").number == 7);
  assert(encoded.compound.at("name").type == 8);
  assert(encoded.compound.at("name").text == "redstone");
  const nbt::Tag &weights = encoded.compound.at("weights");
  assert(weights.type == 9);
  assert(weights.listElementType == 6);
  assert(weights.list.size() == 3);
  assert(weights.list[0].real == 0.5);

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
  assert(reparsed.value.compoundOrder.size() == 3);
  const auto fromBinary = codec::decodeNbt<Dummy>(reparsed.value);
  assert(fromBinary.hasValue());
  assert(fromBinary.value() == original);

  // 带编码选项的重载。
  const nbt::Tag lean = codec::encodeNbt(original, DummyEncodeOptions{false});
  assert(lean.compound.size() == 2);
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
  std::cout << "codec_tests passed\n";
  return 0;
}
