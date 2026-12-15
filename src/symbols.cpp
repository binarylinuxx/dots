// Symbols are white coverage masks tinted by the image shader; each distinct
// shape is rasterized once, so a resting symbol keeps its texture.

#include "symbols.hpp"

#include <vw/animation.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <string>
#include <unordered_map>

namespace blx::symbols {
namespace {

Point lerp(Point a, Point b, float t) { return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t}; }

float distance(Point a, Point b) { return std::hypot(b[0] - a[0], b[1] - a[1]); }

Point centre(const Stroke& stroke) {
  Point sum{0, 0};
  for (const auto& p : stroke.points) sum = {sum[0] + p[0], sum[1] + p[1]};
  const auto n = static_cast<float>(std::max<std::size_t>(stroke.points.size(), 1));
  return {sum[0] / n, sum[1] / n};
}

// Split the longest segments until there are `count` points; corners stay put.
std::vector<Point> padded(std::vector<Point> points, std::size_t count) {
  if (points.empty()) return std::vector<Point>(count, Point{12, 12});
  if (points.size() == 1) return std::vector<Point>(count, points[0]);
  while (points.size() < count) {
    std::size_t longest = 0;
    for (std::size_t i = 1; i + 1 < points.size(); ++i)
      if (distance(points[i], points[i + 1]) > distance(points[longest], points[longest + 1])) longest = i;
    points.insert(points.begin() + static_cast<std::ptrdiff_t>(longest) + 1,
                  lerp(points[longest], points[longest + 1], 0.5F));
  }
  return points;
}

float segment_distance(Point p, Point a, Point b) {
  const float dx = b[0] - a[0], dy = b[1] - a[1];
  const float length = dx * dx + dy * dy;
  const float t = length > 0 ? std::clamp(((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / length, 0.0F, 1.0F) : 0.0F;
  return std::hypot(p[0] - a[0] - dx * t, p[1] - a[1] - dy * t);
}

vw::Pixels rasterize(const Shape& shape, std::uint32_t side, float rotate) {
  const float scale = static_cast<float>(side) / 24.0F;
  const float angle = rotate * std::numbers::pi_v<float> / 180.0F;
  const float c = std::cos(angle), s = std::sin(angle);
  std::vector<std::pair<Point, Point>> segments;
  for (const auto& stroke : shape.strokes) {
    std::vector<Point> points;
    for (const auto& p : stroke.points) {
      const float x = p[0] - 12, y = p[1] - 12;
      points.push_back({(x * c - y * s + 12) * scale, (x * s + y * c + 12) * scale});
    }
    if (points.size() == 1) segments.emplace_back(points[0], points[0]);
    for (std::size_t i = 1; i < points.size(); ++i) segments.emplace_back(points[i - 1], points[i]);
  }
  const float half = shape.weight * scale / 2;
  auto pixels = std::make_shared<std::vector<std::uint32_t>>(static_cast<std::size_t>(side) * side);
  for (std::uint32_t y = 0; y < side; ++y)
    for (std::uint32_t x = 0; x < side; ++x) {
      const Point p{static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F};
      float nearest = std::numeric_limits<float>::max();
      for (const auto& [a, b] : segments) nearest = std::min(nearest, segment_distance(p, a, b));
      const float coverage = std::clamp(half - nearest + 0.5F, 0.0F, 1.0F);
      const auto alpha = static_cast<std::uint32_t>(std::lround(coverage * 255));
      (*pixels)[static_cast<std::size_t>(y) * side + x] = (alpha << 24) | 0x00ffffffU;
    }
  return pixels;
}

vw::Pixels cached(const Shape& shape, std::uint32_t side, float rotate) {
  std::string key;
  const auto put = [&](float value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); };
  put(static_cast<float>(side));
  put(rotate);
  put(shape.weight);
  for (const auto& stroke : shape.strokes) {
    put(std::numeric_limits<float>::quiet_NaN());
    for (const auto& p : stroke.points) put(p[0]), put(p[1]);
  }
  static std::mutex mutex;
  static std::unordered_map<std::string, vw::Pixels> cache;
  std::lock_guard _(mutex);
  if (const auto found = cache.find(key); found != cache.end()) return found->second;
  if (cache.size() >= 256) cache.clear();
  return cache[key] = rasterize(shape, side, rotate);
}

Shape of(std::initializer_list<Stroke> strokes) { return Shape{strokes}; }

const std::map<std::string, Shape, std::less<>>& library() {
  static const std::map<std::string, Shape, std::less<>> shapes{
      {"check", of({{{{5, 12.5F}, {9.5F, 17}}}, {{{9.5F, 17}, {19, 7}}}})},
      {"close", of({{{{6, 6}, {18, 18}}}, {{{6, 18}, {18, 6}}}})},
      {"add", of({{{{5, 12}, {19, 12}}}, {{{12, 5}, {12, 19}}}})},
      {"remove", of({{{{5, 12}, {19, 12}}}})},
      {"menu", of({{{{4, 7}, {20, 7}}}, {{{4, 12}, {20, 12}}}, {{{4, 17}, {20, 17}}}})},
      {"arrow_back", of({{{{5, 12}, {12, 5}}}, {{{5, 12}, {19, 12}}}, {{{5, 12}, {12, 19}}}})},
      {"arrow_forward", of({{{{19, 12}, {12, 5}}}, {{{5, 12}, {19, 12}}}, {{{19, 12}, {12, 19}}}})},
      {"chevron_left", of({{{{14.5F, 6}, {8.5F, 12}}}, {{{8.5F, 12}, {14.5F, 18}}}})},
      {"chevron_right", of({{{{9.5F, 6}, {15.5F, 12}}}, {{{15.5F, 12}, {9.5F, 18}}}})},
      {"expand_more", of({{{{6, 9}, {12, 15}}}, {{{12, 15}, {18, 9}}}})},
      {"expand_less", of({{{{6, 15}, {12, 9}}}, {{{12, 9}, {18, 15}}}})},
      {"play", of({{{{8, 5.5F}, {8, 18.5F}}}, {{{8, 5.5F}, {19, 12}, {8, 18.5F}}}})},
      {"pause", of({{{{8, 5}, {8, 19}}}, {{{16, 5}, {16, 19}}}})},
  };
  return shapes;
}

}  // namespace

const Shape& named(std::string_view name) {
  static const Shape empty;
  const auto& shapes = library();
  const auto found = shapes.find(name);
  return found == shapes.end() ? empty : found->second;
}

Shape morph(const Shape& from, const Shape& to, float t) {
  t = std::clamp(t, 0.0F, 1.0F);
  Shape out;
  out.weight = from.weight + (to.weight - from.weight) * t;
  const auto count = std::max(from.strokes.size(), to.strokes.size());
  for (std::size_t i = 0; i < count; ++i) {
    const Stroke* a = i < from.strokes.size() ? &from.strokes[i] : nullptr;
    const Stroke* b = i < to.strokes.size() ? &to.strokes[i] : nullptr;
    const auto pa_source = a ? a->points : std::vector<Point>{centre(*b)};
    const auto pb_source = b ? b->points : std::vector<Point>{centre(*a)};
    const auto n = std::max(pa_source.size(), pb_source.size());
    const auto pa = padded(pa_source, n), pb = padded(pb_source, n);
    Stroke stroke;
    for (std::size_t k = 0; k < n; ++k) stroke.points.push_back(lerp(pa[k], pb[k], t));
    out.strokes.push_back(std::move(stroke));
  }
  return out;
}

void draw(vw::Ui& ui, const Shape& shape, float x, float y, float size, vw::Color color, float rotate) {
  if (size < 1 || shape.strokes.empty()) return;
  const auto side = static_cast<std::uint32_t>(std::ceil(size));
  ui.image({.bitmap = {side, side, cached(shape, side, rotate), {}},
            .width = static_cast<float>(side),
            .height = static_cast<float>(side),
            .tint = color,
            .place = {.x = x, .y = y}});
}

void draw(vw::Ui& ui, std::string_view id, std::string_view name, float x, float y, float size,
          vw::Color color, double duration) {
  struct Instance {
    std::string name;
    Shape from;
    std::chrono::steady_clock::time_point started;
    double duration = 0;
  };
  static std::unordered_map<std::string, Instance> instances;
  const auto now = std::chrono::steady_clock::now();
  auto& instance = instances[std::string(id)];
  const auto progress = [&] {
    if (instance.duration <= 0) return 1.0;
    return std::clamp(std::chrono::duration<double>(now - instance.started).count() / instance.duration, 0.0, 1.0);
  };
  // InOutQuad, as shapes::draw.
  const auto current = [&] {
    const double t = progress();
    const double eased = t < 0.5 ? 2 * t * t : 1 - std::pow(-2 * t + 2, 2) / 2;
    return morph(instance.from, named(instance.name), static_cast<float>(eased));
  };
  if (instance.name.empty()) {
    instance = {std::string(name), named(name), now, 0};
  } else if (instance.name != name) {
    instance.from = current();
    instance.name = name;
    instance.started = now;
    instance.duration = duration;
  }
  if (progress() < 1) vw::request_animation_continuation();
  else instance.from = named(instance.name);
  draw(ui, progress() < 1 ? current() : named(instance.name), x, y, size, color);
}

}  // namespace blx::symbols
