#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <vector>

// Material colour science, blxshell's own: CAM16, HCT (hue, chroma, tone),
// contrast and tonal palettes, after Material Color Utilities.
namespace blx::material {

using Argb = std::uint32_t;

// sRGB, L* and linear helpers.
double linearized(int component);   // 0..255 -> 0..100
int delinearized(double component);  // 0..100 -> 0..255
double lstar_from_argb(Argb argb);
double lstar_from_y(double y);
double y_from_lstar(double lstar);
Argb argb_from_lstar(double lstar);
Argb argb_from_rgb(int red, int green, int blue);
std::array<double, 3> xyz_from_argb(Argb argb);
std::array<double, 3> lab_from_argb(Argb argb);
Argb argb_from_lab(double l, double a, double b);
double sanitize_degrees(double degrees);
double difference_degrees(double a, double b);
double rotation_direction(double from, double to);

struct ViewingConditions {
  double n, aw, nbb, ncb, c, nc, fl, fl_root, z;
  std::array<double, 3> rgb_d;
  static const ViewingConditions& standard();
};

struct Cam16 {
  double hue = 0;
  double chroma = 0;
  double j = 0;
  static Cam16 from_argb(Argb argb);
  static Cam16 from_xyz(const std::array<double, 3>& xyz);
};

// A colour by hue (0..360), chroma (colourfulness) and tone (L*, 0..100).
// Making one keeps hue and tone and gives up chroma the gamut can't hold.
class Hct {
 public:
  Hct() = default;
  static Hct from(double hue, double chroma, double tone);
  static Hct from_argb(Argb argb);
  double hue() const { return hue_; }
  double chroma() const { return chroma_; }
  double tone() const { return tone_; }
  Argb argb() const { return argb_; }

 private:
  double hue_ = 0;
  double chroma_ = 0;
  double tone_ = 0;
  Argb argb_ = 0xff000000;
};

// The sRGB colour nearest to (hue, chroma, tone): exact hue and tone, chroma
// as close as the gamut allows.
Argb solve(double hue, double chroma, double tone);

// WCAG contrast between tones.
namespace contrast {
double ratio_of_tones(double a, double b);
// A tone that much lighter or darker than `tone`, or -1 when there is none.
double lighter(double tone, double ratio);
double darker(double tone, double ratio);
double lighter_unsafe(double tone, double ratio);
double darker_unsafe(double tone, double ratio);
}  // namespace contrast

// One hue and chroma at every tone.
class TonalPalette {
 public:
  TonalPalette() = default;
  TonalPalette(double hue, double chroma) : hue_(hue), chroma_(chroma) {}
  static TonalPalette from(const Hct& hct) { return {hct.hue(), hct.chroma()}; }
  double hue() const { return hue_; }
  double chroma() const { return chroma_; }
  Argb tone(double tone) const;
  Hct hct(double tone) const { return Hct::from_argb(this->tone(tone)); }

 private:
  double hue_ = 0;
  double chroma_ = 0;
  mutable std::map<long long, Argb> cache_;
};

// Colours people tend to dislike (dark yellow-greens), and their fix.
Hct fix_if_disliked(const Hct& hct);

// Analogous colours spaced by perceived warmth around the colour wheel.
std::vector<Hct> analogous(const Hct& input, int count = 3, int divisions = 6);
// The colour opposite in warmth (warm for cool), at the input's chroma and tone.
Hct complement(const Hct& input);

}  // namespace blx::material
