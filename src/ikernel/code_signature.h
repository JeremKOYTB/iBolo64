// SPDX-License-Identifier: GPL-3.0-or-later

// The code signature embedded in a program, as far as the guest asks for it. Nothing is verified.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ikernel/files.h"

namespace idw::ikernel::code_signature {

struct Signature {
  std::string identifier, team;
  uint64_t slice = 0;                  // where the program starts in its file
  std::vector<uint8_t> hash;           // of the code directory: 20 bytes, or none
  std::vector<uint8_t> blob;           // the whole signature
  std::string entitlements;            // the blob with the XML list, header included
  std::vector<uint8_t> entitlements_der;
};

// Of the program at a guest path. Null, with a Darwin errno, when there is none.
std::shared_ptr<const Signature> of(const std::string& guest_path, int* error);

// The value of an entitlement: its strings when it is a string or a list of them, "true" when
// it is something else that is set. Empty: not entitled.
std::vector<std::string> entitlement(const std::string& guest_path, const std::string& key);

// csops() and csops_audittoken().
files::Result call(const uint64_t* a, bool with_token);

}  // namespace idw::ikernel::code_signature
