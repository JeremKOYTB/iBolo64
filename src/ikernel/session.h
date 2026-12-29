// SPDX-License-Identifier: GPL-3.0-or-later

// One running system: a host process, which runs no guest code, and the guest's processes.
//
// The host makes the shared memory, starts every Windows process that begins with a program
// (exec.h) and ends with the first of them; Windows then ends what is left. fork() alone clones
// a process by itself: a cloned one cannot start others the usual way, so it asks the host too.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "ikernel/trap.h"
#include "wrappers/panel_window.h"

namespace idw::ikernel::session {

// Runs a system whose first program has these arguments. A program that does not start with "/"
// is a path of the host's. Returns the exit code for the shell.
int host(const wchar_t* root, const Process& options, const panel_window::Options& screen, const std::vector<std::string>& arguments);

// The part of a process that the host has started: the arguments after the program's name.
[[noreturn]] void guest(wchar_t** arguments);

// Starts a Windows process that enters the program described at `start` (see exec.h). Returns
// its id, 0 on failure.
uint32_t start_process(const void* start);

}  // namespace idw::ikernel::session
