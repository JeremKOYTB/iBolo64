// SPDX-License-Identifier: GPL-3.0-or-later

// Which translations go together in memory: those that iOS runs most, so that the processor waits less for
// instructions. "ikernel --record DIRECTORY" writes down what runs.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace idw::translation_order {

// Beside the root of a system.
inline constexpr wchar_t kFile[] = L"translations.first";

// Makes the file `to` out of a directory with recordings; the next start translates in this order. The
// programs with the numbers of `before` come first.
bool make(const std::filesystem::path& directory, const std::vector<std::wstring>& before, const std::filesystem::path& to,
          size_t* count, std::string* wrong);

}  // namespace idw::translation_order
