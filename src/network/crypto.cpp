#include "tuff/network/crypto.hpp"
#include "picojson.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <random>
#include <stdexcept>
#include <thread>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace tuff::net::crypto {
namespace {

// ---------------------------------------------------------------------------
// CSPRNG 字节填充
// ---------------------------------------------------------------------------
void fillRandomDevice(std::span<std::uint8_t> out) {
  std::random_device rd;
  std::size_t i = 0;
  while (i < out.size()) {
    const std::uint32_t v = rd();
    for (int shift = 0; shift < 32 && i < out.size(); shift += 8)
      out[i++] = static_cast<std::uint8_t>(v >> shift);
  }
}

// ---------------------------------------------------------------------------
// AES-128 正向分组加密（FIPS 197）
// ---------------------------------------------------------------------------
constexpr std::array<std::uint8_t, 256> kAesSbox{{
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b,
    0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
    0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2,
    0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
    0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
    0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14,
    0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
    0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f,
    0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16,
}};

constexpr std::array<std::uint32_t, 11> kAesRcon{{
    0x00000000u,
    0x01000000u,
    0x02000000u,
    0x04000000u,
    0x08000000u,
    0x10000000u,
    0x20000000u,
    0x40000000u,
    0x80000000u,
    0x1b000000u,
    0x36000000u,
}};

constexpr std::uint32_t subWord(std::uint32_t w) noexcept {
  return (std::uint32_t(kAesSbox[(w >> 24) & 0xff]) << 24) |
         (std::uint32_t(kAesSbox[(w >> 16) & 0xff]) << 16) |
         (std::uint32_t(kAesSbox[(w >> 8) & 0xff]) << 8) |
         std::uint32_t(kAesSbox[w & 0xff]);
}

constexpr std::uint8_t xtime(std::uint8_t x) noexcept {
  return static_cast<std::uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
}

std::uint32_t loadBe32(const std::uint8_t *p) noexcept {
  return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
         (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}

void aes128EncryptBlock(const std::array<std::uint32_t, 44> &rk,
                        std::span<const std::uint8_t, 16> in,
                        std::span<std::uint8_t, 16> out) noexcept {
  std::array<std::uint8_t, 16> s{};
  for (std::size_t i = 0; i < 16; ++i)
    s[i] = in[i];

  auto addRoundKey = [&](std::size_t round) {
    for (std::size_t col = 0; col < 4; ++col) {
      const std::uint32_t w = rk[round * 4 + col];
      s[col * 4 + 0] ^= static_cast<std::uint8_t>((w >> 24) & 0xff);
      s[col * 4 + 1] ^= static_cast<std::uint8_t>((w >> 16) & 0xff);
      s[col * 4 + 2] ^= static_cast<std::uint8_t>((w >> 8) & 0xff);
      s[col * 4 + 3] ^= static_cast<std::uint8_t>(w & 0xff);
    }
  };

  addRoundKey(0);
  for (std::size_t round = 1; round <= 10; ++round) {
    for (std::uint8_t &b : s)
      b = kAesSbox[b];

    // ShiftRows (column-major: state[row + 4*col])
    const std::uint8_t t1 = s[1];
    s[1] = s[5];
    s[5] = s[9];
    s[9] = s[13];
    s[13] = t1;

    std::swap(s[2], s[10]);
    std::swap(s[6], s[14]);

    const std::uint8_t t3 = s[15];
    s[15] = s[11];
    s[11] = s[7];
    s[7] = s[3];
    s[3] = t3;

    if (round < 10) {
      for (std::size_t col = 0; col < 4; ++col) {
        const std::size_t i = col * 4;
        const std::uint8_t a = s[i], b = s[i + 1], c = s[i + 2], d = s[i + 3];
        const std::uint8_t t = static_cast<std::uint8_t>(a ^ b ^ c ^ d);
        s[i + 0] = static_cast<std::uint8_t>(a ^ t ^ xtime(a ^ b));
        s[i + 1] = static_cast<std::uint8_t>(b ^ t ^ xtime(b ^ c));
        s[i + 2] = static_cast<std::uint8_t>(c ^ t ^ xtime(c ^ d));
        s[i + 3] = static_cast<std::uint8_t>(d ^ t ^ xtime(d ^ a));
      }
    }
    addRoundKey(round);
  }
  for (std::size_t i = 0; i < 16; ++i)
    out[i] = s[i];
}

// ---------------------------------------------------------------------------
// 便携式大整数算术（32-bit 小端字序 limb，64-bit 乘加无溢出）
// ---------------------------------------------------------------------------
struct BigUint {
  std::vector<std::uint32_t> limbs; // limbs[0] 为最低有效 32 位

  void trim() {
    while (!limbs.empty() && limbs.back() == 0)
      limbs.pop_back();
  }

  bool isZero() const noexcept { return limbs.empty(); }
  bool isOdd() const noexcept { return !limbs.empty() && (limbs[0] & 1u) != 0; }

  std::size_t bitLength() const noexcept {
    if (limbs.empty())
      return 0;
    return (limbs.size() - 1) * 32 +
           static_cast<std::size_t>(std::bit_width(limbs.back()));
  }

  bool getBit(std::size_t bit) const noexcept {
    const std::size_t word = bit / 32;
    if (word >= limbs.size())
      return false;
    return ((limbs[word] >> (bit % 32)) & 1u) != 0;
  }

  void setBit(std::size_t bit) {
    const std::size_t word = bit / 32;
    if (word >= limbs.size())
      limbs.resize(word + 1, 0);
    limbs[word] |= (std::uint32_t{1} << (bit % 32));
  }

  static BigUint fromU64(std::uint64_t v) {
    BigUint r;
    if (v != 0) {
      r.limbs.push_back(static_cast<std::uint32_t>(v));
      if (const std::uint32_t hi = static_cast<std::uint32_t>(v >> 32))
        r.limbs.push_back(hi);
    }
    return r;
  }

  static BigUint fromBigEndian(std::span<const std::uint8_t> bytes) {
    BigUint r;
    if (bytes.empty())
      return r;
    const std::size_t limbCount = (bytes.size() + 3) / 4;
    r.limbs.assign(limbCount, 0);
    std::size_t idx = 0;
    for (std::size_t pos = bytes.size(); pos > 0;) {
      const std::size_t take = std::min<std::size_t>(4, pos);
      std::uint32_t w = 0;
      for (std::size_t j = 0; j < take; ++j)
        w |= std::uint32_t(bytes[pos - 1 - j]) << (j * 8);
      r.limbs[idx++] = w;
      pos -= take;
    }
    r.trim();
    return r;
  }

  std::vector<std::uint8_t> toBigEndian(std::size_t minBytes = 0) const {
    const std::size_t bits = bitLength();
    const std::size_t naturalBytes = bits == 0 ? 0 : (bits + 7) / 8;
    const std::size_t outLen = std::max(minBytes, naturalBytes);
    std::vector<std::uint8_t> out(outLen, 0);
    for (std::size_t i = 0; i < naturalBytes; ++i) {
      const std::uint32_t w = limbs[i / 4];
      out[outLen - 1 - i] = static_cast<std::uint8_t>((w >> ((i % 4) * 8)) & 0xff);
    }
    return out;
  }
};

int cmpBig(const BigUint &a, const BigUint &b) noexcept {
  if (a.limbs.size() != b.limbs.size())
    return a.limbs.size() < b.limbs.size() ? -1 : 1;
  for (std::size_t i = a.limbs.size(); i > 0; --i) {
    if (a.limbs[i - 1] != b.limbs[i - 1])
      return a.limbs[i - 1] < b.limbs[i - 1] ? -1 : 1;
  }
  return 0;
}

BigUint addBig(const BigUint &a, const BigUint &b) {
  BigUint r;
  const std::size_t n = std::max(a.limbs.size(), b.limbs.size());
  r.limbs.resize(n, 0);
  std::uint64_t carry = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const std::uint64_t av = i < a.limbs.size() ? a.limbs[i] : 0;
    const std::uint64_t bv = i < b.limbs.size() ? b.limbs[i] : 0;
    const std::uint64_t sum = av + bv + carry;
    r.limbs[i] = static_cast<std::uint32_t>(sum);
    carry = sum >> 32;
  }
  if (carry)
    r.limbs.push_back(static_cast<std::uint32_t>(carry));
  r.trim();
  return r;
}

BigUint subBig(const BigUint &a, const BigUint &b) {
  // 前置条件：a >= b
  BigUint r;
  r.limbs.resize(a.limbs.size(), 0);
  std::int64_t borrow = 0;
  for (std::size_t i = 0; i < a.limbs.size(); ++i) {
    const std::int64_t av = static_cast<std::int64_t>(a.limbs[i]);
    const std::int64_t bv =
        i < b.limbs.size() ? static_cast<std::int64_t>(b.limbs[i]) : 0;
    std::int64_t diff = av - bv - borrow;
    if (diff < 0) {
      diff += (std::int64_t{1} << 32);
      borrow = 1;
    } else {
      borrow = 0;
    }
    r.limbs[i] = static_cast<std::uint32_t>(diff);
  }
  r.trim();
  return r;
}

BigUint mulBig(const BigUint &a, const BigUint &b) {
  if (a.isZero() || b.isZero())
    return {};
  BigUint r;
  r.limbs.assign(a.limbs.size() + b.limbs.size(), 0);
  for (std::size_t i = 0; i < a.limbs.size(); ++i) {
    std::uint64_t carry = 0;
    for (std::size_t j = 0; j < b.limbs.size(); ++j) {
      const std::uint64_t sum = static_cast<std::uint64_t>(r.limbs[i + j]) +
                                static_cast<std::uint64_t>(a.limbs[i]) * b.limbs[j] +
                                carry;
      r.limbs[i + j] = static_cast<std::uint32_t>(sum);
      carry = sum >> 32;
    }
    r.limbs[i + b.limbs.size()] += static_cast<std::uint32_t>(carry);
  }
  r.trim();
  return r;
}

BigUint shiftLeft1(const BigUint &a) {
  if (a.isZero())
    return {};
  BigUint r;
  r.limbs.resize(a.limbs.size(), 0);
  std::uint32_t carry = 0;
  for (std::size_t i = 0; i < a.limbs.size(); ++i) {
    r.limbs[i] = (a.limbs[i] << 1) | carry;
    carry = a.limbs[i] >> 31;
  }
  if (carry)
    r.limbs.push_back(carry);
  return r;
}

std::pair<BigUint, BigUint> divModBig(const BigUint &a, const BigUint &b) {
  if (b.isZero())
    throw std::runtime_error("division by zero");
  if (cmpBig(a, b) < 0)
    return {{}, a};
  BigUint q;
  BigUint r;
  const std::size_t bits = a.bitLength();
  q.limbs.assign((bits + 31) / 32, 0);
  for (std::size_t i = bits; i > 0; --i) {
    const std::size_t bit = i - 1;
    r = shiftLeft1(r);
    if (a.getBit(bit)) {
      if (r.limbs.empty())
        r.limbs.push_back(1);
      else
        r.limbs[0] |= 1u;
    }
    if (cmpBig(r, b) >= 0) {
      r = subBig(r, b);
      q.setBit(bit);
    }
  }
  q.trim();
  r.trim();
  return {std::move(q), std::move(r)};
}

BigUint modBig(const BigUint &a, const BigUint &b) {
  return divModBig(a, b).second;
}

std::uint32_t modSmall(const BigUint &a, std::uint32_t m) noexcept {
  std::uint64_t rem = 0;
  for (std::size_t i = a.limbs.size(); i > 0; --i) {
    rem = ((rem << 32) | a.limbs[i - 1]) % m;
  }
  return static_cast<std::uint32_t>(rem);
}

// Montgomery CIOS 模乘器（要求模数 n 为奇数）
struct MontgomeryCtx {
  BigUint mod;
  std::size_t k = 0;
  std::uint32_t n0inv = 0;
  BigUint r2; // R^2 mod n，R = 2^(32*k)

