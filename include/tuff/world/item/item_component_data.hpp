#pragma once
// 稀疏 DataComponentPatch 实现（对齐 Minecraft 26.1）：
// `ItemComponentData` 仅占 48 字节（128-bit 位图 + 按 ComponentId 升序排列的 40B PatchEntry 数组
// + 8B 未知自定义补丁指针），大结构体自动装箱，未修改组件零占用。
#include "tuff/core/nbt.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/item/component_id.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/engine_types.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace tuff {

// 值语义的堆装箱指针（8 字节）：用于将 >32B 的低频组件移出 PatchEntry 内联存储，
// 保持 ItemComponentData 写时拷贝（COW）的深拷贝语义。
template <typename T>
class CopyableBox {
public:
  CopyableBox() = default;
  explicit CopyableBox(T value)
      : ptr_(std::make_unique<T>(std::move(value))) {}
  CopyableBox(const CopyableBox &other)
      : ptr_(other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr) {}
  CopyableBox(CopyableBox &&) noexcept = default;
  CopyableBox &operator=(const CopyableBox &other) {
    if (this == &other)
      return *this;
    if (other.ptr_) {
      if (ptr_)
        *ptr_ = *other.ptr_;
      else
        ptr_ = std::make_unique<T>(*other.ptr_);
    } else {
      ptr_.reset();
    }
    return *this;
  }
  CopyableBox &operator=(CopyableBox &&) noexcept = default;
  ~CopyableBox() = default;

  explicit operator bool() const noexcept { return static_cast<bool>(ptr_); }
  T *get() noexcept { return ptr_.get(); }
  const T *get() const noexcept { return ptr_.get(); }
  T &operator*() noexcept { return *ptr_; }
  const T &operator*() const noexcept { return *ptr_; }
  T *operator->() noexcept { return ptr_.get(); }
  const T *operator->() const noexcept { return ptr_.get(); }

  bool operator==(const CopyableBox &other) const {
    if (ptr_ == other.ptr_)
      return true;
    if (!ptr_ || !other.ptr_)
      return false;
    return *ptr_ == *other.ptr_;
  }

private:
  std::unique_ptr<T> ptr_;
};

// 空标记组件值（如 minecraft:unbreakable）。
struct UnitComponent {
  bool operator==(const UnitComponent &) const = default;
};

using EnchantmentMap = std::map<std::string, int>;
using BlockStateMap = std::map<std::string, std::string>;
using ItemStackList = std::vector<ItemStack>;

// 药水内容组件（对应 26.1 `PotionContents`）。
struct PotionContentsData {
  std::string potionId;
  std::optional<std::int32_t> customColor;
  std::vector<MobEffectInstance> customEffects;
  std::optional<std::string> customName;

  bool empty() const noexcept {
    return potionId.empty() && !customColor && customEffects.empty() &&
           !customName;
  }
  bool operator==(const PotionContentsData &) const = default;
};

// 可写书内容组件（对应 26.1 `WritableBookContent`）。
struct WritableBookContent {
  std::vector<std::string> pages;
  std::vector<std::optional<std::string>> filteredPages;

  bool empty() const noexcept {
    return pages.empty() && filteredPages.empty();
  }
  bool operator==(const WritableBookContent &) const = default;
};

// 成书内容组件（对应 26.1 `WrittenBookContent`）。
struct WrittenBookContent {
  std::string title;
  std::string author;
  int generation = 0;
  std::vector<std::string> pages;
  bool resolved = false;
  std::optional<std::string> filteredTitle{};
  // Indexed by page when populated. Plain raw pages use the pages vector.
  std::vector<std::optional<nbt::Tag>> rawPageTags{};
  std::vector<std::optional<nbt::Tag>> filteredPageTags{};
  bool operator==(const WrittenBookContent &) const = default;
};

// 磁石指南针追踪目标组件（对应 26.1 `LodestoneTracker`）。
struct LodestoneTracker {
  struct GlobalPos {
    std::string dimension;
    Pos pos{};
    bool operator==(const GlobalPos &) const = default;
  };
  std::optional<GlobalPos> target;
  bool tracked = true;
  bool operator==(const LodestoneTracker &) const = default;
};

