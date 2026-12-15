#include "engine.hpp"

#include "quantize.hpp"
#include "jpeg.hpp"
#include "scheme.hpp"

#include <nlohmann/json.hpp>
#include <vw/image.hpp>
#include <vw/process.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

namespace blx::material {
namespace {

namespace fs = std::filesystem;

std::string hex(Argb argb) { return std::format("#{:06x}", argb & 0xffffffU); }

std::string trim(std::string_view text) {
  const auto begin = text.find_first_not_of(" \t\r\n");
  if (begin == std::string_view::npos) return {};
  const auto end = text.find_last_not_of(" \t\r\n");
  return std::string(text.substr(begin, end - begin + 1));
}

bool write_atomically(const fs::path& file, const std::string& text) {
  std::error_code error;
  fs::create_directories(file.parent_path(), error);
  const fs::path temporary = file.string() + ".blxshell.tmp";
  {
    std::ofstream out(temporary, std::ios::binary);
    out << text;
    if (!out) {
      fs::remove(temporary, error);
      return false;
    }
  }
  fs::rename(temporary, file, error);
  if (error) fs::remove(temporary, error);
  return !error;
}

fs::path expand(std::string path) {
  if (path.starts_with("~/"))
    if (const char* home = std::getenv("HOME"); home != nullptr) path = home + path.substr(1);
  return path;
}

// Both modes' roles, and the scheme in the requested mode for its palettes.
struct Result {
  std::vector<std::pair<std::string, Argb>> dark;
  std::vector<std::pair<std::string, Argb>> light;
  Scheme scheme;
};

Result build(Argb source, std::optional<Argb> partner, const Request& request) {
  const Variant variant = parse_variant(request.variant).value_or(Variant::tonal_spot);
  Result result;
  result.dark = roles(make_scheme(source, variant, true, request.contrast, partner));
  result.light = roles(make_scheme(source, variant, false, request.contrast, partner));
  result.scheme = make_scheme(source, variant, request.dark, request.contrast, partner);
  return result;
}

constexpr std::array<int, 18> palette_tones{0, 5, 10, 15, 20, 25, 30, 35, 40, 50, 60, 70, 80, 90, 95, 98, 99, 100};

std::vector<std::pair<const char*, const TonalPalette*>> palettes(const Scheme& s) {
  return {{"primary", &s.primary}, {"secondary", &s.secondary}, {"tertiary", &s.tertiary},
          {"neutral", &s.neutral}, {"neutral_variant", &s.neutral_variant}, {"error", &s.error}};
}

std::string to_json(const Result& result, const Request& request) {
  nlohmann::json root;
  auto& colors = root["colors"];
  for (std::size_t i = 0; i < result.dark.size(); ++i) {
    const auto& [name, dark] = result.dark[i];
    const Argb light = result.light[i].second;
    colors[name] = {{"dark", {{"color", hex(dark)}}},
                    {"default", {{"color", hex(request.dark ? dark : light)}}},
                    {"light", {{"color", hex(light)}}}};
  }
  for (const auto& [name, palette] : palettes(result.scheme))
    for (const int tone : palette_tones) root["palettes"][name][std::to_string(tone)] = {{"color", hex(palette->tone(tone))}};
  root["image"] = request.image;
  root["is_dark_mode"] = request.dark;
  root["mode"] = request.dark ? "dark" : "light";
  return root.dump(2) + "\n";
}

// One value of a colour, as matugen's template formats name them.
std::optional<std::string> format(Argb argb, std::string_view how) {
  const int r = static_cast<int>((argb >> 16) & 255);
  const int g = static_cast<int>((argb >> 8) & 255);
  const int b = static_cast<int>(argb & 255);
  if (how == "hex") return hex(argb);
  if (how == "hex_stripped") return hex(argb).substr(1);
  if (how == "rgb") return std::format("rgb({}, {}, {})", r, g, b);
  if (how == "rgba") return std::format("rgba({}, {}, {}, 1)", r, g, b);
  if (how == "red") return std::to_string(r);
  if (how == "green") return std::to_string(g);
  if (how == "blue") return std::to_string(b);
  if (how == "alpha") return std::string("1");
  if (how == "hsl" || how == "hsla" || how == "hue" || how == "saturation" || how == "lightness") {
    const double rf = r / 255.0, gf = g / 255.0, bf = b / 255.0;
    const double high = std::max({rf, gf, bf}), low = std::min({rf, gf, bf});
    const double l = (high + low) / 2;
    double h = 0, s = 0;
    if (high != low) {
      const double d = high - low;
      s = l > 0.5 ? d / (2 - high - low) : d / (high + low);
      h = high == rf ? (gf - bf) / d + (gf < bf ? 6 : 0) : high == gf ? (bf - rf) / d + 2 : (rf - gf) / d + 4;
      h *= 60;
    }
    const long hue = std::lround(h), sat = std::lround(s * 100), light = std::lround(l * 100);
    if (how == "hue") return std::to_string(hue);
    if (how == "saturation") return std::to_string(sat);
    if (how == "lightness") return std::to_string(light);
    if (how == "hsl") return std::format("hsl({}, {}%, {}%)", hue, sat, light);
    return std::format("hsla({}, {}%, {}%, 1)", hue, sat, light);
  }
  return std::nullopt;
}

// {{colors.<role>.<default|dark|light>.<format>}}, {{palettes.<name>.<tone>.<format>}},
// {{image}} and {{mode}}; anything else is left as written.
std::string render(const std::string& text, const Result& result, const Request& request) {
  const auto lookup = [](const std::vector<std::pair<std::string, Argb>>& list, std::string_view role) -> std::optional<Argb> {
    for (const auto& [name, argb] : list)
      if (name == role) return argb;
    return std::nullopt;
  };
  const auto evaluate = [&](const std::string& expression) -> std::optional<std::string> {
    if (expression == "image") return request.image;
    if (expression == "mode") return std::string(request.dark ? "dark" : "light");
    std::vector<std::string> parts;
    for (std::size_t start = 0;;) {
      const std::size_t dot = expression.find('.', start);
      parts.push_back(expression.substr(start, dot - start));
      if (dot == std::string::npos) break;
      start = dot + 1;
    }
    if (parts.size() != 4) return std::nullopt;
    if (parts[0] == "colors") {
      if (parts[2] != "dark" && parts[2] != "light" && parts[2] != "default") return std::nullopt;
      const bool dark = parts[2] == "dark" || (parts[2] == "default" && request.dark);
      const auto argb = lookup(dark ? result.dark : result.light, parts[1]);
      return argb ? format(*argb, parts[3]) : std::nullopt;
    }
    if (parts[0] == "palettes")
      for (const auto& [name, palette] : palettes(result.scheme))
        if (parts[1] == name) {
          char* end = nullptr;
          const double tone = std::strtod(parts[2].c_str(), &end);
          if (end == parts[2].c_str()) return std::nullopt;
          return format(palette->tone(tone), parts[3]);
        }
    return std::nullopt;
  };
  std::string out;
  std::size_t at = 0;
  while (true) {
    const std::size_t open = text.find("{{", at);
    if (open == std::string::npos) break;
    const std::size_t close = text.find("}}", open + 2);
    if (close == std::string::npos) break;
    out.append(text, at, open - at);
    const auto value = evaluate(trim(std::string_view(text).substr(open + 2, close - open - 2)));
    out += value ? *value : text.substr(open, close + 2 - open);
    at = close + 2;
  }
  out.append(text, at, std::string::npos);
  return out;
}

struct Template {
  std::string name;
  std::string input;
  std::string output;
  std::string post_hook;
};

// The [templates.<name>] tables of a matugen config.toml: string keys only,
// which is all a template needs.
std::vector<Template> read_templates(const fs::path& file) {
  std::vector<Template> templates;
  std::ifstream in(file);
  std::string line;
  Template* current = nullptr;
  while (std::getline(in, line)) {
    const std::string text = trim(line);
    if (text.empty() || text.front() == '#') continue;
    if (text.front() == '[') {
      const std::string section = trim(std::string_view(text).substr(1, text.find(']') - 1));
      current = section.starts_with("templates.") ? &templates.emplace_back(Template{.name = section.substr(10)}) : nullptr;
      continue;
    }
    const std::size_t equals = text.find('=');
    if (current == nullptr || equals == std::string::npos) continue;
    const std::string key = trim(std::string_view(text).substr(0, equals));
    const std::string value = trim(std::string_view(text).substr(equals + 1));
    if (value.size() < 2 || (value.front() != '"' && value.front() != '\'')) continue;
    const char quote = value.front();
    std::string parsed;
    for (std::size_t i = 1; i < value.size() && value[i] != quote; ++i) {
      if (quote == '"' && value[i] == '\\' && i + 1 < value.size()) {
        ++i;
        parsed += value[i] == 'n' ? '\n' : value[i] == 't' ? '\t' : value[i];
      } else {
        parsed += value[i];
      }
    }
    if (key == "input_path") current->input = parsed;
    else if (key == "output_path") current->output = parsed;
    else if (key == "post_hook") current->post_hook = parsed;
  }
  return templates;
}

// A post_hook's commands, each started directly (no shell): split at ; && ||
// and on spaces, quotes kept together. "true" (only there for exit codes)
// is dropped.
void run_hook(const std::string& hook) {
  std::vector<std::vector<std::string>> commands(1);
  std::string word;
  bool in_word = false;
  char quote = 0;
  const auto end_word = [&] {
    if (in_word) commands.back().push_back(word);
    word.clear();
    in_word = false;
  };
  for (std::size_t i = 0; i < hook.size(); ++i) {
    const char c = hook[i];
    if (quote != 0) {
      if (c == quote) quote = 0;
      else word += c;
      continue;
    }
    if (c == '"' || c == '\'') {
      quote = c;
      in_word = true;
    } else if (c == ' ' || c == '\t') {
      end_word();
    } else if (c == ';' || ((c == '&' || c == '|') && i + 1 < hook.size() && hook[i + 1] == c)) {
      end_word();
      commands.emplace_back();
      if (c != ';') ++i;
    } else {
      word += c;
      in_word = true;
    }
  }
  end_word();
  for (const auto& argv : commands)
    if (!argv.empty() && argv.front() != "true") vw::spawn(argv);
}

void apply_templates(const Result& result, const Request& request) {
  if (request.templates.empty()) return;
  std::error_code error;
  for (const Template& t : read_templates(request.templates)) {
    const fs::path input = expand(t.input);
    const fs::path output = expand(t.output);
    if (input.empty() || output.empty()) continue;
    // The scheme file is ours: a template writing there would garble it.
    if (fs::weakly_canonical(output, error) == fs::weakly_canonical(request.output, error)) continue;
    std::ifstream in(input, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "blxshell: template %s: can't read %s\n", t.name.c_str(), input.c_str());
      continue;
    }
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    if (!write_atomically(output, render(text, result, request))) {
      std::fprintf(stderr, "blxshell: template %s: can't write %s\n", t.name.c_str(), output.c_str());
      continue;
    }
    if (!t.post_hook.empty()) run_hook(t.post_hook);
  }
}

}  // namespace

