// SPDX-License-Identifier: GPL-3.0-or-later

#include "cpu/half_float.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace idw {
namespace {

using Half = uint16_t;
constexpr Half kSign = 0x8000, kInfinity = 0x7C00, kQuiet = 0x0200, kDefaultNan = 0x7E00;

enum class Rounding { kEven, kUp, kDown, kZero, kAway };

bool is_nan(Half h) { return (h & 0x7FFF) > kInfinity; }

// The constant an instruction has in eight bits.
Half constant(uint32_t bits) {
  return static_cast<Half>((bits & 128) << 8 | (bits & 64 ? 0x3000 : 0x4000) | (bits & 63) << 6);
}

double widen(Half h) {
  const int exponent = h >> 10 & 31, fraction = h & 1023;
  double v;
  if (exponent == 31) v = fraction ? std::numeric_limits<double>::quiet_NaN() : std::numeric_limits<double>::infinity();
  else v = exponent ? std::ldexp(1024 + fraction, exponent - 25) : std::ldexp(fraction, -24);
  return h & kSign ? -v : v;
}

double round_whole(double v, Rounding mode) {
  switch (mode) {
    case Rounding::kUp: return std::ceil(v);
    case Rounding::kDown: return std::floor(v);
    case Rounding::kZero: return std::trunc(v);
    case Rounding::kAway: return std::round(v);
    default: {
      const double low = std::floor(v), rest = v - low;
      const double nearest = rest > 0.5 || (rest == 0.5 && std::fmod(low, 2) != 0) ? low + 1 : low;
      return std::copysign(nearest, v);
    }
  }
}

// Every result below is exact in a double, or so near that rounding twice changes nothing.
Half narrow(double v, Rounding mode) {
  if (std::isnan(v)) return kDefaultNan;
  const Half sign = std::signbit(v) ? kSign : 0;
  if (std::isinf(v)) return sign | kInfinity;
  if (v == 0) return sign;
  const int exponent = std::max(std::ilogb(v), -14);
  double units = std::fabs(round_whole(std::ldexp(v, 10 - exponent), mode));  // up to 2048
  int biased = exponent + 15;
  if (units == 2048) {
    units = 1024;
    ++biased;
  }
  if (biased >= 31) {
    const bool largest = mode == Rounding::kZero || mode == (sign ? Rounding::kUp : Rounding::kDown);
    return sign | (largest ? kInfinity - 1 : kInfinity);
  }
  const int fraction = static_cast<int>(units);
  return static_cast<Half>(sign | (fraction < 1024 ? fraction : (biased << 10) + fraction - 1024));
}

Rounding current_rounding(const IsaState& cpu) { return static_cast<Rounding>(cpu.get_fpcr() >> 22 & 3); }

uint32_t compare(Half a, Half b) {
  if (is_nan(a) || is_nan(b)) return 0b0011;
  const double x = widen(a), y = widen(b);
  return x == y ? 0b0110 : x < y ? 0b1000 : 0b0010;
}

bool holds(uint32_t condition, uint32_t pstate) {
  const bool n = pstate >> 31 & 1, z = pstate >> 30 & 1, c = pstate >> 29 & 1, v = pstate >> 28 & 1;
  bool r;
  switch (condition >> 1) {
    case 0: r = z; break;
    case 1: r = c; break;
    case 2: r = n; break;
    case 3: r = v; break;
    case 4: r = c && !z; break;
    case 5: r = n == v; break;
    case 6: r = n == v && !z; break;
    default: return true;
  }
  return r != ((condition & 1) != 0);
}

Half pick(Half a, Half b, bool larger, bool numbers) {
  if (numbers && is_nan(a) != is_nan(b)) return is_nan(a) ? b : a;
  if (is_nan(a)) return a | kQuiet;
  if (is_nan(b)) return b | kQuiet;
  const double x = widen(a), y = widen(b);
  if (x == y) return larger ? a & b : a | b;  // of the two zeros
  return (x > y) == larger ? a : b;
}

template <typename T>
T saturate(double v) {
  using Limits = std::numeric_limits<T>;
  if (std::isnan(v)) return 0;
  if (v >= std::ldexp(1.0, Limits::digits)) return Limits::max();
  return v < static_cast<double>(Limits::min()) ? Limits::min() : static_cast<T>(v);
}

uint64_t to_integer(double v, bool wide, bool is_signed) {
  if (wide) return is_signed ? static_cast<uint64_t>(saturate<int64_t>(v)) : saturate<uint64_t>(v);
  return is_signed ? static_cast<uint32_t>(saturate<int32_t>(v)) : saturate<uint32_t>(v);
}

double from_integer(uint64_t v, bool wide, bool is_signed) {
  if (wide) return is_signed ? static_cast<double>(static_cast<int64_t>(v)) : static_cast<double>(v);
  return is_signed ? static_cast<double>(static_cast<int32_t>(v)) : static_cast<double>(static_cast<uint32_t>(v));
}

}  // namespace

