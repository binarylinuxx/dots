#include "apptheme.hpp"

#include <vw/image.hpp>
#include <vw/process.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include "config.hpp"
#include "style.hpp"

namespace blx::apptheme {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

fs::path home() {
  const char* value = std::getenv("HOME");
  return value != nullptr ? fs::path(value) : fs::path("/");
}

fs::path config_home() {
  const char* value = std::getenv("XDG_CONFIG_HOME");
  return value != nullptr && *value ? fs::path(value) : home() / ".config";
}

fs::path data_home() {
  const char* value = std::getenv("XDG_DATA_HOME");
  return value != nullptr && *value ? fs::path(value) : home() / ".local/share";
}

// The GTK theme blxshell owns, picked by name like any other.
constexpr const char* theme_name = "blxshell";

fs::path gtk_theme_dir() { return data_home() / "themes" / theme_name; }

// What the Qt platform theme (src/qt/theme.cpp) reads.
fs::path qt_dir() { return config_home() / "blxshell/qt"; }

fs::path state_file() {
  const char* value = std::getenv("XDG_STATE_HOME");
  return (value != nullptr && *value ? fs::path(value) : home() / ".local/state") / "blxshell/apptheme.json";
}

std::optional<std::string> slurp(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return std::nullopt;
  return std::string((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
}

// Never writes through a symlink: one from a config manager (home-manager,
bool put(const fs::path& path, const std::string& text) {
  std::error_code error;
  if (fs::is_symlink(path, error)) return false;
  if (const auto old = slurp(path); old && *old == text) return false;
  fs::create_directories(path.parent_path(), error);
  const fs::path temporary = path.string() + ".blxshell-tmp";
  {
    std::ofstream output(temporary, std::ios::binary);
    output << text;
    if (!output) return false;
  }
  fs::rename(temporary, path, error);
  return !error;
}

void remove_file(const fs::path& path) {
  std::error_code error;
  if (!fs::is_symlink(path, error)) fs::remove(path, error);
}

bool on_path(const std::string& program) {
  const char* path = std::getenv("PATH");
  std::stringstream stream(path != nullptr ? path : "");
  for (std::string dir; std::getline(stream, dir, ':');)
    if (!dir.empty() && ::access((fs::path(dir) / program).c_str(), X_OK) == 0) return true;
  return false;
}

json load_state() {
  if (const auto text = slurp(state_file())) {
    json state = json::parse(*text, nullptr, false);
    if (state.is_object()) return state;
  }
  return json::object();
}

void save_state(const json& state) { put(state_file(), state.dump(2) + '\n'); }

void back_up(json& record, const fs::path& path) {
  const std::string key = path.string();
  if (record.contains(key)) return;
  std::error_code error;
  const bool existed = fs::exists(path, error) && !fs::is_symlink(path, error);
  if (existed) fs::copy_file(path, path.string() + ".blxshell-backup", fs::copy_options::overwrite_existing, error);
  record[key] = existed;
}

void restore_one(json& record, const std::string& key) {
  if (!record.contains(key)) return;
  const fs::path path = key;
  std::error_code error;
  if (record[key].is_boolean() && record[key].get<bool>()) fs::rename(path.string() + ".blxshell-backup", path, error);
  else remove_file(path);
  record.erase(key);
}

void restore(json& record) {
  for (const auto& [key, existed] : record.items()) {
    const fs::path path = key;
    std::error_code error;
    if (existed.is_boolean() && existed.get<bool>()) fs::rename(path.string() + ".blxshell-backup", path, error);
    else remove_file(path);
  }
  record = json::object();
}

int byte(float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255)); }

std::string hex(vw::Color c) { return std::format("#{:02x}{:02x}{:02x}", byte(c[0]), byte(c[1]), byte(c[2])); }

std::string rgba(vw::Color c, float alpha) {
  return std::format("rgba({},{},{},{:.2f})", byte(c[0]), byte(c[1]), byte(c[2]), alpha);
}

vw::Color mix(vw::Color a, vw::Color b, float t) {
  return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t, 1};
}

bool dark() { return config().matugen_mode != "light"; }

std::string gtk_colours(const Colours& c) {
  std::string css;
  const auto define = [&](std::string_view name, const std::string& value) {
    css += std::format("@define-color {} {};\n", name, value);
  };
  const std::string clear = "rgba(0,0,0,0)";
  const std::string shade = rgba({0, 0, 0, 1}, dark() ? 0.25F : 0.07F);
  define("accent_color", hex(c.primary));
  define("accent_bg_color", hex(c.primary));
  define("accent_fg_color", hex(c.primary_text));
  define("destructive_color", hex(c.error));
  define("destructive_bg_color", hex(c.error));
  define("destructive_fg_color", hex(c.error_text));
  define("error_color", hex(c.error));
  define("error_bg_color", hex(c.error));
  define("error_fg_color", hex(c.error_text));
  define("success_color", hex(c.tertiary));
  define("success_bg_color", hex(c.tertiary_container));
  define("success_fg_color", hex(c.text));
  define("warning_color", hex(mix(c.primary, c.error, 0.5F)));
  define("warning_bg_color", hex(c.secondary_container));
  define("warning_fg_color", hex(c.text));
  define("window_bg_color", hex(c.surface));
  define("window_fg_color", hex(c.text));
  define("view_bg_color", hex(c.surface));
  define("view_fg_color", hex(c.text));
  define("headerbar_bg_color", hex(c.surface));
  define("headerbar_fg_color", hex(c.text));
  define("headerbar_backdrop_color", hex(c.surface));
  define("headerbar_border_color", clear);
  define("headerbar_shade_color", clear);
  define("headerbar_darker_shade_color", clear);
  define("sidebar_bg_color", hex(c.surface_container_low));
  define("sidebar_fg_color", hex(c.text));
  define("sidebar_backdrop_color", hex(c.surface_container_low));
  define("sidebar_border_color", clear);
  define("sidebar_shade_color", clear);
  define("secondary_sidebar_bg_color", hex(c.surface_container_low));
  define("secondary_sidebar_fg_color", hex(c.text));
  define("secondary_sidebar_backdrop_color", hex(c.surface_container_low));
  define("secondary_sidebar_border_color", clear);
  define("secondary_sidebar_shade_color", clear);
  define("card_bg_color", hex(c.surface_container));
  define("card_fg_color", hex(c.text));
  define("card_shade_color", clear);
  define("dialog_bg_color", hex(c.surface_container_high));
  define("dialog_fg_color", hex(c.text));
  define("popover_bg_color", hex(c.surface_container));
  define("popover_fg_color", hex(c.text));
  define("popover_shade_color", shade);
  define("thumbnail_bg_color", hex(c.surface_container));
  define("thumbnail_fg_color", hex(c.text));
  define("shade_color", shade);
  define("scrollbar_outline_color", clear);
  define("m3_field", hex(c.surface_container_highest));
  define("m3_outline", hex(c.outline));
  define("m3_outline_variant", hex(c.outline_variant));
  define("m3_secondary_container", hex(c.secondary_container));
  define("m3_container_highest", hex(c.surface_container_highest));
  define("m3_inverse_surface", hex(c.text));
  define("m3_inverse_text", hex(c.surface));
  define("theme_bg_color", hex(c.surface));
  define("theme_fg_color", hex(c.text));
  define("theme_base_color", hex(c.surface));
  define("theme_text_color", hex(c.text));
  define("theme_selected_bg_color", hex(c.primary));
  define("theme_selected_fg_color", hex(c.primary_text));
  define("theme_unfocused_bg_color", hex(c.surface));
  define("theme_unfocused_fg_color", hex(c.text));
  define("theme_unfocused_base_color", hex(c.surface));
  define("theme_unfocused_text_color", hex(c.text));
  define("theme_unfocused_selected_bg_color", hex(c.primary));
  define("theme_unfocused_selected_fg_color", hex(c.primary_text));
  define("insensitive_bg_color", hex(c.surface_container_low));
  define("insensitive_fg_color", hex(c.text_muted));
  define("borders", hex(c.outline_variant));
  define("unfocused_borders", hex(c.outline_variant));
  return css;
}

