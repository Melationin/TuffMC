#include "tuff/world/block/block_tags.hpp"

namespace tuff {
namespace {

const CompiledTagRegistry &publishedVanillaBlocks() noexcept {
  const auto &blocks = vanillaTagBundle()->blocks;
  static const bool kPublished = [&]() noexcept {
    detail::gBlockTagWords = blocks.wordsPerTag();
    detail::gBlockTagCount = blocks.builtinTagCount();
    detail::gBlockTagMaxBlockIndex = blocks.maxElemIndex();
    detail::gBlockTagBitsets.store(blocks.bitsetData(),
                                   std::memory_order_release);
    return true;
  }();
  (void)kPublished;
  return blocks;
}

} // namespace

namespace detail {
std::atomic<const std::uint64_t *> gBlockTagBitsets{nullptr};
std::size_t gBlockTagWords = 0;
std::uint16_t gBlockTagCount = 0;
std::uint32_t gBlockTagMaxBlockIndex = 0;

bool blockHasTagIdSlow(const Block &block, std::uint16_t tagId) noexcept {
  const auto &blocks = publishedVanillaBlocks();
  if (tagId >= blocks.builtinTagCount())
    return false;
  return blocks.contains(tagId, block.index());
}
} // namespace detail

std::uint16_t findBlockTagId(std::string_view tag) noexcept {
  const auto &blocks = publishedVanillaBlocks();
  const auto slot = blocks.findTagSlot(tag);
  if (!slot || *slot >= blocks.builtinTagCount())
    return kInvalidBlockTagId;
  return *slot;
}

std::optional<bool> blockHasTag(const Block &block, std::string_view tag) {
  return publishedVanillaBlocks().contains(tag, block.index());
}

std::optional<bool> blockHasTag(const BlockState &state, std::string_view tag) {
  return blockHasTag(state.block(), tag);
}

BlockTagRegistry::BlockTagRegistry() : bundle_(vanillaTagBundle()) {}

BlockTagRegistry::BlockTagRegistry(std::shared_ptr<const WorldTagBundle> bundle)
    : bundle_(bundle ? std::move(bundle) : vanillaTagBundle()) {}

std::optional<bool> BlockTagRegistry::contains(std::string_view tag,
                                               std::string_view block) const {
  return bundle_->blocks.containsByName(tag, block);
}

BlockTagRegistry::ReloadResult
BlockTagRegistry::reload(const std::vector<std::filesystem::path> &packs) {
  auto next = reloadWorldTagBundle(packs);
  ReloadResult result;
  result.applied = next.applied;
  result.diagnostics = std::move(next.diagnostics);
  if (next.applied && next.bundle)
    bundle_ = std::move(next.bundle);
  return result;
}

} // namespace tuff
