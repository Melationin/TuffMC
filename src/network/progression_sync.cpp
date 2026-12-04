#include "tuff/network/progression_sync.hpp"

#include "tuff/core/nbt.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_wire_codec.hpp"

#include <algorithm>
#include <limits>
#include <string_view>

namespace tuff::net {
namespace {

std::string normalizeId(std::string_view id) {
  if (id.empty())
    return {};
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  std::string out;
  out.reserve(10 + id.size());
  out.append("minecraft:");
  out.append(id);
  return out;
}

void writeComponentText(Writer &out, std::string_view text) {
  if (text.size() > std::numeric_limits<std::uint16_t>::max())
    throw ProtocolError("component text too long");
  out.u8(8); // TAG_String
  out.i16(static_cast<std::int16_t>(static_cast<std::uint16_t>(text.size())));
  out.raw({reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
}

void writeAdvancementComponent(Writer &out, const nbt::Tag &tag,
                               std::string_view fallbackText,
                               bool isTranslation) {
  if (!tag.isEnd()) {
    const std::vector<std::uint8_t> encoded = nbt::writeNetworkAny(tag);
    out.raw(encoded);
    return;
  }
  if (isTranslation) {
    nbt::Tag comp = nbt::Tag::makeCompound();
    comp.put("translate", nbt::Tag::makeString(fallbackText));
    const std::vector<std::uint8_t> encoded = nbt::writeNetworkAny(comp);
    out.raw(encoded);
    return;
  }
  writeComponentText(out, fallbackText);
}

void writeItemStackTemplate(Writer &out, const Registry &registry,
                            std::string_view itemId, int count,
                            const std::map<std::string, nbt::Tag> &components) {
  int numericId = registry.tryItemId(normalizeId(itemId));
  if (numericId < 0)
    numericId = registry.itemId("minecraft:stone");
  out.varInt(numericId);
  out.varInt(std::max(1, count));
  if (components.empty()) {
    out.varInt(0);
    out.varInt(0);
  } else {
    ItemComponentData compData;
    compData.extraComponents = components;
    writeComponentPatch(out, registry, compData);
  }
}

void writeItemStackTemplate(Writer &out, const Registry &registry,
                            const tuff::ItemStack &stack) {
  if (stack.empty())
    throw ProtocolError("ItemStackTemplate cannot be empty");
  out.varInt(registry.itemId(stack.item()));
  out.varInt(std::max(1, stack.count));
  if (stack.components) {
    writeComponentPatch(out, registry, *stack.components);
  } else {
    out.varInt(0);
    out.varInt(0);
  }
}

void writeSlotDisplay(Writer &out, const Registry &registry,
                      const SlotDisplay &slot) {
  out.varInt(static_cast<std::int32_t>(slot.kind));
  switch (slot.kind) {
  case SlotDisplayKind::Empty:
  case SlotDisplayKind::AnyFuel:
    break;
  case SlotDisplayKind::WithAnyPotion:
    if (slot.children.empty())
      throw ProtocolError("WithAnyPotion SlotDisplay missing child");
    writeSlotDisplay(out, registry, slot.children[0]);
    break;
  case SlotDisplayKind::OnlyWithComponent: {
    if (slot.children.empty())
      throw ProtocolError("OnlyWithComponent SlotDisplay missing source");
    writeSlotDisplay(out, registry, slot.children[0]);
    const auto cid = dataComponentIdByName(normalizeId(slot.componentName));
    if (!cid) {
      throw ProtocolError("unknown data component in SlotDisplay: " +
                          slot.componentName);
    }
    out.varInt(*cid);
    break;
  }
  case SlotDisplayKind::Item:
    out.varInt(registry.itemId(normalizeId(slot.itemId)));
    break;
  case SlotDisplayKind::ItemStack:
    writeItemStackTemplate(out, registry, slot.itemStack);
    break;
  case SlotDisplayKind::Tag:
    out.string(normalizeId(slot.tag));
    break;
  case SlotDisplayKind::Dyed:
  case SlotDisplayKind::WithRemainder:
    if (slot.children.size() < 2)
      throw ProtocolError("binary SlotDisplay missing operands");
    writeSlotDisplay(out, registry, slot.children[0]);
    writeSlotDisplay(out, registry, slot.children[1]);
    break;
  case SlotDisplayKind::SmithingTrim: {
    if (slot.children.size() < 2)
      throw ProtocolError("SmithingTrim SlotDisplay missing base/material");
    writeSlotDisplay(out, registry, slot.children[0]);
    writeSlotDisplay(out, registry, slot.children[1]);
    const int patternId = registry.trimPatternId(normalizeId(slot.trimPattern));
    if (patternId < 0) {
      throw ProtocolError("unknown trim pattern in SlotDisplay: " +
                          slot.trimPattern);
    }
    // TrimPattern.STREAM_CODEC uses ByteBufCodecs.holder -> registryId + 1
    out.varInt(patternId + 1);
    break;
  }
  case SlotDisplayKind::Composite:
    out.varInt(static_cast<std::int32_t>(slot.children.size()));
    for (const auto &child : slot.children)
      writeSlotDisplay(out, registry, child);
    break;
  }
}

void writeRecipeDisplay(Writer &out, const Registry &registry,
                        const RecipeDisplay &disp) {
  out.varInt(static_cast<std::int32_t>(disp.kind));
  switch (disp.kind) {
  case RecipeDisplayKind::CraftingShapeless:
    out.varInt(static_cast<std::int32_t>(disp.ingredients.size()));
    for (const auto &ing : disp.ingredients)
      writeSlotDisplay(out, registry, ing);
    writeSlotDisplay(out, registry, disp.result);
    writeSlotDisplay(out, registry, disp.craftingStation);
    break;
  case RecipeDisplayKind::CraftingShaped:
    if (static_cast<int>(disp.ingredients.size()) != disp.width * disp.height) {
      throw ProtocolError(
          "ShapedCraftingRecipeDisplay ingredients size != width * height");
    }
    out.varInt(disp.width);
    out.varInt(disp.height);
    out.varInt(static_cast<std::int32_t>(disp.ingredients.size()));
    for (const auto &ing : disp.ingredients)
      writeSlotDisplay(out, registry, ing);
    writeSlotDisplay(out, registry, disp.result);
    writeSlotDisplay(out, registry, disp.craftingStation);
    break;
  case RecipeDisplayKind::Furnace:
    writeSlotDisplay(out, registry, disp.input);
    writeSlotDisplay(out, registry, disp.fuel);
    writeSlotDisplay(out, registry, disp.result);
    writeSlotDisplay(out, registry, disp.craftingStation);
    out.varInt(disp.duration);
    out.f32(disp.experience);
    break;
  case RecipeDisplayKind::Stonecutter:
    writeSlotDisplay(out, registry, disp.input);
    writeSlotDisplay(out, registry, disp.result);
    writeSlotDisplay(out, registry, disp.craftingStation);
    break;
  case RecipeDisplayKind::Smithing:
    writeSlotDisplay(out, registry, disp.templateSlot);
    writeSlotDisplay(out, registry, disp.baseSlot);
    writeSlotDisplay(out, registry, disp.additionSlot);
    writeSlotDisplay(out, registry, disp.result);
    writeSlotDisplay(out, registry, disp.craftingStation);
    break;
  }
}

void writeIngredientHolderSet(Writer &out, const Registry &registry,
                              const RecipeIngredientWire &ing) {
  if (ing.tag.has_value()) {
    out.varInt(0);
    out.string(normalizeId(*ing.tag));
  } else {
    out.varInt(static_cast<std::int32_t>(ing.items.size()) + 1);
    for (const auto &itemId : ing.items)
      out.varInt(registry.itemId(normalizeId(itemId)));
  }
}

int statValueRegistryId(const ProtocolData &protocol, StatCategory cat,
                        std::string_view key) {
  const std::string norm = normalizeId(key);
  switch (cat) {
  case StatCategory::Mined: {
    const auto it = protocol.blockIds.find(norm);
    if (it == protocol.blockIds.end())
      throw ProtocolError("unknown block for mined stat: " + norm);
    return it->second;
  }
  case StatCategory::Crafted:
  case StatCategory::Used:
  case StatCategory::Broken:
  case StatCategory::PickedUp:
  case StatCategory::Dropped:
    return protocol.registry.itemId(norm);
  case StatCategory::Killed:
  case StatCategory::KilledBy:
    return protocol.registry.entityTypeId(norm);
  case StatCategory::Custom: {
    const auto id = customStatProtocolId(norm);
    if (!id)
      throw ProtocolError("unknown custom stat: " + norm);
    return *id;
  }
  }
  throw ProtocolError("unknown stat category");
}

} // namespace

// ---------------------------------------------------------------------------
// Clientbound Encoders
// ---------------------------------------------------------------------------

Bytes encodeUpdateAdvancements(const ProtocolData &protocol, bool reset,
                               const PlayerAdvancements &advancements,
                               const AdvancementRegistry &registry,
                               bool showAdvancements) {
  const AdvancementSyncUpdate update =
      advancements.buildSyncSnapshot(registry, reset);
  return encodeUpdateAdvancements(protocol, update, registry, showAdvancements);
}

Bytes encodeUpdateAdvancements(const ProtocolData &protocol,
                               const AdvancementSyncUpdate &update,
                               const AdvancementRegistry &registry,
                               bool showAdvancements) {
  Writer out;
  out.bool_(update.reset);

  std::vector<const tuff::adv::AdvancementDefinition *> addedDefs;
  addedDefs.reserve(update.added.size());
  for (const auto &id : update.added) {
    if (const tuff::adv::AdvancementDefinition *def = registry.get(id))
      addedDefs.push_back(def);
  }

  out.varInt(static_cast<std::int32_t>(addedDefs.size()));
  for (const tuff::adv::AdvancementDefinition *def : addedDefs) {
    out.string(def->id);
    out.bool_(def->parent.has_value());
    if (def->parent)
      out.string(*def->parent);

    out.bool_(def->display.has_value());
    if (def->display) {
      const AdvancementDisplay &disp = *def->display;
      writeAdvancementComponent(out, disp.titleComponent, disp.title,
                                disp.titleIsTranslation);
      writeAdvancementComponent(out, disp.descriptionComponent,
                                disp.description, disp.descriptionIsTranslation);
      writeItemStackTemplate(out, protocol.registry, disp.iconItem,
                             disp.iconCount, disp.iconComponents);
      out.varInt(static_cast<std::int32_t>(disp.frame));
      std::int32_t flags = 0;
      if (disp.background.has_value())
        flags |= 0x01;
      if (disp.showToast)
        flags |= 0x02;
      if (disp.hidden)
        flags |= 0x04;
      out.i32(flags);
      if (disp.background)
        out.string(*disp.background);
      out.f32(disp.x);
      out.f32(disp.y);
    }

    const auto reqs = def->effectiveRequirements();
    out.varInt(static_cast<std::int32_t>(reqs.size()));
    for (const auto &clause : reqs) {
      out.varInt(static_cast<std::int32_t>(clause.size()));
      for (const auto &cname : clause)
        out.string(cname);
    }
    out.bool_(def->sendsTelemetry);
  }

  out.varInt(static_cast<std::int32_t>(update.removed.size()));
  for (const auto &remId : update.removed)
    out.string(remId);

  out.varInt(static_cast<std::int32_t>(update.progress.size()));
  for (const auto &[advId, prog] : update.progress) {
    out.string(advId);
    out.varInt(static_cast<std::int32_t>(prog.criteria.size()));
    for (const auto &[cname, crit] : prog.criteria) {
      out.string(cname);
      out.bool_(crit.granted);
      if (crit.granted)
        out.i64(crit.obtainedEpochMillis);
    }
  }

  out.bool_(showAdvancements);
  return frame(protocol.packet("play", "clientbound", "update_advancements"),
               out.data);
}

Bytes encodeAwardStats(const ProtocolData &protocol,
                       const ServerStatsCounter &stats) {
  const auto dirty = stats.dirtySnapshotView();
  return encodeAwardStats(protocol, dirty);
}

Bytes encodeAwardStats(const ProtocolData &protocol,
                       std::span<const StatEntry> entries) {
  Writer out;
  out.varInt(static_cast<std::int32_t>(entries.size()));
  for (const auto &entry : entries) {
    out.varInt(statCategoryProtocolId(entry.category));
    out.varInt(statValueRegistryId(protocol, entry.category, entry.key));
    out.varInt(entry.value);
  }
  return frame(protocol.packet("play", "clientbound", "award_stats"), out.data);
}

Bytes encodeRecipeBookSettings(const ProtocolData &protocol,
                               const ServerRecipeBook &recipeBook) {
  return encodeRecipeBookSettings(protocol, recipeBook.settings());
}

Bytes encodeRecipeBookSettings(const ProtocolData &protocol,
                               const RecipeBookSettings &settings) {
  Writer out;
  for (std::size_t i = 0; i < kRecipeBookTypeCount; ++i) {
    const auto type = static_cast<RecipeBookType>(i);
    out.bool_(settings.isOpen(type));
    out.bool_(settings.isFiltering(type));
  }
  return frame(protocol.packet("play", "clientbound", "recipe_book_settings"),
               out.data);
}

Bytes encodeRecipeBookAdd(const ProtocolData &protocol,
                          const std::vector<RecipeDisplayEntry> &entries,
                          bool replace) {
  Writer out;
  out.varInt(static_cast<std::int32_t>(entries.size()));
  for (const auto &entry : entries) {
    out.varInt(entry.id);
    writeRecipeDisplay(out, protocol.registry, entry.display);
    out.varInt(entry.group.has_value() ? (*entry.group + 1) : 0);
    out.varInt(static_cast<std::int32_t>(entry.category));
    out.bool_(entry.craftingRequirements.has_value());
    if (entry.craftingRequirements) {
      out.varInt(static_cast<std::int32_t>(entry.craftingRequirements->size()));
      for (const auto &ing : *entry.craftingRequirements)
        writeIngredientHolderSet(out, protocol.registry, ing);
    }
    const std::uint8_t flags = static_cast<std::uint8_t>(
        (entry.notification ? 1 : 0) | (entry.highlight ? 2 : 0));
    out.u8(flags);
  }
  out.bool_(replace);
  return frame(protocol.packet("play", "clientbound", "recipe_book_add"),
               out.data);
}

Bytes encodeRecipeBookRemove(const ProtocolData &protocol,
                             const std::vector<std::int32_t> &displayIds) {
  Writer out;
  out.varInt(static_cast<std::int32_t>(displayIds.size()));
  for (const std::int32_t id : displayIds)
    out.varInt(id);
  return frame(protocol.packet("play", "clientbound", "recipe_book_remove"),
               out.data);
}

// ---------------------------------------------------------------------------
// Serverbound Decoders
// ---------------------------------------------------------------------------

RecipeBookChangeSettingsPacket decodeRecipeBookChangeSettings(Reader &in) {
  const std::int32_t typeOrd = in.varInt();
  const auto typeOpt = recipeBookTypeFromOrdinal(typeOrd);
  if (!typeOpt) {
    throw ProtocolError("invalid RecipeBookType ordinal: " +
                        std::to_string(typeOrd));
  }
  RecipeBookChangeSettingsPacket pkt;
  pkt.bookType = *typeOpt;
  pkt.open = in.bool_();
  pkt.filtering = in.bool_();
  return pkt;
}

RecipeBookSeenRecipePacket decodeRecipeBookSeenRecipe(Reader &in) {
  RecipeBookSeenRecipePacket pkt;
  pkt.displayId = in.varInt();
  return pkt;
}

SeenAdvancementsPacket decodeSeenAdvancements(Reader &in) {
  const std::int32_t actionOrd = in.varInt();
  if (actionOrd < 0 || actionOrd > 1) {
    throw ProtocolError("invalid SeenAdvancements action: " +
                        std::to_string(actionOrd));
  }
  SeenAdvancementsPacket pkt;
  pkt.action = static_cast<SeenAdvancementsAction>(actionOrd);
  if (pkt.action == SeenAdvancementsAction::OpenedTab)
    pkt.tab = in.string();
  return pkt;
}

PlaceRecipePacket decodePlaceRecipe(Reader &in) {
  PlaceRecipePacket pkt;
  pkt.containerId = in.varInt();
  pkt.recipeDisplayId = in.varInt();
  pkt.useMaxItems = in.bool_();
  return pkt;
}

} // namespace tuff::net