  explicit MontgomeryCtx(const BigUint &n) : mod(n), k(n.limbs.size()) {
    const std::uint32_t n0 = n.limbs[0];
    std::uint32_t inv = 1;
    for (int i = 0; i < 5; ++i)
      inv = inv * (2u - n0 * inv);
    n0inv = 0u - inv;

    BigUint rPow;
    rPow.limbs.assign(2 * k + 1, 0);
    rPow.limbs[2 * k] = 1;
    r2 = modBig(rPow, mod);
  }

  // 计算 a * b * R^(-1) mod n，a, b 已归约至 [0, n)
  void mulMont(std::span<const std::uint32_t> a, std::span<const std::uint32_t> b,
               std::vector<std::uint32_t> &out,
               std::vector<std::uint32_t> &t) const {
    t.assign(k + 2, 0);
    for (std::size_t i = 0; i < k; ++i) {
      std::uint64_t c = 0;
      const std::uint64_t bi = i < b.size() ? b[i] : 0;
      for (std::size_t j = 0; j < k; ++j) {
        const std::uint64_t aj = j < a.size() ? a[j] : 0;
        const std::uint64_t s = static_cast<std::uint64_t>(t[j]) + aj * bi + c;
        t[j] = static_cast<std::uint32_t>(s);
        c = s >> 32;
      }
      const std::uint64_t sEnd = static_cast<std::uint64_t>(t[k]) + c;
      t[k] = static_cast<std::uint32_t>(sEnd);
      t[k + 1] = static_cast<std::uint32_t>(sEnd >> 32);

      const std::uint32_t m = t[0] * n0inv;
      std::uint64_t ms =
          static_cast<std::uint64_t>(t[0]) + static_cast<std::uint64_t>(m) * mod.limbs[0];
      c = ms >> 32;
      for (std::size_t j = 1; j < k; ++j) {
        const std::uint64_t s = static_cast<std::uint64_t>(t[j]) +
                                static_cast<std::uint64_t>(m) * mod.limbs[j] + c;
        t[j - 1] = static_cast<std::uint32_t>(s);
        c = s >> 32;
      }
      const std::uint64_t sTop = static_cast<std::uint64_t>(t[k]) + c;
      t[k - 1] = static_cast<std::uint32_t>(sTop);
      t[k] = t[k + 1] + static_cast<std::uint32_t>(sTop >> 32);
    }

    bool ge = (t[k] != 0);
    if (!ge) {
      for (std::size_t i = k; i > 0; --i) {
        if (t[i - 1] != mod.limbs[i - 1]) {
          ge = t[i - 1] > mod.limbs[i - 1];
          break;
        }
        if (i == 1)
          ge = true;
      }
    }
    out.resize(k);
    if (ge) {
      std::int64_t borrow = 0;
      for (std::size_t i = 0; i < k; ++i) {
        std::int64_t diff = static_cast<std::int64_t>(t[i]) -
                            static_cast<std::int64_t>(mod.limbs[i]) - borrow;
        if (diff < 0) {
          diff += (std::int64_t{1} << 32);
          borrow = 1;
        } else {
          borrow = 0;
        }
        out[i] = static_cast<std::uint32_t>(diff);
      }
    } else {
      std::copy_n(t.begin(), k, out.begin());
    }
  }