// Shapes in tokens (see shaped()): lone elements outer all round; grouped
// ones inner, with the group's first and last rounding their outer ends.
constexpr const char* shapes_common = R"(
button { border-radius: {r:O}; }
button.suggested-action { background-color: @accent_bg_color; color: @accent_fg_color; }
button.destructive-action { background-color: @destructive_bg_color; color: @destructive_fg_color; }

.linked:not(.vertical) > button, .linked:not(.vertical) > menubutton > button,
.linked:not(.vertical) > dropdown > button, .linked:not(.vertical) > combobox > box > button,
.linked:not(.vertical) > entry, .linked:not(.vertical) > spinbutton,
.linked.vertical > button, .linked.vertical > menubutton > button, .linked.vertical > entry { border-radius: {r:I}; }
.linked:not(.vertical) > button:first-child, .linked:not(.vertical) > :first-child > button,
.linked:not(.vertical) > :first-child > box > button, .linked:not(.vertical) > entry:first-child,
.linked:not(.vertical) > spinbutton:first-child { border-radius: {r:O:left}; }
.linked:not(.vertical) > button:last-child, .linked:not(.vertical) > :last-child > button,
.linked:not(.vertical) > :last-child > box > button, .linked:not(.vertical) > entry:last-child,
.linked:not(.vertical) > spinbutton:last-child { border-radius: {r:O:right}; }
.linked.vertical > button:first-child, .linked.vertical > :first-child > button,
.linked.vertical > entry:first-child { border-radius: {r:O:top}; }
.linked.vertical > button:last-child, .linked.vertical > :last-child > button,
.linked.vertical > entry:last-child { border-radius: {r:O:bottom}; }
.linked > button:only-child, .linked > :only-child > button, .linked > entry:only-child { border-radius: {r:O}; }

entry, spinbutton:not(.vertical) {
  border-radius: {r:O};
  background-color: @m3_field;
  box-shadow: none;
  outline: none;
}
entry:focus-within, entry:focus, spinbutton:focus-within { box-shadow: inset 0 0 0 2px @accent_bg_color; }

check, checkbutton check { border-radius: {r:I}; }
radio, checkbutton radio { border-radius: 9999px; }

tooltip, tooltip.background { border-radius: {r:I}; background-color: @m3_inverse_surface; box-shadow: none; }
tooltip label { color: @m3_inverse_text; }

scrollbar slider { border-radius: 9999px; }
progressbar trough, progressbar progress { border-radius: 9999px; }
scale trough, scale highlight, scale fill { border-radius: 9999px; }

headerbar { box-shadow: none; border: none; }

.navigation-sidebar > row, placessidebar row, stacksidebar row { border-radius: {r:I}; }
.navigation-sidebar > row:first-child, placessidebar row:first-child, stacksidebar row:first-child { border-radius: {r:O:top}; }
.navigation-sidebar > row:last-child, placessidebar row:last-child, stacksidebar row:last-child { border-radius: {r:O:bottom}; }
.navigation-sidebar > row:only-child, placessidebar row:only-child, stacksidebar row:only-child { border-radius: {r:O}; }
.navigation-sidebar > row:selected, placessidebar row:selected, stacksidebar row:selected {
  background-color: @m3_secondary_container; color: @window_fg_color;
}

notebook > header tab { border-radius: {r:I}; margin: 0 1px; }
notebook > header.top tab:first-child, notebook > header.bottom tab:first-child { border-radius: {r:O:left}; }
notebook > header.top tab:last-child, notebook > header.bottom tab:last-child { border-radius: {r:O:right}; }
notebook > header tab:only-child { border-radius: {r:O}; }
)";

constexpr const char* shapes_gtk4 = R"(
switch {
  min-width: 52px; min-height: 32px; border-radius: 9999px; padding: 0;
  background-color: @m3_container_highest; box-shadow: inset 0 0 0 2px @m3_outline; border: none;
}
switch:checked { background-color: @accent_bg_color; box-shadow: none; }
switch > slider {
  min-width: 16px; min-height: 16px; margin: 8px 5px; border-radius: 9999px;
  background-color: @m3_outline; box-shadow: none; border: none;
}
switch:checked > slider { min-width: 24px; min-height: 24px; margin: 4px 1px; background-color: @accent_fg_color; }

popover > contents, popover.menu > contents { border-radius: {r:O}; }
popover.menu modelbutton, popover modelbutton { border-radius: {r:I}; }

window.dialog, window.messagedialog, dialog-host > dialog.floating sheet, dialog.floating sheet,
window.dialog.message { border-radius: {r:O1.4}; }
dialog.bottom sheet { border-radius: {r:O1.4:top}; }