std::optional<Argb> parse_hex(std::string_view text) {
  if (text.starts_with('#')) text.remove_prefix(1);
  if (text.size() != 6 && text.size() != 8) return std::nullopt;
  if (text.size() == 8) text.remove_prefix(2);
  unsigned value = 0;
  for (const char c : text) {
    const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (digit < 0) return std::nullopt;
    value = value << 4 | static_cast<unsigned>(digit);
  }
  return 0xff000000U | value;
}

namespace {

// image::imageops::resize with FilterType::Triangle, as matugen shrinks a
// wallpaper: rows first into floats, then columns, rounded to 8 bits.
#pragma clang fp contract(off)
std::vector<std::array<float, 4>> sample_rows(const std::vector<std::array<std::uint8_t, 4>>& image, int width,
                                              int height, int new_height) {
  std::vector<std::array<float, 4>> out(static_cast<std::size_t>(width) * new_height);
  const float ratio = static_cast<float>(height) / static_cast<float>(new_height);
  const float scale = ratio < 1.0F ? 1.0F : ratio;
  std::vector<float> weights;
  for (int y = 0; y < new_height; ++y) {
    float input = (static_cast<float>(y) + 0.5F) * ratio;
    const auto left = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(input - scale)), 0, height - 1));
    const auto right = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(std::ceil(input + scale)), left + 1, height));
    input -= 0.5F;
    weights.clear();
    float sum = 0;
    for (int i = left; i < right; ++i) {
      const float x = std::abs((static_cast<float>(i) - input) / scale);
      const float w = x < 1.0F ? 1.0F - x : 0.0F;
      weights.push_back(w);
      sum += w;
    }
    for (float& w : weights) w /= sum;
    for (int x = 0; x < width; ++x) {
      std::array<float, 4> t{};
      for (std::size_t i = 0; i < weights.size(); ++i) {
        const auto& p = image[static_cast<std::size_t>(left + static_cast<int>(i)) * width + x];
        for (int c = 0; c < 4; ++c) t[static_cast<std::size_t>(c)] += static_cast<float>(p[static_cast<std::size_t>(c)]) * weights[i];
      }
      out[static_cast<std::size_t>(y) * width + x] = t;
    }
  }
  return out;
}

