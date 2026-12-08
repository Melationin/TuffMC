#include "tuff/world/loot/random_sequences.hpp"

#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace tuff {
namespace {

void setCompoundField(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.put(std::move(key), std::move(value));
}

nbt::RootTag emptyRandomSequencesDocument() {
  nbt::RootTag root{"", nbt::Tag::makeCompound()};
  setCompoundField(root.value, "DataVersion",
                   nbt::Tag::makeInt(RandomSequences::kDataVersion));
  setCompoundField(root.value, "data", nbt::Tag::makeCompound());
  return root;
}

} // namespace

worldgen::Seed128bit RandomSequence::seedForKey(std::string_view key) noexcept {
  return worldgen::random_support::seedFromHashOf(key);
}

worldgen::XoroshiroRandomSource
RandomSequence::createSequence(std::int64_t seed,
                               std::optional<std::string_view> key) noexcept {
  worldgen::Seed128bit seed128 =
      worldgen::random_support::upgradeSeedTo128bitUnmixed(seed);
  if (key.has_value()) {
    seed128 = seed128.xorWith(seedForKey(*key));
  }
  return worldgen::XoroshiroRandomSource(seed128.mixed());
}

std::filesystem::path
randomSequencesPath(const std::filesystem::path &worldDir) {
  return worldDir / "data" / "minecraft" / "random_sequences.dat";
}

worldgen::PositionalRandomFactory
RandomSequences::DirtyMarkingRandomSource::forkPositional() {
  markDirty();
  return random_->forkPositional();
}

void RandomSequences::DirtyMarkingRandomSource::setSeed(std::int64_t seed) {
  markDirty();
  random_->setSeed(seed);
}

std::int32_t RandomSequences::DirtyMarkingRandomSource::nextInt() {
  markDirty();
  return random_->nextInt();
}

std::int32_t
RandomSequences::DirtyMarkingRandomSource::nextInt(std::int32_t bound) {
  markDirty();
  return random_->nextInt(bound);
}

std::int64_t RandomSequences::DirtyMarkingRandomSource::nextLong() {
  markDirty();
  return random_->nextLong();
}

bool RandomSequences::DirtyMarkingRandomSource::nextBoolean() {
  markDirty();
  return random_->nextBoolean();
}

float RandomSequences::DirtyMarkingRandomSource::nextFloat() {
  markDirty();
  return random_->nextFloat();
}

double RandomSequences::DirtyMarkingRandomSource::nextDouble() {
  markDirty();
  return random_->nextDouble();
}

double RandomSequences::DirtyMarkingRandomSource::nextGaussian() {
  markDirty();
  return random_->nextGaussian();
}

RandomSequences::RandomSequences()
    : SavedData(emptyRandomSequencesDocument()) {}

RandomSequences::RandomSequences(std::int32_t salt, bool includeWorldSeed,
                                 bool includeSequenceId)
    : SavedData(emptyRandomSequencesDocument()), salt_(salt),
      includeWorldSeed_(includeWorldSeed),
      includeSequenceId_(includeSequenceId) {}

RandomSequences::RandomSequences(const RandomSequences &other)
    : SavedData(other), salt_(other.salt_),
      includeWorldSeed_(other.includeWorldSeed_),
      includeSequenceId_(other.includeSequenceId_),
      dirtyFlag_(std::make_shared<bool>(other.dirty())),
      sequences_(other.sequences_) {}

RandomSequences &RandomSequences::operator=(const RandomSequences &other) {
  if (this != &other)
    *this = RandomSequences(other);
  return *this;
}

bool RandomSequences::dirty() const noexcept {
  return SavedData::dirty() || (dirtyFlag_ && *dirtyFlag_);
}

void RandomSequences::setDirty(bool value) noexcept {
  SavedData::setDirty(value);
  if (dirtyFlag_)
    *dirtyFlag_ = value;
}

bool RandomSequences::saveIfDirty(const std::filesystem::path &path) {
  // SavedData gates writes on its own flag. Keep the handle flag set on failure.
  SavedData::setDirty(dirty());
  if (!SavedData::saveIfDirty(path))
    return false;
  clearDirty();
  return true;
}

std::string RandomSequences::normalizeKey(std::string_view key) {
  return canonicalName(std::string(key));
}

