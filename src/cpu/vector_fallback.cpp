// SPDX-License-Identifier: GPL-3.0-or-later

#include "cpu/vector_fallback.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>

namespace idw {
namespace {

using Wide = __int128;

struct Vector {
  uint64_t q[2] = {};

  uint64_t get(unsigned bits, unsigned index) const {
    const uint64_t v = q[index * bits / 64] >> (index * bits % 64);
    return bits == 64 ? v : v & ((uint64_t{1} << bits) - 1);
  }
  int64_t get_signed(unsigned bits, unsigned index) const {
    return static_cast<int64_t>(get(bits, index) << (64 - bits)) >> (64 - bits);
  }
  Wide get(unsigned bits, unsigned index, bool is_signed) const {
    if (is_signed) return get_signed(bits, index);
    return get(bits, index);
  }
  void put(unsigned bits, unsigned index, uint64_t value) {
    const unsigned shift = index * bits % 64;
    const uint64_t mask = (bits == 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1) << shift;
    uint64_t& half = q[index * bits / 64];
    half = (half & ~mask) | (value << shift & mask);
  }
  float get_float(unsigned index) const {
    const uint32_t bits = static_cast<uint32_t>(get(32, index));
    float v;
    memcpy(&v, &bits, sizeof v);
    return v;
  }
};

Vector read(const IsaState& cpu, unsigned index) {
  Vector v;
  cpu.get_v(index, v.q);
  return v;
}

// Saturates, and remembers whether it had to.
class Saturation {
 public:
  Wide operator()(Wide v, unsigned bits, bool is_signed) {
    const Wide top = (Wide{1} << (is_signed ? bits - 1 : bits)) - 1, bottom = is_signed ? -top - 1 : 0;
    if (v >= bottom && v <= top) return v;
    happened_ = true;
    return v < bottom ? bottom : top;
  }
  bool happened() const { return happened_; }

 private:
  bool happened_ = false;
};

Wide round_right(Wide v, unsigned shift) {
  // Beyond 100 bits nothing is left of a number of 64, and rounding gives 0 for both signs.
  return shift > 100 ? 0 : (v + (Wide{1} << (shift - 1))) >> shift;
}

// The value of a half-precision number, which a float has exactly.
float widen(uint64_t half) {
  const uint32_t sign = static_cast<uint32_t>(half & 0x8000) << 16;
  const uint32_t exponent = half >> 10 & 31, fraction = half & 1023;
  uint32_t bits;
  if (exponent == 31) {
    bits = 0x7F800000 | fraction << 13 | (fraction ? 0x400000 : 0);
  } else if (exponent) {
    bits = (exponent + 112) << 23 | fraction << 13;
  } else {
    const float small = std::ldexp(static_cast<float>(fraction), -24);
    memcpy(&bits, &small, sizeof bits);
  }
  bits |= sign;
  float v;
  memcpy(&v, &bits, sizeof v);
  return v;
}

double round_whole(double v, unsigned mode) {
  switch (mode) {
    case 1: return std::ceil(v);
    case 2: return std::floor(v);
    case 3: return std::trunc(v);
    default: return std::nearbyint(v);  // the host rounds to the nearest, as it starts with
  }
}

// FRINT32 and FRINT64: what does not fit becomes the integer's lowest number.
double round_to_fit(double v, unsigned integer_bits, unsigned mode) {
  const double limit = std::ldexp(1.0, static_cast<int>(integer_bits) - 1);
  const double r = std::copysign(round_whole(v, mode), v);
  return r >= -limit && r < limit ? r : -limit;  // a NaN does not compare
}

uint64_t round_lane(uint64_t bits, bool is_double, unsigned integer_bits, unsigned mode) {
  if (is_double) {
    double v;
    memcpy(&v, &bits, sizeof v);
    v = round_to_fit(v, integer_bits, mode);
    memcpy(&bits, &v, sizeof v);
    return bits;
  }
  uint32_t low = static_cast<uint32_t>(bits);
  float v;
  memcpy(&v, &low, sizeof v);
  v = static_cast<float>(round_to_fit(v, integer_bits, mode));
  memcpy(&low, &v, sizeof v);
  return low;
}

struct Instruction {
  explicit Instruction(uint32_t insn)
      : d(insn & 31), n(insn >> 5 & 31), m(insn >> 16 & 31), size(insn >> 22 & 3), scalar(insn >> 28 & 1),
        full(insn >> 30 & 1), upper(insn >> 29 & 1), kind(insn & ~0x50000000u) {}

  unsigned lanes(unsigned bits) const { return scalar ? 1 : (full ? 128 : 64) / bits; }

