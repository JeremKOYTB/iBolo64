# Changes to dynarmic

From https://github.com/azahar-emu/dynarmic at revision `a46601580d55`, 0BSD (see `LICENSE.txt`).
Only the A64 front end and the x64 back end are built.

- All threads of a process share one code cache (`backend/x64/a64_interface.cpp`).
- Processes can share the translations of guest code that is the same in all of them
  (`interface/A64/shared_code.h`, `backend/x64/shared_code.cpp`), and keep them in a file from one run to the next.
- The A64 decoder keeps one list of matchers and indices into it, and a block's instructions come
  in smaller slabs.
- The records of blocks, links and memory accesses are kept small: block ranges by 4 KiB page,
  links as chained indices, memory accesses sorted by address.
- A failed direct memory access no longer has its block compiled again.
- `CNTVCT_EL0`, `CNTPCTSS_EL0` and `CNTVCTSS_EL0` read the same counter as `CNTPCT_EL0`.
- Registers are kept in host registers over a block also when it can stop at a memory access: only
  their stores before the access stay.
- Constant folding leaves an AND alone whose flags are used, and divides the smallest number by -1.
- Translated instead of left to the interpreter: the atomic instructions of ARMv8.1 (LDADD, LDCLR, LDEOR,
  LDSET, SWP, CAS, CASP), LDAPR, LDAPUR and STLUR, and those of pointer authentication, whose keys are off,
  FCMP of half-precision numbers, and the vector forms of SQRSHL and UQRSHL. What fails in an atomic access is found by the interpreter.
- Smaller blocks: a memory access has no code of its own for the case that it fails, the top byte of an address
  is cleared with one instruction, a branch uses the flags of the comparison before it as they are, a jump forward
  does not ask whether to stop, and what a jump does while its target is missing is in one place.
- The lower half of a register written as a whole, and the other way round, does not go through memory.
- 64 return addresses are remembered instead of 8, and blocks shared by processes are first looked up nearby.
- Shared translations are not only of one range: programs are added to an image table, each with a place found from
  its identity, and jumps between two of them are linked only within a group. A file from before the block and link
  tables were doubled keeps its lists of images and blocks.

- An exclusive store on the direct path fails also when another exclusive store changed the memory and it was
  changed back (`exclusive_versions` in `backend/x64/a64_jitstate.h`), as lock-free lists need it.
- A file of shared code whose key no longer fits, but whose guest code is the same, gives the next
  session the places of its images and the list of its blocks. `Jit::TranslateWanted` translates
  them again, in any number of threads and processes (`CodeSharing::WantedCount`, `ImageAt`).
- `CodeSharing::Init` takes a list of blocks to translate before the others, so that what runs together is together in
  memory, and `CodeSharing::own_block` tells which run.
- Calls and returns of the guest are calls and returns of the host too, so that it foresees where a return leads.
  A direct call enters the block it calls through one more instruction in front of it, which takes the return address off.
- Denser blocks. Of shared code, what a jump does while its target is missing is at the far end of the shard, and a
  conditional jump leads to the next block itself. R15 points into the CPU state, so that X0 to X30, SP and
  the flags are in reach of short instructions; X18 has given its place to the flags. A comparison or a test for zero is
  used by the branch, selection or set after it straight from the host's flags. The tag is taken off a
  base register once for all accesses near it (`ir/opt/a64_clean_addresses_pass.cpp`); the exception handler finds the
  address of one that fails. Values that are known to have zeros above are not extended again.
