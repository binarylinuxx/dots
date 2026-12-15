#include "quantize.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <unordered_map>

// Floating-point steps are kept as Material Color Utilities' Rust port
// writes them (fused multiply-adds where it uses mul_add), so ties and
// roundings fall the same way.
#pragma clang fp contract(off)

namespace blx::material {
namespace {

struct Lab {
  double l = 0, a = 0, b = 0;
};

constexpr double white[3] = {95.047, 100.0, 108.883};
constexpr double to_xyz[3][3] = {{0.41233895, 0.35762064, 0.18051042},
                                 {0.2126, 0.7152, 0.0722},
                                 {0.01932141, 0.11916382, 0.95034478}};
constexpr double to_srgb[3][3] = {{3.2413774792388685, -1.5376652402851851, -0.49885366846268053},
                                  {-0.9691452513005321, 1.8758853451067872, 0.04156585616912061},
                                  {0.05562093689691305, -0.20395524564742123, 1.0571799111220335}};

double lab_f(double t) {
  constexpr double e = 216.0 / 24389.0;
  constexpr double kappa = 24389.0 / 27.0;
  return t > e ? std::cbrt(t) : std::fma(kappa, t, 16.0) / 116.0;
}

double lab_inv_f(double ft) {
  constexpr double e = 216.0 / 24389.0;
  constexpr double kappa = 24389.0 / 27.0;
  const double cube = ft * ft * ft;
  return cube > e ? cube : std::fma(116.0, ft, -16.0) / kappa;
}

Lab lab_of(Argb argb) {
  const double r = linearized(static_cast<int>((argb >> 16) & 255));
  const double g = linearized(static_cast<int>((argb >> 8) & 255));
  const double b = linearized(static_cast<int>(argb & 255));
  const double x = std::fma(to_xyz[0][2], b, std::fma(to_xyz[0][0], r, to_xyz[0][1] * g));
  const double y = std::fma(to_xyz[1][2], b, std::fma(to_xyz[1][0], r, to_xyz[1][1] * g));
  const double z = std::fma(to_xyz[2][2], b, std::fma(to_xyz[2][0], r, to_xyz[2][1] * g));
  const double fx = lab_f(x / white[0]);
  const double fy = lab_f(y / white[1]);
  const double fz = lab_f(z / white[2]);
  return {std::fma(116.0, fy, -16.0), 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

Argb argb_of(const Lab& lab) {
  const double fy = (lab.l + 16.0) / 116.0;
  const double fx = lab.a / 500.0 + fy;
  const double fz = fy - lab.b / 200.0;
  const double x = lab_inv_f(fx) * white[0];
  const double y = lab_inv_f(fy) * white[1];
  const double z = lab_inv_f(fz) * white[2];
  const auto channel = [&](int i) {
    return delinearized(std::fma(to_srgb[i][2], z, std::fma(to_srgb[i][0], x, to_srgb[i][1] * y)));
  };
  return argb_from_rgb(channel(0), channel(1), channel(2));
}

double distance(const Lab& one, const Lab& two) {
  const double da = one.a - two.a;
  return std::fma(one.b - two.b, one.b - two.b, std::fma(one.l - two.l, one.l - two.l, da * da));
}

// java.util.Random, as the Rust port has it (its rejection test included).
class Random {
 public:
  explicit Random(std::int64_t seed) : state_((static_cast<std::uint64_t>(seed) ^ 0x5DEECE66DULL) & mask) {}

  std::int32_t next_range(std::int32_t range) {
    if ((range & -range) == range)
      return static_cast<std::int32_t>((static_cast<std::int64_t>(range) * next(31)) >> 31);
    std::int32_t bits = 0;
    std::int32_t value = 0;
    do {
      bits = next(31);
      value = bits % range;
    } while (!(static_cast<std::int32_t>(static_cast<std::uint32_t>(~bits) - static_cast<std::uint32_t>(value) +
                                         static_cast<std::uint32_t>(range - 1)) < 0));
    return value;
  }

 private:
  static constexpr std::uint64_t mask = (1ULL << 48) - 1;
  std::int32_t next(int bits) {
    state_ = (state_ * 0x5DEECE66DULL + 0xBULL) & mask;
    return static_cast<std::int32_t>(state_ >> (48 - bits));
  }
  std::uint64_t state_;
};

// Wu's quantizer on a 32^3 cube of colour moments (with a zero border).
class Wu {
 public:
  std::vector<Argb> quantize(const Population& counts, int max_colors) {
    histogram(counts);
    moments();
    const int count = boxes(max_colors);
    std::vector<Argb> colors;
    for (int i = 0; i < count; ++i) {
      const Box& cube = cubes_[static_cast<std::size_t>(i)];
      const std::int64_t weight = volume(cube, weights_);
      if (weight <= 0) continue;
      const Argb color = argb_from_rgb(static_cast<int>(volume(cube, red_) / weight),
                                       static_cast<int>(volume(cube, green_) / weight),
                                       static_cast<int>(volume(cube, blue_) / weight));
      if (std::ranges::find(colors, color) == colors.end()) colors.push_back(color);
    }
    return colors;
  }

 private:
  static constexpr int side = 33;
  static constexpr int total = side * side * side;
  enum class Axis { red, green, blue };
  struct Box {
    int r0 = 0, r1 = 0, g0 = 0, g1 = 0, b0 = 0, b1 = 0, vol = 0;
  };

  static int index(int r, int g, int b) { return r * side * side + g * side + b; }

  void histogram(const Population& counts) {
    weights_.assign(total, 0);
    red_.assign(total, 0);
    green_.assign(total, 0);
    blue_.assign(total, 0);
    squares_.assign(total, 0);
    // By count, fewest first, as the Rust port sorts its map.
    Population sorted = counts;
    std::ranges::stable_sort(sorted, {}, &Population::value_type::second);
    for (const auto& [pixel, count] : sorted) {
      const int r = static_cast<int>((pixel >> 16) & 255);
      const int g = static_cast<int>((pixel >> 8) & 255);
      const int b = static_cast<int>(pixel & 255);
      const int at = index((r >> 3) + 1, (g >> 3) + 1, (b >> 3) + 1);
      weights_[at] += count;
      red_[at] += static_cast<std::int64_t>(r) * count;
      green_[at] += static_cast<std::int64_t>(g) * count;
      blue_[at] += static_cast<std::int64_t>(b) * count;
      squares_[at] += static_cast<double>(count) * std::fma(b, b, std::fma(r, r, static_cast<double>(g) * g));
    }
  }

  // Cumulative sums, so any box's moments come from eight corners.
  void moments() {
    for (int r = 1; r < side; ++r) {
      std::array<std::int64_t, side> area{}, area_r{}, area_g{}, area_b{};
      std::array<double, side> area_2{};
      for (int g = 1; g < side; ++g) {
        std::int64_t line = 0, line_r = 0, line_g = 0, line_b = 0;
        double line_2 = 0;
        for (int b = 1; b < side; ++b) {
          const int at = index(r, g, b);
          line += weights_[at];
          line_r += red_[at];
          line_g += green_[at];
          line_b += blue_[at];
          line_2 += squares_[at];
          area[b] += line;
          area_r[b] += line_r;
          area_g[b] += line_g;
          area_b[b] += line_b;
          area_2[b] += line_2;
          const int previous = index(r - 1, g, b);
          weights_[at] = weights_[previous] + area[b];
          red_[at] = red_[previous] + area_r[b];
          green_[at] = green_[previous] + area_g[b];
          blue_[at] = blue_[previous] + area_b[b];
          squares_[at] = squares_[previous] + area_2[b];
        }
      }
    }
  }

  int boxes(int max_colors) {
    cubes_.assign(static_cast<std::size_t>(max_colors), {});
    cubes_[0] = {0, side - 1, 0, side - 1, 0, side - 1, 0};
    std::vector<double> variances(static_cast<std::size_t>(max_colors), 0);
    int generated = max_colors;
    int next = 0;
    for (int i = 1; i < max_colors; ++i) {
      auto& one = cubes_[static_cast<std::size_t>(next)];
      auto& two = cubes_[static_cast<std::size_t>(i)];
      if (cut(one, two)) {
        variances[static_cast<std::size_t>(next)] = one.vol > 1 ? variance(one) : 0;
        variances[static_cast<std::size_t>(i)] = two.vol > 1 ? variance(two) : 0;
      } else {
        variances[static_cast<std::size_t>(next)] = 0;
        --i;
      }
      next = 0;
      double largest = variances[0];
      for (int j = 1; j <= i; ++j)
        if (variances[static_cast<std::size_t>(j)] > largest) {
          largest = variances[static_cast<std::size_t>(j)];
          next = j;
        }
      if (largest <= 0) {
        generated = i + 1;
        break;
      }
    }
    return generated;
  }

  double variance(const Box& cube) const {
    const auto dr = static_cast<double>(volume(cube, red_));
    const auto dg = static_cast<double>(volume(cube, green_));
    const auto db = static_cast<double>(volume(cube, blue_));
    const double xx = squares_[index(cube.r1, cube.g1, cube.b1)] - squares_[index(cube.r1, cube.g1, cube.b0)] -
                      squares_[index(cube.r1, cube.g0, cube.b1)] + squares_[index(cube.r1, cube.g0, cube.b0)] -
                      squares_[index(cube.r0, cube.g1, cube.b1)] + squares_[index(cube.r0, cube.g1, cube.b0)] +
                      squares_[index(cube.r0, cube.g0, cube.b1)] - squares_[index(cube.r0, cube.g0, cube.b0)];
    const double hypotenuse = std::fma(db, db, std::fma(dr, dr, dg * dg));
    return xx - hypotenuse / static_cast<double>(volume(cube, weights_));
  }

  bool cut(Box& one, Box& two) const {
    const std::int64_t whole_r = volume(one, red_);
    const std::int64_t whole_g = volume(one, green_);
    const std::int64_t whole_b = volume(one, blue_);
    const std::int64_t whole_w = volume(one, weights_);
    const auto [cut_r, max_r] = maximize(one, Axis::red, one.r0 + 1, one.r1, whole_r, whole_g, whole_b, whole_w);
    const auto [cut_g, max_g] = maximize(one, Axis::green, one.g0 + 1, one.g1, whole_r, whole_g, whole_b, whole_w);
    const auto [cut_b, max_b] = maximize(one, Axis::blue, one.b0 + 1, one.b1, whole_r, whole_g, whole_b, whole_w);
    Axis axis = Axis::blue;
    if (max_r >= max_g && max_r >= max_b) {
      if (cut_r < 0) return false;
      axis = Axis::red;
    } else if (max_g >= max_r && max_g >= max_b) {
      axis = Axis::green;
    }
    two.r1 = one.r1;
    two.g1 = one.g1;
    two.b1 = one.b1;
    switch (axis) {
      case Axis::red:
        one.r1 = cut_r;
        two.r0 = one.r1;
        two.g0 = one.g0;
        two.b0 = one.b0;
        break;
      case Axis::green:
        one.g1 = cut_g;
        two.r0 = one.r0;
        two.g0 = one.g1;
        two.b0 = one.b0;
        break;
      case Axis::blue:
        one.b1 = cut_b;
        two.r0 = one.r0;
        two.g0 = one.g0;
        two.b0 = one.b1;
        break;
    }
    one.vol = (one.r1 - one.r0) * (one.g1 - one.g0) * (one.b1 - one.b0);
    two.vol = (two.r1 - two.r0) * (two.g1 - two.g0) * (two.b1 - two.b0);
    return true;
  }

  std::pair<int, double> maximize(const Box& cube, Axis axis, int first, int last, std::int64_t whole_r,
                                  std::int64_t whole_g, std::int64_t whole_b, std::int64_t whole_w) const {
    const auto bottom_r = static_cast<double>(bottom(cube, axis, red_));
    const auto bottom_g = static_cast<double>(bottom(cube, axis, green_));
    const auto bottom_b = static_cast<double>(bottom(cube, axis, blue_));
    const auto bottom_w = static_cast<double>(bottom(cube, axis, weights_));
    double best = 0;
    int cut_at = -1;
    for (int i = first; i < last; ++i) {
      double half_r = bottom_r + static_cast<double>(top(cube, axis, i, red_));
      double half_g = bottom_g + static_cast<double>(top(cube, axis, i, green_));
      double half_b = bottom_b + static_cast<double>(top(cube, axis, i, blue_));
      double half_w = bottom_w + static_cast<double>(top(cube, axis, i, weights_));
      if (half_w == 0) continue;
      double value = std::fma(half_b, half_b, std::fma(half_r, half_r, half_g * half_g)) / half_w;
      half_r = static_cast<double>(whole_r) - half_r;
      half_g = static_cast<double>(whole_g) - half_g;
      half_b = static_cast<double>(whole_b) - half_b;
      half_w = static_cast<double>(whole_w) - half_w;
      if (half_w == 0) continue;
      value += std::fma(half_b, half_b, std::fma(half_r, half_r, half_g * half_g)) / half_w;
      if (value > best) {
        best = value;
        cut_at = i;
      }
    }
    return {cut_at, best};
  }

  template <typename T>
  static T volume(const Box& c, const std::vector<T>& m) {
    return m[index(c.r1, c.g1, c.b1)] - m[index(c.r1, c.g1, c.b0)] - m[index(c.r1, c.g0, c.b1)] +
           m[index(c.r1, c.g0, c.b0)] - m[index(c.r0, c.g1, c.b1)] + m[index(c.r0, c.g1, c.b0)] +
           m[index(c.r0, c.g0, c.b1)] - m[index(c.r0, c.g0, c.b0)];
  }

  static std::int64_t bottom(const Box& c, Axis axis, const std::vector<std::int64_t>& m) {
    switch (axis) {
      case Axis::red:
        return -m[index(c.r0, c.g1, c.b1)] + m[index(c.r0, c.g1, c.b0)] + m[index(c.r0, c.g0, c.b1)] -
               m[index(c.r0, c.g0, c.b0)];
      case Axis::green:
        return -m[index(c.r1, c.g0, c.b1)] + m[index(c.r1, c.g0, c.b0)] + m[index(c.r0, c.g0, c.b1)] -
               m[index(c.r0, c.g0, c.b0)];
      case Axis::blue:
        return -m[index(c.r1, c.g1, c.b0)] + m[index(c.r1, c.g0, c.b0)] + m[index(c.r0, c.g1, c.b0)] -
               m[index(c.r0, c.g0, c.b0)];
    }
    return 0;
  }

  static std::int64_t top(const Box& c, Axis axis, int position, const std::vector<std::int64_t>& m) {
    switch (axis) {
      case Axis::red:
        return m[index(position, c.g1, c.b1)] - m[index(position, c.g1, c.b0)] - m[index(position, c.g0, c.b1)] +
               m[index(position, c.g0, c.b0)];
      case Axis::green:
        return m[index(c.r1, position, c.b1)] - m[index(c.r1, position, c.b0)] - m[index(c.r0, position, c.b1)] +
               m[index(c.r0, position, c.b0)];
      case Axis::blue:
        return m[index(c.r1, c.g1, position)] - m[index(c.r1, c.g0, position)] - m[index(c.r0, c.g1, position)] +
               m[index(c.r0, c.g0, position)];
    }
    return 0;
  }

  std::vector<std::int64_t> weights_, red_, green_, blue_;
  std::vector<double> squares_;
  std::vector<Box> cubes_;
};

// Weighted k-means in Lab from Wu's colours. Point i starts in cluster
// i mod k; clusters Wu didn't provide are seeded from pixels.
Population wsmeans(const Population& counts, const std::vector<Argb>& starting, int max_colors) {
  std::vector<Lab> points;
  points.reserve(counts.size());
  for (const auto& entry : counts) points.push_back(lab_of(entry.first));
  const std::size_t cluster_count = std::min(static_cast<std::size_t>(max_colors), points.size());
  if (cluster_count == 0) return {};
  std::vector<Lab> clusters;
  for (const Argb color : starting) clusters.push_back(lab_of(color));
  if (clusters.size() < cluster_count) {
    Random random(0x42688);
    std::vector<std::size_t> picked;
    for (std::size_t n = clusters.size(); n < cluster_count; ++n) {
      auto index = static_cast<std::size_t>(random.next_range(static_cast<std::int32_t>(points.size())));
      while (std::ranges::find(picked, index) != picked.end())
        index = static_cast<std::size_t>(random.next_range(static_cast<std::int32_t>(points.size())));
      picked.push_back(index);
    }
    for (const std::size_t index : picked) clusters.push_back(points[index]);
  }
  clusters.resize(std::max(clusters.size(), cluster_count));

  std::vector<std::size_t> assigned(points.size());
  for (std::size_t i = 0; i < points.size(); ++i) assigned[i] = i % cluster_count;
  struct Gap {
    double distance;
    std::size_t index;
  };
  std::vector<std::vector<Gap>> gaps(cluster_count, std::vector<Gap>(cluster_count));
  for (auto& row : gaps)
    for (std::size_t j = 0; j < cluster_count; ++j) row[j] = {0, j};
  std::vector<std::uint32_t> totals(cluster_count, 0);

  for (int iteration = 0; iteration < 10; ++iteration) {
    for (std::size_t i = 0; i < cluster_count; ++i) {
      for (std::size_t j = i + 1; j < cluster_count; ++j) {
        const double d = distance(clusters[i], clusters[j]);
        gaps[j][i] = {d, i};
        gaps[i][j] = {d, j};
      }
      std::ranges::stable_sort(gaps[i], {}, &Gap::distance);
    }
    std::size_t moved = 0;
    for (std::size_t i = 0; i < points.size(); ++i) {
      const std::size_t previous = assigned[i];
      const double previous_distance = distance(points[i], clusters[previous]);
      double minimum = previous_distance;
      std::optional<std::size_t> better;
      for (std::size_t j = 0; j < cluster_count; ++j) {
        // As written upstream: the j-th nearest gap, against cluster j.
        if (gaps[previous][j].distance >= 4.0 * previous_distance) continue;
        if (const double d = distance(points[i], clusters[j]); d < minimum) {
          minimum = d;
          better = j;
        }
      }
      if (better) {
        ++moved;
        assigned[i] = *better;
      }
    }
    if (moved == 0 && iteration > 0) break;

    std::vector<double> sum_l(cluster_count, 0), sum_a(cluster_count, 0), sum_b(cluster_count, 0);
    std::ranges::fill(totals, 0);
    for (std::size_t i = 0; i < points.size(); ++i) {
      const std::size_t c = assigned[i];
      const std::uint32_t count = counts[i].second;
      totals[c] += count;
      sum_l[c] += points[i].l * static_cast<double>(count);
      sum_a[c] += points[i].a * static_cast<double>(count);
      sum_b[c] += points[i].b * static_cast<double>(count);
    }
    for (std::size_t c = 0; c < cluster_count; ++c)
      clusters[c] = totals[c] == 0 ? Lab{} : Lab{sum_l[c] / totals[c], sum_a[c] / totals[c], sum_b[c] / totals[c]};
  }

  Population result;
  for (std::size_t c = 0; c < cluster_count; ++c) {
    if (totals[c] == 0) continue;
    const Argb color = argb_of(clusters[c]);
    if (std::ranges::any_of(result, [&](const auto& entry) { return entry.first == color; })) continue;
    result.emplace_back(color, totals[c]);
  }
  return result;
}

}  // namespace

Population quantize(std::span<const Argb> pixels, int max_colors) {
  // Distinct colours in order of first appearance, with their counts.
  Population counts;
  std::unordered_map<Argb, std::size_t> seen;
  for (const Argb pixel : pixels) {
    const auto [it, fresh] = seen.try_emplace(pixel, counts.size());
    if (fresh) counts.emplace_back(pixel, 0);
    ++counts[it->second].second;
  }
  if (counts.empty()) return {};
  Wu wu;
  return wsmeans(counts, wu.quantize(counts, max_colors), max_colors);
}

std::vector<Argb> score(const Population& population, std::size_t desired) {
  std::array<std::uint32_t, 360> hue_population{};
  double total = 0;
  std::vector<Hct> colors;
  for (const auto& [argb, count] : population) {
    const Hct hct = Hct::from_argb(argb);
    colors.push_back(hct);
    hue_population[static_cast<std::size_t>(std::floor(hct.hue())) % 360] += count;
    total += count;
  }
  // Each hue's share, spread over its 30-degree neighbourhood.
  std::array<double, 360> excited{};
  for (int hue = 0; hue < 360; ++hue) {
    const double proportion = hue_population[static_cast<std::size_t>(hue)] / total;
    for (int i = hue - 14; i < hue + 16; ++i) excited[static_cast<std::size_t>((i % 360 + 360) % 360)] += proportion;
  }
  std::vector<std::pair<Hct, double>> scored;
  for (const Hct& hct : colors) {
    const auto hue = static_cast<int>(std::round(hct.hue()));
    const double proportion = excited[static_cast<std::size_t>((hue % 360 + 360) % 360)];
    if (hct.chroma() < 5 || proportion <= 0.01) continue;
    const double chroma_weight = hct.chroma() < 48 ? 0.1 : 0.3;
    scored.emplace_back(hct, proportion * 100 * 0.7 + (hct.chroma() - 48) * chroma_weight);
  }
  std::ranges::stable_sort(scored, [](const auto& a, const auto& b) { return a.second > b.second; });
  // As far apart in hue as still yields `desired` colours.
  std::vector<Hct> chosen;
  for (int apart = 90; apart >= 15; --apart) {
    chosen.clear();
    for (const auto& [hct, value] : scored) {
      const bool near = std::ranges::any_of(chosen, [&](const Hct& c) { return difference_degrees(hct.hue(), c.hue()) < apart; });
      if (!near) chosen.push_back(hct);
      if (chosen.size() >= desired) break;
    }
    if (chosen.size() >= desired) break;
  }
  std::vector<Argb> result;
  for (const Hct& hct : chosen) result.push_back(hct.argb());
  if (result.empty()) result.push_back(0xff4285f4);
  return result;
}

Argb prefer(const std::vector<Argb>& ranked, std::string_view preference) {
  if (ranked.empty()) return 0xff4285f4;
  // matugen's measures: RGB spread for saturation, a quick L* for lightness.
  const auto channels = [](Argb argb) {
    return std::array<float, 3>{static_cast<float>((argb >> 16) & 255), static_cast<float>((argb >> 8) & 255),
                                static_cast<float>(argb & 255)};
  };
  const auto saturation = [&](Argb argb) {
    const auto c = channels(argb);
    return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]});
  };
  const auto lightness = [&](Argb argb) {
    const auto c = channels(argb);
    const float y = (0.2126F * c[0] + 0.7152F * c[1] + 0.0722F * c[2]) / 255.0F;
    return y <= 0.008856F ? y * 903.3F : std::pow(y, 1.0F / 3.0F) * 116.0F - 16.0F;
  };
  const auto value = [&](Argb argb) {
    const auto c = channels(argb);
    return std::max({c[0], c[1], c[2]}) * (100.0F / 255.0F);
  };
  // The first with the smallest key, as min_by keeps it.
  const auto smallest = [&](auto key) {
    std::size_t best = 0;
    for (std::size_t i = 1; i < ranked.size(); ++i)
      if (key(ranked[i]) < key(ranked[best])) best = i;
    return ranked[best];
  };
  if (preference == "saturation") return smallest([&](Argb a) { return -saturation(a); });
  if (preference == "less-saturation") return smallest(saturation);
  if (preference == "darkness") return smallest(lightness);
  if (preference == "lightness") return smallest([&](Argb a) { return -lightness(a); });
  if (preference == "value") return smallest(value);
  return ranked.front();
}

}  // namespace blx::material
