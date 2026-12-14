#pragma once

#include <vw/scene.hpp>

#include <cstddef>
#include <string>

// Video wallpapers, decoded with ffmpeg (libavcodec) on a worker thread,
// scaled once to the size they are drawn at. The first loop's frames are
// kept zstd-compressed and, when the whole loop fits the cache budget,
// written to $XDG_CACHE_HOME/blxshell/video-v1: from then on, restarts
// included, playback reads the cache and ffmpeg is not opened again.
namespace blx::video {

// By extension: mp4, webm, mkv, mov, m4v, avi, ogv.
bool is_video(const std::string& path);

// A PNG of a video's first frame (cached), for everything that wants a
// still: colours, frost, previews, the lock screen. Other paths come back
// as they are; "" when the video can't be read.
std::string still(const std::string& path);

// The frame to show now, `width` x `height` (the video covering it,
// centred), or an empty bitmap until the first is decoded. While `playing`
// it advances and keeps animation frames coming; paused it holds still and
// stops decoding. `cache_megabytes` bounds the compressed loop cache.
vw::Bitmap frame(const std::string& path, int width, int height, bool playing, std::size_t cache_megabytes);

}  // namespace blx::video
