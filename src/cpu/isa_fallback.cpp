// SPDX-License-Identifier: GPL-3.0-or-later

#include "cpu/isa_fallback.h"

#include <cmath>
#include <cstring>
#include <type_traits>

#include "cpu/half_float.h"
#include "cpu/vector_fallback.h"
#include "vm/guest_space.h"

namespace idw {
namespace {

struct Access {
  uint64_t* address;
  bool* write;
  // Leaves the address without its tag.
  bool ok(uint64_t& a, unsigned size, bool w) const {
    a = guest_space::untagged(a);
    if (guest_space::accessible(a, size, w)) return true;
    *address = a;
    *write = w;
    return false;
  }
};

uint64_t base_register(const IsaState& cpu, unsigned n) { return n == 31 ? cpu.get_sp() : cpu.get_x(n); }

template <typename T>
T modify(T old, T operand, unsigned op) {
  using S = std::make_signed_t<T>;
  switch (op) {
    case 0: return static_cast<T>(old + operand);
    case 1: return static_cast<T>(old & ~operand);
    case 2: return static_cast<T>(old ^ operand);
    case 3: return static_cast<T>(old | operand);
    case 4: return static_cast<S>(old) > static_cast<S>(operand) ? old : operand;
    case 5: return static_cast<S>(old) < static_cast<S>(operand) ? old : operand;
    case 6: return old > operand ? old : operand;
    case 7: return old < operand ? old : operand;
    default: return operand;  // SWP
  }
}

template <typename T>
uint64_t atomic_modify(uint64_t address, uint64_t operand, unsigned op) {
  T* p = reinterpret_cast<T*>(address);
  T old = __atomic_load_n(p, __ATOMIC_RELAXED);
  while (!__atomic_compare_exchange_n(p, &old, modify<T>(old, static_cast<T>(operand), op), true,
                                      __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
  }
  return old;
}

template <typename T>
uint64_t atomic_cas(uint64_t address, uint64_t expected, uint64_t desired) {
  T value = static_cast<T>(expected);
  __atomic_compare_exchange_n(reinterpret_cast<T*>(address), &value, static_cast<T>(desired), false,
                              __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  return value;
}

uint64_t load_acquire(uint64_t address, unsigned log2) {
  switch (log2) {
    case 0: return __atomic_load_n(reinterpret_cast<uint8_t*>(address), __ATOMIC_ACQUIRE);
    case 1: return __atomic_load_n(reinterpret_cast<uint16_t*>(address), __ATOMIC_ACQUIRE);
    case 2: return __atomic_load_n(reinterpret_cast<uint32_t*>(address), __ATOMIC_ACQUIRE);
    default: return __atomic_load_n(reinterpret_cast<uint64_t*>(address), __ATOMIC_ACQUIRE);
  }
}

void store_release(uint64_t address, uint64_t v, unsigned log2) {
  switch (log2) {
    case 0: __atomic_store_n(reinterpret_cast<uint8_t*>(address), static_cast<uint8_t>(v), __ATOMIC_RELEASE); break;
    case 1: __atomic_store_n(reinterpret_cast<uint16_t*>(address), static_cast<uint16_t>(v), __ATOMIC_RELEASE); break;
    case 2: __atomic_store_n(reinterpret_cast<uint32_t*>(address), static_cast<uint32_t>(v), __ATOMIC_RELEASE); break;
    default: __atomic_store_n(reinterpret_cast<uint64_t*>(address), v, __ATOMIC_RELEASE); break;
  }
}

int64_t sign_extend(uint64_t v, unsigned bits) {
  return static_cast<int64_t>(v << (64 - bits)) >> (64 - bits);
}

// Double to int32 with JavaScript (modulo 2^32) semantics. Z is set when exact.
uint32_t js_convert(double d, bool* exact) {
  *exact = false;
  if (!std::isfinite(d)) return 0;
  const double t = std::trunc(d);
  double m = std::fmod(t, 4294967296.0);
  if (m < 0) m += 4294967296.0;
  const uint32_t r = static_cast<uint32_t>(static_cast<uint64_t>(m));
  *exact = t == d && t >= -2147483648.0 && t <= 2147483647.0 && !(d == 0 && std::signbit(d));
  return r;
}

}  // namespace

IsaResult execute_fallback(IsaState& cpu, uint32_t insn, uint64_t* address, bool* write) {
  const Access access{address, write};
  const unsigned t = insn & 31, n = (insn >> 5) & 31, s = (insn >> 16) & 31;
  const unsigned log2 = insn >> 30;

  // LD<op>, SWP and LDAPR.
  if ((insn & 0x3F200C00) == 0x38200000) {
    const bool o3 = insn & (1u << 15);
    const unsigned opc = (insn >> 12) & 7;
    uint64_t a = base_register(cpu, n);
    if (o3 && opc == 4) {
      if ((insn & 0x00FF0000) != 0x00BF0000) return IsaResult::kUnknown;
      if (!access.ok(a, 1u << log2, false)) return IsaResult::kFault;
      cpu.put_x(t, load_acquire(a, log2));
      return IsaResult::kDone;
    }
    if (o3 && opc != 0) return IsaResult::kUnknown;
    const unsigned op = o3 ? 8 : opc;
    if (!access.ok(a, 1u << log2, true)) return IsaResult::kFault;
    const uint64_t operand = cpu.get_x(s);
    uint64_t old;
    switch (log2) {
      case 0: old = atomic_modify<uint8_t>(a, operand, op); break;
      case 1: old = atomic_modify<uint16_t>(a, operand, op); break;
      case 2: old = atomic_modify<uint32_t>(a, operand, op); break;
      default: old = atomic_modify<uint64_t>(a, operand, op); break;
    }
    cpu.put_x(t, old);
    return IsaResult::kDone;
  }

  // CAS
  if ((insn & 0x3FA07C00) == 0x08A07C00) {
    uint64_t a = base_register(cpu, n);
    const uint64_t expected = cpu.get_x(s), desired = cpu.get_x(t);
    if (!access.ok(a, 1u << log2, true)) return IsaResult::kFault;
    uint64_t old;
    switch (log2) {
      case 0: old = atomic_cas<uint8_t>(a, expected, desired); break;
      case 1: old = atomic_cas<uint16_t>(a, expected, desired); break;
      case 2: old = atomic_cas<uint32_t>(a, expected, desired); break;
      default: old = atomic_cas<uint64_t>(a, expected, desired); break;
    }
    cpu.put_x(s, old);
    return IsaResult::kDone;
  }

  // CASP
  if ((insn & 0xBFA07C00) == 0x08207C00) {
    if ((s | t) & 1) return IsaResult::kUnknown;
    uint64_t a = base_register(cpu, n);
    if (insn & (1u << 30)) {
      if (a & 15) {
        *address = a;
        *write = true;
        return IsaResult::kFault;
      }
      if (!access.ok(a, 16, true)) return IsaResult::kFault;
      using U128 = unsigned __int128;
      U128 value = (static_cast<U128>(cpu.get_x(s + 1)) << 64) | cpu.get_x(s);
      const U128 desired = (static_cast<U128>(cpu.get_x(t + 1)) << 64) | cpu.get_x(t);
      __atomic_compare_exchange_n(reinterpret_cast<U128*>(a), &value, desired, false, __ATOMIC_SEQ_CST,
                                  __ATOMIC_SEQ_CST);
      cpu.put_x(s, static_cast<uint64_t>(value));
      cpu.put_x(s + 1, static_cast<uint64_t>(value >> 64));
    } else {
      if (!access.ok(a, 8, true)) return IsaResult::kFault;
      const uint64_t expected = (cpu.get_x(s + 1) << 32) | static_cast<uint32_t>(cpu.get_x(s));
      const uint64_t desired = (cpu.get_x(t + 1) << 32) | static_cast<uint32_t>(cpu.get_x(t));
      const uint64_t old = atomic_cas<uint64_t>(a, expected, desired);
      cpu.put_x(s, static_cast<uint32_t>(old));
      cpu.put_x(s + 1, old >> 32);
    }
    return IsaResult::kDone;
  }

  // LDAPUR and STLUR
  if ((insn & 0x3F200C00) == 0x19000000) {
    const unsigned opc = (insn >> 22) & 3;
    uint64_t a = base_register(cpu, n) + sign_extend((insn >> 12) & 0x1FF, 9);
    if (!access.ok(a, 1u << log2, opc == 0)) return IsaResult::kFault;
    if (opc == 0) {
      store_release(a, cpu.get_x(t), log2);
      return IsaResult::kDone;
    }
    uint64_t v = load_acquire(a, log2);
    if (opc >= 2) {
      if (log2 == 3 || (log2 == 2 && opc == 3)) return IsaResult::kUnknown;
      v = static_cast<uint64_t>(sign_extend(v, 8u << log2));
      if (opc == 3) v = static_cast<uint32_t>(v);
    }
    cpu.put_x(t, v);
    return IsaResult::kDone;
  }

  // FJCVTZS
  if ((insn & 0xFFFFFC00) == 0x1E7E0000) {
    double d;
    const uint64_t bits = cpu.get_d(n);
    memcpy(&d, &bits, sizeof d);
    bool exact;
    cpu.put_x(t, js_convert(d, &exact));
    cpu.put_pstate((cpu.get_pstate() & 0x0FFFFFFFu) | (exact ? 1u << 30 : 0));
    return IsaResult::kDone;
  }

  const IsaResult r = execute_half_float(cpu, insn);
  return r == IsaResult::kUnknown ? execute_vector_fallback(cpu, insn) : r;
}

}  // namespace idw