.card { border-radius: {r:O}; box-shadow: none; }

list.boxed-list, list.boxed-list-separate { background-color: transparent; box-shadow: none; border: none; }
list.boxed-list > row, list.boxed-list-separate > row {
  background-color: @card_bg_color; border-radius: {r:I}; margin-bottom: 2px; border: none; box-shadow: none;
}
list.boxed-list > row:first-child, list.boxed-list-separate > row:first-child { border-radius: {r:O:top}; }
list.boxed-list > row:last-child, list.boxed-list-separate > row:last-child { border-radius: {r:O:bottom}; margin-bottom: 0; }
list.boxed-list > row:only-child, list.boxed-list-separate > row:only-child { border-radius: {r:O}; }

scale > trough { min-height: 12px; }
scale > trough > slider {
  min-width: 4px; min-height: 32px; margin: -10px 0; border-radius: 2px;
  background-color: @accent_bg_color; box-shadow: none; border: none;
}
)";

constexpr const char* shapes_gtk3 = R"(
switch { border-radius: 9999px; background-color: @m3_container_highest; box-shadow: inset 0 0 0 2px @m3_outline; border: none; }
switch:checked { background-color: @accent_bg_color; box-shadow: none; }
switch slider { border-radius: 9999px; background-color: @m3_outline; box-shadow: none; border: 4px solid transparent; background-clip: padding-box; }
switch:checked slider { background-color: @accent_fg_color; border-width: 2px; }

menu, .menu, .context-menu, popover, popover.background { border-radius: {r:O}; }
menu menuitem, popover modelbutton { border-radius: {r:I}; }

window.dialog, messagedialog, .csd.dialog decoration { border-radius: {r:O1.4}; }

.card, frame > border { border-radius: {r:O}; box-shadow: none; }
)";

// GTK 3's built-in Adwaita draws in literal colours, not named ones: these
// put the shell's on its widgets, focused or not.
constexpr const char* widgets_gtk3 = R"(
window, .background, dialog, window:backdrop, .background:backdrop { background-color: @window_bg_color; color: @window_fg_color; }
.view, view, textview text, iconview, treeview.view, list, row, flowbox, .view:backdrop, textview text:backdrop,
treeview.view:backdrop, list:backdrop { background-color: @view_bg_color; color: @view_fg_color; }
.view:selected, .view:selected:focus, treeview.view:selected, iconview:selected, row:selected, flowboxchild:selected,
.view:selected:backdrop, row:selected:backdrop, selection, text selection, entry selection, label selection {
  background-color: @accent_bg_color; color: @accent_fg_color;
}
row:hover:not(:selected) { background-color: alpha(@view_fg_color, 0.06); }
treeview.view header button, treeview.view header button:backdrop {
  background: @view_bg_color; color: alpha(@view_fg_color, 0.7); border-color: @borders; box-shadow: none;
}

headerbar, .titlebar, headerbar:backdrop, .titlebar:backdrop, menubar {
  background: @headerbar_bg_color; color: @headerbar_fg_color; border-color: transparent; box-shadow: none;
}
.sidebar, placessidebar, stacksidebar, .navigation-sidebar, .sidebar:backdrop, placessidebar:backdrop {
  background-color: @sidebar_bg_color; color: @sidebar_fg_color; border-color: transparent;
}

button, button:backdrop {
  background-image: none; background-color: alpha(@window_fg_color, 0.08); color: @window_fg_color;
  border-color: transparent; box-shadow: none; text-shadow: none; -gtk-icon-shadow: none;
}
button:hover { background-color: alpha(@window_fg_color, 0.14); }
button:active, button:checked, button:checked:backdrop { background-color: alpha(@window_fg_color, 0.22); }
button:disabled, button:disabled:backdrop { background-color: alpha(@window_fg_color, 0.04); color: alpha(@window_fg_color, 0.38); }
button.flat, button.flat:backdrop, headerbar button.flat, .titlebar button.titlebutton { background-color: transparent; }
button.flat:hover, button.titlebutton:hover { background-color: alpha(@window_fg_color, 0.08); }
button.suggested-action:hover { background-color: mix(@accent_bg_color, @accent_fg_color, 0.08); }
button.destructive-action:hover { background-color: mix(@destructive_bg_color, @destructive_fg_color, 0.08); }

entry, spinbutton:not(.vertical), entry:backdrop {
  background-image: none; color: @view_fg_color; border-color: transparent; caret-color: @accent_bg_color;
}
entry:disabled { color: alpha(@view_fg_color, 0.38); }
entry image { color: alpha(@view_fg_color, 0.7); }

menu, .menu, .context-menu, popover, popover.background, menu:backdrop, popover:backdrop {
  background-color: @popover_bg_color; color: @popover_fg_color; border-color: transparent;
}
menuitem:hover, menu menuitem:hover, popover modelbutton:hover { background-color: alpha(@popover_fg_color, 0.08); color: @popover_fg_color; }

notebook > header, notebook > header:backdrop { background-color: @window_bg_color; border-color: @borders; }
notebook > header tab { color: alpha(@window_fg_color, 0.7); }
notebook > header tab:checked { color: @window_fg_color; box-shadow: inset 0 -3px @accent_bg_color; }
notebook > stack:not(:only-child) { background-color: @view_bg_color; }

scrollbar, scrollbar:backdrop { background-color: transparent; border-color: transparent; }
scrollbar slider { background-color: alpha(@window_fg_color, 0.4); }
scrollbar slider:hover { background-color: alpha(@window_fg_color, 0.55); }
scrollbar slider:active { background-color: @accent_bg_color; }

check, radio, check:backdrop, radio:backdrop {
  background-image: none; background-color: transparent; border: 2px solid @m3_outline; color: @accent_fg_color; box-shadow: none;
}
check:checked, check:indeterminate, radio:checked, check:checked:backdrop, radio:checked:backdrop {
  background-color: @accent_bg_color; border-color: @accent_bg_color;
}

scale trough, progressbar trough, levelbar trough { background-image: none; background-color: @m3_container_highest; border-color: transparent; }
scale highlight, progressbar progress, levelbar block.filled { background-image: none; background-color: @accent_bg_color; border-color: transparent; }
scale slider { background-image: none; background-color: @accent_bg_color; border-color: @accent_bg_color; box-shadow: none; }

separator { background-color: @m3_outline_variant; }
frame > border, .frame { border-color: @borders; }
)";