  BigUint modPow(const BigUint &base, const BigUint &exp) const {
    BigUint baseReduced = cmpBig(base, mod) >= 0 ? modBig(base, mod) : base;
    std::vector<std::uint32_t> baseLimbs = baseReduced.limbs;
    baseLimbs.resize(k, 0);
    std::vector<std::uint32_t> r2Limbs = r2.limbs;
    r2Limbs.resize(k, 0);

    std::vector<std::uint32_t> one(k, 0);
    one[0] = 1;

    std::vector<std::uint32_t> scratch;
    std::vector<std::uint32_t> res(k, 0);
    std::vector<std::uint32_t> x(k, 0);
    std::vector<std::uint32_t> tmp(k, 0);
    mulMont(one, r2Limbs, res, scratch);
    mulMont(baseLimbs, r2Limbs, x, scratch);

    const std::size_t bits = exp.bitLength();
    for (std::size_t i = bits; i > 0; --i) {
      mulMont(res, res, tmp, scratch);
      res.swap(tmp);
      if (exp.getBit(i - 1)) {
        mulMont(res, x, tmp, scratch);
        res.swap(tmp);
      }
    }
    mulMont(res, one, tmp, scratch);
    BigUint out;
    out.limbs = std::move(tmp);
    out.trim();
    return out;
  }
};

BigUint modPowBig(const BigUint &base, const BigUint &exp, const BigUint &mod) {
  if (mod.limbs.size() == 1 && mod.limbs[0] == 1)
    return {};
  if (mod.isOdd()) {
    MontgomeryCtx ctx(mod);
    return ctx.modPow(base, exp);
  }
  BigUint result = BigUint::fromU64(1);
  BigUint cur = modBig(base, mod);
  const std::size_t bits = exp.bitLength();
  for (std::size_t i = 0; i < bits; ++i) {
    if (exp.getBit(i))
      result = modBig(mulBig(result, cur), mod);
    if (i + 1 < bits)
      cur = modBig(mulBig(cur, cur), mod);
  }
  return result;
}

BigUint modInverseBig(const BigUint &a, const BigUint &m) {
  // 扩展欧几里得：使用带符号位的高精度值计算 a^(-1) mod m
  struct SignedBig {
    BigUint mag;
    bool neg = false;
  };
  auto subSigned = [](const SignedBig &x, const SignedBig &y) -> SignedBig {
    // x - y
    if (x.neg == y.neg) {
      const int c = cmpBig(x.mag, y.mag);
      if (c == 0)
        return {{}, false};
      if (c > 0)
        return {subBig(x.mag, y.mag), x.neg};
      return {subBig(y.mag, x.mag), !x.neg};
    }
    return {addBig(x.mag, y.mag), x.neg};
  };

  BigUint r0 = m;
  BigUint r1 = modBig(a, m);
  SignedBig t0{{}, false};
  SignedBig t1{BigUint::fromU64(1), false};

  while (!r1.isZero()) {
    auto [q, rem] = divModBig(r0, r1);
    r0 = std::move(r1);
    r1 = std::move(rem);
    SignedBig qt1{mulBig(q, t1.mag), t1.neg};
    SignedBig nextT = subSigned(t0, qt1);
    t0 = std::move(t1);
    t1 = std::move(nextT);
  }
  if (r0.limbs.size() != 1 || r0.limbs[0] != 1)
    throw std::runtime_error("modular inverse does not exist");
  if (t0.neg)
    return subBig(m, modBig(t0.mag, m));
  return modBig(t0.mag, m);
}

constexpr std::array<std::uint16_t, 54> kSmallPrimes{{
    3,   5,   7,   11,  13,  17,  19,  23,  29,  31,  37,  41,  43,  47,
    53,  59,  61,  67,  71,  73,  79,  83,  89,  97,  101, 103, 107, 109,
    113, 127, 131, 137, 139, 149, 151, 157, 163, 167, 173, 179, 181, 191,
    193, 197, 199, 211, 223, 227, 229, 233, 239, 241, 251, 257,
}};

bool isProbablePrime(const BigUint &n) {
  if (n.limbs.empty() || !n.isOdd())
    return false;
  if (n.limbs.size() == 1 && n.limbs[0] <= 2)
    return n.limbs[0] == 2;
  for (const std::uint16_t p : kSmallPrimes) {
    if (n.limbs.size() == 1 && n.limbs[0] == p)
      return true;
    if (modSmall(n, p) == 0)
      return false;
  }

  const BigUint one = BigUint::fromU64(1);
  const BigUint nMinus1 = subBig(n, one);
  BigUint d = nMinus1;
  std::size_t s = 0;
  while (!d.isZero() && !d.getBit(0)) {
    // 右移 1 位
    for (std::size_t i = 0; i < d.limbs.size(); ++i) {
      d.limbs[i] >>= 1;
      if (i + 1 < d.limbs.size())
        d.limbs[i] |= (d.limbs[i + 1] & 1u) << 31;
    }
    d.trim();
    ++s;
  }

  const MontgomeryCtx mont(n);
  auto witnessCheck = [&](const BigUint &a) -> bool {
    BigUint x = mont.modPow(a, d);
    if (cmpBig(x, one) == 0 || cmpBig(x, nMinus1) == 0)
      return true;
    for (std::size_t r = 1; r < s; ++r) {
      x = mont.modPow(x, BigUint::fromU64(2));
      if (cmpBig(x, nMinus1) == 0)
        return true;
    }
    return false;
  };

  if (!witnessCheck(BigUint::fromU64(2)))
    return false;
  constexpr std::array<std::uint32_t, 12> kBases{{3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41}};
  for (const std::uint32_t b : kBases) {
    if (!witnessCheck(BigUint::fromU64(b)))
      return false;
  }
  return true;
}

BigUint randomPrime512() {
  std::array<std::uint8_t, 64> buf{};
  for (;;) {
    secureRandomBytes(buf);
    buf[0] |= 0xc0u;  // 确保乘积稳定为 1024-bit（最高位为 1）
    buf[63] |= 0x01u; // 奇数
    BigUint candidate = BigUint::fromBigEndian(buf);
    // 顺序步进搜索可大幅减少 CSPRNG 调用与大整数构造成本
    for (int step = 0; step < 512; ++step) {
      if (modSmall(candidate, 65537u) != 1u && isProbablePrime(candidate))
        return candidate;
      candidate = addBig(candidate, BigUint::fromU64(2));
      if (candidate.bitLength() != 512)
        break;
    }
  }
}

// ---------------------------------------------------------------------------
// ASN.1 DER 编码与解码辅助函数（RSA X.509 SPKI）
// ---------------------------------------------------------------------------
void appendDerLength(std::vector<std::uint8_t> &out, std::size_t len) {
  if (len < 128) {
    out.push_back(static_cast<std::uint8_t>(len));
    return;
  }
  std::array<std::uint8_t, 8> buf{};
  std::size_t count = 0;
  std::size_t tmp = len;
  while (tmp > 0) {
    buf[count++] = static_cast<std::uint8_t>(tmp & 0xff);
    tmp >>= 8;
  }
  out.push_back(static_cast<std::uint8_t>(0x80u | count));
  for (std::size_t i = count; i > 0; --i)
    out.push_back(buf[i - 1]);
}

void appendDerTlv(std::vector<std::uint8_t> &out, std::uint8_t tag,
                  std::span<const std::uint8_t> content) {
  out.push_back(tag);
  appendDerLength(out, content.size());
  out.insert(out.end(), content.begin(), content.end());
}

void appendDerPositiveInteger(std::vector<std::uint8_t> &out,
                              std::span<const std::uint8_t> be) {
  std::size_t start = 0;
  while (start < be.size() && be[start] == 0)
    ++start;
  std::vector<std::uint8_t> content;
  if (start == be.size()) {
    content.push_back(0);
  } else {
    if (be[start] & 0x80u)
      content.push_back(0);
    content.insert(content.end(), be.begin() + static_cast<std::ptrdiff_t>(start),
                   be.end());
  }
  appendDerTlv(out, 0x02, content);
}

bool readDerTlv(std::span<const std::uint8_t> &in, std::uint8_t expectedTag,
                std::span<const std::uint8_t> &contentOut) {
  if (in.size() < 2 || in[0] != expectedTag)
    return false;
  std::size_t pos = 1;
  const std::uint8_t firstLen = in[pos++];
  std::size_t len = 0;
  if ((firstLen & 0x80u) == 0) {
    len = firstLen;
  } else {
    const std::size_t lenBytes = firstLen & 0x7fu;
    if (lenBytes == 0 || lenBytes > 4 || pos + lenBytes > in.size())
      return false;
    if (in[pos] == 0)
      return false; // DER 禁止长度前导零
    for (std::size_t i = 0; i < lenBytes; ++i)
      len = (len << 8) | in[pos++];
    if (len < 128)
      return false; // DER 要求 <128 使用短格式
  }
  if (len > in.size() - pos)
    return false;
  contentOut = in.subspan(pos, len);
  in = in.subspan(pos + len);
  return true;
}

bool readDerPositiveInteger(std::span<const std::uint8_t> &in,
                            std::vector<std::uint8_t> &outBe) {
  std::span<const std::uint8_t> content;
  if (!readDerTlv(in, 0x02, content) || content.empty())
    return false;
  if (content[0] & 0x80u)
    return false; // 非正数
  if (content.size() > 1 && content[0] == 0 && (content[1] & 0x80u) == 0)
    return false; // 非规范 DER 前导零
  std::size_t start = 0;
  if (content.size() > 1 && content[0] == 0)
    start = 1;
  outBe.assign(content.begin() + static_cast<std::ptrdiff_t>(start),
               content.end());
  return !outBe.empty();
}

std::vector<std::uint8_t> hexToBytes(std::string_view hex) {
  std::vector<std::uint8_t> out;
  out.reserve(hex.size() / 2);
  auto nibble = [](char ch) -> int {
    if (ch >= '0' && ch <= '9')
      return ch - '0';
    if (ch >= 'a' && ch <= 'f')
      return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
      return ch - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    const int hi = nibble(hex[i]);
    const int lo = nibble(hex[i + 1]);
    if (hi < 0 || lo < 0)
      return {};
    out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
  }
  return out;
}

bool parseHexUuid32(std::string_view hex, std::array<std::uint8_t, 16> &out) {
  std::string compact;
  compact.reserve(32);
  for (char ch : hex) {
    if (ch != '-')
      compact.push_back(ch);
  }
  if (compact.size() != 32)
    return false;
  const auto bytes = hexToBytes(compact);
  if (bytes.size() != 16)
    return false;
  std::copy_n(bytes.begin(), 16, out.begin());
  return true;
}

bool isValidUsername(std::string_view name) noexcept {
  if (name.empty() || name.size() > 16)
    return false;
  return std::all_of(name.begin(), name.end(), [](unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
  });
}

bool isValidServerHash(std::string_view hash) noexcept {
  if (hash.empty() || hash.size() > 41)
    return false;
  std::size_t start = (hash.front() == '-') ? 1 : 0;
  if (start >= hash.size())
    return false;
  return std::all_of(hash.begin() + static_cast<std::ptrdiff_t>(start),
                     hash.end(), [](unsigned char c) {
                       return (c >= '0' && c <= '9') ||
                              (c >= 'a' && c <= 'f') ||
                              (c >= 'A' && c <= 'F');
                     });
}

} // namespace