// 烟火之星爆炸形态组件（对应 26.1 `FireworkExplosion`）。
struct FireworkExplosionData {
  std::uint8_t shape = 0;
  std::vector<std::int32_t> colors;
  std::vector<std::int32_t> fadeColors;
  bool hasTrail = false;
  bool hasTwinkle = false;
  bool operator==(const FireworkExplosionData &) const = default;
};

// 烟花火箭组件（对应 26.1 `Fireworks`）。
struct FireworksData {
  std::uint8_t flightDuration = 1;
  std::vector<FireworkExplosionData> explosions;
  bool operator==(const FireworksData &) const = default;
};

// 物品冷却组件（对应 26.1 `UseCooldown`）。
struct UseCooldownData {
  float seconds = 0.0f;
  std::optional<std::string> cooldownGroup;
  bool operator==(const UseCooldownData &) const = default;
};

// PatchEntry 中存储的值类型标签。
enum class ComponentValueKind : std::uint8_t {
  Removed = 0,
  Unit = 1,
  Int32 = 2,
  Uint32 = 3,
  String = 4,
  NbtTag = 5,
  ItemStackList = 6,
  EnchantmentMap = 7,
  BlockStateMap = 8,
  PotionContents = 9,
  WritableBook = 10,
  WrittenBook = 11,
  LodestoneTracker = 12,
  FireworkExplosion = 13,
  Fireworks = 14,
  UseCooldown = 15,
};

// 编译期组件类型映射：将每个 ComponentId 静态绑定到其值类型与存储类别。
template <ComponentId Id>
struct ComponentTraits {
  using Type = nbt::Tag;
  static constexpr ComponentValueKind kKind = ComponentValueKind::NbtTag;
  static constexpr bool kBoxed = false;
};

