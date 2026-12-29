// SPDX-License-Identifier: GPL-3.0-or-later

// The language, the serial number and the camera of a system. The first two change at its next
// start: while iOS runs it writes the same files.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "base/camera_choice.h"
#include "cli/session.h"

namespace idw::settings {

struct Language {
  const char* code;     // as iOS names it
  const wchar_t* name;  // in itself
};
const std::vector<Language>& languages();

struct Spoken {
  std::string code;     // one of languages(), or what iOS has otherwise; empty: not known
  bool waits = false;   // for the next start
};
Spoken language(const std::filesystem::path& root);
bool set_language(const std::filesystem::path& root, const std::string& code);

std::string serial(const std::filesystem::path& root);
// Empty: the default again.
bool set_serial(const std::filesystem::path& root, const std::string& serial);
std::string random_serial();

// The camera needs a component in iOS, iDroid's capture provider. False: it is nowhere.
inline constexpr wchar_t kCameraPart[] = L"ISP.mediacapture";
bool has_camera_part(const Places& places);
// At once, also while iOS runs. Empty, or what did not work.
std::string switch_camera(const Places& places, camera_choice::Camera to);

// Before a start: hands over what waits, and prepares iOS for a camera that is on. Empty, or what
// did not work; that waits on.
std::string apply(const Places& places);

}  // namespace idw::settings