void secureRandomBytes(std::span<std::uint8_t> out) {
  if (out.empty())
    return;
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
  const int fd = ::open("/dev/urandom", O_RDONLY);
  if (fd >= 0) {
    std::size_t off = 0;
    while (off < out.size()) {
      const ssize_t n = ::read(fd, out.data() + off, out.size() - off);
      if (n > 0) {
        off += static_cast<std::size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        break;
      }
    }
    ::close(fd);
    if (off == out.size())
      return;
  }
#endif
  fillRandomDevice(out);
}

// ---------------------------------------------------------------------------
// Aes128Cfb8 实现
// ---------------------------------------------------------------------------
Aes128Cfb8::Aes128Cfb8(std::span<const std::uint8_t, 16> key)
    : Aes128Cfb8(key, key) {}

Aes128Cfb8::Aes128Cfb8(std::span<const std::uint8_t, 16> key,
                       std::span<const std::uint8_t, 16> iv) {
  expandKey(key);
  std::copy(iv.begin(), iv.end(), iv_.begin());
}

void Aes128Cfb8::expandKey(std::span<const std::uint8_t, 16> key) {
  for (std::size_t i = 0; i < 4; ++i)
    roundKeys_[i] = loadBe32(key.data() + i * 4);
  for (std::size_t i = 4; i < 44; ++i) {
    std::uint32_t temp = roundKeys_[i - 1];
    if (i % 4 == 0) {
      temp = subWord(std::rotl(temp, 8)) ^ kAesRcon[i / 4];
    }
    roundKeys_[i] = roundKeys_[i - 4] ^ temp;
  }
}

