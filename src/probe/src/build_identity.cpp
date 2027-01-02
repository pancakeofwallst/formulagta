#include "race_ai/probe/build_identity.hpp"

#include <cstring>

namespace race_ai::probe {
namespace {

std::uint16_t U16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0]) |
         (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t U32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

bool InRange(std::size_t offset, std::size_t length, std::size_t total) {
  return offset <= total && length <= total - offset;
}

}  // namespace

bool ReadPeEvidence(const std::uint8_t* header, std::size_t header_size,
                    PeEvidence* out) {
  if (header == nullptr || out == nullptr || header_size < 0x40 ||
      U16(header) != 0x5a4d) {
    return false;
  }
  const std::size_t pe = U32(header + 0x3c);
  // The signature, the file header and the first two bytes of what follows.
  if (!InRange(pe, 26, header_size) || U32(header + pe) != 0x00004550 ||
      U16(header + pe + 24) != 0x20b) {
    return false;
  }
  const std::size_t optional = pe + 24;
  if (!InRange(optional, 112 + 6 * 8 + 8, header_size)) {
    return false;
  }
  PeEvidence result;
  result.image_size = U32(header + optional + 56);
  const std::uint32_t debug_rva = U32(header + optional + 112 + 6 * 8);
  const std::uint32_t debug_size = U32(header + optional + 112 + 6 * 8 + 4);
  if (!InRange(debug_rva, debug_size, header_size) || debug_rva == 0) {
    *out = result;
    return true;
  }
  const std::size_t end = static_cast<std::size_t>(debug_rva) + debug_size;
  for (std::size_t entry = debug_rva; entry + 28 <= end; entry += 28) {
    if (U32(header + entry + 12) != 2) {
      continue;
    }
    const std::uint32_t cv_rva = U32(header + entry + 20);
    if (!InRange(cv_rva, 24, header_size) ||
        U32(header + cv_rva) != 0x53445352u) {
      continue;
    }
    result.has_code_view = true;
    std::memcpy(result.code_view_guid, header + cv_rva + 4, 16);
    result.code_view_age = U32(header + cv_rva + 20);
    break;
  }
  *out = result;
  return true;
}

bool IsExpectedBuild(const PeEvidence& evidence) {
  return evidence.has_code_view && evidence.code_view_age == BuildIdentity::kCodeViewAge &&
         std::memcmp(evidence.code_view_guid, BuildIdentity::kCodeViewGuid, 16) == 0;
}

}  // namespace race_ai::probe