template <> struct ComponentTraits<ComponentId::MaxStackSize> {
  using Type = std::int32_t;
  static constexpr ComponentValueKind kKind = ComponentValueKind::Int32;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::MaxDamage> {
  using Type = std::int32_t;
  static constexpr ComponentValueKind kKind = ComponentValueKind::Int32;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::Damage> {
  using Type = std::int32_t;
  static constexpr ComponentValueKind kKind = ComponentValueKind::Int32;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::Unbreakable> {
  using Type = UnitComponent;
  static constexpr ComponentValueKind kKind = ComponentValueKind::Unit;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::CustomName> {
  using Type = nbt::Tag;
  static constexpr ComponentValueKind kKind = ComponentValueKind::NbtTag;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::ItemName> {
  using Type = nbt::Tag;
  static constexpr ComponentValueKind kKind = ComponentValueKind::NbtTag;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::Enchantments> {
  using Type = EnchantmentMap;
  static constexpr ComponentValueKind kKind = ComponentValueKind::EnchantmentMap;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::RepairCost> {
  using Type = std::int32_t;
  static constexpr ComponentValueKind kKind = ComponentValueKind::Int32;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::UseCooldown> {
  using Type = UseCooldownData;
  static constexpr ComponentValueKind kKind = ComponentValueKind::UseCooldown;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::StoredEnchantments> {
  using Type = EnchantmentMap;
  static constexpr ComponentValueKind kKind = ComponentValueKind::EnchantmentMap;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::DyedColor> {
  using Type = std::uint32_t;
  static constexpr ComponentValueKind kKind = ComponentValueKind::Uint32;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::MapId> {
  using Type = std::int32_t;
  static constexpr ComponentValueKind kKind = ComponentValueKind::Int32;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::ChargedProjectiles> {
  using Type = ItemStackList;
  static constexpr ComponentValueKind kKind = ComponentValueKind::ItemStackList;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::BundleContents> {
  using Type = ItemStackList;
  static constexpr ComponentValueKind kKind = ComponentValueKind::ItemStackList;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::PotionContents> {
  using Type = PotionContentsData;
  static constexpr ComponentValueKind kKind = ComponentValueKind::PotionContents;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::WritableBookContent> {
  using Type = WritableBookContent;
  static constexpr ComponentValueKind kKind = ComponentValueKind::WritableBook;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::WrittenBookContent> {
  using Type = WrittenBookContent;
  static constexpr ComponentValueKind kKind = ComponentValueKind::WrittenBook;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::Instrument> {
  using Type = std::string;
  static constexpr ComponentValueKind kKind = ComponentValueKind::String;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::LodestoneTracker> {
  using Type = LodestoneTracker;
  static constexpr ComponentValueKind kKind = ComponentValueKind::LodestoneTracker;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::FireworkExplosion> {
  using Type = FireworkExplosionData;
  static constexpr ComponentValueKind kKind = ComponentValueKind::FireworkExplosion;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::Fireworks> {
  using Type = FireworksData;
  static constexpr ComponentValueKind kKind = ComponentValueKind::Fireworks;
  static constexpr bool kBoxed = true;
};
template <> struct ComponentTraits<ComponentId::Container> {
  using Type = ItemStackList;
  static constexpr ComponentValueKind kKind = ComponentValueKind::ItemStackList;
  static constexpr bool kBoxed = false;
};
template <> struct ComponentTraits<ComponentId::BlockState> {
  using Type = BlockStateMap;
  static constexpr ComponentValueKind kKind = ComponentValueKind::BlockStateMap;
  static constexpr bool kBoxed = true;
};

constexpr bool isModeledComponentId(ComponentId id) noexcept {
  switch (id) {
  case ComponentId::MaxStackSize:
  case ComponentId::MaxDamage:
  case ComponentId::Damage:
  case ComponentId::Unbreakable:
  case ComponentId::CustomName:
  case ComponentId::ItemName:
  case ComponentId::Enchantments:
  case ComponentId::RepairCost:
  case ComponentId::UseCooldown:
  case ComponentId::StoredEnchantments:
  case ComponentId::DyedColor:
  case ComponentId::MapId:
  case ComponentId::ChargedProjectiles:
  case ComponentId::BundleContents:
  case ComponentId::PotionContents:
  case ComponentId::WritableBookContent:
  case ComponentId::WrittenBookContent:
  case ComponentId::Instrument:
  case ComponentId::LodestoneTracker:
  case ComponentId::FireworkExplosion:
  case ComponentId::Fireworks:
  case ComponentId::Container:
  case ComponentId::BlockState:
    return true;
  default:
    return false;
  }
}

// 单条稀疏补丁记录（固定 40 字节）：32B 内联/装箱载荷 + 1B ComponentId + 1B ValueKind。
struct PatchEntry {
  alignas(8) std::byte storage[32]{};
  ComponentId id = ComponentId::CustomData;
  ComponentValueKind kind = ComponentValueKind::Removed;

  PatchEntry() noexcept = default;
  explicit PatchEntry(ComponentId cid) noexcept
      : id(cid), kind(ComponentValueKind::Removed) {}

  PatchEntry(const PatchEntry &other);
  PatchEntry(PatchEntry &&other) noexcept;
  PatchEntry &operator=(const PatchEntry &other);
  PatchEntry &operator=(PatchEntry &&other) noexcept;
  ~PatchEntry();

  bool isRemoved() const noexcept { return kind == ComponentValueKind::Removed; }

  template <typename T>
  T *rawPtr() noexcept {
    static_assert(sizeof(T) <= 32 && alignof(T) <= 8);
    return std::launder(reinterpret_cast<T *>(storage));
  }
  template <typename T>
  const T *rawPtr() const noexcept {
    static_assert(sizeof(T) <= 32 && alignof(T) <= 8);
    return std::launder(reinterpret_cast<const T *>(storage));
  }

  template <ComponentId Id, typename... Args>
  static PatchEntry make(Args &&...args) {
    using Traits = ComponentTraits<Id>;
    using T = typename Traits::Type;
    PatchEntry e(Id);
    e.kind = Traits::kKind;
    if constexpr (Traits::kBoxed) {
      ::new (static_cast<void *>(e.storage))
          CopyableBox<T>(T(std::forward<Args>(args)...));
    } else if constexpr (!std::is_same_v<T, UnitComponent>) {
      ::new (static_cast<void *>(e.storage)) T(std::forward<Args>(args)...);
    }
    return e;
  }

  static PatchEntry makeNbt(ComponentId cid, nbt::Tag value) {
    PatchEntry e(cid);
    e.kind = ComponentValueKind::NbtTag;
    ::new (static_cast<void *>(e.storage)) nbt::Tag(std::move(value));
    return e;
  }

  template <ComponentId Id>
  const typename ComponentTraits<Id>::Type *asPtr() const noexcept {
    using Traits = ComponentTraits<Id>;
    using T = typename Traits::Type;
    if (kind != Traits::kKind)
      return nullptr;
    if constexpr (Traits::kBoxed) {
      return rawPtr<CopyableBox<T>>()->get();
    } else if constexpr (std::is_same_v<T, UnitComponent>) {
      static constexpr UnitComponent kUnit{};
      return &kUnit;
    } else {
      return rawPtr<T>();
    }
  }

  template <ComponentId Id>
  typename ComponentTraits<Id>::Type *asMutPtr() noexcept {
    using Traits = ComponentTraits<Id>;
    using T = typename Traits::Type;
    if (kind != Traits::kKind)
      return nullptr;
    if constexpr (Traits::kBoxed) {
      return rawPtr<CopyableBox<T>>()->get();
    } else if constexpr (std::is_same_v<T, UnitComponent>) {
      return nullptr;
    } else {
      return rawPtr<T>();
    }
  }

  const nbt::Tag *asNbt() const noexcept {
    return kind == ComponentValueKind::NbtTag ? rawPtr<nbt::Tag>() : nullptr;
  }
  nbt::Tag *asNbtMut() noexcept {
    return kind == ComponentValueKind::NbtTag ? rawPtr<nbt::Tag>() : nullptr;
  }

  bool operator==(const PatchEntry &other) const;
  bool operator!=(const PatchEntry &other) const { return !(*this == other); }

private:
  void destroyValue() noexcept;
  void copyValueFrom(const PatchEntry &other);
  void moveValueFrom(PatchEntry &&other) noexcept;
};

static_assert(sizeof(PatchEntry) == 40, "PatchEntry must remain 40 bytes");

// 非原版（不在 0..109 范围内）的自定义命名空间组件补丁，仅按需堆分配。
struct UnknownPatchData {
  std::map<std::string, nbt::Tag> extraComponents;
  std::vector<std::string> removedComponents;

  bool empty() const noexcept {
    return extraComponents.empty() && removedComponents.empty();
  }
  bool operator==(const UnknownPatchData &other) const;
};

enum class ComponentPatchState : std::uint8_t {
  Absent = 0,
  Removed = 1,
  Present = 2,
};

template <typename T>
struct ComponentPatchQuery {
  ComponentPatchState state = ComponentPatchState::Absent;
  const T *value = nullptr;

  bool isPresent() const noexcept {
    return state == ComponentPatchState::Present;
  }
  bool isRemoved() const noexcept {
    return state == ComponentPatchState::Removed;
  }
  bool isAbsent() const noexcept {
    return state == ComponentPatchState::Absent;
  }
};

// 单个 ItemStack 的稀疏组件补丁（48 字节，对齐 26.1 DataComponentPatch）。
struct ItemComponentData {
  std::array<std::uint64_t, 2> touchedMask{};
  std::vector<PatchEntry> entries;
  CopyableBox<UnknownPatchData> unknownPatch;

  bool empty() const noexcept {
    return entries.empty() && (!unknownPatch || unknownPatch->empty());
  }

  bool hasTouch(ComponentId id) const noexcept {
    const auto raw = static_cast<std::uint8_t>(id);
    if (raw >= kComponentTypeCount)
      return false;
    return (touchedMask[raw >> 6] & (std::uint64_t{1} << (raw & 63))) != 0;
  }

  const PatchEntry *findEntry(ComponentId id) const noexcept {
    if (!hasTouch(id))
      return nullptr;
    for (const PatchEntry &e : entries) {
      if (e.id == id)
        return &e;
      if (e.id > id)
        break;
    }
    return nullptr;
  }

  PatchEntry *findEntryMut(ComponentId id) noexcept {
    if (!hasTouch(id))
      return nullptr;
    for (PatchEntry &e : entries) {
      if (e.id == id)
        return &e;
      if (e.id > id)
        break;
    }
    return nullptr;
  }

  bool has(ComponentId id) const noexcept {
    const PatchEntry *e = findEntry(id);
    return e != nullptr && !e->isRemoved();
  }

  bool isRemoved(ComponentId id) const noexcept {
    const PatchEntry *e = findEntry(id);
    return e != nullptr && e->isRemoved();
  }

  template <ComponentId Id>
  const typename ComponentTraits<Id>::Type *get() const noexcept {
    const PatchEntry *e = findEntry(Id);
    if (!e || e->isRemoved())
      return nullptr;
    return e->asPtr<Id>();
  }

  template <ComponentId Id>
  typename ComponentTraits<Id>::Type *getMut() noexcept {
    PatchEntry *e = findEntryMut(Id);
    if (!e || e->isRemoved())
      return nullptr;
    return e->asMutPtr<Id>();
  }

  template <ComponentId Id>
  ComponentPatchQuery<typename ComponentTraits<Id>::Type>
  query() const noexcept {
    const PatchEntry *e = findEntry(Id);
    if (!e)
      return {ComponentPatchState::Absent, nullptr};
    if (e->isRemoved())
      return {ComponentPatchState::Removed, nullptr};
    return {ComponentPatchState::Present, e->asPtr<Id>()};
  }

  template <ComponentId Id>
  typename ComponentTraits<Id>::Type &
  set(typename ComponentTraits<Id>::Type value) {
    PatchEntry &slot = upsertEntry(PatchEntry::make<Id>(std::move(value)));
    if constexpr (std::is_same_v<typename ComponentTraits<Id>::Type,
                                 UnitComponent>) {
      static UnitComponent kDummy{};
      return kDummy;
    } else {
      return *slot.asMutPtr<Id>();
    }
  }

  template <ComponentId Id>
  typename ComponentTraits<Id>::Type &getOrEmplace() {
    if (auto *existing = getMut<Id>())
      return *existing;
    return set<Id>(typename ComponentTraits<Id>::Type{});
  }

  void markRemoved(ComponentId id) { upsertEntry(PatchEntry(id)); }

  bool unmarkRemoved(ComponentId id) noexcept {
    if (!isRemoved(id))
      return false;
    return clear(id);
  }

  bool clear(ComponentId id) noexcept {
    if (!hasTouch(id))
      return false;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
      if (it->id == id) {
        entries.erase(it);
        clearTouchBit(id);
        return true;
      }
      if (it->id > id)
        break;
    }
    clearTouchBit(id);
    return false;
  }

  // 未显式建模的原版 0..109 组件与自定义命名空间组件的 NBT 访问接口。
  const nbt::Tag *getExtra(ComponentId id) const noexcept {
    const PatchEntry *e = findEntry(id);
    return (e && !e->isRemoved()) ? e->asNbt() : nullptr;
  }
  const nbt::Tag *getExtra(std::string_view key) const noexcept;
  nbt::Tag &setExtra(ComponentId id, nbt::Tag value) {
    PatchEntry &slot = upsertEntry(PatchEntry::makeNbt(id, std::move(value)));
    return *slot.asNbtMut();
  }
  nbt::Tag &setExtra(std::string_view key, nbt::Tag value);
  bool hasExtra(std::string_view key) const noexcept {
    return getExtra(key) != nullptr;
  }
  bool eraseExtra(ComponentId id) noexcept {
    const PatchEntry *e = findEntry(id);
    if (!e || e->kind != ComponentValueKind::NbtTag)
      return false;
    return clear(id);
  }
  bool eraseExtra(std::string_view key) noexcept;
  bool hasAnyExtra() const noexcept;
  std::size_t extraCount() const noexcept;

  template <typename Fn>
  void forEachExtra(Fn &&fn) const {
    for (const PatchEntry &e : entries) {
      if (e.kind == ComponentValueKind::NbtTag &&
          e.id != ComponentId::CustomName && e.id != ComponentId::ItemName) {
        fn(componentNameById(e.id), *e.asNbt());
      }
    }
    if (unknownPatch) {
      for (const auto &[k, v] : unknownPatch->extraComponents) {
        fn(std::string_view(k), v);
      }
    }
  }

  bool isComponentRemoved(std::string_view componentId) const noexcept;
  void markComponentRemoved(std::string_view componentId);
  void unmarkComponentRemoved(std::string_view componentId);
  bool hasAnyRemoved() const noexcept;

  template <typename Fn>
  void forEachRemoved(Fn &&fn) const {
    for (const PatchEntry &e : entries) {
      if (e.isRemoved())
        fn(componentNameById(e.id));
    }
    if (unknownPatch) {
      for (const std::string &k : unknownPatch->removedComponents)
        fn(std::string_view(k));
    }
  }

  // 便捷文本组件读写（统一 CustomName / ItemName 到单条 nbt::Tag）。
  static std::string extractPlainText(const nbt::Tag &tag);
  std::optional<std::string> customNamePlain() const;
  std::optional<std::string> itemNamePlain() const;
  const nbt::Tag *customNameTag() const noexcept {
    return get<ComponentId::CustomName>();
  }
  const nbt::Tag *itemNameTag() const noexcept {
    return get<ComponentId::ItemName>();
  }
  void setCustomName(std::string text);
  void setCustomNameTag(nbt::Tag tag) {
    set<ComponentId::CustomName>(std::move(tag));
  }
  void setItemName(std::string text);
  void setItemNameTag(nbt::Tag tag) {
    set<ComponentId::ItemName>(std::move(tag));
  }

  // 高频标量便捷读取。
  int damageOrZero() const noexcept {
    const auto *p = get<ComponentId::Damage>();
    return p ? *p : 0;
  }
  bool isUnbreakable() const noexcept { return has(ComponentId::Unbreakable); }
  void setUnbreakable(bool v) {
    if (v)
      set<ComponentId::Unbreakable>(UnitComponent{});
    else
      clear(ComponentId::Unbreakable);
  }

  bool operator==(const ItemComponentData &other) const;
  bool operator!=(const ItemComponentData &other) const {
    return !(*this == other);
  }

private:
  void setTouchBit(ComponentId id) noexcept {
    const auto raw = static_cast<std::uint8_t>(id);
    if (raw < kComponentTypeCount)
      touchedMask[raw >> 6] |= (std::uint64_t{1} << (raw & 63));
  }
  void clearTouchBit(ComponentId id) noexcept {
    const auto raw = static_cast<std::uint8_t>(id);
    if (raw < kComponentTypeCount)
      touchedMask[raw >> 6] &= ~(std::uint64_t{1} << (raw & 63));
  }
  PatchEntry &upsertEntry(PatchEntry entry) {
    const ComponentId cid = entry.id;
    setTouchBit(cid);
    auto it = entries.begin();
    while (it != entries.end() && it->id < cid)
      ++it;
    if (it != entries.end() && it->id == cid) {
      *it = std::move(entry);
      return *it;
    }
    return *entries.emplace(it, std::move(entry));
  }
  UnknownPatchData &ensureUnknownPatch() {
    if (!unknownPatch)
      unknownPatch = CopyableBox<UnknownPatchData>(UnknownPatchData{});
    return *unknownPatch;
  }
};

static_assert(sizeof(ItemComponentData) == 48,
              "ItemComponentData must remain 48 bytes");

} // namespace tuff
