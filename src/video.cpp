#include "video.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}
#include <zstd.h>

#include <vw/animation.hpp>
#include <vw/image.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>

namespace blx::video {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

std::string lower(std::string text) {
  for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

std::string hash(std::string_view value) {
  std::uint64_t h = 14695981039346656037ULL;
  for (const unsigned char c : value) h = (h ^ c) * 1099511628211ULL;
  return std::format("{:016x}", h);
}

fs::path cache_directory() {
  if (const char* cache = std::getenv("XDG_CACHE_HOME"); cache != nullptr && fs::path(cache).is_absolute())
    return fs::path(cache) / "blxshell" / "video-v1";
  if (const char* home = std::getenv("HOME"); home != nullptr && *home != 0)
    return fs::path(home) / ".cache" / "blxshell" / "video-v1";
  return {};
}

// The source's identity: path, size and modification time.
std::string source_key(const std::string& path) {
  std::error_code error;
  const auto modified = fs::last_write_time(path, error);
  if (error) return {};
  const auto bytes = fs::file_size(path, error);
  if (error) return {};
  return hash(path) + "-" + hash(std::format("{}:{}", modified.time_since_epoch().count(), bytes));
}

// Drops older revisions of the same source: files starting "<path hash>-"
// other than `keep`.
void prune(const fs::path& keep) {
  const std::string name = keep.filename().string();
  const std::string prefix = name.substr(0, name.find('-') + 1);
  std::error_code error;
  for (fs::directory_iterator it(keep.parent_path(), error), end; !error && it != end; it.increment(error)) {
    const fs::path other = it->path();
    const std::string other_name = other.filename().string();
    if (other == keep || !other_name.starts_with(prefix)) continue;
    // Keep the poster beside its frames and vice versa.
    if (other_name.substr(0, other_name.find('.')) == name.substr(0, name.find('.'))) continue;
    std::error_code ignored;
    fs::remove(other, ignored);
  }
}

// One opened video stream, frames converted to RGBA at a chosen size.
class Decoder {
 public:
  explicit Decoder(const std::string& path) {
    if (avformat_open_input(&format_, path.c_str(), nullptr, nullptr) < 0) return;
    if (avformat_find_stream_info(format_, nullptr) < 0) return;
    const AVCodec* codec = nullptr;
    stream_ = av_find_best_stream(format_, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (stream_ < 0 || codec == nullptr) return;
    codec_ = avcodec_alloc_context3(codec);
    if (codec_ == nullptr) return;
    if (avcodec_parameters_to_context(codec_, format_->streams[stream_]->codecpar) < 0) return;
    codec_->thread_count = 0;  // as many as ffmpeg likes
    if (avcodec_open2(codec_, codec, nullptr) < 0) return;
    packet_ = av_packet_alloc();
    frame_ = av_frame_alloc();
    const AVStream* stream = format_->streams[stream_];
    time_base_ = av_q2d(stream->time_base);
    const AVRational rate = stream->avg_frame_rate.num > 0 ? stream->avg_frame_rate : stream->r_frame_rate;
    frame_duration_ = rate.num > 0 && rate.den > 0 ? av_q2d(av_inv_q(rate)) : 1.0 / 30;
    ok_ = packet_ != nullptr && frame_ != nullptr;
  }

  ~Decoder() {
    sws_freeContext(scaler_);
    av_frame_free(&frame_);
    av_packet_free(&packet_);
    avcodec_free_context(&codec_);
    avformat_close_input(&format_);
  }

  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;

  bool ok() const { return ok_; }
  int width() const { return codec_ != nullptr ? codec_->width : 0; }
  int height() const { return codec_ != nullptr ? codec_->height : 0; }
  double frame_duration() const { return frame_duration_; }

  // The next frame and its time in seconds from the stream's first frame;
  // false at the end of the stream (or on an error).
  bool next(double& seconds) {
    while (ok_) {
      const int received = avcodec_receive_frame(codec_, frame_);
      if (received == 0) {
        const std::int64_t stamp = frame_->best_effort_timestamp;
        double at = stamp == AV_NOPTS_VALUE ? last_ + frame_duration_ : static_cast<double>(stamp) * time_base_;
        if (!first_) first_ = at;
        at -= *first_;
        // Never backwards: some streams repeat or skip stamps.
        if (at <= last_ && decoded_ > 0) at = last_ + frame_duration_ * 0.5;
        last_ = at;
        ++decoded_;
        seconds = at;
        return true;
      }
      if (received == AVERROR_EOF) return false;
      if (received != AVERROR(EAGAIN)) return false;
      if (draining_) return false;
      const int read = av_read_frame(format_, packet_);
      if (read < 0) {
        draining_ = true;
        avcodec_send_packet(codec_, nullptr);
        continue;
      }
      if (packet_->stream_index == stream_) avcodec_send_packet(codec_, packet_);
      av_packet_unref(packet_);
    }
    return false;
  }

  // Back to the first frame for the next loop.
  bool rewind() {
    if (!ok_) return false;
    if (av_seek_frame(format_, stream_, 0, AVSEEK_FLAG_BACKWARD) < 0 &&
        avformat_seek_file(format_, -1, INT64_MIN, 0, 0, 0) < 0)
      return false;
    avcodec_flush_buffers(codec_);
    draining_ = false;
    last_ = 0;
    decoded_ = 0;
    first_.reset();
    return true;
  }

  // The current frame scaled to cover width x height, centred and cropped:
  // RGBA, red in the low byte, as vw draws it.
  std::vector<std::uint32_t> convert(int width, int height) {
    std::vector<std::uint32_t> out(static_cast<std::size_t>(width) * height, 0xff000000U);
    const int source_width = frame_->width;
    const int source_height = frame_->height;
    if (source_width <= 0 || source_height <= 0) return out;
    const double scale = std::max(static_cast<double>(width) / source_width, static_cast<double>(height) / source_height);
    const int scaled_width = std::max(width, static_cast<int>(std::ceil(source_width * scale)));
    const int scaled_height = std::max(height, static_cast<int>(std::ceil(source_height * scale)));
    scaler_ = sws_getCachedContext(scaler_, source_width, source_height, static_cast<AVPixelFormat>(frame_->format),
                                   scaled_width, scaled_height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (scaler_ == nullptr) return out;
    // Scaled straight into the output when it fits exactly, else via a
    // scratch image and cropped.
    if (scaled_width == width && scaled_height == height) {
      std::array<std::uint8_t*, 4> planes{reinterpret_cast<std::uint8_t*>(out.data()), nullptr, nullptr, nullptr};
      std::array<int, 4> strides{width * 4, 0, 0, 0};
      sws_scale(scaler_, frame_->data, frame_->linesize, 0, source_height, planes.data(), strides.data());
      return out;
    }
    scratch_.resize(static_cast<std::size_t>(scaled_width) * scaled_height);
    std::array<std::uint8_t*, 4> planes{reinterpret_cast<std::uint8_t*>(scratch_.data()), nullptr, nullptr, nullptr};
    std::array<int, 4> strides{scaled_width * 4, 0, 0, 0};
    sws_scale(scaler_, frame_->data, frame_->linesize, 0, source_height, planes.data(), strides.data());
    const int left = (scaled_width - width) / 2;
    const int top = (scaled_height - height) / 2;
    for (int y = 0; y < height; ++y)
      std::memcpy(&out[static_cast<std::size_t>(y) * width],
                  &scratch_[static_cast<std::size_t>(y + top) * scaled_width + left],
                  static_cast<std::size_t>(width) * 4);
    return out;
  }

 private:
  AVFormatContext* format_ = nullptr;
  AVCodecContext* codec_ = nullptr;
  AVPacket* packet_ = nullptr;
  AVFrame* frame_ = nullptr;
  SwsContext* scaler_ = nullptr;
  int stream_ = -1;
  double time_base_ = 0;
  double frame_duration_ = 1.0 / 30;
  std::optional<double> first_;
  double last_ = 0;
  std::size_t decoded_ = 0;
  bool draining_ = false;
  bool ok_ = false;
  std::vector<std::uint32_t> scratch_;
};

// The loop's frames, zstd-compressed, with their times; on disk as
// "BLXVIDEO" w h count duration, then per frame its time, size and bytes.
struct Loop {
  int width = 0;
  int height = 0;
  double duration = 0;
  std::vector<double> times;
  std::vector<std::vector<char>> frames;
  std::size_t bytes = 0;
};

constexpr std::array<char, 8> magic{'B', 'L', 'X', 'V', 'I', 'D', 'E', 'O'};

template <typename T>
void put(std::ofstream& out, const T& value) {
  out.write(reinterpret_cast<const char*>(&value), sizeof value);
}
template <typename T>
bool get(std::ifstream& in, T& value) {
  return static_cast<bool>(in.read(reinterpret_cast<char*>(&value), sizeof value));
}

bool save(const Loop& loop, const fs::path& file) {
  std::error_code error;
  fs::create_directories(file.parent_path(), error);
  const fs::path temporary = file.string() + ".tmp";
  {
    std::ofstream out(temporary, std::ios::binary);
    out.write(magic.data(), magic.size());
    put(out, static_cast<std::uint32_t>(loop.width));
    put(out, static_cast<std::uint32_t>(loop.height));
    put(out, static_cast<std::uint32_t>(loop.frames.size()));
    put(out, loop.duration);
    for (std::size_t i = 0; i < loop.frames.size(); ++i) {
      put(out, loop.times[i]);
      put(out, static_cast<std::uint64_t>(loop.frames[i].size()));
      out.write(loop.frames[i].data(), static_cast<std::streamsize>(loop.frames[i].size()));
    }
    if (!out) {
      fs::remove(temporary, error);
      return false;
    }
  }
  fs::rename(temporary, file, error);
  if (error) return false;
  prune(file);
  return true;
}

std::optional<Loop> load(const fs::path& file, int width, int height, std::size_t budget) {
  std::error_code error;
  if (!fs::is_regular_file(file, error) || fs::file_size(file, error) > budget) return std::nullopt;
  std::ifstream in(file, std::ios::binary);
  std::array<char, 8> head{};
  if (!in.read(head.data(), head.size()) || head != magic) return std::nullopt;
  std::uint32_t w = 0;
  std::uint32_t h = 0;
  std::uint32_t count = 0;
  Loop loop;
  if (!get(in, w) || !get(in, h) || !get(in, count) || !get(in, loop.duration)) return std::nullopt;
  if (static_cast<int>(w) != width || static_cast<int>(h) != height || count == 0) return std::nullopt;
  loop.width = width;
  loop.height = height;
  for (std::uint32_t i = 0; i < count; ++i) {
    double at = 0;
    std::uint64_t size = 0;
    if (!get(in, at) || !get(in, size) || size > budget) return std::nullopt;
    std::vector<char> bytes(size);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(size))) return std::nullopt;
    loop.times.push_back(at);
    loop.bytes += size;
    loop.frames.push_back(std::move(bytes));
  }
  return loop;
}

std::vector<char> compress(const std::vector<std::uint32_t>& pixels, ZSTD_CCtx* context) {
  const std::size_t size = pixels.size() * 4;
  std::vector<char> out(ZSTD_compressBound(size));
  const std::size_t written = ZSTD_compressCCtx(context, out.data(), out.size(), pixels.data(), size, 1);
  if (ZSTD_isError(written)) return {};
  out.resize(written);
  out.shrink_to_fit();
  return out;
}

bool decompress(const std::vector<char>& bytes, std::vector<std::uint32_t>& pixels, ZSTD_DCtx* context) {
  const std::size_t read = ZSTD_decompressDCtx(context, pixels.data(), pixels.size() * 4, bytes.data(), bytes.size());
  return !ZSTD_isError(read) && read == pixels.size() * 4;
}

// Plays one video at one size: a worker decodes (or reads the cache) a few
// frames ahead, each stamped with its time on a timeline that keeps going
// across loops; the shell shows the latest one that is due.
class Player {
 public:
  Player(std::string path, int width, int height, std::size_t budget)
      : path_(std::move(path)), width_(width), height_(height), budget_(budget) {
    const std::string key = source_key(path_);
    if (!key.empty() && !cache_directory().empty())
      cache_file_ = cache_directory() / std::format("{}.{}x{}.frames", key, width_, height_);
    worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
  }

  ~Player() {
    worker_.request_stop();
    room_.notify_all();
  }

  bool matches(const std::string& path, int width, int height, std::size_t budget) const {
    return path == path_ && width == width_ && height == height_ && budget == budget_;
  }

  // The latest frame due at `now` on the playback clock, which only runs
  // while playing.
  vw::Pixels at(bool playing) {
    const auto now = vw::animation_time();
    if (playing && last_tick_) clock_ += std::chrono::duration<double>(now - *last_tick_).count();
    last_tick_ = playing ? std::optional(now) : std::nullopt;
    std::lock_guard lock(mutex_);
    paused_ = !playing;
    // Before the first frame shows, the clock waits for it.
    if (!current_ && !queue_.empty()) clock_ = std::max(clock_, queue_.front().at);
    bool popped = false;
    while (!queue_.empty() && queue_.front().at <= clock_) {
      current_ = std::move(queue_.front().pixels);
      queue_.pop_front();
      popped = true;
    }
    if (popped || !paused_) room_.notify_all();
    return current_;
  }

 private:
  struct Timed {
    double at = 0;
    vw::Pixels pixels;
  };
  static constexpr std::size_t ahead = 3;

  // Waits for room in the queue (and for play); false when stopping.
  bool push(std::stop_token& stop, double at, std::vector<std::uint32_t> pixels) {
    std::unique_lock lock(mutex_);
    room_.wait(lock, stop, [this] { return queue_.size() < ahead && !paused_; });
    if (stop.stop_requested()) return false;
    queue_.push_back({at, std::make_shared<const std::vector<std::uint32_t>>(std::move(pixels))});
    return true;
  }

  void run(std::stop_token stop) {
    double offset = 0;  // where this loop starts on the timeline
    if (auto cached = load(cache_file_, width_, height_, budget_)) {
      play_cached(stop, *cached, offset);
      return;
    }
    Decoder decoder(path_);
    if (!decoder.ok()) return;
    ZSTD_CCtx* compressor = ZSTD_createCCtx();
    Loop loop{.width = width_, .height = height_};
    bool caching = compressor != nullptr && !cache_file_.empty();
    double duration = 0;
    while (!stop.stop_requested()) {
      double at = 0;
      bool any = false;
      while (!stop.stop_requested() && decoder.next(at)) {
        any = true;
        std::vector<std::uint32_t> pixels = decoder.convert(width_, height_);
        if (caching) {
          std::vector<char> packed = compress(pixels, compressor);
          if (packed.empty() || loop.bytes + packed.size() > budget_) {
            // Too long to keep: decode every loop instead.
            caching = false;
            loop = {};
          } else {
            loop.bytes += packed.size();
            loop.times.push_back(at);
            loop.frames.push_back(std::move(packed));
          }
        }
        if (!push(stop, offset + at, std::move(pixels))) break;
        duration = std::max(duration, at + decoder.frame_duration());
      }
      if (stop.stop_requested() || !any) break;
      offset += std::max(duration, decoder.frame_duration());
      if (caching && !loop.frames.empty()) {
        loop.duration = duration;
        ZSTD_freeCCtx(compressor);
        compressor = nullptr;
        save(loop, cache_file_);
        play_cached(stop, loop, offset);
        return;
      }
      if (!decoder.rewind()) break;
    }
    ZSTD_freeCCtx(compressor);
  }

  void play_cached(std::stop_token& stop, const Loop& loop, double offset) {
    ZSTD_DCtx* decompressor = ZSTD_createDCtx();
    if (decompressor == nullptr) return;
    while (!stop.stop_requested()) {
      for (std::size_t i = 0; i < loop.frames.size() && !stop.stop_requested(); ++i) {
        std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width_) * height_);
        if (!decompress(loop.frames[i], pixels, decompressor)) continue;
        if (!push(stop, offset + loop.times[i], std::move(pixels))) break;
      }
      offset += std::max(loop.duration, 1.0 / 60);
    }
    ZSTD_freeDCtx(decompressor);
  }