// Expands the shape tokens. Within a group (linked buttons, a boxed list,
// tabs) every corner is the inner radius and only the group's ends are
// outer; a lone element is outer all round.
//   {r:T[:side]}  CSS's four radii; T is I (inner) or O (outer), optionally
//                 scaled (O1.4); a side (top, bottom, left, right) makes only
//                 that side T and the rest inner.
//   {c:T}         one radius.
//   {q:T[:side][:MAX]}  Qt's four corner properties, each at most MAX (Qt
//                 draws radii past half a widget's height wrongly; GTK
//                 scales them down itself).
std::string shaped(std::string text) {
  const Config& config_ = config();
  const float inner = std::clamp(config_.app_corner_inner, 0.0F, 24.0F);
  const float outer = std::clamp(config_.app_corner_outer, 0.0F, 48.0F);
  const auto px = [](float v) { return std::format("{}px", std::lround(v)); };
  for (std::size_t at = text.find('{'); at != std::string::npos; at = text.find('{', at + 1)) {
    const std::size_t close = text.find('}', at);
    if (close == std::string::npos || close - at < 4 || text[at + 2] != ':') continue;
    const char kind = text[at + 1];
    if (kind != 'r' && kind != 'c' && kind != 'q') continue;
    std::vector<std::string> parts;
    for (std::size_t from = at + 3;;) {
      const std::size_t colon = text.find(':', from);
      if (colon == std::string::npos || colon > close) {
        parts.push_back(text.substr(from, close - from));
        break;
      }
      parts.push_back(text.substr(from, colon - from));
      from = colon + 1;
    }
    if (parts[0].empty() || (parts[0][0] != 'I' && parts[0][0] != 'O')) continue;
    float factor = 1;
    if (parts[0].size() > 1) {
      try {
        factor = std::stof(parts[0].substr(1));
      } catch (const std::exception&) {
        continue;
      }
    }
    const float tier = (parts[0][0] == 'I' ? inner : outer) * factor;
    std::array<float, 4> r{tier, tier, tier, tier};  // top-left, top-right, bottom-right, bottom-left
    std::optional<float> most;
    for (std::size_t i = 1; i < parts.size(); ++i) {
      const std::string& option = parts[i];
      if (option == "top") r = {tier, tier, inner, inner};
      else if (option == "bottom") r = {inner, inner, tier, tier};
      else if (option == "left") r = {tier, inner, inner, tier};
      else if (option == "right") r = {inner, tier, tier, inner};
      else
        try {
          most = std::stof(option);
        } catch (const std::exception&) {
        }
    }
    if (most)
      for (float& v : r) v = std::min(v, *most);
    std::string value;
    if (kind == 'c') value = px(r[0]);
    else if (kind == 'r') value = px(r[0]) + " " + px(r[1]) + " " + px(r[2]) + " " + px(r[3]);
    else
      value = std::format("border-top-left-radius: {}; border-top-right-radius: {}; border-bottom-right-radius: {}; "
                          "border-bottom-left-radius: {};",
                          px(r[0]), px(r[1]), px(r[2]), px(r[3]));
    text.replace(at, close + 1 - at, value);
  }
  return text;
}

std::string gtk_css(const Colours& c) {
  return "/* Written by blxshell from its colours (Settings → Theme → GTK apps); changes are overwritten. */\n\n" +
         gtk_colours(c) + shaped(std::string(shapes_common) + shapes_gtk4);
}

// The whole GTK 3 theme: GTK's own Adwaita underneath, then the shell's.
std::string gtk3_theme(const Colours& c) {
  return std::format("/* blxshell's GTK 3 theme, written from its colours (Settings → Theme → GTK apps); changes are "
                     "overwritten. */\n\n@import url(\"resource:///org/gtk/libgtk/theme/Adwaita/gtk-contained{}.css\");\n\n",
                     dark() ? "-dark" : "") +
         gtk_colours(c) + widgets_gtk3 + shaped(std::string(shapes_common) + shapes_gtk3);
}

constexpr const char* index_theme = R"([Desktop Entry]
Type=X-GNOME-Metatheme
Name=blxshell
Comment=Written by blxshell from its colours
Encoding=UTF-8

[X-GNOME-Metatheme]
GtkTheme=blxshell
)";

constexpr std::string_view import_begin = "/* blxshell: begin. Managed by blxshell (Settings → Theme → GTK apps). */";
constexpr std::string_view import_end = "/* blxshell: end */";

std::string with_import(std::string text, bool present) {
  if (const auto begin = text.find(import_begin); begin != std::string::npos) {
    const auto end = text.find(import_end, begin);
    if (end != std::string::npos) {
      auto stop = end + import_end.size();
      if (stop < text.size() && text[stop] == '\n') ++stop;
      std::size_t start = begin;
      if (start > 0 && text[start - 1] == '\n' && (start < 2 || text[start - 2] == '\n')) --start;
      text.erase(start, stop - start);
    }
  }
  if (present) {
    if (!text.empty() && text.back() != '\n') text += '\n';
    if (!text.empty()) text += '\n';
    text += std::string(import_begin) + "\n@import url(\"blxshell.css\");\n" + std::string(import_end) + '\n';
  }
  return text;
}

