#pragma once

#include <cstddef>
#include <cstdint>

namespace race_ai::probe {

// The linker gives each build a GUID of its own. The size of the image is no part
// of this: a launcher may add sections to the game or drop some, and its code and
// data stay where they are.
struct BuildIdentity {
  static constexpr std::uint8_t kCodeViewAge = 1;
  static constexpr std::uint8_t kCodeViewGuid[16] = {
      0xba, 0x12, 0x69, 0x2a, 0x4f, 0xeb, 0x7f, 0x42,
      0x4c, 0x4c, 0x44, 0x20, 0x50, 0x44, 0x42, 0x2e};
};

struct PeEvidence {
  std::uint32_t image_size = 0;
  bool has_code_view = false;
  std::uint8_t code_view_guid[16] = {};
  std::uint32_t code_view_age = 0;
};

// Parses only the fixed PE fields needed for the verified 1.0.2.1 identity.
bool ReadPeEvidence(const std::uint8_t* header, std::size_t header_size,
                    PeEvidence* out);
bool IsExpectedBuild(const PeEvidence& evidence);

}  // namespace race_ai::probe
