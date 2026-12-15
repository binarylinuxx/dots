#include "scheme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>

namespace blx::material {
namespace {

// Contrast ratios wanted at contrast levels -1, 0, 0.5 and 1.
struct Curve {
  double low, normal, medium, high;
  double get(double level) const {
    if (level <= -1) return low;
    if (level < 0) return std::lerp(low, normal, level + 1);
    if (level < 0.5) return std::lerp(normal, medium, level / 0.5);
    if (level < 1) return std::lerp(medium, high, (level - 0.5) / 0.5);
    return high;
  }
};

enum class Polarity { darker, lighter, nearer };
struct Role;
// Two roles kept `delta` tones apart, like a container and its colour.
struct Pair {
  const Role* a;
  const Role* b;
  double delta;
  Polarity polarity;
  bool stay_together;
};

using PaletteOf = const TonalPalette& (*)(const Scheme&);
using RoleOf = std::function<const Role*(const Scheme&)>;

struct Role {
  const char* name = "";
  PaletteOf palette = nullptr;
  std::function<double(const Scheme&)> tone;
  bool background = false;
  RoleOf behind;         // the background it must contrast with
  RoleOf second_behind;  // and a second one (fixed colours)
  std::optional<Curve> curve;
  std::function<std::optional<Pair>(const Scheme&)> pair;
};

bool fidelity(const Scheme& s) { return s.variant == Variant::fidelity || s.variant == Variant::content; }
bool mono(const Scheme& s) { return s.variant == Variant::monochrome; }
bool prefers_light_foreground(double tone) { return std::round(tone) < 60; }

// The tone nearest the `ratio` against `background`, on the side text reads
// best on.
double foreground_tone(double background, double ratio) {
  const double lighter = contrast::lighter_unsafe(background, ratio);
  const double darker = contrast::darker_unsafe(background, ratio);
  const double lighter_ratio = contrast::ratio_of_tones(lighter, background);
  const double darker_ratio = contrast::ratio_of_tones(darker, background);
  if (prefers_light_foreground(background)) {
    const bool negligible = std::abs(lighter_ratio - darker_ratio) < 0.1 && lighter_ratio < ratio && darker_ratio < ratio;
    return lighter_ratio >= ratio || lighter_ratio >= darker_ratio || negligible ? lighter : darker;
  }
  return darker_ratio >= ratio || darker_ratio >= lighter_ratio ? darker : lighter;
}

// Walks the tone towards where the palette reaches `chroma`, for containers
// in the colourful variants.
double desired_chroma_tone(double hue, double chroma, double tone, bool decreasing) {
  double answer = tone;
  Hct closest = Hct::from(hue, chroma, tone);
  if (closest.chroma() < chroma) {
    double peak = closest.chroma();
    while (closest.chroma() < chroma) {
      answer += decreasing ? -1 : 1;
      const Hct candidate = Hct::from(hue, chroma, answer);
      if (peak > candidate.chroma()) break;
      if (std::abs(candidate.chroma() - chroma) < 0.4) break;
      if (std::abs(candidate.chroma() - chroma) < std::abs(closest.chroma() - chroma)) closest = candidate;
      peak = std::max(peak, candidate.chroma());
    }
  }
  return answer;
}

const TonalPalette& primary_of(const Scheme& s) { return s.primary; }
const TonalPalette& secondary_of(const Scheme& s) { return s.secondary; }
const TonalPalette& tertiary_of(const Scheme& s) { return s.tertiary; }
const TonalPalette& neutral_of(const Scheme& s) { return s.neutral; }
const TonalPalette& variant_of(const Scheme& s) { return s.neutral_variant; }
const TonalPalette& error_of(const Scheme& s) { return s.error; }

struct Roles {
  Role background, on_background, surface, surface_dim, surface_bright, surface_container_lowest,
      surface_container_low, surface_container, surface_container_high, surface_container_highest, on_surface,
      surface_variant, on_surface_variant, inverse_surface, inverse_on_surface, outline, outline_variant, shadow, scrim,
      surface_tint, primary, on_primary, primary_container, on_primary_container, inverse_primary, secondary,
      on_secondary, secondary_container, on_secondary_container, tertiary, on_tertiary, tertiary_container,
      on_tertiary_container, error, on_error, error_container, on_error_container, primary_fixed, primary_fixed_dim,
      on_primary_fixed, on_primary_fixed_variant, secondary_fixed, secondary_fixed_dim, on_secondary_fixed,
      on_secondary_fixed_variant, tertiary_fixed, tertiary_fixed_dim, on_tertiary_fixed, on_tertiary_fixed_variant;
  std::vector<const Role*> all;
};

double by_mode(const Scheme& s, double dark, double light) { return s.dark ? dark : light; }

void fill(Roles& r) {
  const RoleOf highest = [&r](const Scheme& s) { return s.dark ? &r.surface_bright : &r.surface_dim; };
  const auto fixed = [](const Role* role) { return RoleOf([role](const Scheme&) { return role; }); };
  // Foggy lifts dark surfaces into a haze and dims light ones a touch.
  const auto surface = [](const char* name, std::function<double(const Scheme&)> tone) {
    return Role{.name = name, .palette = neutral_of,
                .tone = [tone = std::move(tone)](const Scheme& s) {
                  const double lift = s.variant != Variant::foggy ? 0 : s.dark ? 4 : -1.5;
                  return std::clamp(tone(s) + lift, 0.0, 100.0);
                },
                .background = true};
  };

  r.background = surface("background", [](const Scheme& s) { return by_mode(s, 6, 98); });
  r.on_background = {.name = "on_background", .palette = neutral_of, .tone = [](const Scheme& s) { return by_mode(s, 90, 10); },
                     .behind = fixed(&r.background), .curve = Curve{3, 3, 4.5, 7}};
  r.surface = surface("surface", [](const Scheme& s) { return by_mode(s, 6, 98); });
  r.surface_dim = surface("surface_dim", [](const Scheme& s) { return s.dark ? 6 : Curve{87, 87, 80, 75}.get(s.contrast); });
  r.surface_bright = surface("surface_bright", [](const Scheme& s) { return s.dark ? Curve{24, 24, 29, 34}.get(s.contrast) : 98; });
  r.surface_container_lowest = surface("surface_container_lowest", [](const Scheme& s) { return s.dark ? Curve{4, 4, 2, 0}.get(s.contrast) : 100; });
  r.surface_container_low = surface("surface_container_low", [](const Scheme& s) {
    return s.dark ? Curve{10, 10, 11, 12}.get(s.contrast) : Curve{96, 96, 96, 95}.get(s.contrast);
  });
  r.surface_container = surface("surface_container", [](const Scheme& s) {
    return s.dark ? Curve{12, 12, 16, 20}.get(s.contrast) : Curve{94, 94, 92, 90}.get(s.contrast);
  });
  r.surface_container_high = surface("surface_container_high", [](const Scheme& s) {
    return s.dark ? Curve{17, 17, 21, 25}.get(s.contrast) : Curve{92, 92, 88, 85}.get(s.contrast);
  });
  r.surface_container_highest = surface("surface_container_highest", [](const Scheme& s) {
    return s.dark ? Curve{22, 22, 26, 30}.get(s.contrast) : Curve{90, 90, 84, 80}.get(s.contrast);
  });
  r.on_surface = {.name = "on_surface", .palette = neutral_of, .tone = [](const Scheme& s) { return by_mode(s, 90, 10); },
                  .behind = highest, .curve = Curve{4.5, 7, 11, 21}};
  r.surface_variant = {.name = "surface_variant", .palette = variant_of, .tone = [](const Scheme& s) { return by_mode(s, 30, 90); },
                       .background = true};
  r.on_surface_variant = {.name = "on_surface_variant", .palette = variant_of,
                          .tone = [](const Scheme& s) { return by_mode(s, 80, 30); }, .behind = highest,
                          .curve = Curve{3, 4.5, 7, 11}};
  r.inverse_surface = {.name = "inverse_surface", .palette = neutral_of, .tone = [](const Scheme& s) { return by_mode(s, 90, 20); }};
  r.inverse_on_surface = {.name = "inverse_on_surface", .palette = neutral_of,
                          .tone = [](const Scheme& s) { return by_mode(s, 20, 95); }, .behind = fixed(&r.inverse_surface),
                          .curve = Curve{4.5, 7, 11, 21}};
  r.outline = {.name = "outline", .palette = variant_of, .tone = [](const Scheme& s) { return by_mode(s, 60, 50); },
               .behind = highest, .curve = Curve{1.5, 3, 4.5, 7}};
  r.outline_variant = {.name = "outline_variant", .palette = variant_of, .tone = [](const Scheme& s) { return by_mode(s, 30, 80); },
                       .behind = highest, .curve = Curve{1, 1, 3, 4.5}};
  r.shadow = {.name = "shadow", .palette = neutral_of, .tone = [](const Scheme&) { return 0.0; }};
  r.scrim = {.name = "scrim", .palette = neutral_of, .tone = [](const Scheme&) { return 0.0; }};
  r.surface_tint = {.name = "surface_tint", .palette = primary_of, .tone = [](const Scheme& s) { return by_mode(s, 80, 40); },
                    .background = true};

  // Accent colours and their containers, each pair kept 10 tones apart.
  const auto accents = [&](Role& colour, Role& on_colour, Role& container, Role& on_container, const char* names[4],
                           PaletteOf palette, std::function<double(const Scheme&)> colour_tone,
                           std::function<double(const Scheme&)> on_tone, std::function<double(const Scheme&)> container_tone,
                           std::function<double(const Scheme&)> on_container_tone) {
    const auto pair = [&colour, &container](const Scheme&) {
      return std::optional(Pair{&container, &colour, 10, Polarity::nearer, false});
    };
    colour = {.name = names[0], .palette = palette, .tone = std::move(colour_tone), .background = true, .behind = highest,
              .curve = Curve{3, 4.5, 7, 7}, .pair = pair};
    on_colour = {.name = names[1], .palette = palette, .tone = std::move(on_tone), .behind = fixed(&colour),
                 .curve = Curve{4.5, 7, 11, 21}};
    container = {.name = names[2], .palette = palette, .tone = std::move(container_tone), .background = true,
                 .behind = highest, .curve = Curve{1, 1, 3, 4.5}, .pair = pair};
    on_container = {.name = names[3], .palette = palette, .tone = std::move(on_container_tone),
                    .behind = fixed(&container), .curve = Curve{4.5, 7, 11, 21}};
  };

  static const char* primary_names[4] = {"primary", "on_primary", "primary_container", "on_primary_container"};
  accents(r.primary, r.on_primary, r.primary_container, r.on_primary_container, primary_names, primary_of,
          [](const Scheme& s) { return mono(s) ? by_mode(s, 100, 0) : by_mode(s, 80, 40); },
          [](const Scheme& s) { return mono(s) ? by_mode(s, 10, 90) : by_mode(s, 20, 100); },
          [](const Scheme& s) {
            if (fidelity(s)) return s.source.tone();
            return mono(s) ? by_mode(s, 85, 25) : by_mode(s, 30, 90);
          },
          [&r](const Scheme& s) {
            if (fidelity(s)) return foreground_tone(r.primary_container.tone(s), 4.5);
            return mono(s) ? by_mode(s, 0, 100) : by_mode(s, 90, 10);
          });
  // matugen eases on_primary further than the other "on" colours.
  r.on_primary.curve = Curve{3, 7, 11, 21};
  r.inverse_primary = {.name = "inverse_primary", .palette = primary_of, .tone = [](const Scheme& s) { return by_mode(s, 40, 80); },
                       .behind = fixed(&r.inverse_surface), .curve = Curve{3, 4.5, 7, 7}};

  static const char* secondary_names[4] = {"secondary", "on_secondary", "secondary_container", "on_secondary_container"};
  accents(r.secondary, r.on_secondary, r.secondary_container, r.on_secondary_container, secondary_names, secondary_of,
          [](const Scheme& s) { return by_mode(s, 80, 40); },
          [](const Scheme& s) { return mono(s) ? by_mode(s, 10, 100) : by_mode(s, 20, 100); },
          [](const Scheme& s) {
            const double initial = by_mode(s, 30, 90);
            if (!fidelity(s)) return initial;
            return desired_chroma_tone(s.secondary.hue(), s.secondary.chroma(), initial, !s.dark);
          },
          [&r](const Scheme& s) {
            if (mono(s)) return by_mode(s, 90, 10);
            if (!fidelity(s)) return by_mode(s, 90, 10);
            return foreground_tone(r.secondary_container.tone(s), 4.5);
          });

  static const char* tertiary_names[4] = {"tertiary", "on_tertiary", "tertiary_container", "on_tertiary_container"};
  accents(r.tertiary, r.on_tertiary, r.tertiary_container, r.on_tertiary_container, tertiary_names, tertiary_of,
          [](const Scheme& s) { return mono(s) ? by_mode(s, 90, 25) : by_mode(s, 80, 40); },
          [](const Scheme& s) { return mono(s) ? by_mode(s, 10, 90) : by_mode(s, 20, 100); },
          [](const Scheme& s) {
            if (mono(s)) return by_mode(s, 60, 49);
            if (!fidelity(s)) return by_mode(s, 30, 90);
            return fix_if_disliked(s.tertiary.hct(s.source.tone())).tone();
          },
          [&r](const Scheme& s) {
            if (mono(s)) return by_mode(s, 0, 100);
            if (!fidelity(s)) return by_mode(s, 90, 10);
            return foreground_tone(r.tertiary_container.tone(s), 4.5);
          });

  static const char* error_names[4] = {"error", "on_error", "error_container", "on_error_container"};
  accents(r.error, r.on_error, r.error_container, r.on_error_container, error_names, error_of,
          [](const Scheme& s) { return by_mode(s, 80, 40); }, [](const Scheme& s) { return by_mode(s, 20, 100); },
          [](const Scheme& s) { return by_mode(s, 30, 90); }, [](const Scheme& s) { return by_mode(s, 90, 10); });

  // Fixed colours: the same tones in both modes.
  const auto fixeds = [&](Role& colour, Role& dim, Role& on, Role& on_variant, const char* names[4], PaletteOf palette,
                          std::array<double, 4> normal, std::array<double, 4> monochrome) {
    const auto pick = [normal, monochrome](int i) {
      return [normal, monochrome, i](const Scheme& s) { return mono(s) ? monochrome[static_cast<std::size_t>(i)] : normal[static_cast<std::size_t>(i)]; };
    };
    const auto pair = [&colour, &dim](const Scheme&) { return std::optional(Pair{&colour, &dim, 10, Polarity::lighter, true}); };
    colour = {.name = names[0], .palette = palette, .tone = pick(0), .background = true, .behind = highest,
              .curve = Curve{1, 1, 3, 4.5}, .pair = pair};
    dim = {.name = names[1], .palette = palette, .tone = pick(1), .background = true, .behind = highest,
           .curve = Curve{1, 1, 3, 4.5}, .pair = pair};
    on = {.name = names[2], .palette = palette, .tone = pick(2), .behind = fixed(&dim), .second_behind = fixed(&colour),
          .curve = Curve{4.5, 7, 11, 21}};
    on_variant = {.name = names[3], .palette = palette, .tone = pick(3), .behind = fixed(&dim),
                  .second_behind = fixed(&colour), .curve = Curve{3, 4.5, 7, 11}};
  };
  static const char* primary_fixed[4] = {"primary_fixed", "primary_fixed_dim", "on_primary_fixed", "on_primary_fixed_variant"};
  fixeds(r.primary_fixed, r.primary_fixed_dim, r.on_primary_fixed, r.on_primary_fixed_variant, primary_fixed, primary_of,
         {90, 80, 10, 30}, {40, 30, 100, 90});
  static const char* secondary_fixed[4] = {"secondary_fixed", "secondary_fixed_dim", "on_secondary_fixed",
                                           "on_secondary_fixed_variant"};
  fixeds(r.secondary_fixed, r.secondary_fixed_dim, r.on_secondary_fixed, r.on_secondary_fixed_variant, secondary_fixed,
         secondary_of, {90, 80, 10, 30}, {80, 70, 10, 25});
  static const char* tertiary_fixed[4] = {"tertiary_fixed", "tertiary_fixed_dim", "on_tertiary_fixed", "on_tertiary_fixed_variant"};
  fixeds(r.tertiary_fixed, r.tertiary_fixed_dim, r.on_tertiary_fixed, r.on_tertiary_fixed_variant, tertiary_fixed,
         tertiary_of, {90, 80, 10, 30}, {40, 30, 100, 90});

  r.all = {&r.background, &r.on_background, &r.surface, &r.surface_dim, &r.surface_bright,
           &r.surface_container_lowest, &r.surface_container_low, &r.surface_container, &r.surface_container_high,
           &r.surface_container_highest, &r.on_surface, &r.surface_variant, &r.on_surface_variant,
           &r.inverse_surface, &r.inverse_on_surface, &r.outline, &r.outline_variant, &r.shadow, &r.scrim,
           &r.surface_tint, &r.primary, &r.on_primary, &r.primary_container, &r.on_primary_container,
           &r.inverse_primary, &r.secondary, &r.on_secondary, &r.secondary_container, &r.on_secondary_container,
           &r.tertiary, &r.on_tertiary, &r.tertiary_container, &r.on_tertiary_container, &r.error, &r.on_error,
           &r.error_container, &r.on_error_container, &r.primary_fixed, &r.primary_fixed_dim, &r.on_primary_fixed,
           &r.on_primary_fixed_variant, &r.secondary_fixed, &r.secondary_fixed_dim, &r.on_secondary_fixed,
           &r.on_secondary_fixed_variant, &r.tertiary_fixed, &r.tertiary_fixed_dim, &r.on_tertiary_fixed,
           &r.on_tertiary_fixed_variant};
}

const Roles& table() {
  static Roles roles;
  static const bool filled = (fill(roles), true);
  (void)filled;
  return roles;
}

// A role's final tone: its own, moved as far as its contrast curve needs
// from what it sits on.
double tone_of(const Role& role, const Scheme& s, std::map<const Role*, double>& memo) {
  if (const auto found = memo.find(&role); found != memo.end()) return found->second;
  const bool decreasing = s.contrast < 0;
  double answer = 0;
  if (const auto pair = role.pair ? role.pair(s) : std::nullopt; pair) {
    const double behind = tone_of(*role.behind(s), s, memo);
    const bool a_nearer = pair->polarity == Polarity::nearer || (pair->polarity == Polarity::lighter && !s.dark) ||
                          (pair->polarity == Polarity::darker && s.dark);
    const Role& nearer = a_nearer ? *pair->a : *pair->b;
    const Role& farther = a_nearer ? *pair->b : *pair->a;
    const double direction = s.dark ? 1 : -1;
    const double near_ratio = nearer.curve->get(s.contrast);
    const double far_ratio = farther.curve->get(s.contrast);
    double near_tone = nearer.tone(s);
    if (contrast::ratio_of_tones(behind, near_tone) < near_ratio) near_tone = foreground_tone(behind, near_ratio);
    double far_tone = farther.tone(s);
    if (contrast::ratio_of_tones(behind, far_tone) < far_ratio) far_tone = foreground_tone(behind, far_ratio);
    if (decreasing) {
      near_tone = foreground_tone(behind, near_ratio);
      far_tone = foreground_tone(behind, far_ratio);
    }
    if ((far_tone - near_tone) * direction < pair->delta) {
      far_tone = std::clamp(near_tone + pair->delta * direction, 0.0, 100.0);
      if ((far_tone - near_tone) * direction < pair->delta)
        near_tone = std::clamp(far_tone - pair->delta * direction, 0.0, 100.0);
    }
    // Mid tones (50..60) read poorly either way: step out of them.
    if (50 <= near_tone && near_tone < 60) {
      if (direction > 0) {
        near_tone = 60;
        far_tone = std::max(far_tone, near_tone + pair->delta * direction);
      } else {
        near_tone = 49;
        far_tone = std::min(far_tone, near_tone + pair->delta * direction);
      }
    } else if (50 <= far_tone && far_tone < 60) {
      if (pair->stay_together) {
        if (direction > 0) {
          near_tone = 60;
          far_tone = std::max(far_tone, near_tone + pair->delta * direction);
        } else {
          near_tone = 49;
          far_tone = std::min(far_tone, near_tone + pair->delta * direction);
        }
      } else {
        far_tone = direction > 0 ? 60 : 49;
      }
    }
    answer = &role == &nearer ? near_tone : far_tone;
  } else {
    answer = role.tone(s);
    if (role.behind) {
      const double behind = tone_of(*role.behind(s), s, memo);
      const double wanted = role.curve->get(s.contrast);
      if (contrast::ratio_of_tones(behind, answer) < wanted) answer = foreground_tone(behind, wanted);
      if (decreasing) answer = foreground_tone(behind, wanted);
      if (role.background && 50 <= answer && answer < 60)
        answer = contrast::ratio_of_tones(49, behind) >= wanted ? 49 : 60;
      if (role.second_behind) {
        const double first = tone_of(*role.behind(s), s, memo);
        const double second = tone_of(*role.second_behind(s), s, memo);
        const double upper = std::max(first, second);
        const double lower = std::min(first, second);
        if (!(contrast::ratio_of_tones(upper, answer) >= wanted && contrast::ratio_of_tones(lower, answer) >= wanted)) {
          const double light = contrast::lighter(upper, wanted);
          const double dark = contrast::darker(lower, wanted);
          int available = (light >= 0 ? 1 : 0) + (dark >= 0 ? 1 : 0);
          if (prefers_light_foreground(first) || prefers_light_foreground(second)) answer = light < 0 ? 100 : light;
          else if (available == 1) answer = light >= 0 ? light : dark;
          else answer = dark < 0 ? 0 : dark;
        }
      }
    }
  }
  memo[&role] = answer;
  return answer;
}

// The hue a rotation table gives for the source's hue.
double rotated(double source, const std::array<double, 9>& hues, const std::array<double, 9>& rotations) {
  for (std::size_t i = 0; i + 1 < hues.size(); ++i)
    if (hues[i] < source && source < hues[i + 1]) return sanitize_degrees(source + rotations[i]);
  return source;
}

}  // namespace

std::optional<Variant> parse_variant(std::string_view name) {
  if (name.starts_with("scheme-")) name.remove_prefix(7);
  static const std::map<std::string_view, Variant> names{
      {"tonal-spot", Variant::tonal_spot}, {"content", Variant::content},       {"expressive", Variant::expressive},
      {"fidelity", Variant::fidelity},     {"fidelety", Variant::fidelity},     {"fruit-salad", Variant::fruit_salad},
      {"monochrome", Variant::monochrome}, {"neutral", Variant::neutral},       {"rainbow", Variant::rainbow},
      {"vibrant", Variant::vibrant},       {"foggy", Variant::foggy},           {"dual", Variant::dual}};
  const auto found = names.find(name);
  return found == names.end() ? std::nullopt : std::optional(found->second);
}

Scheme make_scheme(Argb source_argb, Variant variant, bool dark, double level, std::optional<Argb> partner) {
  Scheme s;
  s.source = Hct::from_argb(source_argb);
  s.variant = variant;
  s.dark = dark;
  // Foggy runs softer than asked.
  s.contrast = std::clamp(level - (variant == Variant::foggy ? 0.4 : 0.0), -1.0, 1.0);
  const double hue = s.source.hue();
  const double chroma = s.source.chroma();
  s.error = {25, 84};
  switch (variant) {
    case Variant::tonal_spot:
      s.primary = {hue, 36};
      s.secondary = {hue, 16};
      s.tertiary = {sanitize_degrees(hue + 60), 24};
      s.neutral = {hue, 6};
      s.neutral_variant = {hue, 8};
      break;
    case Variant::neutral:
      s.primary = {hue, 12};
      s.secondary = {hue, 8};
      s.tertiary = {hue, 16};
      s.neutral = {hue, 2};
      s.neutral_variant = {hue, 2};
      break;
    case Variant::vibrant: {
      constexpr std::array<double, 9> hues{0, 41, 61, 101, 131, 181, 251, 301, 360};
      s.primary = {hue, 200};
      s.secondary = {rotated(hue, hues, {18, 15, 10, 12, 15, 18, 15, 12, 12}), 24};
      s.tertiary = {rotated(hue, hues, {35, 30, 20, 25, 30, 35, 30, 25, 25}), 32};
      s.neutral = {hue, 10};
      s.neutral_variant = {hue, 10};
      break;
    }
    case Variant::expressive: {
      constexpr std::array<double, 9> hues{0, 21, 51, 121, 151, 191, 271, 321, 360};
      s.primary = {sanitize_degrees(hue + 240), 40};
      s.secondary = {rotated(hue, hues, {45, 95, 45, 20, 45, 90, 45, 45, 45}), 24};
      s.tertiary = {rotated(hue, hues, {120, 120, 20, 45, 20, 15, 20, 120, 120}), 32};
      s.neutral = {sanitize_degrees(hue + 15), 8};
      s.neutral_variant = {sanitize_degrees(hue + 15), 12};
      break;
    }
    case Variant::content:
    case Variant::fidelity:
      s.primary = {hue, chroma};
      s.secondary = {hue, std::max(chroma - 32, chroma * 0.5)};
      s.tertiary = TonalPalette::from(fix_if_disliked(variant == Variant::content ? analogous(s.source, 3, 6).back()
                                                                                   : complement(s.source)));
      s.neutral = {hue, chroma / 8};
      s.neutral_variant = {hue, chroma / 8 + 4};
      break;
    case Variant::monochrome:
      s.primary = {hue, 0};
      s.secondary = {hue, 0};
      s.tertiary = {hue, 0};
      s.neutral = {hue, 0};
      s.neutral_variant = {hue, 0};
      break;
    case Variant::rainbow:
      s.primary = {hue, 48};
      s.secondary = {hue, 16};
      s.tertiary = {sanitize_degrees(hue + 60), 24};
      s.neutral = {hue, 0};
      s.neutral_variant = {hue, 0};
      break;
    case Variant::foggy:
      // Mist over the source: its hue at a fraction of its chroma, a near
      // tertiary, tinted neutrals and a muted error.
      s.primary = {hue, std::clamp(chroma * 0.45, 10.0, 22.0)};
      s.secondary = {hue, 10};
      s.tertiary = {sanitize_degrees(hue + 35), 14};
      s.neutral = {hue, 8};
      s.neutral_variant = {hue, 10};
      s.error = {25, 34};
      break;
    case Variant::dual: {
      // Two groups: the source for primary, the partner for secondary and
      // tertiary (calm and vivid), neutrals from the source.
      const Hct other = partner ? Hct::from_argb(*partner) : complement(s.source);
      s.primary = {hue, std::max(chroma, 40.0)};
      s.secondary = {other.hue(), std::clamp(other.chroma() * 0.6, 20.0, 32.0)};
      s.tertiary = {other.hue(), std::max(other.chroma(), 40.0)};
      s.neutral = {hue, 6};
      s.neutral_variant = {hue, 8};
      break;
    }
    case Variant::fruit_salad:
      s.primary = {sanitize_degrees(hue - 50), 48};
      s.secondary = {sanitize_degrees(hue - 50), 36};
      s.tertiary = {hue, 36};
      s.neutral = {hue, 10};
      s.neutral_variant = {hue, 16};
      break;
  }
  return s;
}

std::vector<std::pair<std::string, Argb>> roles(const Scheme& scheme) {
  std::vector<std::pair<std::string, Argb>> out;
  std::map<const Role*, double> memo;
  for (const Role* role : table().all) out.emplace_back(role->name, role->palette(scheme).tone(tone_of(*role, scheme, memo)));
  out.emplace_back("source_color", scheme.source.argb());
  return out;
}

}  // namespace blx::material
