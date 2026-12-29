// SPDX-License-Identifier: GPL-3.0-or-later
//
// What a new serial number and a new language need follows iDroid's Kernel.java and Locales.java
// (GPL-3.0-or-later).

#include "cli/settings.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>

#include "base/beside_root.h"
#include "base/serial_choice.h"
#include "cli/session.h"

namespace idw::settings {
namespace {

namespace fs = std::filesystem;
constexpr wchar_t kLanguageFile[] = L"language", kSerialSeen[] = L"serial-in-use";
constexpr wchar_t kGestalt[] = L"com.apple.MobileGestalt.plist";

std::string contents(const fs::path& file) {
  std::ifstream in(any_length(file), std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

// The strings that a binary property list has for a key of its outermost dictionary: one, or those
// of an array.
class Plist {
 public:
  explicit Plist(std::string data) : data_(std::move(data)) {
    constexpr size_t kTrailer = 32;
    if (data_.size() < 8 + kTrailer || data_.compare(0, 6, "bplist")) return;
    const size_t t = data_.size() - kTrailer;
    offset_size_ = static_cast<uint8_t>(data_[t + 6]);
    ref_size_ = static_cast<uint8_t>(data_[t + 7]);
    count_ = number(t + 8, 8);
    top_ = number(t + 16, 8);
    table_ = number(t + 24, 8);
  }
  std::vector<std::string> strings(const std::string& key) const {
    std::vector<std::string> out;
    size_t at, n;
    if (open(top_, 0xD, &at, &n))
      for (size_t i = 0; i < n; ++i) {
        if (text(ref(at, i)) != key) continue;
        const uint64_t value = ref(at, n + i);
        size_t first, many;
        if (!open(value, 0xA, &first, &many)) return {text(value)};
        for (size_t k = 0; k < many; ++k) out.push_back(text(ref(first, k)));
      }
    return out;
  }

 private:
  uint64_t number(uint64_t at, size_t size) const {
    if (size > 8 || at > data_.size() || size > data_.size() - at) return UINT64_MAX;
    uint64_t v = 0;
    for (size_t i = 0; i < size; ++i) v = v << 8 | static_cast<uint8_t>(data_[at + i]);
    return v;
  }
  uint64_t ref(size_t first, size_t i) const { return number(first + i * ref_size_, ref_size_); }
  // Where the content of an object of this kind begins, and how many elements it has.
  bool open(uint64_t object, uint8_t kind, size_t* at, size_t* n) const {
    if (object >= count_) return false;
    const uint64_t place = number(table_ + object * offset_size_, offset_size_);
    if (place >= data_.size()) return false;
    const auto mark = static_cast<uint8_t>(data_[place]);
    if (mark >> 4 != kind) return false;
    *at = place + 1;
    *n = mark & 0xF;
    if (*n == 0xF) {
      const size_t size = size_t{1} << (number(*at, 1) & 3);
      *n = number(*at + 1, size);
      *at += 1 + size;
    }
    return *n <= data_.size();
  }
  std::string text(uint64_t object) const {
    size_t at, n;
    return open(object, 0x5, &at, &n) && at <= data_.size() ? data_.substr(at, n) : "";
  }

  std::string data_;
  size_t offset_size_ = 0, ref_size_ = 0;
  uint64_t count_ = 0, top_ = 0, table_ = 0;
};

constexpr wchar_t kPreferences[] = L"private/var/mobile/Library/Preferences/.GlobalPreferences.plist";
// Where iOS's own Settings keep the languages, too, once they were changed there. It goes first.
constexpr wchar_t kChosenInside[] = L"private/var/mobile/Library/Preferences/.GlobalPreferences_m.plist";
std::vector<std::string> spoken(const fs::path& root) {
  constexpr char kKey[] = "AppleLanguages";
  const auto inside = Plist(contents(root / kChosenInside)).strings(kKey);
  return inside.empty() ? Plist(contents(root / kPreferences)).strings(kKey) : inside;
}

// "zh-Hans" of "zh-Hans-US": the longest of ours that it begins with.
std::string known(const std::string& language) {
  std::string best;
  for (const Language& l : languages()) {
    const std::string code = l.code;
    if (code.size() > best.size() && !language.compare(0, code.size(), code) && (language.size() == code.size() || language[code.size()] == '-'))
      best = code;
  }
  return best;
}
// "US" of "en_US@calendar=...".
std::string region(const Plist& preferences) {
  const auto locale = preferences.strings("AppleLocale");
  std::string s = locale.empty() ? "" : locale[0].substr(0, locale[0].find('@'));
  s = s.find('_') == std::string::npos ? "" : s.substr(s.rfind('_') + 1);
  const bool fits = (s.size() == 2 || s.size() == 3) && std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
  return fits ? s : "US";
}

// fwprep writes only what differs from its last time. What was chosen in iOS since then it does not
// know, so it forgets that time.
void forget_last(const fs::path& root) {
  const fs::path stamp = any_length(root / L"private/var/idroid/locale.json");
  std::string text = contents(stamp);
  if (text.empty()) return;
  for (const char* key : {"\"locale\"", "\"languages\""})
    if (const size_t at = text.find(key); at != std::string::npos) text.insert(at + 1, "old-");
  std::ofstream(stamp, std::ios::binary | std::ios::trunc) << text;
}

bool run(const fs::path& program, const std::vector<std::wstring>& words) {
  std::wstring command = quoted(program);
  for (const std::wstring& w : words) command += L" " + quoted(w);
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process;
  if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return !code;
}

bool apply_language(const Places& places) {
  const fs::path& root = places.root;
  const std::string code = beside_root::read(root, kLanguageFile);
  if (code.empty()) return true;
  const std::string where = region(Plist(contents(root / kPreferences)));
  std::string all = code + "-" + where;
  for (const std::string& other : spoken(root))
    if (!other.empty() && known(other) != code) all += "," + other;
  forget_last(root);
  if (!run(places.part(L"fwprep.exe"),
           {L"locale", L"-root", root.wstring(), L"-languages", to_wide(all), L"-locale", to_wide(code + "_" + where)}))
    return false;
  std::error_code error;
  fs::remove(any_length(root / kChosenInside), error);
  return !error && beside_root::write(root, kLanguageFile, "");
}

// What is installed already, or the one to install.
fs::path camera_part(const Places& places) {
  std::error_code error;
  for (const fs::path& part : {places.part(kCameraPart), places.root / L"System/Library/MediaCapture" / kCameraPart})
    if (fs::is_regular_file(part, error)) return part;
  return {};
}

// Both lenses are the webcam, in the size that wrappers/camera_host.cpp gives. Doing it again changes nothing.
bool apply_camera(const Places& places) {
  const fs::path& root = places.root;
  if (camera_choice::read(root) == camera_choice::Camera::kOff) return true;
  // iOS wants to know the lens: that of a usual webcam, which sees 43 degrees from top to bottom.
  constexpr char kLens[] =
      R"({"width": 1440, "height": 1080, "hasAutoFocus": false, "PixelSize": 1.9, "FocalLength": 3.47, "LensFNumber": 2.0})";
  const fs::path part = camera_part(places), lenses = beside_root::file(root, L"camera-lenses.json");
  if (part.empty()) return false;
  std::ofstream(lenses, std::ios::binary | std::ios::trunc) << "{\"Back Camera\": " << kLens << ", \"Front Camera\": " << kLens << "}\n";
  const bool done = run(places.part(L"fwprep.exe"), {L"camera", root.wstring(), part.wstring(), lenses.wstring(), L"-microphone"});
  std::error_code error;
  fs::remove(lenses, error);
  return done;
}

// iOS keeps the number in caches of its own.
void apply_serial(const fs::path& root) {
  const std::string now = serial_choice::read(root), seen = beside_root::read(root, kSerialSeen);
  if (now == seen) return;
  std::error_code error;
  fs::remove(any_length(root / L"private/var/mobile/Library/Caches" / kGestalt), error);
  for (const auto& group : fs::directory_iterator(any_length(root / L"private/var/containers/Shared/SystemGroup"), error))
    fs::remove(group.path() / L"Library" / L"Caches" / kGestalt, error);
  beside_root::write(root, kSerialSeen, now);
}

}  // namespace

const std::vector<Language>& languages() {
  static const std::vector<Language> all = {
      {"zh-Hans", L"简体中文"}, {"zh-Hant", L"繁體中文"}, {"en", L"English"},    {"ja", L"日本語"},     {"ko", L"한국어"},
      {"fr", L"Français"},      {"de", L"Deutsch"},       {"es", L"Español"},    {"it", L"Italiano"},   {"pt-BR", L"Português (Brasil)"},
      {"ru", L"Русский"},       {"vi", L"Tiếng Việt"},    {"th", L"ไทย"},
  };
  return all;
}

Spoken language(const fs::path& root) {
  if (const std::string waits = beside_root::read(root, kLanguageFile); !waits.empty()) return {waits, true};
  const auto now = spoken(root);
  if (now.empty()) return {};
  const std::string ours = known(now[0]);
  return {ours.empty() ? now[0] : ours};
}
bool set_language(const fs::path& root, const std::string& code) {
  const auto& all = languages();
  return std::any_of(all.begin(), all.end(), [&](const Language& l) { return code == l.code; }) && beside_root::write(root, kLanguageFile, code);
}

std::string serial(const fs::path& root) {
  const std::string s = serial_choice::read(root);
  return s.empty() ? serial_choice::kDefault : s;
}
bool set_serial(const fs::path& root, const std::string& serial) {
  return (serial.empty() || serial_choice::valid(serial)) &&
         beside_root::write(root, serial_choice::kFile, serial == serial_choice::kDefault ? "" : serial);
}
std::string random_serial() {
  constexpr char kFirst[] = "CDFGHJKMNP", kOther[] = "0123456789ACDEFGHJKLMNPQRTUVWXYZ";
  constexpr int kLength = 12;
  std::random_device random;
  const auto one_of = [&](const char* letters) { return letters[std::uniform_int_distribution<size_t>(0, strlen(letters) - 1)(random)]; };
  std::string out(1, one_of(kFirst));
  while (out.size() < kLength) out += one_of(kOther);
  return out;
}

bool has_camera_part(const Places& places) { return !camera_part(places).empty(); }

std::string switch_camera(const Places& places, camera_choice::Camera to) {
  const fs::path& root = places.root;
  const camera_choice::Camera before = camera_choice::read(root);
  if (!camera_choice::write(root, to)) return "cannot save this";
  Session session(root);
  if (session.busy()) return "another command is still at work";
  if (!session.runs()) return "";  // the next start does the rest
  if (!apply_camera(places)) {
    camera_choice::write(root, before);
    return "the camera could not be prepared";
  }
  std::string answer;
  return session.ask({"camera"}, &answer) ? "" : answer;
}

std::string apply(const Places& places) {
  apply_serial(places.root);
  std::string wrong;
  if (!apply_language(places)) wrong = "the language could not be set";
  if (!apply_camera(places)) wrong += std::string(wrong.empty() ? "" : "; ") + "the camera could not be prepared";
  return wrong;
}

}  // namespace idw::settings