std::vector<std::array<std::uint8_t, 4>> sample_columns(const std::vector<std::array<float, 4>>& image, int width,
                                                        int height, int new_width) {
  std::vector<std::array<std::uint8_t, 4>> out(static_cast<std::size_t>(new_width) * height);
  const float ratio = static_cast<float>(width) / static_cast<float>(new_width);
  const float scale = ratio < 1.0F ? 1.0F : ratio;
  std::vector<float> weights;
  for (int x = 0; x < new_width; ++x) {
    float input = (static_cast<float>(x) + 0.5F) * ratio;
    const auto left = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(input - scale)), 0, width - 1));
    const auto right = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(std::ceil(input + scale)), left + 1, width));
    input -= 0.5F;
    weights.clear();
    float sum = 0;
    for (int i = left; i < right; ++i) {
      const float d = std::abs((static_cast<float>(i) - input) / scale);
      const float w = d < 1.0F ? 1.0F - d : 0.0F;
      weights.push_back(w);
      sum += w;
    }
    for (float& w : weights) w /= sum;
    for (int y = 0; y < height; ++y) {
      std::array<float, 4> t{};
      for (std::size_t i = 0; i < weights.size(); ++i) {
        const auto& p = image[static_cast<std::size_t>(y) * width + left + static_cast<int>(i)];
        for (int c = 0; c < 4; ++c) t[static_cast<std::size_t>(c)] += p[static_cast<std::size_t>(c)] * weights[i];
      }
      auto& o = out[static_cast<std::size_t>(y) * new_width + x];
      for (int c = 0; c < 4; ++c)
        o[static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(std::round(std::clamp(t[static_cast<std::size_t>(c)], 0.0F, 255.0F)));
    }
  }
  return out;
}