std::string gsettings_get(const std::string& key) {
  std::string command = "gsettings get org.gnome.desktop.interface " + key + " 2>/dev/null";
  std::string out;
  if (FILE* pipe = ::popen(command.c_str(), "r")) {
    char buffer[256];
    while (std::fgets(buffer, sizeof buffer, pipe) != nullptr) out += buffer;
    ::pclose(pipe);
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
  if (out.size() >= 2 && out.front() == '\'' && out.back() == '\'') out = out.substr(1, out.size() - 2);
  return out;
}

void gsettings_apply(const std::string& theme, const std::string& scheme) {
  if (!on_path("gsettings")) return;
  const std::string set = "gsettings set org.gnome.desktop.interface ";
  // Running apps ignore a setting re-set to its current value, so each one is
  // moved away first: GTK3 reloads gtk.css on a real theme change, GTK4 and
  // libadwaita restyle on a colour-scheme change.
  std::string script;
  if (!scheme.empty())
    script += set + "color-scheme '" + std::string(scheme == "default" ? "prefer-dark" : "default") +
              "'; sleep 0.1; " + set + "color-scheme '" + scheme + "'; ";
  if (!theme.empty())
    script += set + "gtk-theme '" + std::string(theme == "Adwaita" ? "Adwaita-dark" : "Adwaita") +
              "'; sleep 0.1; " + set + "gtk-theme '" + theme + "'";
  if (!script.empty()) vw::spawn({"sh", "-c", script});
}

void apply_gtk(const Colours& c, json& state) {
  json& gtk = state["gtk"];
  if (!gtk.is_object()) gtk = json::object();
  const bool first = !gtk.value("applied", false);
  if (first) {
    gtk["theme"] = gsettings_get("gtk-theme");
    gtk["scheme"] = gsettings_get("color-scheme");
    gtk["applied"] = true;
  }
  bool changed = first;
  // GTK 3: a theme of its own.
  changed |= put(gtk_theme_dir() / "index.theme", index_theme);
  changed |= put(gtk_theme_dir() / "gtk-3.0/gtk.css", gtk3_theme(c));
  // Before the theme, GTK 3 was styled through its user stylesheet.
  const fs::path gtk3_main = config_home() / "gtk-3.0/gtk.css";
  if (const auto text = slurp(gtk3_main); text && text->find(import_begin) != std::string::npos) {
    const std::string without = with_import(*text, false);
    if (without.find_first_not_of(" \n\t") == std::string::npos) remove_file(gtk3_main);
    else put(gtk3_main, without);
  }
  remove_file(config_home() / "gtk-3.0/blxshell.css");
  // GTK 4 and libadwaita take no theme by name: their user stylesheet.
  const fs::path folder = config_home() / "gtk-4.0";
  changed |= put(folder / "blxshell.css", gtk_css(c));
  const fs::path main = folder / "gtk.css";
  changed |= put(main, with_import(slurp(main).value_or(""), true));
  const std::string scheme = dark() ? "prefer-dark" : "prefer-light";
  const bool settings_differ = gsettings_get("gtk-theme") != theme_name || gsettings_get("color-scheme") != scheme;
  if (changed || settings_differ) gsettings_apply(theme_name, scheme);
}

void undo_gtk(json& state) {
  json& gtk = state["gtk"];
  if (!gtk.is_object() || !gtk.value("applied", false)) return;
  for (const char* version : {"gtk-3.0", "gtk-4.0"}) {
    const fs::path folder = config_home() / version;
    const fs::path main = folder / "gtk.css";
    if (const auto text = slurp(main)) {
      const std::string without = with_import(*text, false);
      if (without.find_first_not_of(" \n\t") == std::string::npos) remove_file(main);
      else put(main, without);
    }
    remove_file(folder / "blxshell.css");
  }
  std::error_code error;
  if (!fs::is_symlink(gtk_theme_dir(), error)) fs::remove_all(gtk_theme_dir(), error);
  gsettings_apply(gtk.value("theme", std::string()), gtk.value("scheme", std::string()));
  gtk = json::object();
}

// QPalette's roles in order: WindowText, Button, Light, Midlight, Dark, Mid,
std::string qt_palette_line(const Colours& c, bool disabled, int count) {
  const auto argb = [](vw::Color colour, float alpha = 1) {
    return std::format("#{:02x}{:02x}{:02x}{:02x}", byte(alpha), byte(colour[0]), byte(colour[1]), byte(colour[2]));
  };
  const vw::Color text = disabled ? c.text_muted : c.text;
  const float fade = disabled ? 0.6F : 1;
  const std::vector<std::string> roles{
      argb(text),                                // WindowText
      argb(c.surface_container_high),            // Button
      argb(c.surface_container_highest),         // Light
      argb(c.surface_container_high),            // Midlight
      argb(mix(c.surface, {0, 0, 0, 1}, 0.35F)), // Dark
      argb(c.surface_container),                 // Mid
      argb(text),                                // Text
      argb(c.error),                             // BrightText
      argb(text),                                // ButtonText
      argb(c.surface_container_low),             // Base
      argb(c.surface),                           // Window
      argb({0, 0, 0, 1}, 0.4F),                  // Shadow
      argb(c.primary, fade),                     // Highlight
      argb(c.primary_text),                      // HighlightedText
      argb(c.primary),                           // Link
      argb(c.tertiary),                          // LinkVisited
      argb(c.surface_container),                 // AlternateBase
      argb(c.surface),                           // NoRole
      argb(c.text),                              // ToolTipBase: inverse surface
      argb(c.surface),                           // ToolTipText
      argb(c.text_muted),                        // PlaceholderText
      argb(c.primary, fade),                     // Accent
  };
  std::string line;
  for (int index = 0; index < count && index < static_cast<int>(roles.size()); ++index)
    line += (index ? ", " : "") + roles[static_cast<std::size_t>(index)];
  return line;
}

// A stroked polyline (points on a 24-unit grid, round caps and joins) as a
// 32 px PNG: Qt reads PNG without plugins, unlike SVG.
void write_mark(const fs::path& path, std::vector<std::array<float, 2>> points, vw::Color colour) {
  constexpr int size = 32;
  constexpr float scale = size / 24.0F;
  constexpr float half_width = 1.6F * scale;
  for (auto& p : points) p = {p[0] * scale, p[1] * scale};
  auto pixels = std::make_shared<std::vector<std::uint32_t>>(static_cast<std::size_t>(size * size));
  const auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255)); };
  for (int y = 0; y < size; ++y)
    for (int x = 0; x < size; ++x) {
      const float px = static_cast<float>(x) + 0.5F;
      const float py = static_cast<float>(y) + 0.5F;
      float nearest = 1e9F;
      for (std::size_t i = 0; i + 1 < points.size(); ++i) {
        const auto& a = points[i];
        const auto& b = points[i + 1];
        const float dx = b[0] - a[0], dy = b[1] - a[1];
        const float t = std::clamp(((px - a[0]) * dx + (py - a[1]) * dy) / (dx * dx + dy * dy), 0.0F, 1.0F);
        nearest = std::min(nearest, std::hypot(px - (a[0] + t * dx), py - (a[1] + t * dy)));
      }
      const float coverage = std::clamp(half_width - nearest + 0.5F, 0.0F, 1.0F);
      (*pixels)[static_cast<std::size_t>(y * size + x)] =
          byte(colour[0]) | byte(colour[1]) << 8 | byte(colour[2]) << 16 | byte(coverage) << 24;
    }
  std::error_code error;
  fs::create_directories(path.parent_path(), error);
  vw::save_png({size, size, pixels, {}}, path);
}

