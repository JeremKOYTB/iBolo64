// SPDX-License-Identifier: GPL-3.0-or-later

// The PC's speakers and microphone, in the session's host: they play and fill the rings of
// ikernel/audio.h. The microphone is open only while a guest records,
// and never when the system is not to hear it (base/microphone_choice.h).
#pragma once
#include <string>

namespace idw::sound_host {

bool start(const std::wstring& root);  // empty: there is no system, only a program

}  // namespace idw::sound_host