std::vector<std::array<std::uint8_t, 4>> resize_triangle(const std::vector<std::array<std::uint8_t, 4>>& image, int width,
                                                         int height, int new_width, int new_height) {
  if (width == new_width && height == new_height) return image;
  return sample_columns(sample_rows(image, width, height, new_height), width, new_height, new_width);
}

// The image as matugen decodes it: JPEGs through a zune-jpeg twin (vw's own
// decoder rounds differently), everything else through vw.
std::optional<RgbaImage> load(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
  if (auto jpeg = decode_jpeg(bytes)) return jpeg;
  const auto bitmap = vw::load_image(path);
  if (!bitmap || bitmap->empty()) return std::nullopt;
  RgbaImage image{static_cast<int>(bitmap->width), static_cast<int>(bitmap->height), {}};
  auto& rgba = image.pixels;
  rgba.resize(static_cast<std::size_t>(image.width) * image.height);
  for (std::size_t i = 0; i < rgba.size(); ++i) {
    if (bitmap->rgba) {
      const std::uint32_t p = (*bitmap->rgba)[i];
      rgba[i] = {static_cast<std::uint8_t>(p), static_cast<std::uint8_t>(p >> 8), static_cast<std::uint8_t>(p >> 16),
                 static_cast<std::uint8_t>(p >> 24)};
    } else {
      const std::uint64_t p = (*bitmap->rgba16)[i];
      const auto eight = [](std::uint64_t v) { return static_cast<std::uint8_t>(((v & 0xffff) + 128) / 257); };
      rgba[i] = {eight(p), eight(p >> 16), eight(p >> 32), eight(p >> 48)};
    }
  }
  return image;
}

}  // namespace

