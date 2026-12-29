// SPDX-License-Identifier: GPL-3.0-or-later

// Turns a static arm64 ELF into a static Mach-O executable, so guest tests can be
// built without Apple's linker.
//
//   elf2macho INPUT.elf OUTPUT
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

template <typename T>
T read_at(const std::vector<uint8_t>& b, size_t off) {
  T v{};
  if (off + sizeof v <= b.size()) memcpy(&v, b.data() + off, sizeof v);
  return v;
}

template <typename T>
void append(std::vector<uint8_t>& b, T v) {
  const auto* p = reinterpret_cast<const uint8_t*>(&v);
  b.insert(b.end(), p, p + sizeof v);
}

struct Segment {
  char name[16] = {};
  uint64_t address, size, file_offset, file_size;
  uint32_t protection;
};

void append_segment(std::vector<uint8_t>& b, const Segment& s) {
  append<uint32_t>(b, 0x19);  // LC_SEGMENT_64
  append<uint32_t>(b, 72);
  b.insert(b.end(), s.name, s.name + 16);
  append(b, s.address);
  append(b, s.size);
  append(b, s.file_offset);
  append(b, s.file_size);
  append(b, s.protection);
  append(b, s.protection);
  append<uint64_t>(b, 0);  // nsects, flags
}

}  // namespace

int main(int argc, char** argv) {
  constexpr uint64_t kPage = 0x4000, kBase = 0x100000000;
  if (argc != 3) return 2;
  std::vector<uint8_t> elf;
  FILE* in = fopen(argv[1], "rb");
  if (!in) return 1;
  for (int c; (c = fgetc(in)) != EOF;) elf.push_back(static_cast<uint8_t>(c));
  fclose(in);
  if (elf.size() < 64 || memcmp(elf.data(), "\x7f" "ELF", 4) != 0) return 1;

  const auto entry = read_at<uint64_t>(elf, 24), table = read_at<uint64_t>(elf, 32);
  const auto count = read_at<uint16_t>(elf, 56);
  std::vector<Segment> segments;
  Segment zero{};
  strcpy(zero.name, "__PAGEZERO");
  zero.size = kBase;
  segments.push_back(zero);
  Segment header{};
  strcpy(header.name, "__HEADER");
  header.address = kBase;
  header.size = header.file_size = kPage;
  header.protection = 1;
  segments.push_back(header);

  std::vector<uint8_t> body;
  for (unsigned i = 0; i < count; ++i) {
    const size_t p = table + i * 56;
    if (read_at<uint32_t>(elf, p) != 1) continue;  // PT_LOAD
    const auto flags = read_at<uint32_t>(elf, p + 4);
    const auto offset = read_at<uint64_t>(elf, p + 8), address = read_at<uint64_t>(elf, p + 16);
    const auto file_size = read_at<uint64_t>(elf, p + 32), size = read_at<uint64_t>(elf, p + 40);
    if (!size) continue;
    if (address % kPage || address < kBase + kPage || offset + file_size > elf.size()) return 1;
    Segment s{};
    snprintf(s.name, sizeof s.name, "__SEG%u", i);
    s.address = address;
    s.size = (size + kPage - 1) / kPage * kPage;
    s.file_offset = kPage + body.size();
    s.file_size = file_size;
    s.protection = (flags & 4 ? 1u : 0u) | (flags & 2 ? 2u : 0u) | (flags & 1 ? 4u : 0u);
    segments.push_back(s);
    body.insert(body.end(), elf.begin() + offset, elf.begin() + offset + file_size);
    body.resize((body.size() + kPage - 1) / kPage * kPage);
  }

  constexpr uint32_t kThreadCommand = 16 + 68 * 4;
  std::vector<uint8_t> out;
  append<uint32_t>(out, 0xFEEDFACF);
  append<uint32_t>(out, 0x0100000C);  // CPU_TYPE_ARM64
  append<uint32_t>(out, 0);
  append<uint32_t>(out, 2);  // MH_EXECUTE
  append<uint32_t>(out, static_cast<uint32_t>(segments.size() + 1));
  append<uint32_t>(out, static_cast<uint32_t>(segments.size() * 72 + kThreadCommand));
  append<uint64_t>(out, 1);  // MH_NOUNDEFS, reserved
  for (const auto& s : segments) append_segment(out, s);
  append<uint32_t>(out, 5);  // LC_UNIXTHREAD
  append<uint32_t>(out, kThreadCommand);
  append<uint32_t>(out, 6);  // ARM_THREAD_STATE64
  append<uint32_t>(out, 68);
  for (int i = 0; i < 32; ++i) append<uint64_t>(out, 0);
  append(out, entry);
  append<uint64_t>(out, 0);  // cpsr, padding
  if (out.size() > kPage) return 1;
  out.resize(kPage);
  out.insert(out.end(), body.begin(), body.end());

  FILE* f = fopen(argv[2], "wb");
  if (!f) return 1;
  const bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
  return fclose(f) == 0 && ok ? 0 : 1;
}
