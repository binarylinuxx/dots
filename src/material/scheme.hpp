#pragma once

#include "color.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Material 3 dynamic colour schemes (the 2021 spec): a source colour's
// palettes by variant, and every role's tone against its background, with
// the contrast level (-1..1) raising or easing contrast. Besides
// Material's variants, two of blxshell's own: foggy (soft, misty colours at
// lower contrast) and dual (two colour groups: primary from the source,
// secondary and tertiary from a partner colour).
namespace blx::material {

enum class Variant { tonal_spot, content, expressive, fidelity, fruit_salad, monochrome, neutral, rainbow, vibrant, foggy, dual };

// Whether a variant builds from two colours.
inline bool uses_partner(Variant variant) { return variant == Variant::dual; }

// "tonal-spot" or "scheme-tonal-spot" (and "foggy", "dual"); nullopt for
// anything else.
std::optional<Variant> parse_variant(std::string_view name);

struct Scheme {
  Hct source;
  Variant variant = Variant::tonal_spot;
  bool dark = true;
  double contrast = 0;
  TonalPalette primary, secondary, tertiary, neutral, neutral_variant, error;
};

// `partner` is dual's second colour; without one it takes the source's
// complement by warmth.
Scheme make_scheme(Argb source, Variant variant, bool dark, double contrast, std::optional<Argb> partner = std::nullopt);

// Every role, under matugen's names (primary, on_primary, surface_container,
// ...), plus source_color.
std::vector<std::pair<std::string, Argb>> roles(const Scheme& scheme);

}  // namespace blx::material