RandomSequence
RandomSequences::createSequence(std::string_view normalizedKey,
                                std::int64_t worldSeed, std::int32_t salt,
                                bool includeWorldSeed,
                                bool includeSequenceId) const {
  // Java: long seed = (includeWorldSeed ? worldSeed : 0L) ^ salt;
  const std::int64_t effectiveWorldSeed = includeWorldSeed ? worldSeed : 0;
  const std::int64_t seed = effectiveWorldSeed ^ static_cast<std::int64_t>(salt);
  return RandomSequence(
      seed, includeSequenceId ? std::optional<std::string_view>(normalizedKey)
                              : std::optional<std::string_view>{});
}

RandomSequence &RandomSequences::getOrCreateSequence(std::string_view key,
                                                     std::int64_t worldSeed) {
  std::string normalized = normalizeKey(key);
  if (auto it = sequences_.find(normalized); it != sequences_.end()) {
    return it->second;
  }
  RandomSequence seq = createSequence(normalized, worldSeed, salt_,
                                      includeWorldSeed_, includeSequenceId_);
  auto [inserted, ok] =
      sequences_.emplace(std::move(normalized), std::move(seq));
  (void)ok;
  return inserted->second;
}

RandomSequences::DirtyMarkingRandomSource
RandomSequences::get(std::string_view key, std::int64_t worldSeed) {
  if (!dirtyFlag_)
    dirtyFlag_ = std::make_shared<bool>(false);
  RandomSequence &seq = getOrCreateSequence(key, worldSeed);
  return DirtyMarkingRandomSource(seq.source_, dirtyFlag_);
}

const RandomSequence *RandomSequences::find(std::string_view key) const {
  const std::string normalized = normalizeKey(key);
  const auto it = sequences_.find(normalized);
  return it == sequences_.end() ? nullptr : &it->second;
}

int RandomSequences::clear() {
  const int count = static_cast<int>(sequences_.size());
  sequences_.clear();
  return count;
}

void RandomSequences::reset(std::string_view key, std::int64_t worldSeed) {
  reset(key, worldSeed, salt_, includeWorldSeed_, includeSequenceId_);
}

void RandomSequences::reset(std::string_view key, std::int64_t worldSeed,
                            std::int32_t salt, bool includeWorldSeed,
                            bool includeSequenceId) {
  std::string normalized = normalizeKey(key);
  RandomSequence seq = createSequence(normalized, worldSeed, salt,
                                      includeWorldSeed, includeSequenceId);
  sequences_.insert_or_assign(std::move(normalized), std::move(seq));
}

