#include "redstone/world/loot/random_sequences.hpp"

#include "redstone/world/level/engine_types.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace redstone {
namespace {

std::vector<std::uint8_t> readBinaryFile(const std::filesystem::path &path,
                                         std::size_t maxBytes = 64 * 1024 * 1024) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in)
    throw nbt::Error("cannot open " + path.string());
  const auto sz = in.tellg();
  if (sz < 0 || static_cast<std::uint64_t>(sz) > maxBytes)
    throw nbt::Error("file too large: " + path.string());
  std::vector<std::uint8_t> out(static_cast<std::size_t>(sz));
  in.seekg(0);
  if (!out.empty() && !in.read(reinterpret_cast<char *>(out.data()),
                               static_cast<std::streamsize>(out.size()))) {
    throw nbt::Error("cannot read " + path.string());
  }
  return out;
}

void writeGzipAtomic(const std::filesystem::path &target,
                     const std::vector<std::uint8_t> &bytes) {
  const auto parent = target.parent_path();
  if (!parent.empty())
    std::filesystem::create_directories(parent);
  std::filesystem::path tmp = target;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out)
      throw nbt::Error("cannot open temp file " + tmp.string());
    if (!bytes.empty()) {
      out.write(reinterpret_cast<const char *>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    if (!out)
      throw nbt::Error("cannot write temp file " + tmp.string());
  }
  std::error_code ec;
  std::filesystem::rename(tmp, target, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    throw nbt::Error("cannot replace " + target.string());
  }
}

void setCompoundField(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.compound[key] = std::move(value);
  if (std::find(compound.compoundOrder.begin(), compound.compoundOrder.end(),
                key) == compound.compoundOrder.end()) {
    compound.compoundOrder.push_back(std::move(key));
  }
}