// The scored colours of an image, best first; empty when unreadable.
std::vector<Argb> ranked_from_image(const std::string& path) {
  const auto image = load(path);
  if (!image || image->pixels.empty()) return {};
  const int width = image->width;
  const int height = image->height;
  const auto& rgba = image->pixels;
  // As matugen: squeezed to 112 x 112, opaque pixels only, colours under
  // chroma 5 dropped before scoring.
  const auto small = resize_triangle(rgba, width, height, 112, 112);
  std::vector<Argb> pixels;
  pixels.reserve(small.size());
  for (const auto& p : small)
    if (p[3] == 255) pixels.push_back(argb_from_rgb(p[0], p[1], p[2]));
  Population population = quantize(pixels, 128);
  std::erase_if(population, [](const auto& entry) { return Cam16::from_argb(entry.first).chroma < 5.0; });
  return score(population);
}

std::optional<Argb> source_from_image(const std::string& path, std::string_view preference) {
  const auto ranked = ranked_from_image(path);
  if (ranked.empty()) return std::nullopt;
  return prefer(ranked, preference);
}

bool generate_now(const Request& request) {
  std::optional<Argb> source = request.seed;
  std::optional<Argb> partner;
  if (!source && !request.image.empty()) {
    const auto ranked = ranked_from_image(request.image);
    if (!ranked.empty()) source = prefer(ranked, request.prefer);
    // Dual's second group: the best other colour clearly apart in hue; with
    // none, the scheme takes the complement.
    if (source && uses_partner(parse_variant(request.variant).value_or(Variant::tonal_spot))) {
      const double hue = Hct::from_argb(*source).hue();
      for (const Argb candidate : ranked)
        if (candidate != *source && difference_degrees(Hct::from_argb(candidate).hue(), hue) >= 60) {
          partner = candidate;
          break;
        }
    }
  }
  if (!source) return false;
  const Result result = build(*source, partner, request);
  if (!write_atomically(request.output, to_json(result, request))) return false;
  apply_templates(result, request);
  return true;
}

void generate(Request request) {
  // One worker; the latest request waiting wins.
  static std::mutex mutex;
  static std::condition_variable_any ready;
  static std::optional<Request> pending;
  static std::jthread worker([](std::stop_token stop) {
    std::unique_lock lock(mutex);
    while (ready.wait(lock, stop, [] { return pending.has_value(); })) {
      Request next = std::move(*pending);
      pending.reset();
      lock.unlock();
      try {
        if (!generate_now(next)) std::fprintf(stderr, "blxshell: no colours from %s\n", next.image.c_str());
      } catch (const std::exception& error) {
        std::fprintf(stderr, "blxshell: colours: %s\n", error.what());
      }
      lock.lock();
    }
  });
  {
    std::lock_guard lock(mutex);
    pending = std::move(request);
  }
  ready.notify_one();
}

}  // namespace blx::material
