#pragma once
#include <vw/image.hpp>
#include "video.hpp"
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace blx {
class LauncherPreviews {
 public:
  static constexpr float width = 384;
  static constexpr float height = 240;
  using Wake = void (*)();
  struct Item { std::filesystem::path source, preview; };
  explicit LauncherPreviews(Wake wake) : wake_(wake) {}

  std::string get(const std::string& path, std::vector<Item>& requested) {
    namespace fs = std::filesystem;
    std::error_code error;
    if (directory_.empty()) return path;
    const auto modified = fs::last_write_time(path, error);
    if (error) return path;
    const auto bytes = fs::file_size(path, error);
    if (error) return path;
    const auto key = hash(path);
    const auto stamp = hash(std::to_string(modified.time_since_epoch().count()) + ':' + std::to_string(bytes));
    const auto target = directory_ / (key + "-" + stamp + ".png");
    if (fs::is_regular_file(target, error)) return target.string();
    {
      std::lock_guard lock(mutex_);
      if (failed_.contains(target.string())) return path;
    }
    requested.push_back({path, target});
    return {};
  }

  void visible(std::vector<Item> items) {
    std::unique_lock lock(mutex_);
    queue_.clear();
    std::unordered_set<std::string> seen;
    // The launcher paints nearest cards last. Decode them first.
    for (auto item = items.rbegin(); item != items.rend(); ++item)
      if (item->preview != pending_ && seen.emplace(item->preview.string()).second)
        queue_.push_back(std::move(*item));
    if (queue_.empty()) return;
    if (!worker_.joinable()) worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
    ready_.notify_one();
  }

 private:
  static std::filesystem::path directory() {
    namespace fs = std::filesystem;
    if (const char* cache = std::getenv("XDG_CACHE_HOME"); cache && fs::path(cache).is_absolute())
      return fs::path(cache) / "blxshell" / "carousel-v1";
    if (const char* home = std::getenv("HOME"); home && *home)
      return fs::path(home) / ".cache" / "blxshell" / "carousel-v1";
    return {};
  }

  static std::string hash(std::string_view value) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : value) hash = (hash ^ c) * 1099511628211ULL;
    return std::to_string(hash);
  }

  static bool make(const Item& item) {
    namespace fs = std::filesystem;
    std::error_code error;
    if (fs::is_regular_file(item.preview, error)) return true;
    vw::Scene scratch;
    // A video previews as its first frame.
    const std::string source = video::still(item.source.string());
    if (source.empty()) return false;
    if (!vw::add_image(scratch, source, width, height, {}, vw::ImageFit::cover, vw::ImageLoad{.play = false}))
      return false;
    const auto& raster = scratch.rasters.back();
    if (!vw::save_png({raster.width, raster.height, raster.rgba, raster.rgba16}, item.preview)) return false;
    // One saved revision per source: don't grow the cache on edits.
    const std::string filename = item.preview.filename().string();
    const auto prefix = filename.substr(0, filename.find('-') + 1);
    fs::directory_iterator entries(item.preview.parent_path(), error), end;
    while (!error && entries != end) {
      const auto other = entries->path();
      if (other != item.preview && other.extension() == ".png" && other.filename().string().starts_with(prefix)) {
        std::error_code ignored;
        fs::remove(other, ignored);
      }
      entries.increment(error);
    }
    return true;
  }

  void run(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested() && ready_.wait(lock, stop, [this] { return !queue_.empty(); })) {
      if (stop.stop_requested()) break;
      Item item = std::move(queue_.front());
      queue_.pop_front();
      pending_ = item.preview;
      lock.unlock();
      bool ok = false;
      try { ok = make(item); } catch (const std::exception&) {}
      lock.lock();
      pending_.clear();
      if (!ok) {
        if (failed_.size() >= 32) failed_.erase(failed_.begin());
        failed_.insert(item.preview.string());
      }
      lock.unlock();
      if (wake_) wake_();
      lock.lock();
    }
  }

  std::filesystem::path directory_ = directory();
  Wake wake_;
  std::mutex mutex_;
  std::condition_variable_any ready_;
  std::deque<Item> queue_;
  std::filesystem::path pending_;
  std::unordered_set<std::string> failed_;
  std::jthread worker_;
};
}  // namespace blx
