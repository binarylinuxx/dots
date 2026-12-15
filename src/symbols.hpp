#pragma once

#include <vw/ui.hpp>

#include <array>
#include <string_view>
#include <vector>

// Stroked Material symbols on the 24-unit grid that morph into each other
// (check into close, menu into arrow_back, ...).
namespace blx::symbols {

using Point = std::array<float, 2>;

// An open polyline; one point is a dot.
struct Stroke {
  std::vector<Point> points;
};

struct Shape {
  std::vector<Stroke> strokes;
  float weight = 2.0F;
};

// check, close, add, remove, menu, arrow_back, arrow_forward, chevron_left,
// chevron_right, expand_more, expand_less, play, pause; unknown names are empty.
const Shape& named(std::string_view name);

// Strokes pair by index; one without a partner grows from (or shrinks into)
// the middle of its counterpart.
Shape morph(const Shape& from, const Shape& to, float t);

// The shape in a size x size square at (x, y), rotated clockwise in degrees.
void draw(vw::Ui& ui, const Shape& shape, float x, float y, float size, vw::Color color,
          float rotate = 0);

// Changing `name` for the same id morphs to it over `duration` seconds,
// starting from whatever is on screen, so it can turn back mid-way.
void draw(vw::Ui& ui, std::string_view id, std::string_view name, float x, float y, float size,
          vw::Color color, double duration = 0.3);

}  // namespace blx::symbols
