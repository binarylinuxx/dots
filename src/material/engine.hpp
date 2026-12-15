#pragma once

#include "color.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// blxshell's theming engine: a wallpaper (or seed colour) to a Material 3
// scheme in matugen's JSON layout, plus the user's matugen templates.
namespace blx::material {

struct Request {
  std::string image;          // the wallpaper; empty when seed is set
  std::optional<Argb> seed;   // a colour to build from instead
  bool dark = true;           // which palette "default" holds
  std::string variant = "scheme-tonal-spot";
  double contrast = 0;        // -1..1
  std::string prefer = "saturation";
  std::filesystem::path output;     // the scheme JSON
  std::filesystem::path templates;  // a matugen config.toml, if any
};

// Runs on a worker thread; a newer request replaces one still waiting.
void generate(Request request);

// The same, here and now. False when there was nothing to build from.
bool generate_now(const Request& request);

// The source colour an image yields, by preference; nullopt when unreadable.
std::optional<Argb> source_from_image(const std::string& path, std::string_view prefer);

std::optional<Argb> parse_hex(std::string_view text);

}  // namespace blx::material
