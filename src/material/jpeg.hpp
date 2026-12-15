#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// A JPEG decoder for the theming engine that produces the same pixels as
// zune-jpeg (the decoder behind matugen): its integer IDCTs, its fancy
// chroma upsampling and its fixed-point YCbCr conversion. Entropy decoding
// after vw's. Colour choice is chaotic in the pixels, so a decoder that
// rounds differently picks other colours.
namespace blx::material {

struct RgbaImage {
  int width = 0;
  int height = 0;
  std::vector<std::array<std::uint8_t, 4>> pixels;
};

// nullopt for what it doesn't take (12-bit, CMYK, arithmetic coding) and
// broken files: the caller falls back to vw's decoder.
std::optional<RgbaImage> decode_jpeg(std::span<const std::uint8_t> bytes);

}  // namespace blx::material
