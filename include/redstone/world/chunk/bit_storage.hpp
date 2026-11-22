#pragma once
// 编译期固定位宽与长度的打包位存储（`FixedBitStorage<Bits, Size>`），
// 对齐原版 `SimpleBitStorage` 的非跨字打包布局：每个 64 位字存放整数个值，无堆分配、无运行期 `idiv`。

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace redstone {

template <int Bits, std::size_t Size> class FixedBitStorage {
public:
  static_assert(Bits >= 1 && Bits <= 32,
                "FixedBitStorage Bits must be in [1, 32]");
  static_assert(Size > 0, "FixedBitStorage Size must be positive");

  static constexpr int kBits = Bits;
  static constexpr std::size_t kSize = Size;
  static constexpr int kValuesPerLong = 64 / Bits;
  static constexpr std::size_t kWordCount =
      (Size + static_cast<std::size_t>(kValuesPerLong) - 1u) /
      static_cast<std::size_t>(kValuesPerLong);
  static constexpr std::uint64_t kMask =
      (Bits == 64) ? ~0ull : ((std::uint64_t{1} << Bits) - 1ull);

  static constexpr int getFromWords(const std::uint64_t *words,
                                    int index) noexcept {
    const std::size_t uindex = static_cast<std::size_t>(index);
    const std::size_t cell = uindex / static_cast<std::size_t>(kValuesPerLong);
    const int bit =
        static_cast<int>(uindex % static_cast<std::size_t>(kValuesPerLong)) *
        kBits;
    return static_cast<int>((words[cell] >> bit) & kMask);
  }

  static constexpr void setInWords(std::uint64_t *words, int index,
                                   int value) noexcept {
    const std::size_t uindex = static_cast<std::size_t>(index);
    const std::size_t cell = uindex / static_cast<std::size_t>(kValuesPerLong);
    const int bit =
        static_cast<int>(uindex % static_cast<std::size_t>(kValuesPerLong)) *
        kBits;
    std::uint64_t &word = words[cell];
    word = (word & ~(kMask << bit)) |
           ((static_cast<std::uint64_t>(value) & kMask) << bit);
  }

  constexpr int get(int index) const noexcept {
    return getFromWords(data_.data(), index);
  }

  constexpr void set(int index, int value) noexcept {
    setInWords(data_.data(), index, value);
  }

  constexpr void clear() noexcept { data_.fill(0); }

  constexpr std::span<const std::uint64_t> rawData() const noexcept {
    return data_;
  }
  constexpr std::span<std::uint64_t> rawDataMut() noexcept { return data_; }
  constexpr const std::array<std::uint64_t, kWordCount> &
  words() const noexcept {
    return data_;
  }
  constexpr std::size_t wordCount() const noexcept { return kWordCount; }

private:
  std::array<std::uint64_t, kWordCount> data_{};
};

} // namespace redstone