namespace {

// Of a vector register; a scalar is a vector of one.
struct Lanes {
  Half h[8] = {};
};
Lanes read(const IsaState& cpu, unsigned index) {
  uint64_t v[2];
  cpu.get_v(index, v);
  Lanes out;
  memcpy(out.h, v, sizeof v);
  return out;
}
void write(IsaState& cpu, unsigned index, Lanes lanes, unsigned count) {
  std::fill(lanes.h + count, lanes.h + 8, Half{0});
  uint64_t v[2];
  memcpy(v, lanes.h, sizeof v);
  cpu.put_v(index, v);
}

Half truth(bool v) { return v ? 0xFFFF : 0; }

// What an operation makes of its operands when one is not a number. False: both are.
bool not_numbers(Half a, Half b, Half* out) {
  if (!is_nan(a) && !is_nan(b)) return false;
  *out = (is_nan(a) ? a : b) | kQuiet;
  return true;
}
Half arithmetic(char operation, Half a, Half b, Rounding rounding) {
  Half r;
  if (not_numbers(a, b, &r)) return r;
  const double x = widen(a), y = widen(b);
  switch (operation) {
    case '+': return narrow(x + y, rounding);
    case '-': return narrow(x - y, rounding);
    case '*': return narrow(x * y, rounding);
    default: return narrow(x / y, rounding);
  }
}
// For FMULX and the two steps, where infinity times zero has a value.
double product(Half a, Half b, double of_infinity_and_zero) {
  const double x = widen(a), y = widen(b);
  if ((std::isinf(x) && y == 0) || (x == 0 && std::isinf(y)))
    return std::signbit(x) != std::signbit(y) ? -of_infinity_and_zero : of_infinity_and_zero;
  return x * y;
}
Half multiply_add(Half sum, Half a, Half b, bool subtract, Rounding rounding) {
  for (const Half h : {sum, a, b})
    if (is_nan(h)) return h | kQuiet;
  const double v = widen(a) * widen(b);
  return narrow(widen(sum) + (subtract ? -v : v), rounding);
}

// The architecture's estimates, which have eight bits.
Half reciprocal_estimate(Half h, Rounding rounding) {
  if (is_nan(h)) return h | kQuiet;
  const double v = widen(h);
  if (std::isinf(v)) return h & kSign;
  if (v == 0) return h | kInfinity;
  if (std::fabs(v) < std::ldexp(1.0, -16)) return narrow(std::copysign(1e9, v), rounding);
  int exponent;
  const double part = std::frexp(std::fabs(v), &exponent);
  const int a = static_cast<int>(part * 512) * 2 + 1, r = ((1 << 19) / a + 1) / 2;
  return narrow(std::copysign(std::ldexp(r, -8 - exponent), v), Rounding::kZero);
}
Half root_estimate(Half h) {
  if (is_nan(h)) return h | kQuiet;
  const double v = widen(h);
  if (v == 0) return h | kInfinity;
  if (v < 0) return kDefaultNan;
  if (std::isinf(v)) return 0;
  int exponent;
  double part = std::frexp(v, &exponent);
  if (exponent & 1) {
    part /= 2;
    ++exponent;
  }
  int a = static_cast<int>(part * 512);
  a = a < 256 ? a * 2 + 1 : ((a >> 1 << 1) + 1) * 2;
  int b = 512;
  while (static_cast<int64_t>(a) * (b + 1) * (b + 1) < 1 << 28) ++b;
  return narrow(std::ldexp((b + 1) / 2, -8 - exponent / 2), Rounding::kZero);
}

// An operation on two registers, by its bits U, a and opcode. False: there is none.
bool combine(unsigned operation, Half a, Half b, Half old, Rounding rounding, Half* out) {
  const double x = widen(a), y = widen(b);  // comparisons with a NaN are false
  switch (operation) {
    case 0b0'0'000: *out = pick(a, b, true, true); return true;
    case 0b0'1'000: *out = pick(a, b, false, true); return true;
    case 0b0'0'001: *out = multiply_add(old, a, b, false, rounding); return true;
    case 0b0'1'001: *out = multiply_add(old, a, b, true, rounding); return true;
    case 0b0'0'010: *out = arithmetic('+', a, b, rounding); return true;
    case 0b0'1'010: *out = arithmetic('-', a, b, rounding); return true;
    case 0b0'0'011:
      if (!not_numbers(a, b, out)) *out = narrow(product(a, b, 2), rounding);
      return true;
    case 0b0'0'100: *out = truth(x == y); return true;
    case 0b0'0'110: *out = pick(a, b, true, false); return true;
    case 0b0'1'110: *out = pick(a, b, false, false); return true;
    case 0b0'0'111:
      if (!not_numbers(a, b, out)) *out = narrow(2 - product(a, b, 0), rounding);
      return true;
    case 0b0'1'111:
      if (!not_numbers(a, b, out)) *out = narrow((3 - product(a, b, 0)) / 2, rounding);
      return true;
    case 0b1'0'011: *out = arithmetic('*', a, b, rounding); return true;
    case 0b1'0'100: *out = truth(x >= y); return true;
    case 0b1'1'100: *out = truth(x > y); return true;
    case 0b1'0'101: *out = truth(std::fabs(x) >= std::fabs(y)); return true;
    case 0b1'1'101: *out = truth(std::fabs(x) > std::fabs(y)); return true;
    case 0b1'0'111: *out = arithmetic('/', a, b, rounding); return true;
    case 0b1'1'010: *out = arithmetic('-', a, b, rounding) & 0x7FFF; return true;
    default: return false;
  }
}

// The same on neighbours (FADDP and the others).
bool combine_pair(unsigned operation, Half a, Half b, Rounding rounding, Half* out) {
  switch (operation) {
    case 0b1'0'000: *out = pick(a, b, true, true); return true;
    case 0b1'1'000: *out = pick(a, b, false, true); return true;
    case 0b1'0'010: *out = arithmetic('+', a, b, rounding); return true;
    case 0b1'0'110: *out = pick(a, b, true, false); return true;
    case 0b1'1'110: *out = pick(a, b, false, false); return true;
    default: return false;
  }
}

Half to_lane(double v, bool is_signed) {
  if (is_signed) return static_cast<Half>(saturate<int16_t>(v));
  return saturate<uint16_t>(v);
}
double from_lane(Half h, bool is_signed) {
  if (is_signed) return static_cast<int16_t>(h);
  return h;
}

Half round_lane(Half h, Rounding how, Rounding rounding) {
  if (is_nan(h)) return h | kQuiet;
  if ((h & 0x7FFF) == kInfinity) return h;
  return narrow(std::copysign(round_whole(widen(h), how), widen(h)), rounding);
}

// An operation on one register, by its bits U, a and opcode.
bool change(unsigned operation, Half h, Rounding rounding, Half* out) {
  const double v = widen(h);
  const bool is_signed = !(operation >> 6);
  switch (operation) {
    case 0b0'0'11000: *out = round_lane(h, Rounding::kEven, rounding); return true;
    case 0b0'0'11001: *out = round_lane(h, Rounding::kDown, rounding); return true;
    case 0b0'1'11000: *out = round_lane(h, Rounding::kUp, rounding); return true;
    case 0b0'1'11001: *out = round_lane(h, Rounding::kZero, rounding); return true;
    case 0b1'0'11000: *out = round_lane(h, Rounding::kAway, rounding); return true;
    case 0b1'0'11001: case 0b1'1'11001: *out = round_lane(h, rounding, rounding); return true;
    case 0b0'0'11010: case 0b1'0'11010: *out = to_lane(round_whole(v, Rounding::kEven), is_signed); return true;
    case 0b0'0'11011: case 0b1'0'11011: *out = to_lane(round_whole(v, Rounding::kDown), is_signed); return true;
    case 0b0'1'11010: case 0b1'1'11010: *out = to_lane(round_whole(v, Rounding::kUp), is_signed); return true;
    case 0b0'1'11011: case 0b1'1'11011: *out = to_lane(round_whole(v, Rounding::kZero), is_signed); return true;
    case 0b0'0'11100: case 0b1'0'11100: *out = to_lane(round_whole(v, Rounding::kAway), is_signed); return true;
    case 0b0'0'11101: case 0b1'0'11101: *out = narrow(from_lane(h, is_signed), rounding); return true;
    case 0b0'1'01100: *out = truth(v > 0); return true;
    case 0b0'1'01101: *out = truth(v == 0); return true;
    case 0b0'1'01110: *out = truth(v < 0); return true;
    case 0b1'1'01100: *out = truth(v >= 0); return true;
    case 0b1'1'01101: *out = truth(v <= 0); return true;
    case 0b0'1'01111: *out = h & 0x7FFF; return true;
    case 0b1'1'01111: *out = h ^ kSign; return true;
    case 0b0'1'11101: *out = reciprocal_estimate(h, rounding); return true;
    case 0b1'1'11101: *out = root_estimate(h); return true;
    case 0b1'1'11111: *out = is_nan(h) ? h | kQuiet : narrow(std::sqrt(v), rounding); return true;
    default: return false;
  }
}

IsaResult execute_vector(IsaState& cpu, uint32_t insn) {
  const unsigned d = insn & 31, n = insn >> 5 & 31, m = insn >> 16 & 31;
  const bool scalar = insn >> 28 & 1, upper = insn >> 29 & 1, second = insn >> 23 & 1;
  const unsigned count = scalar ? 1 : insn >> 30 & 1 ? 8 : 4;
  const uint32_t kind = insn & ~0x50000000u;  // the same for scalars and both sizes of vectors
  const Rounding rounding = current_rounding(cpu);
  const Lanes a = read(cpu, n), b = read(cpu, m), old = read(cpu, d);
  Lanes out;
  auto done = [&](unsigned lanes) {
    write(cpu, d, out, lanes);
    return IsaResult::kDone;
  };

  if ((kind & 0x9F60C400) == 0x0E400400) {  // three registers
    const unsigned operation = upper << 4 | second << 3 | (insn >> 11 & 7);
    for (unsigned i = 0; i < count; ++i) {
      if (combine(operation, a.h[i], b.h[i], old.h[i], rounding, &out.h[i])) continue;
      if (scalar) return IsaResult::kUnknown;
      const Half* const pair = (i < count / 2 ? a : b).h + i % (count / 2) * 2;
      if (!combine_pair(operation, pair[0], pair[1], rounding, &out.h[i])) return IsaResult::kUnknown;
    }
    return done(count);
  }
  if ((kind & 0x9F7E0C00) == 0x0E780800) {  // one register
    const unsigned opcode = insn >> 12 & 31;
    if (scalar && opcode == 0b11111 && !upper && second) {  // FRECPX
      const Half h = a.h[0], sign = h & kSign;
      out.h[0] = is_nan(h) ? h | kQuiet : h & kInfinity ? sign | (~h & kInfinity) : sign | 30 << 10;
      return done(1);
    }
    for (unsigned i = 0; i < count; ++i)
      if (!change(upper << 6 | second << 5 | opcode, a.h[i], rounding, &out.h[i])) return IsaResult::kUnknown;
    return done(count);
  }
  if ((kind & 0x9FC00400) == 0x0F000000) {  // by an element
    const Half element = read(cpu, m & 15).h[(insn >> 11 & 1) << 2 | (insn >> 21 & 1) << 1 | (insn >> 20 & 1)];
    const unsigned opcode = insn >> 12 & 15;
    unsigned operation;
    if (opcode == 9) operation = upper ? 0b0'0'011 : 0b1'0'011;
    else if (!upper && (opcode == 1 || opcode == 5)) operation = opcode == 1 ? 0b0'0'001 : 0b0'1'001;
    else return IsaResult::kUnknown;
    for (unsigned i = 0; i < count; ++i) combine(operation, a.h[i], element, old.h[i], rounding, &out.h[i]);
    return done(count);
  }
  if ((kind & 0x9FF0FC00) == 0x0F10FC00 || (kind & 0x9FF0FC00) == 0x0F10E400) {  // fixed-point numbers
    const int fraction = 32 - static_cast<int>(insn >> 16 & 31);
    const bool from_fixed = (kind & 0xFC00) == 0xE400;
    for (unsigned i = 0; i < count; ++i)
      out.h[i] = from_fixed ? narrow(std::ldexp(from_lane(a.h[i], !upper), -fraction), rounding)
                            : to_lane(std::trunc(std::ldexp(widen(a.h[i]), fraction)), !upper);
    return done(count);
  }
  if ((insn & 0xBFF8FC00) == 0x0F00FC00) {  // FMOV of a constant
    std::fill(out.h, out.h + count, constant((insn >> 16 & 7) << 5 | (insn >> 5 & 31)));
    return done(count);
  }
  // Across a vector, or the two lanes of a pair
  if ((kind & 0xFF7F0C00) == 0x0E300800) {
    const unsigned opcode = insn >> 12 & 31;
    const bool add = scalar && opcode == 0b01101 && !second, numbers = opcode == 0b01100;
    if (!add && !numbers && opcode != 0b01111) return IsaResult::kUnknown;
    Lanes v = a;
    for (unsigned left = scalar ? 2 : count; left > 1; left /= 2)
      for (unsigned i = 0; i < left; i += 2)
        v.h[i / 2] = add ? arithmetic('+', v.h[i], v.h[i + 1], rounding) : pick(v.h[i], v.h[i + 1], !second, numbers);
    out.h[0] = v.h[0];
    return done(1);
  }
  return IsaResult::kUnknown;
}

}  // namespace

