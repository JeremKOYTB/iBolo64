// SPDX-License-Identifier: GPL-3.0-or-later

// The folder that Windows and iOS share: "Windows" in On My iPhone of the app Files. Files of iOS are
// files for Windows, too, so that both work on the same ones and nothing is copied to and fro.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace idw::share {

// `words`: what follows "share". Prints to `*out`; false: `*wrong` says why.
bool command(const std::filesystem::path& root, const std::vector<std::wstring>& words, std::wstring* out, std::wstring* wrong);

}  // namespace idw::share
