#pragma once

#include "color.hpp"

#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// From an image's pixels to the colours a scheme can grow from, step for
// step as Material Color Utilities (and so matugen) do it.
namespace blx::material {

// Colours with their pixel counts, in the order the quantizer made them
// (scoring breaks ties by that order).
using Population = std::vector<std::pair<Argb, std::uint32_t>>;

// Pixels down to at most max_colors colours: Wu's box cut, refined by
// weighted k-means in Lab (Material's "Celebi").
Population quantize(std::span<const Argb> pixels, int max_colors = 128);

// The colours most suited to be a scheme's source, best first: common hues
// with enough chroma, kept apart in hue. Never empty (Google blue fallback).
std::vector<Argb> score(const Population& population, std::size_t desired = 4);

// One of the scored colours, as matugen's --prefer picks: "saturation",
// "less-saturation", "darkness", "lightness", "value"; else the best.
Argb prefer(const std::vector<Argb>& ranked, std::string_view preference);

}  // namespace blx::material