std::string qt_stylesheet(const Colours& c) {
  // {q:...} are corners (see shaped()): lone widgets outer, items inside
  // menus and lists inner, tabs a group; MAX keeps them within half the
  // widget's height. Popups are made translucent by the platform theme so
  // their corners show.
  std::string qss = R"(/* Written by blxshell from its colours (Settings → Theme → Qt apps); changes are overwritten. */

* { outline: none; }

QPushButton {
  {q:O:18} padding: 8px 20px; min-height: 20px;
  background-color: @secondary_container; color: @text; border: none;
}
QPushButton:hover { background-color: @secondary_container_hover; }
QPushButton:pressed { background-color: @secondary_container_pressed; }
QPushButton:default { background-color: @primary; color: @on_primary; }
QPushButton:default:hover { background-color: @primary_hover; }
QPushButton:disabled { background-color: @disabled_container; color: @disabled_text; }
QPushButton:flat { background-color: transparent; color: @primary; }
QPushButton:flat:hover { background-color: @hover; }
QPushButton::menu-indicator { subcontrol-position: right center; right: 10px; }

QToolButton { {q:O:14} padding: 6px; border: none; background: transparent; color: @text; }
QToolButton:hover { background-color: @hover; }
QToolButton:pressed { background-color: @pressed; }
QToolButton:checked { background-color: @secondary_container; }
QToolButton[popupMode="1"] { padding-right: 18px; }
QToolButton::menu-button { border: none; width: 16px; }

QLineEdit, QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit, QKeySequenceEdit {
  {q:O:16} border: 2px solid transparent;
  background-color: @field; color: @text; padding: 5px 10px; min-height: 22px;
  selection-background-color: @primary; selection-color: @on_primary;
}
QLineEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover { background-color: @field_hover; }
QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QDateEdit:focus, QTimeEdit:focus, QDateTimeEdit:focus {
  border: 2px solid @primary;
}
QLineEdit:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled { color: @disabled_text; }
QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { padding-left: 12px; padding-right: 30px; }
QAbstractSpinBox::up-button, QAbstractSpinBox::down-button {
  subcontrol-origin: border; width: 26px; border: none; background: transparent;
}
QAbstractSpinBox::up-button { subcontrol-position: top right; margin: 3px 4px 0 0; }
QAbstractSpinBox::down-button { subcontrol-position: bottom right; margin: 0 4px 3px 0; }
QAbstractSpinBox::up-button:hover, QAbstractSpinBox::down-button:hover { background-color: @hover; border-radius: 6px; }
QAbstractSpinBox::up-arrow { image: url(@up_image); width: 10px; height: 10px; }
QAbstractSpinBox::down-arrow { image: url(@down_image); width: 10px; height: 10px; }
QTextEdit, QPlainTextEdit {
  {q:O} border: 2px solid transparent; background-color: @field; color: @text; padding: 4px;
  selection-background-color: @primary; selection-color: @on_primary;
}
QTextEdit:focus, QPlainTextEdit:focus { border: 2px solid @primary; }

QComboBox {
  {q:O:17} border: none; padding: 6px 16px; min-height: 22px;
  background-color: @secondary_container; color: @text;
}
QComboBox:hover { background-color: @secondary_container_hover; }
QComboBox:editable { background-color: @field; }
QComboBox::drop-down { border: none; width: 32px; subcontrol-position: center right; }
QComboBox::down-arrow { image: url(@down_image); width: 12px; height: 12px; }
QComboBox QAbstractItemView {
  {q:O} background-color: @container; padding: 6px; border: none; outline: none;
  selection-background-color: @secondary_container; selection-color: @text;
}
QComboBox QAbstractItemView::item { {q:I} min-height: 32px; padding: 0 12px; }
QComboBox QAbstractItemView::item:hover { background-color: @hover; }
QComboBox QAbstractItemView::item:selected { background-color: @secondary_container; color: @text; }

QMenu { {q:O} background-color: @container; border: none; padding: 8px 6px; }
QMenu::item { {q:I} padding: 9px 28px 9px 14px; background: transparent; }
QMenu::item:selected { background-color: @secondary_container; color: @text; }
QMenu::item:disabled { color: @disabled_text; }
QMenu::separator { height: 1px; background: @outline_variant; margin: 6px 12px; }
QMenu::icon { padding-left: 10px; }
QMenuBar { background: transparent; border: none; }
QMenuBar::item { {q:O:14} padding: 6px 12px; background: transparent; }
QMenuBar::item:selected { background-color: @hover; }

QToolTip { {q:I} background-color: @text; color: @surface; border: none; padding: 6px 10px; }

QCheckBox, QRadioButton { spacing: 10px; color: @text; }
QCheckBox::indicator, QTreeView::indicator, QListView::indicator, QTableView::indicator {
  {q:I:6} width: 16px; height: 16px; border: 2px solid @outline; background: transparent;
}
QCheckBox::indicator:hover { border-color: @text; }
QCheckBox::indicator:checked, QTreeView::indicator:checked, QListView::indicator:checked, QTableView::indicator:checked {
  border-color: @primary; background-color: @primary; image: url(@check_image);
}
QCheckBox::indicator:indeterminate { border-color: @primary; background-color: @primary; image: url(@dash_image); }
QCheckBox::indicator:disabled { border-color: @disabled_text; }
QRadioButton::indicator { width: 16px; height: 16px; border: 2px solid @outline; border-radius: 10px; background: transparent; }
QRadioButton::indicator:hover { border-color: @text; }
QRadioButton::indicator:checked {
  border-color: @primary;
  background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 @primary, stop:0.5 @primary, stop:0.56 transparent, stop:1 transparent);
}

QScrollBar:vertical { background: transparent; width: 12px; margin: 2px; }
QScrollBar:horizontal { background: transparent; height: 12px; margin: 2px; }
QScrollBar::handle { background: @outline_variant; border-radius: 4px; min-height: 36px; min-width: 36px; margin: 2px; }
QScrollBar::handle:hover { background: @outline; }
QScrollBar::handle:pressed { background: @primary; }
QScrollBar::add-line, QScrollBar::sub-line, QScrollBar::add-page, QScrollBar::sub-page { background: none; border: none; width: 0; height: 0; }

QProgressBar { border: none; border-radius: 4px; background-color: @field; max-height: 8px; text-align: center; color: transparent; }
QProgressBar::chunk { border-radius: 4px; background-color: @primary; }

