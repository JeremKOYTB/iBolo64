# iDroid

From https://github.com/tiann/iDroid at revision `648bf35baa699f8a814e8c61c16670a692cc7757`,
licensed under GPL-3.0-or-later (see `LICENSE`).

As section 7(e) of the GPL allows, iDroid's license grants no rights under trademark law to its name
or picture: https://github.com/tiann/iDroid/blob/648bf35baa699f8a814e8c61c16670a692cc7757/TRADEMARKS.md

Changed for Windows (the headers they include from outside this directory are in `src/xnu`):

- `kernel/ipc.cpp`: Mach ports, messages, semaphores and timers. Threads, waits and the sparse
  tables come from `src/xnu`; message buffers are checked before direct access. Messages carry
  vouchers (also in `kernel/ipc.h`), of which there is one to a persona.
- `kernel/kevent.cpp`, `kernel/kevent.h`: kqueues and workloops. Descriptors come from
  `src/ikernel/fd_events.cpp` instead of epoll and eventfd, waits from `src/xnu/lock.h`.
- `kernel/mach.cpp`: Mach trap dispatch. Host headers removed.
- `kernel/mig.cpp`, `kernel/mig.h`: MIG services. What was read from Linux's /proc is in
  `src/xnu/host.cpp`.
- `kernel/iokit.cpp`: IOKit services and the registry. Host access goes through
  `src/xnu/iokit_host.cpp`, the sound devices are those of `src/ikernel/audio.h`. The parser of
  binary property lists reads a shared object again instead of keeping copies of all.
- `kernel/iosurface.cpp`, `kernel/iosurface.h`, `kernel/scaler.cpp`: surfaces and scaling, in
  memory from `src/xnu/surface_memory.cpp`. A process that ends gives back the surfaces it still holds.
- `kernel/aks.h`: the key store. Its master key is read and made by `src/xnu/iokit_host.cpp`.
- `kernel/sandbox.h`: sandbox extensions and tokens.
- `kernel/psynch.cpp`, `kernel/psynch.h`: pthread mutexes, conditions and read-write locks, taken
  out of upstream's kernel into files of their own.

- `gpu/host/gpu-host.cpp`: the GPU's host, a library for Windows (`gpu/host/gpu-host.h`). It serves
  the guests' processes through a named pipe, shares surfaces as sections and draws into a window
  (`gpu/host/display_window.hpp`) instead of an Android surface.

The other files are unchanged.

`patches/` holds the changes for Windows to `tools/fwprep`, which is not in this repository, and to the
go-apfs module that it uses. `scripts/build-fwprep.ps1` applies them.