  std::string path_;
  int width_;
  int height_;
  std::size_t budget_;
  fs::path cache_file_;
  std::mutex mutex_;
  std::condition_variable_any room_;
  std::deque<Timed> queue_;
  vw::Pixels current_;
  bool paused_ = false;
  double clock_ = 0;
  std::optional<Clock::time_point> last_tick_;
  std::jthread worker_;
};

}  // namespace

bool is_video(const std::string& path) {
  const std::string extension = lower(fs::path(path).extension().string());
  return extension == ".mp4" || extension == ".webm" || extension == ".mkv" || extension == ".mov" ||
         extension == ".m4v" || extension == ".avi" || extension == ".ogv";
}

std::string still(const std::string& path) {
  if (!is_video(path)) return path;
  static std::mutex mutex;
  static std::map<std::string, std::string> made;  // source key -> poster
  const std::string key = source_key(path);
  if (key.empty() || cache_directory().empty()) return {};
  std::lock_guard lock(mutex);
  if (const auto found = made.find(key); found != made.end()) return found->second;
  const fs::path poster = cache_directory() / (key + ".poster.png");
  std::error_code error;
  if (!fs::is_regular_file(poster, error)) {
    Decoder decoder(path);
    double at = 0;
    if (!decoder.ok() || !decoder.next(at)) return made[key] = {};
    // At most 1920 on the long side, the aspect ratio kept.
    const double scale = std::min(1.0, 1920.0 / std::max(decoder.width(), decoder.height()));
    const int width = std::max(1, static_cast<int>(std::lround(decoder.width() * scale)));
    const int height = std::max(1, static_cast<int>(std::lround(decoder.height() * scale)));
    auto pixels = std::make_shared<const std::vector<std::uint32_t>>(decoder.convert(width, height));
    fs::create_directories(poster.parent_path(), error);
    if (!vw::save_png({static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), pixels, {}}, poster))
      return made[key] = {};
    prune(poster);
  }
  return made[key] = poster.string();
}

vw::Bitmap frame(const std::string& path, int width, int height, bool playing, std::size_t cache_megabytes) {
  static std::unique_ptr<Player> player;
  if (path.empty() || width <= 0 || height <= 0) {
    player.reset();
    return {};
  }
  const std::size_t budget = cache_megabytes * 1024 * 1024;
  if (!player || !player->matches(path, width, height, budget))
    player = std::make_unique<Player>(path, width, height, budget);
  const vw::Pixels pixels = player->at(playing);
  if (playing) vw::request_animation_continuation();
  if (!pixels) return {};
  return {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), pixels, {}};
}

}  // namespace blx::video