QSlider::groove:horizontal { height: 6px; border-radius: 3px; background: @field; }
QSlider::sub-page:horizontal { border-radius: 3px; background: @primary; }
QSlider::handle:horizontal { width: 18px; height: 18px; margin: -6px 0; border-radius: 9px; background: @primary; }
QSlider::groove:vertical { width: 6px; border-radius: 3px; background: @field; }
QSlider::add-page:vertical { border-radius: 3px; background: @primary; }
QSlider::handle:vertical { width: 18px; height: 18px; margin: 0 -6px; border-radius: 9px; background: @primary; }

QTabWidget::pane { {q:O} border: none; background-color: @container_low; top: -1px; }
QTabBar::tab { {q:I} padding: 8px 18px; border: none; background: @field; color: @text_muted; margin: 2px 1px; }
QTabBar::tab:first { {q:O:16:left} }
QTabBar::tab:last { {q:O:16:right} }
QTabBar::tab:only-one { {q:O:16} }
QTabBar::tab:hover { background: @field_hover; color: @text; }
QTabBar::tab:selected { background: @secondary_container; color: @text; }

QGroupBox { {q:O} border: none; background-color: @container; margin-top: 22px; padding: 14px 12px 12px 12px; }
QGroupBox::title { subcontrol-origin: margin; left: 14px; padding: 0 4px; color: @text_muted; }
QFrame[frameShape="1"], QFrame[frameShape="2"] { {q:O} border: 1px solid @outline_variant; }
QAbstractScrollArea { border: none; }

QHeaderView { background: transparent; border: none; }
QHeaderView::section { background-color: transparent; color: @text_muted; border: none; padding: 6px 10px; }
QTreeView, QListView, QTableView, QColumnView {
  {q:O} border: none; background-color: @surface; alternate-background-color: @container_low;
  selection-background-color: @secondary_container; selection-color: @text;
}
QTreeView::item, QListView::item { {q:I} padding: 4px 6px; }
QTreeView::item:hover, QListView::item:hover { background-color: @hover; }
QTreeView::item:selected, QListView::item:selected { background-color: @secondary_container; color: @text; }
QTableView { gridline-color: @outline_variant; }

QStatusBar { background: transparent; color: @text_muted; }
QStatusBar::item { border: none; }
QToolBar { background: transparent; border: none; spacing: 4px; padding: 4px; }
QSplitter::handle { background: transparent; }
QDockWidget::title { padding: 6px; background: transparent; }
)";
  qss = shaped(qss);
  const std::vector<std::pair<std::string, std::string>> tokens{
      {"@secondary_container_pressed", hex(mix(c.secondary_container, c.text, 0.16F))},
      {"@secondary_container_hover", hex(mix(c.secondary_container, c.text, 0.08F))},
      {"@secondary_container", hex(c.secondary_container)},
      {"@primary_hover", hex(mix(c.primary, c.primary_text, 0.08F))},
      {"@field_hover", hex(mix(c.surface_container_highest, c.text, 0.05F))},
      {"@pressed", rgba(c.text, 0.14F)},
      {"@check_image", (qt_dir() / "check.png").string()},
      {"@dash_image", (qt_dir() / "dash.png").string()},
      {"@down_image", (qt_dir() / "down.png").string()},
      {"@up_image", (qt_dir() / "up.png").string()},
      {"@disabled_container", rgba(c.text, 0.12F)},
      {"@disabled_text", rgba(c.text, 0.38F)},
      {"@outline_variant", hex(c.outline_variant)},
      {"@container_low", hex(c.surface_container_low)},
      {"@on_primary", hex(c.primary_text)},
      {"@text_muted", hex(c.text_muted)},
      {"@container", hex(c.surface_container)},
      {"@primary", hex(c.primary)},
      {"@surface", hex(c.surface)},
      {"@outline", hex(c.outline)},
      {"@field", hex(c.surface_container_highest)},
      {"@hover", rgba(c.text, 0.08F)},
      {"@text", hex(c.text)},
  };
  for (const auto& [token, value] : tokens) {
    for (std::size_t at = qss.find(token); at != std::string::npos; at = qss.find(token, at + value.size()))
      qss.replace(at, token.size(), value);
  }
  return qss;
}

std::string ini_with(const std::string& text, const std::string& section,
                     const std::vector<std::pair<std::string, std::optional<std::string>>>& keys) {
  std::vector<std::string> lines;
  std::stringstream stream(text);
  for (std::string line; std::getline(stream, line);) lines.push_back(line);
  auto start = std::ranges::find(lines, "[" + section + "]");
  if (start == lines.end()) {
    if (!lines.empty() && !lines.back().empty()) lines.emplace_back();
    lines.push_back("[" + section + "]");
    start = lines.end() - 1;
  }
  auto end = std::find_if(start + 1, lines.end(), [](const std::string& line) { return line.starts_with('['); });
  for (const auto& [key, value] : keys) {
    const auto found = std::find_if(start + 1, end, [&](const std::string& line) { return line.starts_with(key + "="); });
    if (found != end) {
      if (value) *found = key + "=" + *value;
      else {
        lines.erase(found);
        --end;
      }
    } else if (value) {
      auto at = end;
      while (at > start + 1 && (at - 1)->empty()) --at;
      lines.insert(at, key + "=" + *value);
    }
    start = std::ranges::find(lines, "[" + section + "]");
    end = std::find_if(start + 1, lines.end(), [](const std::string& line) { return line.starts_with('['); });
  }
  std::string result;
  for (const std::string& line : lines) result += line + '\n';
  return result;
}

