// SPDX-License-Identifier: GPL-3.0-or-later

// Software execution of the arm64 instructions the JIT does not translate:
// LSE atomics, RCpc loads and stores, pointer authentication, FJCVTZS, arithmetic on
// half-precision numbers and some vector instructions.
#pragma once
#include <cstdint>

namespace idw {

// Register access for the fallback. Index 31 reads as zero and ignores writes.
class IsaState {
 public:
  virtual uint64_t get_x(unsigned index) const = 0;
  virtual void put_x(unsigned index, uint64_t value) = 0;
  virtual uint64_t get_sp() const = 0;
  virtual uint32_t get_pstate() const = 0;
  virtual void put_pstate(uint32_t value) = 0;
  virtual uint64_t get_d(unsigned index) const = 0;
  virtual void put_d(unsigned index, uint64_t value) = 0;  // clears the upper half
  virtual void get_v(unsigned index, uint64_t value[2]) const = 0;
  virtual void put_v(unsigned index, const uint64_t value[2]) = 0;
  virtual uint32_t get_fpcr() const = 0;
  virtual void put_saturated() = 0;  // FPSR.QC

 protected:
  ~IsaState() = default;
};

enum class IsaResult { kDone, kFault, kUnknown };

// Executes `insn`; the caller advances the PC. On kFault, *address and *write describe the access.
IsaResult execute_fallback(IsaState& cpu, uint32_t insn, uint64_t* address, bool* write);

}  // namespace idw
