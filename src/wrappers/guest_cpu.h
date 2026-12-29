// SPDX-License-Identifier: GPL-3.0-or-later

// One guest arm64 thread executed by the dynarmic JIT. Guest addresses are host
// addresses: the guest range is reserved in this process (see vm/guest_space.h).
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace idw {

namespace shared_arena {
class Lock;
}

struct GuestFault {
  enum class Kind { kNone, kMemory, kNoExecute, kUndefined, kBreakpoint };
  Kind kind = Kind::kNone;
  uint64_t pc = 0;
  uint64_t address = 0;
  bool write = false;
  uint32_t insn = 0;
};

class GuestCpu {
 public:
  // Called for every guest `svc`. The PC already points past the instruction.
  using SvcHandler = void (*)(GuestCpu& cpu, uint32_t imm, void* context);

  static constexpr uint32_t kCarry = 1u << 29;

  GuestCpu(SvcHandler handler, void* context);
  ~GuestCpu();
  GuestCpu(const GuestCpu&) = delete;
  GuestCpu& operator=(const GuestCpu&) = delete;

  // Runs until stop() is called or the guest faults.
  void run();
  void stop();
  // Makes this CPU leave guest code soon and go through the hook. From any thread.
  void interrupt();
  // Called on the CPU's own thread each time before it goes (back) into guest code.
  static void set_hook(void (*hook)(GuestCpu& cpu));

  uint64_t x(unsigned index) const;
  void set_x(unsigned index, uint64_t value);
  uint64_t sp() const;
  void set_sp(uint64_t value);
  uint64_t pc() const;
  void set_pc(uint64_t value);
  uint32_t pstate() const;
  void set_pstate(uint32_t value);
  std::array<uint64_t, 2> q(unsigned index) const;
  void set_q(unsigned index, std::array<uint64_t, 2> value);
  uint32_t fpsr() const;
  uint32_t fpcr() const;
  void set_fp_state(uint32_t fpsr, uint32_t fpcr);

  // TPIDRRO_EL0: the Darwin thread pointer.
  void set_thread_pointer(uint64_t value);
  uint64_t thread_pointer() const;

  // Drops translations of the range in every live thread of the process.
  static void invalidate_all(uint64_t address, uint64_t size);
  // Lets the processes of a session share the translations of code that is the same in all of
  // them. Makes the memory and gives its section, inheritable, or maps the one that `*section`
  // names. Before the first CPU. When it fails, every process translates for itself.
  static constexpr size_t kSharedCodeLocks = 16;
  // With `file` they stay in it, for the next session with this `key`.
  // Of a file with another key, but the same `guest` (which stands for the guest code), the places of the
  // programs stay, and the list of what was translated: blocks_to_translate() of them, which
  // translate_again() goes through in small steps while it returns true, in any number of threads and processes that have the code mapped.
  // `first`: blocks to translate before all others, in this order, so that they are together in memory.
  static bool init_shared_code(void** section, shared_arena::Lock* locks, void* file = nullptr, uint64_t key = 0, uint64_t guest = 0,
                               const std::vector<uint64_t>& first = {});
  static size_t blocks_to_translate();
  bool translate_again();
  // At the session's end, in its host, when nothing else runs any more.
  static void close_shared_code();
  // The guest code of this range is such code.
  static void share_code(uint64_t address, uint64_t size);
  // A place in [low, high) that programs with this identity, which stands for their code, always
  // have, and no others; 0 without one. Their code can then be shared: with `share_program_code`,
  // which goes on when that of the system libraries is not used any more, and the reverse.
  // `file` and `kind` are kept with the place: program_at() gives them, by index, until it returns false.
  static uint64_t place_of_program(const uint64_t (&identity)[2], uint64_t size, uint64_t low, uint64_t high,
                                   const std::wstring& file, uint32_t kind);
  static bool program_at(size_t index, std::wstring* file, uint32_t* kind);
  static void share_program_code(uint64_t address, uint64_t size);
  // Makes every CPU that runs guest code call world::safepoint() soon.
  static void interrupt_all();
  // In a cloned process: this CPU is the only one left.
  void after_fork_child();
  const GuestFault& fault() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace idw