std::string kde_colours(const std::string& text, const Colours& c) {
  const auto rgb = [](vw::Color colour) {
    return std::format("{},{},{}", byte(colour[0]), byte(colour[1]), byte(colour[2]));
  };
  const auto set = [&](const std::string& current, const std::string& section, vw::Color background,
                       vw::Color alternate, vw::Color foreground) {
    return ini_with(current, section,
                    {{"BackgroundNormal", rgb(background)},
                     {"BackgroundAlternate", rgb(alternate)},
                     {"ForegroundNormal", rgb(foreground)},
                     {"ForegroundInactive", rgb(c.text_muted)},
                     {"ForegroundActive", rgb(c.primary)},
                     {"ForegroundLink", rgb(c.primary)},
                     {"ForegroundVisited", rgb(c.tertiary)},
                     {"ForegroundNegative", rgb(c.error)},
                     {"ForegroundNeutral", rgb(mix(c.primary, c.error, 0.5F))},
                     {"ForegroundPositive", rgb(c.tertiary)},
                     {"DecorationFocus", rgb(c.primary)},
                     {"DecorationHover", rgb(c.primary)}});
  };
  std::string result = text;
  result = set(result, "Colors:Window", c.surface, c.surface_container_low, c.text);
  result = set(result, "Colors:View", c.surface, c.surface_container_low, c.text);
  result = set(result, "Colors:Button", c.surface_container_high, c.surface_container, c.text);
  result = set(result, "Colors:Selection", c.primary, c.primary, c.primary_text);
  result = set(result, "Colors:Tooltip", c.text, c.text, c.surface);
  result = set(result, "Colors:Complementary", c.surface_container, c.surface_container_low, c.text);
  result = set(result, "Colors:Header", c.surface, c.surface, c.text);
  result = ini_with(result, "General", {{"ColorScheme", std::string("blxshell")}});
  return result;
}

// Where blxshell's Qt platform theme is: the build tree's while developing,
// else the installed one.
std::optional<fs::path> qt_plugin_dir() {
  std::error_code error;
  for (const fs::path dir : {fs::path(BLXSHELL_BUILD_QT_PLUGIN_DIR), fs::path(BLXSHELL_QT_PLUGIN_DIR)})
    if (fs::exists(dir / "platformthemes/libblxshell-qt.so", error)) return dir;
  return std::nullopt;
}

// The platform themes blxshell takes over; any other the user chose stays.
bool ours_to_set(const char* current) {
  const std::string_view name = current != nullptr ? current : "";
  return name.empty() || name == "qt5ct" || name == "qt6ct" || name == theme_name;
}

void publish(const std::vector<std::string>& assignments) {
  if (!on_path("dbus-update-activation-environment")) return;
  std::vector<std::string> command{"dbus-update-activation-environment", "--systemd"};
  command.insert(command.end(), assignments.begin(), assignments.end());
  vw::spawn(command);
}

// Apps started from here on, by the shell or through D-Bus and systemd.
void qt_environment(bool on) {
  const char* current = std::getenv("QT_QPA_PLATFORMTHEME");
  if (!on) {
    if (current != nullptr && current == std::string_view(theme_name)) {
      ::unsetenv("QT_QPA_PLATFORMTHEME");
      publish({"QT_QPA_PLATFORMTHEME="});
    }
    return;
  }
  const auto plugins = qt_plugin_dir();
  if (!plugins || !ours_to_set(current)) return;
  const char* path = std::getenv("QT_PLUGIN_PATH");
  std::string search = path != nullptr ? path : "";
  if ((":" + search + ":").find(":" + plugins->string() + ":") == std::string::npos)
    search = plugins->string() + (search.empty() ? "" : ":" + search);
  const bool same = current != nullptr && current == std::string_view(theme_name) && path != nullptr && search == path;
  ::setenv("QT_QPA_PLATFORMTHEME", theme_name, 1);
  ::setenv("QT_PLUGIN_PATH", search.c_str(), 1);
  if (!same) publish({std::string("QT_QPA_PLATFORMTHEME=") + theme_name, "QT_PLUGIN_PATH=" + search});
}

std::string qt_theme_conf(const Colours& c) {
  const Config& settings = config();
  return std::format(
      "; Written by blxshell from its colours (Settings → Theme → Qt apps); changes are overwritten.\n"
      "[Theme]\nactive_colors={0}\ndisabled_colors={1}\ninactive_colors={0}\n"
      "font=\"{2},10\"\nfixed_font=\"monospace,10\"\nicon_theme={3}\nstyle=Fusion\ndark={4}\n",
      qt_palette_line(c, false, 22), qt_palette_line(c, true, 22), settings.font_utility, gsettings_get("icon-theme"),
      dark() ? "true" : "false");
}

void apply_qt(const Colours& c, json& state) {
  json& qt = state["qt"];
  if (!qt.is_object()) qt = json::object();
  json& files = qt["files"];
  if (!files.is_object()) files = json::object();
  qt["applied"] = true;
  put(qt_dir() / "theme.conf", qt_theme_conf(c));
  // The marks the stylesheet points at, before the stylesheet.
  write_mark(qt_dir() / "check.png", {{5, 12.5F}, {9.5F, 17}, {19, 7.5F}}, c.primary_text);
  write_mark(qt_dir() / "dash.png", {{6, 12}, {18, 12}}, c.primary_text);
  write_mark(qt_dir() / "down.png", {{6.5F, 9.5F}, {12, 15}, {17.5F, 9.5F}}, c.text_muted);
  write_mark(qt_dir() / "up.png", {{6.5F, 14.5F}, {12, 9}, {17.5F, 14.5F}}, c.text_muted);
  put(qt_dir() / "style.qss", qt_stylesheet(c));
  // Before its own theme, blxshell went through qt5ct and qt6ct: give them back.
  for (const char* name : {"qt6ct", "qt5ct"}) {
    restore_one(files, (config_home() / name / (std::string(name) + ".conf")).string());
    remove_file(config_home() / name / "colors/blxshell.conf");
    remove_file(config_home() / name / "qss/blxshell.qss");
  }
  // KDE apps read their colours from here, whatever the platform theme.
  const fs::path kdeglobals = config_home() / "kdeglobals";
  back_up(files, kdeglobals);
  put(kdeglobals, kde_colours(slurp(kdeglobals).value_or(""), c));
  qt_environment(true);
}

void undo_qt(json& state) {
  json& qt = state["qt"];
  if (!qt.is_object() || !qt.value("applied", false)) return;
  if (qt.contains("files") && qt["files"].is_object()) restore(qt["files"]);
  remove_file(qt_dir() / "theme.conf");
  remove_file(qt_dir() / "style.qss");
  for (const char* mark : {"check.png", "dash.png", "down.png", "up.png"}) remove_file(qt_dir() / mark);
  qt_environment(false);
  qt = json::object();
}

}  // namespace

void apply() {
  const Config& c = config();
  json state = load_state();
  const std::string before = state.dump();
  try {
    if (c.theme_gtk_apps) apply_gtk(colours(), state);
    else undo_gtk(state);
    if (c.theme_qt_apps) apply_qt(colours(), state);
    else undo_qt(state);
  } catch (const std::exception&) {
  }
  if (state.dump() != before) save_state(state);
}

}  // namespace blx::apptheme