RandomSequences RandomSequences::fromNbt(const nbt::RootTag &root) {
  if (!root.value.isCompound())
    throw nbt::Error("random_sequences root must be a compound");

  nbt::RootTag normalized = root;
  const nbt::Tag *version = normalized.value.get("DataVersion");
  if (!version) {
    // Matches SavedDataStorage.java:141-142: missing DataVersion defaults to 1343
    // and upgrades via DFU before decoding.
    normalized.value.put("DataVersion", nbt::Tag::makeInt(1343));
    (void)DataFixer::upgradeSavedDataNbt(normalized, "random_sequences");
  } else {
    if (!version->isInt()) {
      throw nbt::Error(
          "unsupported random_sequences DataVersion (expected 26.1: 4786)");
    }
    const std::int64_t dv = version->asNumber();
    if (dv < 0 || dv > kDataVersion) {
      throw nbt::Error(
          "unsupported random_sequences DataVersion (expected 26.1: 4786)");
    }
    if (dv < kDataVersion) {
      (void)DataFixer::upgradeSavedDataNbt(normalized, "random_sequences");
    }
  }

  nbt::Tag *data = normalized.value.get("data");
  if (!data || !data->isCompound())
    throw nbt::Error("missing or invalid random_sequences data");

  // Matches RandomSequenceSettingsFix.java:15-19: if legacy entries sit directly
  // under `data` without a `sequences` sub-compound, relocate them into `sequences`.
  if (!data->contains("sequences")) {
    nbt::Tag migratedSeqs = nbt::Tag::makeCompound();
    std::vector<std::string> movedKeys;
    for (auto &[k, v] : data->asCompound()) {
      if (k == "salt" || k == "include_world_seed" ||
          k == "include_sequence_id" || k == "sequences") {
        continue;
      }
      movedKeys.push_back(k);
      migratedSeqs.put(k, std::move(v));
    }
    for (const std::string &k : movedKeys)
      data->erase(k);
    data->put("sequences", std::move(migratedSeqs));
  }

  std::int32_t salt = 0;
  if (const nbt::Tag *saltTag = data->get("salt")) {
    if (!saltTag->isInt())
      throw nbt::Error("missing or invalid random_sequences.salt");
    salt = static_cast<std::int32_t>(saltTag->asNumber());
  }

  auto readOptionalBool = [&](const char *field, bool fallback) -> bool {
    const nbt::Tag *t = data->get(field);
    if (!t)
      return fallback;
    if (!t->isByte() || (t->asNumber() != 0 && t->asNumber() != 1))
      throw nbt::Error(std::string("invalid random_sequences.") + field);
    return t->asNumber() != 0;
  };

  const bool includeWorldSeed = readOptionalBool("include_world_seed", true);
  const bool includeSequenceId = readOptionalBool("include_sequence_id", true);

  RandomSequences out(salt, includeWorldSeed, includeSequenceId);
  out.document_ = normalized;

  const nbt::Tag *seqsTag = data->get("sequences");
  if (!seqsTag || !seqsTag->isCompound())
    throw nbt::Error("missing or invalid random_sequences.sequences");

  // SavedDataStorage accepts the partial result of the sequence map codec.
  for (const auto &[rawKey, entry] : seqsTag->asCompound()) {
    const nbt::Tag *sourceTag = entry.get("source");
    const auto invalidSource = [&] {
      std::clog << "Invalid random_sequences source for '" << rawKey << "'\n";
    };
    std::int64_t seedLo = 0;
    std::int64_t seedHi = 0;
    if (sourceTag && sourceTag->isLongArray()) {
      const auto &longs = sourceTag->asLongs();
      if (longs.size() != 2) {
        invalidSource();
        continue;
      }
      seedLo = longs[0];
      seedHi = longs[1];
    } else if (sourceTag && sourceTag->isList()) {
      const auto &list = sourceTag->asList();
      if (list.size() != 2 || !list[0].isLong() || !list[1].isLong()) {
        invalidSource();
        continue;
      }
      seedLo = list[0].asNumber();
      seedHi = list[1].asNumber();
    } else {
      invalidSource();
      continue;
    }
    out.sequences_.emplace(
        normalizeKey(rawKey),
        RandomSequence(worldgen::XoroshiroRandomSource(seedLo, seedHi)));
  }

  return out;
}

RandomSequences RandomSequences::load(const std::filesystem::path &path) {
  RandomSequences result;
  // 文件不存在时的默认值、DataVersion 校验与 gzip/裸 NBT 兼容由 SavedData::loadFile
  // 统一承担；这里的解码逻辑仍由 fromNbt() 决定，错误语义与迁移前一致。
  if (!result.loadFile(path))
    result.setDirty();
  return result;
}

nbt::RootTag RandomSequences::toNbt() const {
  nbt::RootTag doc =
      document_.value.isCompound() ? document_ : emptyRandomSequencesDocument();
  setCompoundField(doc.value, "DataVersion", nbt::Tag::makeInt(kDataVersion));

  nbt::Tag *data = doc.value.get("data");
  if (!data || !data->isCompound()) {
    setCompoundField(doc.value, "data", nbt::Tag::makeCompound());
    data = doc.value.get("data");
  }

  setCompoundField(*data, "salt", nbt::Tag::makeInt(salt_));
  setCompoundField(*data, "include_world_seed",
                   nbt::Tag::makeByte(includeWorldSeed_ ? 1 : 0));
  setCompoundField(*data, "include_sequence_id",
                   nbt::Tag::makeByte(includeSequenceId_ ? 1 : 0));

  nbt::Tag seqsCompound = nbt::Tag::makeCompound();
  for (const auto &[key, seq] : sequences_) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    setCompoundField(
        entry, "source",
        nbt::Tag::makeLongArray({seq.random().engine().seedLo(),
                                 seq.random().engine().seedHi()}));
    setCompoundField(seqsCompound, key, std::move(entry));
  }
  setCompoundField(*data, "sequences", std::move(seqsCompound));
  return doc;
}

void RandomSequences::loadFromDocument(const nbt::RootTag &root) {
  // 复用公开的 fromNbt()，因此 DataVersion / salt / sequences 的结构校验与
  // 迁移前 `load()` 完全一致（DataVersion != 4786 抛 nbt::Error）。
  *this = fromNbt(root);
}

void RandomSequences::saveToDocument(nbt::RootTag &document) const {
  // toNbt() 以 document_ 为模板，只覆盖 DataVersion 与 data 下的已建模字段，
  // 未知顶层字段与未知 data 子字段因此原样保留。
  document = toNbt();
}

} // namespace tuff
