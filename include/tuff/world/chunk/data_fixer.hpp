#pragma once

#include "tuff/core/nbt.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

inline constexpr std::int32_t kCurrentDataVersion = 4786;

enum class FixDomain : std::uint8_t {
  Chunk,
  LevelDat,
  Entity,
  BlockEntity,
  ItemStack,
  SavedData,
};

class DataFixer;

struct FixContext {
  std::int32_t sourceVersion = 0;
  std::int32_t targetVersion = kCurrentDataVersion;
  const DataFixer *fixer = nullptr;
  std::string_view dataId = {};
};

struct FixStep {
  std::int32_t version = 0;
  FixDomain domain = FixDomain::Chunk;
  std::string name;
  std::function<void(nbt::Tag &root, const FixContext &ctx)> apply;
};

// Versioned DataFixer migration pipeline targeting Minecraft 26.1 (DataVersion 4786).
//
// Ordered steps run only when the loaded DataVersion is strictly below `targetVersion`,
// guaranteeing zero work / byte-identical pass-through for native 26.1 saves.
class DataFixer {
public:
  DataFixer() = default;

  static DataFixer createDefault();
  static const DataFixer &defaultFixer();

  void registerFix(FixStep step);
  const std::vector<FixStep> &steps() const noexcept { return steps_; }

  // Extracts DataVersion from `root` for `domain` if valid/determinable.
  // Returns std::nullopt when DataVersion is missing (except pre-1.9 Level-wrapped
  // chunks or LevelDat.Data containers, which infer sourceVersion = 0) or non-numeric.
  static std::optional<std::int32_t> extractDataVersion(const nbt::Tag &root,
                                                        FixDomain domain);

  // Upgrades `root` in-place from its detected DataVersion up to `targetVersion`.
  // Returns true if migrated; false if already >= targetVersion or unmigratable.
  bool upgrade(FixDomain domain, nbt::Tag &root,
               std::int32_t targetVersion = kCurrentDataVersion) const;

  // Upgrades `root` in-place assuming `sourceVersion` up to `targetVersion`.
  // Useful for sub-objects (nested entities, block entities, item stacks) whose
  // version comes from an enclosing chunk/file header.
  bool upgradeWithVersion(FixDomain domain, nbt::Tag &root,
                          std::int32_t sourceVersion,
                          std::int32_t targetVersion = kCurrentDataVersion,
                          bool writeDataVersion = false) const;

  // Default-registry helpers used by chunk/level/entity loaders.
  static bool upgradeChunkNbt(nbt::Tag &root,
                              std::string_view dimensionId = {});
  static bool upgradeChunkNbt(nbt::RootTag &root,
                              std::string_view dimensionId = {});
  static bool upgradeLevelDatNbt(nbt::Tag &root);
  static bool upgradeLevelDatNbt(nbt::RootTag &root);
  static bool upgradeEntityNbt(nbt::Tag &root);
  static bool upgradeEntityNbt(nbt::RootTag &root);
  static bool upgradeEntityChunkNbt(nbt::Tag &root);
  static bool upgradeEntityChunkNbt(nbt::RootTag &root);
  static bool upgradeBlockEntityNbt(nbt::Tag &root);
  static bool upgradeItemStackNbt(nbt::Tag &root);
  static bool upgradeSavedDataNbt(nbt::Tag &root,
                                  std::string_view dataId = {});
  static bool upgradeSavedDataNbt(nbt::RootTag &root,
                                  std::string_view dataId = {});

  // Extracts readable text or compact JSON string from either TAG_String or
  // 26.1 text-component TAG_Compound (returns std::nullopt for other tag types).
  static std::optional<std::string>
  textComponentTagToString(const nbt::Tag &tag);

private:
  std::vector<FixStep> steps_;
};

} // namespace tuff
