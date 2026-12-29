// SPDX-License-Identifier: GPL-3.0-or-later

// Names and letters as the keys of a US keyboard, in the form the session's host takes them:
// HID usages in hexadecimal, joined by "+".
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace idw::keys {

// A button of the phone: usage page << 16 | usage. 0: none.
inline uint32_t button(const std::string& name) {
  if (name == "power") return 0x0C0030;
  if (name == "volup") return 0x0C00E9;
  if (name == "voldown") return 0x0C00EA;
  return 0;
}

// Empty: it is not on this keyboard.
inline std::string of_letter(wchar_t c) {
  // From usage 0x1E and from 0x33 on. What Shift leaves alone is \r there.
  constexpr char kFirst[] = "1234567890\n\x1B\b\t -=[]\\", kFirstShifted[] = "!@#$%^&*()\r\r\r\r\r_+{}|";
  constexpr char kSecond[] = ";'`,./", kSecondShifted[] = ":\"~<>?";
  const auto text = [](int usage, bool shift) {
    char out[16];
    snprintf(out, sizeof out, shift ? "e1+%x" : "%x", static_cast<unsigned>(usage));
    return std::string(out);
  };
  if (c >= 'a' && c <= 'z') return text(4 + (c - 'a'), false);
  if (c >= 'A' && c <= 'Z') return text(4 + (c - 'A'), true);
  if (!c || c > 0x7E || c == '\r') return {};
  const char letter = static_cast<char>(c);
  if (const char* p = strchr(kFirst, letter)) return text(0x1E + static_cast<int>(p - kFirst), false);
  if (const char* p = strchr(kFirstShifted, letter)) return text(0x1E + static_cast<int>(p - kFirstShifted), true);
  if (const char* p = strchr(kSecond, letter)) return text(0x33 + static_cast<int>(p - kSecond), false);
  if (const char* p = strchr(kSecondShifted, letter)) return text(0x33 + static_cast<int>(p - kSecondShifted), true);
  return {};
}

// "cmd+shift+4", "return", "a". Empty: no such key.
inline std::string chord(const std::string& name) {
  struct Named {
    const char *name, *usage;
  };
  constexpr Named kNamed[] = {{"cmd", "e3"},       {"ctrl", "e0"},  {"shift", "e1"}, {"alt", "e2"},    {"return", "28"}, {"enter", "28"},
                              {"esc", "29"},       {"tab", "2b"},   {"space", "2c"}, {"delete", "4c"}, {"pageup", "4b"}, {"pagedown", "4e"},
                              {"backspace", "2a"}, {"right", "4f"}, {"left", "50"},  {"down", "51"},   {"up", "52"}};
  std::string out;
  for (size_t at = 0; at <= name.size();) {
    size_t end = name.find('+', at);
    if (end == std::string::npos) end = name.size();
    const std::string part = name.substr(at, end - at);
    std::string usage = part.size() == 1 ? of_letter(static_cast<unsigned char>(part[0])) : "";
    for (const Named& k : kNamed)
      if (part == k.name) usage = k.usage;
    if (usage.empty()) return {};
    if (!out.empty()) out += '+';
    out += usage;
    at = end + 1;
  }
  return out;
}

}  // namespace idw::keys