std::uint8_t Aes128Cfb8::keystreamByte() {
  std::array<std::uint8_t, 16> out{};
  aes128EncryptBlock(roundKeys_, iv_, out);
  return out[0];
}

void Aes128Cfb8::encryptInPlace(std::span<std::uint8_t> data) {
  for (std::uint8_t &b : data) {
    const std::uint8_t c = static_cast<std::uint8_t>(b ^ keystreamByte());
    std::memmove(iv_.data(), iv_.data() + 1, 15);
    iv_[15] = c;
    b = c;
  }
}

void Aes128Cfb8::decryptInPlace(std::span<std::uint8_t> data) {
  for (std::uint8_t &b : data) {
    const std::uint8_t c = b;
    const std::uint8_t p = static_cast<std::uint8_t>(c ^ keystreamByte());
    std::memmove(iv_.data(), iv_.data() + 1, 15);
    iv_[15] = c;
    b = p;
  }
}

std::vector<std::uint8_t> Aes128Cfb8::encrypt(std::span<const std::uint8_t> data) {
  std::vector<std::uint8_t> out(data.begin(), data.end());
  encryptInPlace(out);
  return out;
}

std::vector<std::uint8_t> Aes128Cfb8::decrypt(std::span<const std::uint8_t> data) {
  std::vector<std::uint8_t> out(data.begin(), data.end());
  decryptInPlace(out);
  return out;
}