  unsigned d, n, m, size;
  bool scalar, full, upper;
  uint32_t kind;  // the same for scalars and both sizes of vectors
};

// The register and the lane of "by element". Lanes have 16 or 32 bits.
unsigned element_register(const Instruction& i, unsigned bits) { return bits == 16 ? i.m & 15 : i.m; }
unsigned element_index(uint32_t insn, unsigned bits) {
  const unsigned h = insn >> 11 & 1, l = insn >> 21 & 1, m = insn >> 20 & 1;
  return bits == 16 ? h << 2 | l << 1 | m : h << 1 | l;
}

// Integers whose results saturate. False: none of them.
bool saturating(const IsaState& cpu, uint32_t insn, const Instruction& i, Vector* out, Saturation& saturate) {
  const unsigned bits = 8u << i.size;
  const Vector a = read(cpu, i.n), old = read(cpu, i.d);

  if ((i.kind & 0x9F20FC00) == 0x0E205C00) {  // SQRSHL, UQRSHL
    if (bits == 64 && !i.full) return false;
    const Vector b = read(cpu, i.m);
    const bool is_signed = !i.upper;
    for (unsigned k = 0; k < i.lanes(bits); ++k) {
      const int shift = static_cast<int8_t>(b.get(bits, k));
      const Wide v = a.get(bits, k, is_signed);
      Wide r;
      if (shift < 0) r = round_right(v, static_cast<unsigned>(-shift));
      else if (shift < static_cast<int>(bits)) r = v * (Wide{1} << shift);
      else r = v * (Wide{1} << bits);  // too large, unless it is 0
      out->put(bits, k, static_cast<uint64_t>(saturate(r, bits, is_signed)));
    }
    return true;
  }

  // SQRDMLAH, SQRDMLSH
  const bool rounding_vector = (i.kind & 0xBF20F400) == 0x2E008400, rounding_element = (i.kind & 0xBF00D400) == 0x2F00D000;
  if (rounding_vector || rounding_element) {
    if (bits != 16 && bits != 32) return false;
    const bool subtract = insn & (rounding_vector ? 1u << 11 : 1u << 13);
    const Vector b = read(cpu, rounding_vector ? i.m : element_register(i, bits));
    for (unsigned k = 0; k < i.lanes(bits); ++k) {
      const Wide product = Wide{2} * a.get_signed(bits, k) * b.get_signed(bits, rounding_vector ? k : element_index(insn, bits));
      const Wide sum = Wide{old.get_signed(bits, k)} * (Wide{1} << bits) + (subtract ? -product : product);
      out->put(bits, k, static_cast<uint64_t>(saturate(round_right(sum, bits), bits, true)));
    }
    return true;
  }

  // SQDMLAL, SQDMLSL, SQDMULL
  const uint32_t three = i.kind & 0xBF20FC00, element = i.kind & 0xBF00F400;
  const bool by_vector = three == 0x0E209000 || three == 0x0E20B000 || three == 0x0E20D000;
  if (by_vector || element == 0x0F003000 || element == 0x0F007000 || element == 0x0F00B000) {
    if (bits != 16 && bits != 32) return false;
    const bool only_product = three == 0x0E20D000 || element == 0x0F00B000;
    const bool subtract = three == 0x0E20B000 || element == 0x0F007000;
    const Vector b = read(cpu, by_vector ? i.m : element_register(i, bits));
    const unsigned count = i.scalar ? 1 : 64 / bits, first = !i.scalar && i.full ? count : 0;
    for (unsigned k = 0; k < count; ++k) {
      const Wide factor = b.get_signed(bits, by_vector ? first + k : element_index(insn, bits));
      Wide r = saturate(2 * a.get_signed(bits, first + k) * factor, 2 * bits, true);
      if (!only_product) r = saturate(old.get_signed(2 * bits, k) + (subtract ? -r : r), 2 * bits, true);
      out->put(2 * bits, k, static_cast<uint64_t>(r));
    }
    return true;
  }

  // SQRSHRN, UQRSHRN, SQRSHRUN of a scalar
  const uint32_t narrowing = insn & 0xFF80FC00;
  if (narrowing == 0x5F009C00 || narrowing == 0x7F009C00 || narrowing == 0x7F008C00) {
    const unsigned value = insn >> 16 & 127;
    if (value < 8 || value >= 64) return false;
    const unsigned to = value < 16 ? 8 : value < 32 ? 16 : 32;
    const Wide v = a.get(2 * to, 0, narrowing != 0x7F009C00);
    out->put(to, 0, static_cast<uint64_t>(saturate(round_right(v, 2 * to - value), to, narrowing == 0x5F009C00)));
    return true;
  }
  return false;
}

// Sums of products of bytes: SMMLA, UMMLA, USMMLA, USDOT, SUDOT. False: none of them.
bool products_of_bytes(const IsaState& cpu, uint32_t insn, const Instruction& i, Vector* out) {
  const Vector a = read(cpu, i.n), b = read(cpu, i.m), old = read(cpu, i.d);
  auto sum = [&](unsigned from_a, unsigned from_b, unsigned count, bool signed_a, bool signed_b) {
    int64_t s = 0;
    for (unsigned k = 0; k < count; ++k)
      s += static_cast<int64_t>(a.get(8, from_a + k, signed_a)) * static_cast<int64_t>(b.get(8, from_b + k, signed_b));
    return static_cast<uint64_t>(s);
  };

  const uint32_t matrix = insn & 0xFFE0FC00;
  if (matrix == 0x4E80A400 || matrix == 0x6E80A400 || matrix == 0x4E80AC00) {
    for (unsigned k = 0; k < 4; ++k)
      out->put(32, k, old.get(32, k) + sum(k / 2 * 8, k % 2 * 8, 8, matrix == 0x4E80A400, matrix != 0x6E80A400));
    return true;
  }
  if ((insn & 0xBFE0FC00) == 0x0E809C00) {
    for (unsigned k = 0; k < i.lanes(32); ++k) out->put(32, k, old.get(32, k) + sum(k * 4, k * 4, 4, false, true));
    return true;
  }
  const uint32_t element = insn & 0xBFC0F400;
  if (element == 0x0F80F000 || element == 0x0F00F000) {
    const bool signed_a = element == 0x0F00F000;
    for (unsigned k = 0; k < i.lanes(32); ++k)
      out->put(32, k, old.get(32, k) + sum(k * 4, element_index(insn, 32) * 4, 4, signed_a, !signed_a));
    return true;
  }
  return false;
}

// FMLAL, FMLSL and the forms for the upper half. False: none of them.
bool widening_products(const IsaState& cpu, uint32_t insn, const Instruction& i, Vector* out) {
  const uint32_t three = insn & 0xBF60FC00, element = insn & 0xBFC0B400;
  const bool lower = three == 0x0E20EC00 || element == 0x0F800000;
  const bool by_vector = three == 0x0E20EC00 || three == 0x2E20CC00;
  if (!lower && three != 0x2E20CC00 && element != 0x2F808000) return false;
  const bool subtract = insn & (by_vector ? 1u << 23 : 1u << 14);
  const Vector a = read(cpu, i.n), b = read(cpu, by_vector ? i.m : i.m & 15), old = read(cpu, i.d);
  const unsigned count = i.lanes(32), first = lower ? 0 : count;
  for (unsigned k = 0; k < count; ++k) {
    const float x = widen(a.get(16, first + k)), y = widen(b.get(16, by_vector ? first + k : element_index(insn, 16)));
    const float r = std::fma(subtract ? -x : x, y, old.get_float(k));
    uint32_t bits;
    memcpy(&bits, &r, sizeof bits);
    out->put(32, k, bits);
  }
  return true;
}

// FRINT32X, FRINT32Z, FRINT64X, FRINT64Z. False: none of them.
bool rounding_to_fit(const IsaState& cpu, uint32_t insn, const Instruction& i, Vector* out) {
  const unsigned current = cpu.get_fpcr() >> 22 & 3;
  const Vector a = read(cpu, i.n);
  if ((insn & 0xFFBE7C00) == 0x1E284000) {
    const bool is_double = insn >> 22 & 1;
    out->q[0] = round_lane(a.q[0], is_double, insn >> 16 & 1 ? 64 : 32, insn >> 15 & 1 ? current : 3);
    return true;
  }
  if ((insn & 0x9FBFEC00) == 0x0E21E800) {
    const bool is_double = insn >> 22 & 1;
    if (is_double && !i.full) return false;
    const unsigned bits = is_double ? 64 : 32;
    for (unsigned k = 0; k < i.lanes(bits); ++k)
      out->put(bits, k, round_lane(a.get(bits, k), is_double, insn >> 12 & 1 ? 64 : 32, i.upper ? current : 3));
    return true;
  }
  return false;
}

}  // namespace

IsaResult execute_vector_fallback(IsaState& cpu, uint32_t insn) {
  if (insn == 0xD50330FF) {  // SB
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return IsaResult::kDone;
  }
  if ((insn & 0xFFFFBC1F) == 0x3A00080D) {  // SETF8, SETF16
    const unsigned bits = insn & 1 << 14 ? 16 : 8;
    const uint64_t v = cpu.get_x(insn >> 5 & 31);
    const uint32_t negative = v >> (bits - 1) & 1, zero = !(v & ((1u << bits) - 1)), overflow = (v >> bits & 1) ^ negative;
    cpu.put_pstate((cpu.get_pstate() & 0x2FFFFFFF) | negative << 31 | zero << 30 | overflow << 28);
    return IsaResult::kDone;
  }

  const Instruction i(insn);
  Vector out;
  Saturation saturation;
  if (!saturating(cpu, insn, i, &out, saturation) && !products_of_bytes(cpu, insn, i, &out) &&
      !widening_products(cpu, insn, i, &out) && !rounding_to_fit(cpu, insn, i, &out))
    return IsaResult::kUnknown;
  cpu.put_v(i.d, out.q);
  if (saturation.happened()) cpu.put_saturated();
  return IsaResult::kDone;
}

}  // namespace idw