IsaResult execute_half_float(IsaState& cpu, uint32_t insn) {
  if ((insn & 0x9E000000) == 0x0E000000 || (insn & 0xDE000000) == 0x5E000000) return execute_vector(cpu, insn);
  const unsigned d = insn & 31, n = insn >> 5 & 31, m = insn >> 16 & 31;
  const Half a = static_cast<Half>(cpu.get_d(n)), b = static_cast<Half>(cpu.get_d(m));
  const Rounding rounding = current_rounding(cpu);
  auto done = [&](Half r) {
    cpu.put_d(d, r);
    return IsaResult::kDone;
  };
  auto set_flags = [&](uint32_t flags) {
    cpu.put_pstate((cpu.get_pstate() & 0x0FFFFFFF) | flags << 28);
    return IsaResult::kDone;
  };

  // FMADD, FMSUB, FNMADD, FNMSUB
  if ((insn & 0xFFC00000) == 0x1FC00000) {
    const Half c = static_cast<Half>(cpu.get_d(insn >> 10 & 31));
    const bool negate = insn & 1 << 21, subtract = insn & 1 << 15;
    for (const Half h : {c, a, b})
      if (is_nan(h)) return done(h | kQuiet);
    const double product = widen(a) * widen(b);
    return done(narrow((negate ? -widen(c) : widen(c)) + (negate != subtract ? -product : product), rounding));
  }

  // Conversions between whole or fixed-point numbers and halves, and FMOV
  if ((insn & 0x7FC00000) == 0x1EC00000) {
    const bool wide = insn >> 31;
    const unsigned mode = insn >> 19 & 3, opcode = insn >> 16 & 7;
    const bool fixed = !(insn & 1 << 21);
    if (fixed || !(insn >> 10 & 63)) {
      const int scale = fixed ? 64 - static_cast<int>(insn >> 10 & 63) : 0;
      if (fixed && !(mode == 0 && (opcode == 2 || opcode == 3)) && !(mode == 3 && opcode < 2)) return IsaResult::kUnknown;
      if (opcode == 2 || opcode == 3) {
        if (mode) return IsaResult::kUnknown;
        return done(narrow(std::ldexp(from_integer(cpu.get_x(n), wide, opcode == 2), -scale), rounding));
      }
      if (opcode == 6 && !mode) {
        cpu.put_x(d, a);
        return IsaResult::kDone;
      }
      if (opcode == 7 && !mode) return done(static_cast<Half>(cpu.get_x(n)));
      if (opcode > 5 || (opcode > 1 && mode)) return IsaResult::kUnknown;
      const Rounding how = opcode > 1 ? Rounding::kAway : static_cast<Rounding>(mode);
      cpu.put_x(d, to_integer(round_whole(std::ldexp(widen(a), scale), how), wide, !(opcode & 1)));
      return IsaResult::kDone;
    }
  }

  if ((insn & 0xFFE00000) != 0x1EE00000) return IsaResult::kUnknown;
  const uint32_t condition = insn >> 12 & 15;
  switch (insn >> 10 & 3) {
    case 1:  // FCCMP
      return set_flags(holds(condition, cpu.get_pstate()) ? compare(a, b) : insn & 15);
    case 3:  // FCSEL
      return done(holds(condition, cpu.get_pstate()) ? a : b);
    case 2: {
      const unsigned opcode = condition;
      if (opcode >= 4 && opcode <= 7) return done(pick(a, b, !(opcode & 1), opcode >= 6));
      if (opcode > 8) return IsaResult::kUnknown;
      if (is_nan(a)) return done(a | kQuiet);
      if (is_nan(b)) return done(b | kQuiet);
      const double x = widen(a), y = widen(b);
      switch (opcode) {
        case 0: return done(narrow(x * y, rounding));
        case 1: return done(narrow(x / y, rounding));
        case 2: return done(narrow(x + y, rounding));
        case 3: return done(narrow(x - y, rounding));
        default: return done(narrow(-(x * y), rounding));
      }
    }
    default: break;
  }
  if ((insn & 0x3C00) == 0x2000 && !(insn & 7)) return set_flags(compare(a, insn & 8 ? 0 : b));  // FCMP, FCMPE
  if ((insn & 0x1FE0) == 0x1000) return done(constant(insn >> 13 & 255));  // FMOV
  if ((insn & 0x7C00) == 0x4000) {
    const unsigned opcode = insn >> 15 & 63;
    if (opcode == 0) return done(a);
    if (opcode == 1) return done(a & 0x7FFF);
    if (opcode == 2) return done(a ^ kSign);
    if (opcode != 3 && (opcode < 8 || opcode == 13 || opcode > 15)) return IsaResult::kUnknown;
    if (is_nan(a)) return done(a | kQuiet);
    if (opcode == 3) return done(narrow(std::sqrt(widen(a)), rounding));
    const Rounding how = opcode >= 14 ? rounding : static_cast<Rounding>(opcode - 8);
    if ((a & kInfinity) == kInfinity) return done(a);
    return done(narrow(std::copysign(round_whole(widen(a), how), widen(a)), rounding));
  }
  return IsaResult::kUnknown;
}

}  // namespace idw