nbt::RootTag emptyRandomSequencesDocument() {
  nbt::RootTag root;
  root.name.clear();
  root.value.type = 10;
  nbt::Tag version;
  version.type = 3;
  version.number = RandomSequences::kDataVersion;
  setCompoundField(root.value, "DataVersion", std::move(version));
  nbt::Tag data;
  data.type = 10;
  setCompoundField(root.value, "data", std::move(data));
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

void RandomSequences::DirtyMarkingRandomSource::consumeCount(int rounds) {
  markDirty();
  random_->consumeCount(rounds);
}

RandomSequences::RandomSequences()
    : document_(emptyRandomSequencesDocument()) {}

RandomSequences::RandomSequences(std::int32_t salt, bool includeWorldSeed,
                                 bool includeSequenceId)
    : salt_(salt), includeWorldSeed_(includeWorldSeed),
      includeSequenceId_(includeSequenceId),
      document_(emptyRandomSequencesDocument()) {}

std::string RandomSequences::normalizeKey(std::string_view key) {
  return canonicalName(std::string(key));
}

RandomSequence
RandomSequences::createSequence(std::string_view normalizedKey,
                                std::int64_t worldSeed, std::int32_t salt,
                                bool includeWorldSeed,
                                bool includeSequenceId) const noexcept {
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
  RandomSequence &seq = getOrCreateSequence(key, worldSeed);
  return DirtyMarkingRandomSource(this, &seq.random());
}

const RandomSequence *RandomSequences::find(std::string_view key) const {
  const std::string normalized = normalizeKey(key);
  const auto it = sequences_.find(normalized);
  return it == sequences_.end() ? nullptr : &it->second;
}

int RandomSequences::clear() {
  const int count = static_cast<int>(sequences_.size());
  sequences_.clear();
  if (count > 0)
    dirty_ = true;
  return count;
}

void RandomSequences::reset(std::string_view key, std::int64_t worldSeed) {
  std::string normalized = normalizeKey(key);
  RandomSequence seq = createSequence(normalized, worldSeed, salt_,
                                      includeWorldSeed_, includeSequenceId_);
  sequences_.insert_or_assign(std::move(normalized), std::move(seq));
  dirty_ = true;
}

void RandomSequences::reset(std::string_view key, std::int64_t worldSeed,
                            std::int32_t salt, bool includeWorldSeed,
                            bool includeSequenceId) {
  std::string normalized = normalizeKey(key);
  RandomSequence seq = createSequence(normalized, worldSeed, salt,
                                      includeWorldSeed, includeSequenceId);
  sequences_.insert_or_assign(std::move(normalized), std::move(seq));
  dirty_ = true;
}

RandomSequences RandomSequences::fromNbt(const nbt::RootTag &root) {
  if (root.value.type != 10)
    throw nbt::Error("random_sequences root must be a compound");
  const nbt::Tag *version = root.value.get("DataVersion");
  if (!version || version->type != 3 || version->number != kDataVersion) {
    throw nbt::Error(
        "unsupported random_sequences DataVersion (expected 26.1: 4786)");
  }
  const nbt::Tag *data = root.value.get("data");
  if (!data || data->type != 10)
    throw nbt::Error("missing or invalid random_sequences data");

  const nbt::Tag *saltTag = data->get("salt");
  if (!saltTag || saltTag->type != 3)
    throw nbt::Error("missing or invalid random_sequences.salt");
  const std::int32_t salt = static_cast<std::int32_t>(saltTag->number);

  auto readOptionalBool = [&](const char *field, bool fallback) -> bool {
    const nbt::Tag *t = data->get(field);
    if (!t)
      return fallback;
    if (t->type != 1 || (t->number != 0 && t->number != 1))
      throw nbt::Error(std::string("invalid random_sequences.") + field);
    return t->number != 0;
  };

  const bool includeWorldSeed = readOptionalBool("include_world_seed", true);
  const bool includeSequenceId = readOptionalBool("include_sequence_id", true);

  RandomSequences out(salt, includeWorldSeed, includeSequenceId);
  out.document_ = root;

  const nbt::Tag *seqsTag = data->get("sequences");
  if (!seqsTag || seqsTag->type != 10)
    throw nbt::Error("missing or invalid random_sequences.sequences");

  for (const auto &[rawKey, entry] : seqsTag->compound) {
    if (entry.type != 10)
      throw nbt::Error("invalid random sequence entry: " + rawKey);
    const nbt::Tag *sourceTag = entry.get("source");
    if (!sourceTag)
      throw nbt::Error("missing random sequence source: " + rawKey);
    std::int64_t seedLo = 0;
    std::int64_t seedHi = 0;
    if (sourceTag->type == 12) {
      if (sourceTag->longs.size() != 2)
        throw nbt::Error("random sequence source must have 2 longs: " + rawKey);
      seedLo = sourceTag->longs[0];
      seedHi = sourceTag->longs[1];
    } else if (sourceTag->type == 9) {
      if (sourceTag->list.size() != 2 || sourceTag->list[0].type != 4 ||
          sourceTag->list[1].type != 4) {
        throw nbt::Error("random sequence source list must have 2 longs: " +
                         rawKey);
      }
      seedLo = sourceTag->list[0].number;
      seedHi = sourceTag->list[1].number;
    } else {
      throw nbt::Error("invalid random sequence source tag type: " + rawKey);
    }
    out.sequences_.emplace(
        normalizeKey(rawKey),
        RandomSequence(worldgen::XoroshiroRandomSource(seedLo, seedHi)));
  }

  out.dirty_ = false;
  return out;
}

RandomSequences RandomSequences::load(const std::filesystem::path &path) {
  if (!std::filesystem::exists(path))
    return RandomSequences{};
  const auto bytes = readBinaryFile(path);
  const bool gzip = bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
  const nbt::RootTag root =
      nbt::parseRoot(gzip ? nbt::decompress(bytes, 31) : bytes);
  return fromNbt(root);
}

nbt::RootTag RandomSequences::toNbt() const {
  nbt::RootTag doc =
      document_.value.type == 10 ? document_ : emptyRandomSequencesDocument();
  nbt::Tag version;
  version.type = 3;
  version.number = kDataVersion;
  setCompoundField(doc.value, "DataVersion", std::move(version));

  nbt::Tag *data = doc.value.get("data");
  if (!data || data->type != 10) {
    nbt::Tag created;
    created.type = 10;
    setCompoundField(doc.value, "data", std::move(created));
    data = doc.value.get("data");
  }

  nbt::Tag saltTag;
  saltTag.type = 3;
  saltTag.number = salt_;
  setCompoundField(*data, "salt", std::move(saltTag));

  nbt::Tag includeSeedTag;
  includeSeedTag.type = 1;
  includeSeedTag.number = includeWorldSeed_ ? 1 : 0;
  setCompoundField(*data, "include_world_seed", std::move(includeSeedTag));

  nbt::Tag includeIdTag;
  includeIdTag.type = 1;
  includeIdTag.number = includeSequenceId_ ? 1 : 0;
  setCompoundField(*data, "include_sequence_id", std::move(includeIdTag));

  nbt::Tag seqsCompound;
  seqsCompound.type = 10;
  for (const auto &[key, seq] : sequences_) {
    nbt::Tag entry;
    entry.type = 10;
    nbt::Tag source;
    source.type = 12;
    source.longs = {seq.random().engine().seedLo(),
                    seq.random().engine().seedHi()};
    setCompoundField(entry, "source", std::move(source));
    setCompoundField(seqsCompound, key, std::move(entry));
  }
  setCompoundField(*data, "sequences", std::move(seqsCompound));
  return doc;
}

bool RandomSequences::saveIfDirty(const std::filesystem::path &path) {
  if (!dirty_)
    return false;
  document_ = toNbt();
  const auto encoded = nbt::compress(nbt::writeRoot(document_), 31);
  writeGzipAtomic(path, encoded);
  dirty_ = false;
  return true;
}

} // namespace redstone