// ---------------------------------------------------------------------------
// SHA-1 与 Minecraft 有符号补码十六进制摘要
// ---------------------------------------------------------------------------
std::array<std::uint8_t, 20>
sha1Parts(std::initializer_list<std::span<const std::uint8_t>> parts) {
  std::uint32_t h0 = 0x67452301u;
  std::uint32_t h1 = 0xefcdab89u;
  std::uint32_t h2 = 0x98badcfeu;
  std::uint32_t h3 = 0x10325476u;
  std::uint32_t h4 = 0xc3d2e1f0u;

  std::array<std::uint8_t, 64> block{};
  std::size_t blockLen = 0;
  std::uint64_t totalBits = 0;

  auto compress = [&](const std::uint8_t *blk) {
    std::array<std::uint32_t, 80> w{};
    for (std::size_t i = 0; i < 16; ++i)
      w[i] = loadBe32(blk + i * 4);
    for (std::size_t i = 16; i < 80; ++i)
      w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
    for (std::size_t i = 0; i < 80; ++i) {
      std::uint32_t f = 0;
      std::uint32_t k = 0;
      if (i < 20) {
        f = (b & c) | ((~b) & d);
        k = 0x5a827999u;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ed9eba1u;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8f1bbcdcu;
      } else {
        f = b ^ c ^ d;
        k = 0xca62c1d6u;
      }
      const std::uint32_t temp = std::rotl(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = std::rotl(b, 30);
      b = a;
      a = temp;
    }
    h0 += a;
    h1 += b;
    h2 += c;
    h3 += d;
    h4 += e;
  };

  auto update = [&](std::span<const std::uint8_t> data) {
    totalBits += static_cast<std::uint64_t>(data.size()) * 8;
    std::size_t off = 0;
    while (off < data.size()) {
      const std::size_t take = std::min(64 - blockLen, data.size() - off);
      std::memcpy(block.data() + blockLen, data.data() + off, take);
      blockLen += take;
      off += take;
      if (blockLen == 64) {
        compress(block.data());
        blockLen = 0;
      }
    }
  };

  for (const auto part : parts)
    update(part);

  block[blockLen++] = 0x80u;
  if (blockLen > 56) {
    while (blockLen < 64)
      block[blockLen++] = 0;
    compress(block.data());
    blockLen = 0;
  }
  while (blockLen < 56)
    block[blockLen++] = 0;
  for (int i = 7; i >= 0; --i)
    block[blockLen++] = static_cast<std::uint8_t>((totalBits >> (i * 8)) & 0xff);
  compress(block.data());

  std::array<std::uint8_t, 20> out{};
  const std::array<std::uint32_t, 5> hs{h0, h1, h2, h3, h4};
  for (std::size_t i = 0; i < 5; ++i) {
    out[i * 4 + 0] = static_cast<std::uint8_t>((hs[i] >> 24) & 0xff);
    out[i * 4 + 1] = static_cast<std::uint8_t>((hs[i] >> 16) & 0xff);
    out[i * 4 + 2] = static_cast<std::uint8_t>((hs[i] >> 8) & 0xff);
    out[i * 4 + 3] = static_cast<std::uint8_t>(hs[i] & 0xff);
  }
  return out;
}

std::array<std::uint8_t, 20> sha1(std::span<const std::uint8_t> data) {
  return sha1Parts({data});
}

std::string minecraftSignedHexDigest(std::span<const std::uint8_t, 20> hash) {
  std::array<std::uint8_t, 20> mag{};
  std::copy(hash.begin(), hash.end(), mag.begin());
  const bool negative = (mag[0] & 0x80u) != 0;
  if (negative) {
    std::uint16_t carry = 1;
    for (std::size_t i = 20; i > 0; --i) {
      const std::uint16_t val =
          static_cast<std::uint16_t>(static_cast<std::uint8_t>(~mag[i - 1])) +
          carry;
      mag[i - 1] = static_cast<std::uint8_t>(val & 0xff);
      carry = val >> 8;
    }
  }

  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  if (negative)
    out.push_back('-');
  bool started = false;
  for (std::uint8_t b : mag) {
    const std::uint8_t hi = b >> 4;
    const std::uint8_t lo = b & 0x0f;
    if (started || hi != 0) {
      out.push_back(kHex[hi]);
      started = true;
    }
    if (started || lo != 0) {
      out.push_back(kHex[lo]);
      started = true;
    }
  }
  if (!started)
    return "0";
  return out;
}

std::string digestData(std::string_view serverId,
                       std::span<const std::uint8_t> sharedSecret,
                       std::span<const std::uint8_t> publicKeyDer) {
  const std::span<const std::uint8_t> idBytes{
      reinterpret_cast<const std::uint8_t *>(serverId.data()), serverId.size()};
  const auto hash = sha1Parts({idBytes, sharedSecret, publicKeyDer});
  return minecraftSignedHexDigest(hash);
}

// ---------------------------------------------------------------------------
// RSA-1024 DER 与 PKCS#1 v1.5
// ---------------------------------------------------------------------------
std::vector<std::uint8_t>
encodeRsaPublicKeySpkiDer(std::span<const std::uint8_t> modulusBe,
                          std::span<const std::uint8_t> exponentBe) {
  std::vector<std::uint8_t> rsaPubBody;
  appendDerPositiveInteger(rsaPubBody, modulusBe);
  appendDerPositiveInteger(rsaPubBody, exponentBe);

  std::vector<std::uint8_t> rsaPubSeq;
  appendDerTlv(rsaPubSeq, 0x30, rsaPubBody);

  std::vector<std::uint8_t> bitStringContent;
  bitStringContent.reserve(1 + rsaPubSeq.size());
  bitStringContent.push_back(0x00); // unused bits = 0
  bitStringContent.insert(bitStringContent.end(), rsaPubSeq.begin(),
                          rsaPubSeq.end());

  // AlgorithmIdentifier: SEQUENCE { OID rsaEncryption (1.2.840.113549.1.1.1), NULL }
  static constexpr std::array<std::uint8_t, 15> kRsaAlgId{{
      0x30, 0x0d, 0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
      0xf7, 0x0d, 0x01, 0x01, 0x01, 0x05, 0x00,
  }};

  std::vector<std::uint8_t> spkiBody;
  spkiBody.insert(spkiBody.end(), kRsaAlgId.begin(), kRsaAlgId.end());
  appendDerTlv(spkiBody, 0x03, bitStringContent);

  std::vector<std::uint8_t> spki;
  appendDerTlv(spki, 0x30, spkiBody);
  return spki;
}

std::optional<RsaPublicKey>
parseRsaPublicKeySpkiDer(std::span<const std::uint8_t> spkiDer) {
  std::span<const std::uint8_t> top = spkiDer;
  std::span<const std::uint8_t> spkiSeq;
  if (!readDerTlv(top, 0x30, spkiSeq) || !top.empty())
    return std::nullopt;

  static constexpr std::array<std::uint8_t, 15> kExpectedAlgId{{
      0x30, 0x0d, 0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
      0xf7, 0x0d, 0x01, 0x01, 0x01, 0x05, 0x00,
  }};
  if (spkiSeq.size() < kExpectedAlgId.size() ||
      !std::equal(kExpectedAlgId.begin(), kExpectedAlgId.end(),
                  spkiSeq.begin())) {
    return std::nullopt;
  }
  spkiSeq = spkiSeq.subspan(kExpectedAlgId.size());

  std::span<const std::uint8_t> bitString;
  if (!readDerTlv(spkiSeq, 0x03, bitString) || !spkiSeq.empty() ||
      bitString.empty() || bitString[0] != 0x00) {
    return std::nullopt;
  }
  std::span<const std::uint8_t> keyWrap = bitString.subspan(1);
  std::span<const std::uint8_t> rsaPubSeq;
  if (!readDerTlv(keyWrap, 0x30, rsaPubSeq) || !keyWrap.empty())
    return std::nullopt;

  RsaPublicKey out;
  if (!readDerPositiveInteger(rsaPubSeq, out.modulusBe) ||
      !readDerPositiveInteger(rsaPubSeq, out.exponentBe) ||
      !rsaPubSeq.empty()) {
    return std::nullopt;
  }
  out.spkiDer.assign(spkiDer.begin(), spkiDer.end());
  return out;
}

RsaKeyPair generateRsa1024KeyPair() {
  for (;;) {
    BigUint p = randomPrime512();
    BigUint q = randomPrime512();
    if (cmpBig(p, q) == 0)
      continue;
    if (cmpBig(p, q) < 0)
      std::swap(p, q); // 保证 p > q

    const BigUint one = BigUint::fromU64(1);
    const BigUint n = mulBig(p, q);
    if (n.bitLength() != 1024)
      continue;
    const BigUint p1 = subBig(p, one);
    const BigUint q1 = subBig(q, one);
    const BigUint phi = mulBig(p1, q1);
    const BigUint e = BigUint::fromU64(65537);
    const BigUint d = modInverseBig(e, phi);
    const BigUint dp = modBig(d, p1);
    const BigUint dq = modBig(d, q1);
    const BigUint qInv = modInverseBig(q, p);

    RsaKeyPair kp;
    kp.publicKey.modulusBe = n.toBigEndian(128);
    kp.publicKey.exponentBe = e.toBigEndian();
    kp.publicKey.spkiDer = encodeRsaPublicKeySpkiDer(kp.publicKey.modulusBe,
                                                     kp.publicKey.exponentBe);
    kp.pBe = p.toBigEndian();
    kp.qBe = q.toBigEndian();
    kp.dBe = d.toBigEndian();
    kp.dpBe = dp.toBigEndian();
    kp.dqBe = dq.toBigEndian();
    kp.qInvBe = qInv.toBigEndian();
    return kp;
  }
}

const RsaKeyPair &deterministicTestRsa1024KeyPair() {
  static const RsaKeyPair kPair = []() {
    RsaKeyPair kp;
    kp.publicKey.modulusBe = hexToBytes(
        "ee1050f50349205d90059349b60b781572df4c9d835d25cc417a103927864a0b"
        "63704ba0570fa429668e4bd2caabb371efeaecaab8cfb053a2dec705082f266c"
        "a2e4f8b4771a0ab3c273501105542ed3946828853f8d10ecfa756be4d8f64dd4"
        "695d9993b17287b020c7cbe78587b8cc8b765a9e13a1bb1d39ff7b763dd5a995");
    kp.publicKey.exponentBe = hexToBytes("010001");
    kp.publicKey.spkiDer = encodeRsaPublicKeySpkiDer(kp.publicKey.modulusBe,
                                                     kp.publicKey.exponentBe);
    kp.pBe = hexToBytes(
        "f980f15daf0ebdd53d0e5a6408079d789c395c3647614fd07fae7d9a8a762f24"
        "23a369556a39bcc878ecd85c29676bc6038af40a2923445001e4e38e5c95eead");
    kp.qBe = hexToBytes(
        "f4431ef191f22b5c9201676a618848935970db2743d39ee2caa0ecd8a3d04ab7"
        "07f13b85a1fea36ea51983307195997d8fcdd2cc75a28ff2d87d039832258b89");
    kp.dBe = hexToBytes(
        "b7640e5990dc66786d183e6c8c36ad9d284ee8c0768fed2c3a4c83eee389c9c4"
        "9827cbba8b16db89a11d813fb32d2e2159870a2642148c6b018ec89611c5f0bc"
        "4728409ea75c18b9f8fafa7e496c9dfc59474d5d1ecabe22de95888b3dc8116d"
        "71b13b047b141f9053151d2e8c7ba8ee9ce47c112ceeb21a0b8a62d437b9de41");
    kp.dpBe = hexToBytes(
        "c1153d348fcdabb0c2b041d959b172f6ac87634a0a114faffdaf6e3a535ec47a"
        "862de6cd18089884d7b80a73c002ee0f6e1c71610f96e03dbe4980a46218117d");
    kp.dqBe = hexToBytes(
        "b7fbe6cee6b3965dbfcc36ed3651c4f8d821ddb111b1d0b7db10a3d5fa6de619"
        "3f6e40fb432dde44752f665592f8b00897ccdcbf0ccc49c90daffc89231c8ca1");
    kp.qInvBe = hexToBytes(
        "5a9ffd4314bf55ae4447cd59c9f42e1f81f86b7cfc48e4ee61674c51813b0f7a"
        "9cd2bf4e5c781c9e6c00ce16e0b7f88fc013c1644aafae954b0842184fa8b812");
    return kp;
  }();
  return kPair;
}

std::vector<std::uint8_t>
rsaEncryptPkcs1v15(const RsaPublicKey &publicKey,
                   std::span<const std::uint8_t> plaintext) {
  const BigUint n = BigUint::fromBigEndian(publicKey.modulusBe);
  const BigUint e = BigUint::fromBigEndian(publicKey.exponentBe);
  const std::size_t k = (n.bitLength() + 7) / 8;
  if (k < 11 || plaintext.size() > k - 11)
    throw std::invalid_argument("RSA PKCS#1 v1.5 plaintext too long");

  const std::size_t psLen = k - plaintext.size() - 3;
  std::vector<std::uint8_t> em(k, 0);
  em[0] = 0x00;
  em[1] = 0x02;
  for (std::size_t i = 0; i < psLen; ++i) {
    std::uint8_t b = 0;
    do {
      secureRandomBytes({&b, 1});
    } while (b == 0);
    em[2 + i] = b;
  }
  em[2 + psLen] = 0x00;
  if (!plaintext.empty()) {
    std::copy(plaintext.begin(), plaintext.end(),
              em.begin() + static_cast<std::ptrdiff_t>(3 + psLen));
  }
  const BigUint m = BigUint::fromBigEndian(em);
  const BigUint c = modPowBig(m, e, n);
  return c.toBigEndian(k);
}

std::optional<std::vector<std::uint8_t>>
rsaDecryptPkcs1v15(const RsaKeyPair &keyPair,
                   std::span<const std::uint8_t> ciphertext) {
  const BigUint n = BigUint::fromBigEndian(keyPair.publicKey.modulusBe);
  const std::size_t k = (n.bitLength() + 7) / 8;
  if (k < 11 || ciphertext.size() != k)
    return std::nullopt;
  const BigUint c = BigUint::fromBigEndian(ciphertext);
  if (cmpBig(c, n) >= 0)
    return std::nullopt;

  BigUint m;
  if (!keyPair.pBe.empty() && !keyPair.qBe.empty() && !keyPair.dpBe.empty() &&
      !keyPair.dqBe.empty() && !keyPair.qInvBe.empty()) {
    const BigUint p = BigUint::fromBigEndian(keyPair.pBe);
    const BigUint q = BigUint::fromBigEndian(keyPair.qBe);
    const BigUint dp = BigUint::fromBigEndian(keyPair.dpBe);
    const BigUint dq = BigUint::fromBigEndian(keyPair.dqBe);
    const BigUint qInv = BigUint::fromBigEndian(keyPair.qInvBe);

    const BigUint mp = modPowBig(modBig(c, p), dp, p);
    const BigUint mq = modPowBig(modBig(c, q), dq, q);
    const BigUint mqModP = modBig(mq, p);
    const BigUint diff =
        cmpBig(mp, mqModP) >= 0 ? subBig(mp, mqModP) : subBig(addBig(mp, p), mqModP);
    const BigUint h = modBig(mulBig(qInv, diff), p);
    m = addBig(mq, mulBig(h, q));
  } else {
    const BigUint d = BigUint::fromBigEndian(keyPair.dBe);
    m = modPowBig(c, d, n);
  }

  const std::vector<std::uint8_t> em = m.toBigEndian(k);
  if (em.size() != k || em[0] != 0x00 || em[1] != 0x02)
    return std::nullopt;

  std::size_t sep = 2;
  while (sep < em.size() && em[sep] != 0x00)
    ++sep;
  if (sep >= em.size() || sep < 10)
    return std::nullopt;

  return std::vector<std::uint8_t>(
      em.begin() + static_cast<std::ptrdiff_t>(sep + 1), em.end());
}

// ---------------------------------------------------------------------------
// Mojang hasJoined JSON 解析与默认验证钩子
// ---------------------------------------------------------------------------
std::optional<AuthProfile> parseMojangHasJoinedJson(std::string_view jsonText) {
  if (jsonText.empty())
    return std::nullopt;
  picojson::value root;
  std::string err;
  picojson::parse(root, jsonText.begin(), jsonText.end(), &err);
  if (!err.empty() || !root.is<picojson::object>())
    return std::nullopt;

  const auto &obj = root.get<picojson::object>();
  const auto idIt = obj.find("id");
  const auto nameIt = obj.find("name");
  if (idIt == obj.end() || !idIt->second.is<std::string>() ||
      nameIt == obj.end() || !nameIt->second.is<std::string>()) {
    return std::nullopt;
  }

  AuthProfile profile;
  if (!parseHexUuid32(idIt->second.get<std::string>(), profile.uuid))
    return std::nullopt;
  profile.name = nameIt->second.get<std::string>();
  if (!isValidUsername(profile.name))
    return std::nullopt;

  if (const auto propsIt = obj.find("properties");
      propsIt != obj.end() && propsIt->second.is<picojson::array>()) {
    const auto &arr = propsIt->second.get<picojson::array>();
    if (arr.size() > 16)
      return std::nullopt;
    for (const auto &entry : arr) {
      if (!entry.is<picojson::object>())
        continue;
      const auto &po = entry.get<picojson::object>();
      const auto pn = po.find("name");
      const auto pv = po.find("value");
      if (pn == po.end() || !pn->second.is<std::string>() ||
          pv == po.end() || !pv->second.is<std::string>()) {
        continue;
      }
      AuthProfileProperty prop;
      prop.name = pn->second.get<std::string>();
      prop.value = pv->second.get<std::string>();
      if (const auto ps = po.find("signature");
          ps != po.end() && ps->second.is<std::string>()) {
        prop.signature = ps->second.get<std::string>();
      }
      profile.properties.push_back(std::move(prop));
    }
  }
  return profile;
}

std::optional<AuthProfile>
defaultMojangHasJoinedVerifier(std::string_view username,
                               std::string_view serverHash) {
  if (!isValidUsername(username) || !isValidServerHash(serverHash))
    return std::nullopt;
  const std::string url =
      "https://sessionserver.mojang.com/session/minecraft/hasJoined?username=" +
      std::string(username) + "&serverId=" + std::string(serverHash);

  std::string body;
#ifdef _WIN32
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE readPipe = nullptr, writePipe = nullptr;
  if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
    return std::nullopt;
  SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOA si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = writePipe;
  si.hStdError = writePipe;
  PROCESS_INFORMATION pi{};
  std::string cmd = "curl.exe --silent --fail --max-time 10 \"" + url + "\"";
  const BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(writePipe);
  if (!ok) {
    CloseHandle(readPipe);
    return std::nullopt;
  }
  char buf[4096];
  DWORD bytesRead = 0;
  while (body.size() < 1024 * 1024 &&
         ReadFile(readPipe, buf, sizeof(buf), &bytesRead, nullptr) &&
         bytesRead > 0) {
    body.append(buf, bytesRead);
  }
  CloseHandle(readPipe);
  WaitForSingleObject(pi.hProcess, 15000);
  DWORD exitCode = 1;
  GetExitCodeProcess(pi.hProcess, &exitCode);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  if (exitCode != 0)
    return std::nullopt;
#else
  int pipeFds[2]{-1, -1};
  if (::pipe(pipeFds) != 0)
    return std::nullopt;
  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipeFds[0]);
    ::close(pipeFds[1]);
    return std::nullopt;
  }
  if (pid == 0) {
    ::close(pipeFds[0]);
    ::dup2(pipeFds[1], STDOUT_FILENO);
    ::close(pipeFds[1]);
    const char *const argv[] = {"curl", "--silent", "--fail", "--max-time",
                                "10",   url.c_str(), nullptr};
    ::execvp("curl", const_cast<char *const *>(argv));
    ::_exit(127);
  }
  ::close(pipeFds[1]);
  char buf[4096];
  for (;;) {
    const ssize_t n = ::read(pipeFds[0], buf, sizeof(buf));
    if (n > 0) {
      if (body.size() + static_cast<std::size_t>(n) > 1024 * 1024) {
        body.clear();
        break;
      }
      body.append(buf, static_cast<std::size_t>(n));
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      break;
    }
  }
  ::close(pipeFds[0]);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    return std::nullopt;
#endif
  return parseMojangHasJoinedJson(body);
}

AsyncAuthRequest startAsyncAuthVerification(AuthVerifierFn verifier,
                                            std::string username,
                                            std::string serverHash) {
  std::promise<std::optional<AuthProfile>> promise;
  std::shared_future<std::optional<AuthProfile>> future =
      promise.get_future().share();
  auto cancelled = std::make_shared<std::atomic<bool>>(false);
  if (!verifier) {
    verifier = AuthVerifierFn(&defaultMojangHasJoinedVerifier);
  }
  std::thread([promise = std::move(promise), verifier = std::move(verifier),
               username = std::move(username),
               serverHash = std::move(serverHash),
               cancelled]() mutable {
    std::optional<AuthProfile> result;
    if (!cancelled->load(std::memory_order_acquire)) {
      try {
        result = verifier(username, serverHash);
      } catch (...) {
        result = std::nullopt;
      }
    }
    promise.set_value(std::move(result));
  }).detach();
  return AsyncAuthRequest{std::move(future), std::move(cancelled)};
}

} // namespace tuff::net::crypto
