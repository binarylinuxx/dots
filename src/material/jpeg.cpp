#include "jpeg.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace blx::material {
namespace {

[[noreturn]] void fail(const char* reason) { throw std::runtime_error(reason); }

constexpr std::array<std::uint8_t, 64> zigzag{
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22,
    15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

class Reader {
 public:
  explicit Reader(std::span<const std::uint8_t> data) : data_(data) {}
  std::size_t left() const { return pos_ < data_.size() ? data_.size() - pos_ : 0; }
  std::size_t pos() const { return pos_; }
  void seek(std::size_t pos) { pos_ = pos; }
  std::uint8_t u8() {
    if (left() < 1) fail("truncated JPEG");
    return data_[pos_++];
  }
  std::uint16_t be16() {
    const unsigned high = u8();
    return static_cast<std::uint16_t>(high << 8 | u8());
  }
  const std::uint8_t* take(std::size_t n) {
    if (left() < n) fail("truncated JPEG");
    const std::uint8_t* at = data_.data() + pos_;
    pos_ += n;
    return at;
  }

 private:
  std::span<const std::uint8_t> data_;
  std::size_t pos_ = 0;
};

struct Huffman {
  Huffman() { max_code.fill(-1); }
  void build(const std::uint8_t* counts, const std::uint8_t* symbols, int total) {
    std::copy(symbols, symbols + total, values.begin());
    fast.fill(0);
    max_code.fill(-1);
    int code = 0, k = 0;
    for (int length = 1; length <= 16; ++length) {
      value_offset[static_cast<std::size_t>(length)] = k;
      min_code[static_cast<std::size_t>(length)] = code;
      const int n = counts[length - 1];
      for (int i = 0; i < n; ++i, ++code, ++k) {
        if (length > 9) continue;
        const int base = code << (9 - length);
        for (int j = 0; j < 1 << (9 - length); ++j)
          fast[static_cast<std::size_t>(base + j)] = static_cast<std::uint16_t>(length << 8 | values[static_cast<std::size_t>(k)]);
      }
      if (n != 0) max_code[static_cast<std::size_t>(length)] = code - 1;
      if (code > (1 << length)) fail("invalid JPEG Huffman table");
      code <<= 1;
    }
  }
  std::array<std::uint16_t, 512> fast{};
  std::array<int, 17> max_code{};
  std::array<int, 17> min_code{};
  std::array<int, 17> value_offset{};
  std::array<std::uint8_t, 256> values{};
};

class Bits {
 public:
  Bits(std::span<const std::uint8_t> data, std::size_t pos) : data_(data), pos_(pos) {}
  unsigned bits(int n) {
    if (n == 0) return 0;
    fill();
    const unsigned value = buffer_ >> (32 - n);
    buffer_ <<= n;
    count_ -= n;
    return value;
  }
  int receive(int size) {
    if (size == 0) return 0;
    if (size > 16) fail("corrupt JPEG");
    const unsigned value = bits(size);
    return value < (1U << (size - 1)) ? static_cast<int>(value) - (1 << size) + 1 : static_cast<int>(value);
  }
  int decode(const Huffman& table) {
    fill();
    if (const std::uint16_t entry = table.fast[buffer_ >> 23U]) {
      const int length = entry >> 8;
      buffer_ <<= length;
      count_ -= length;
      return entry & 255;
    }
    for (int length = 10; length <= 16; ++length) {
      const int code = static_cast<int>(buffer_ >> (32 - length));
      if (code <= table.max_code[static_cast<std::size_t>(length)]) {
        buffer_ <<= length;
        count_ -= length;
        return table.values[static_cast<std::size_t>(table.value_offset[static_cast<std::size_t>(length)] + code -
                                                     table.min_code[static_cast<std::size_t>(length)])];
      }
    }
    fail("corrupt JPEG");
  }
  void restart() {
    buffer_ = 0;
    count_ = 0;
    if (marker_ == 0) find_marker();
    if (marker_ >= 0xD0 && marker_ <= 0xD7) {
      pos_ += 2;
      marker_ = 0;
    }
  }
  std::size_t end() {
    if (marker_ == 0) find_marker();
    return pos_;
  }

 private:
  void fill() {
    while (count_ <= 24) {
      unsigned byte = 0;
      if (marker_ == 0 && pos_ < data_.size()) {
        byte = data_[pos_];
        if (byte == 0xFF) {
          const unsigned next = pos_ + 1 < data_.size() ? data_[pos_ + 1] : 0xD9U;
          if (next == 0) {
            pos_ += 2;
          } else {
            marker_ = next;
            byte = 0;
          }
        } else {
          ++pos_;
        }
      }
      buffer_ |= byte << (24 - count_);
      count_ += 8;
    }
  }
  void find_marker() {
    while (pos_ + 1 < data_.size()) {
      if (data_[pos_] == 0xFF && data_[pos_ + 1] != 0 && data_[pos_ + 1] != 0xFF) {
        marker_ = data_[pos_ + 1];
        return;
      }
      ++pos_;
    }
    pos_ = data_.size();
  }
  std::span<const std::uint8_t> data_;
  std::size_t pos_;
  std::uint32_t buffer_ = 0;
  int count_ = 0;
  unsigned marker_ = 0;
};

struct Component {
  int id = 0, h = 1, v = 1, quant = 0;
  int dc_table = 0, ac_table = 0;
  int pred = 0;
  int blocks_wide = 0, blocks_high = 0;
  std::vector<std::int16_t> coefficients;
  // Baseline: how far into zig-zag order each block's data ran, which picks
  // zune's IDCT (1x1, 4x4 or full).
  std::vector<std::uint8_t> lengths;
  std::vector<std::int16_t> samples;
};

// zune-jpeg's integer IDCTs (after stb_image), wrapping like its Rust.
std::int32_t wa(std::int32_t a, std::int32_t b) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b)); }
std::int32_t ws(std::int32_t a, std::int32_t b) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) - static_cast<std::uint32_t>(b)); }
std::int32_t wm(std::int32_t a, std::int32_t b) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) * static_cast<std::uint32_t>(b)); }
std::int32_t fsh(std::int32_t x) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(x) << 12); }
std::int16_t clamp8(std::int32_t a) { return static_cast<std::int16_t>(std::clamp(a, 0, 255)); }
constexpr std::int32_t scale_bits = 512 + 65536 + (128 << 17);

void idct_1x1(const std::int32_t* in, std::int16_t* out, std::size_t stride) {
  const auto value = static_cast<std::int16_t>(std::clamp(wa(wa(in[0], 4), 1024) >> 3, 0, 255));
  for (int y = 0; y < 8; ++y) std::fill_n(out + static_cast<std::size_t>(y) * stride, 8, value);
}

void idct_full(std::int32_t* in, std::int16_t* out, std::size_t stride) {
  if (std::all_of(in + 1, in + 64, [](std::int32_t c) { return c == 0; })) return idct_1x1(in, out, stride);
  for (int ptr = 0; ptr < 8; ++ptr) {
    std::int32_t p2 = in[ptr + 16];
    std::int32_t p3 = in[ptr + 48];
    std::int32_t p1 = wm(wa(p2, p3), 2217);
    std::int32_t t2 = wa(p1, wm(p3, -7567));
    std::int32_t t3 = wa(p1, wm(p2, 3135));
    p2 = in[ptr];
    p3 = in[32 + ptr];
    std::int32_t t0 = fsh(wa(p2, p3));
    std::int32_t t1 = fsh(ws(p2, p3));
    const std::int32_t x0 = wa(wa(t0, t3), 512);
    const std::int32_t x3 = wa(ws(t0, t3), 512);
    const std::int32_t x1 = wa(wa(t1, t2), 512);
    const std::int32_t x2 = wa(ws(t1, t2), 512);
    t0 = in[ptr + 56];
    t1 = in[ptr + 40];
    t2 = in[ptr + 24];
    t3 = in[ptr + 8];
    p3 = wa(t0, t2);
    std::int32_t p4 = wa(t1, t3);
    p1 = wa(t0, t3);
    p2 = wa(t1, t2);
    const std::int32_t p5 = wm(wa(p3, p4), 4816);
    t0 = wm(t0, 1223);
    t1 = wm(t1, 8410);
    t2 = wm(t2, 12586);
    t3 = wm(t3, 6149);
    p1 = wa(p5, wm(p1, -3685));
    p2 = wa(p5, wm(p2, -10497));
    p3 = wm(p3, -8034);
    p4 = wm(p4, -1597);
    t3 = wa(t3, wa(p1, p4));
    t2 = wa(t2, wa(p2, p3));
    t1 = wa(t1, wa(p2, p4));
    t0 = wa(t0, wa(p1, p3));
    in[ptr] = wa(x0, t3) >> 10;
    in[ptr + 8] = wa(x1, t2) >> 10;
    in[ptr + 16] = wa(x2, t1) >> 10;
    in[ptr + 24] = wa(x3, t0) >> 10;
    in[ptr + 32] = ws(x3, t0) >> 10;
    in[ptr + 40] = ws(x2, t1) >> 10;
    in[ptr + 48] = ws(x1, t2) >> 10;
    in[ptr + 56] = ws(x0, t3) >> 10;
  }
  for (int row = 0; row < 8; ++row) {
    const std::int32_t* r = in + row * 8;
    std::int32_t p2 = r[2];
    std::int32_t p3 = r[6];
    std::int32_t p1 = wm(wa(p2, p3), 2217);
    std::int32_t t2 = wa(p1, wm(p3, -7567));
    std::int32_t t3 = wa(p1, wm(p2, 3135));
    p2 = r[0];
    p3 = r[4];
    std::int32_t t0 = fsh(wa(p2, p3));
    std::int32_t t1 = fsh(ws(p2, p3));
    const std::int32_t x0 = wa(wa(t0, t3), scale_bits);
    const std::int32_t x3 = wa(ws(t0, t3), scale_bits);
    const std::int32_t x1 = wa(wa(t1, t2), scale_bits);
    const std::int32_t x2 = wa(ws(t1, t2), scale_bits);
    t0 = r[7];
    t1 = r[5];
    t2 = r[3];
    t3 = r[1];
    p3 = wa(t0, t2);
    std::int32_t p4 = wa(t1, t3);
    p1 = wa(t0, t3);
    p2 = wa(t1, t2);
    const std::int32_t p5 = wm(wa(p3, p4), 4816);
    t0 = wm(t0, 1223);
    t1 = wm(t1, 8410);
    t2 = wm(t2, 12586);
    t3 = wm(t3, 6149);
    p1 = wa(p5, wm(p1, -3685));
    p2 = wa(p5, wm(p2, -10497));
    p3 = wm(p3, -8034);
    p4 = wm(p4, -1597);
    t3 = wa(t3, wa(p1, p4));
    t2 = wa(t2, wa(p2, p3));
    t1 = wa(t1, wa(p2, p4));
    t0 = wa(t0, wa(p1, p3));
    std::int16_t* o = out + static_cast<std::size_t>(row) * stride;
    o[0] = clamp8(wa(x0, t3) >> 17);
    o[1] = clamp8(wa(x1, t2) >> 17);
    o[2] = clamp8(wa(x2, t1) >> 17);
    o[3] = clamp8(wa(x3, t0) >> 17);
    o[4] = clamp8(ws(x3, t0) >> 17);
    o[5] = clamp8(ws(x2, t1) >> 17);
    o[6] = clamp8(ws(x1, t2) >> 17);
    o[7] = clamp8(ws(x0, t3) >> 17);
  }
}

// Only the top-left 4x4 coefficients set.
void idct_4x4(std::int32_t* in, std::int16_t* out, std::size_t stride) {
  for (int ptr = 0; ptr < 4; ++ptr) {
    const std::int32_t i0 = wa(fsh(in[ptr]), 512);
    const std::int32_t i2 = in[ptr + 16];
    std::int32_t p1 = wm(i2, 2217);
    std::int32_t p3 = wm(i2, 5352);
    const std::int32_t x0 = wa(i0, p3);
    const std::int32_t x1 = wa(i0, p1);
    const std::int32_t x2 = ws(i0, p1);
    const std::int32_t x3 = ws(i0, p3);
    const std::int32_t i4 = in[ptr + 24];
    const std::int32_t i3 = in[ptr + 8];
    const std::int32_t p5 = wm(wa(i4, i3), 4816);
    p1 = wa(p5, wm(i3, -3685));
    const std::int32_t p2 = wa(p5, wm(i4, -10497));
    const std::int32_t t3 = wa(p5, wm(i3, 867));
    const std::int32_t t2 = wa(p5, wm(i4, -5945));
    const std::int32_t t1 = wa(p2, wm(i3, -1597));
    const std::int32_t t0 = wa(p1, wm(i4, -8034));
    in[ptr] = wa(x0, t3) >> 10;
    in[ptr + 8] = wa(x1, t2) >> 10;
    in[ptr + 16] = wa(x2, t1) >> 10;
    in[ptr + 24] = wa(x3, t0) >> 10;
    in[ptr + 32] = ws(x3, t0) >> 10;
    in[ptr + 40] = ws(x2, t1) >> 10;
    in[ptr + 48] = ws(x1, t2) >> 10;
    in[ptr + 56] = ws(x0, t3) >> 10;
  }
  for (int row = 0; row < 8; ++row) {
    const std::int32_t* r = in + row * 8;
    const std::int32_t i2 = r[2];
    const std::int32_t i0 = r[0];
    const std::int32_t t0 = wa(fsh(i0), scale_bits);
    const std::int32_t t2 = wm(i2, 2217);
    const std::int32_t t3 = wm(i2, 5352);
    const std::int32_t x0 = wa(t0, t3);
    const std::int32_t x3 = ws(t0, t3);
    const std::int32_t x1 = wa(t0, t2);
    const std::int32_t x2 = ws(t0, t2);
    const std::int32_t i3 = r[3];
    const std::int32_t i1 = r[1];
    const std::int32_t p5 = wm(wa(i3, i1), 4816);
    const std::int32_t p1 = wa(p5, wm(i1, -3685));
    const std::int32_t p2 = wa(p5, wm(i3, -10497));
    const std::int32_t u3 = wa(p5, wm(i1, 867));
    const std::int32_t u2 = wa(p5, wm(i3, -5945));
    const std::int32_t u1 = wa(p2, wm(i1, -1597));
    const std::int32_t u0 = wa(p1, wm(i3, -8034));
    std::int16_t* o = out + static_cast<std::size_t>(row) * stride;
    o[0] = clamp8(wa(x0, u3) >> 17);
    o[1] = clamp8(wa(x1, u2) >> 17);
    o[2] = clamp8(wa(x2, u1) >> 17);
    o[3] = clamp8(wa(x3, u0) >> 17);
    o[4] = clamp8(ws(x3, u0) >> 17);
    o[5] = clamp8(ws(x2, u1) >> 17);
    o[6] = clamp8(ws(x1, u2) >> 17);
    o[7] = clamp8(ws(x0, u3) >> 17);
  }
}

// zune's fancy upsampling, over a whole padded plane: triangle filters
// that round after each direction, clamped at the plane's edges.
std::vector<std::int16_t> upsample_rows(const std::vector<std::int16_t>& plane, int width, int height) {
  std::vector<std::int16_t> out(static_cast<std::size_t>(width) * 2 * height);
  for (int y = 0; y < height; ++y) {
    const std::int16_t* in = plane.data() + static_cast<std::size_t>(y) * width;
    std::int16_t* o = out.data() + static_cast<std::size_t>(y) * width * 2;
    if (width < 2) {
      std::fill_n(o, width * 2, in[0]);
      continue;
    }
    o[0] = in[0];
    o[1] = static_cast<std::int16_t>((in[0] * 3 + in[1] + 2) >> 2);
    for (int i = 1; i + 1 < width; ++i) {
      const int sample = 3 * in[i] + 2;
      o[i * 2] = static_cast<std::int16_t>((sample + in[i - 1]) >> 2);
      o[i * 2 + 1] = static_cast<std::int16_t>((sample + in[i + 1]) >> 2);
    }
    o[width * 2 - 2] = static_cast<std::int16_t>((3 * in[width - 1] + in[width - 2] + 2) >> 2);
    o[width * 2 - 1] = in[width - 1];
  }
  return out;
}

std::vector<std::int16_t> upsample_columns(const std::vector<std::int16_t>& plane, int width, int height) {
  std::vector<std::int16_t> out(static_cast<std::size_t>(width) * height * 2);
  for (int y = 0; y < height; ++y) {
    const std::int16_t* in = plane.data() + static_cast<std::size_t>(y) * width;
    const std::int16_t* up = plane.data() + static_cast<std::size_t>(std::max(y - 1, 0)) * width;
    const std::int16_t* down = plane.data() + static_cast<std::size_t>(std::min(y + 1, height - 1)) * width;
    std::int16_t* top = out.data() + static_cast<std::size_t>(y) * 2 * width;
    std::int16_t* bottom = top + width;
    for (int x = 0; x < width; ++x) {
      top[x] = static_cast<std::int16_t>(((3 * in[x]) + 2 + up[x]) >> 2);
      bottom[x] = static_cast<std::int16_t>(((3 * in[x]) + 2 + down[x]) >> 2);
    }
  }
  return out;
}

std::vector<std::int16_t> upsample_nearest(const std::vector<std::int16_t>& plane, int width, int height, int fx, int fy) {
  std::vector<std::int16_t> out(static_cast<std::size_t>(width) * fx * height * fy);
  const std::size_t out_width = static_cast<std::size_t>(width) * fx;
  for (int y = 0; y < height * fy; ++y)
    for (std::size_t x = 0; x < out_width; ++x)
      out[static_cast<std::size_t>(y) * out_width + x] = plane[static_cast<std::size_t>(y / fy) * width + x / fx];
  return out;
}

}  // namespace

std::optional<RgbaImage> decode_jpeg(std::span<const std::uint8_t> bytes) try {
  if (bytes.size() < 4 || bytes[0] != 0xFF || bytes[1] != 0xD8) return std::nullopt;
  Reader reader(bytes);
  reader.take(2);
  std::array<std::array<std::int32_t, 64>, 4> quant{};
  std::array<Huffman, 4> dc_tables, ac_tables;
  std::vector<Component> components;
  int width = 0, height = 0, hmax = 1, vmax = 1, mcus_wide = 0, mcus_high = 0;
  bool progressive = false, frame = false;
  int restart_interval = 0, adobe = -1;

  while (reader.left() > 0) {
    if (reader.u8() != 0xFF) continue;
    std::uint8_t marker = 0xFF;
    while (marker == 0xFF && reader.left() > 0) marker = reader.u8();
    if (marker == 0xD9) break;
    if ((marker >= 0xD0 && marker <= 0xD7) || marker == 0x01 || marker == 0xFF) continue;
    const std::uint16_t length = reader.be16();
    if (length < 2) fail("corrupt JPEG segment");
    Reader segment(std::span(reader.take(length - 2U), length - 2U));
    switch (marker) {
      case 0xDB:
        while (segment.left() > 0) {
          const unsigned info = segment.u8();
          if ((info & 15U) > 3) fail("invalid JPEG quantization table");
          auto& table = quant[info & 15U];
          for (const std::uint8_t position : zigzag) table[position] = (info >> 4U) != 0 ? segment.be16() : segment.u8();
        }
        break;
      case 0xC4:
        while (segment.left() > 0) {
          const unsigned info = segment.u8();
          if ((info & 15U) > 3 || (info >> 4U) > 1) fail("invalid JPEG Huffman table");
          const std::uint8_t* counts = segment.take(16);
          int total = 0;
          for (int i = 0; i < 16; ++i) total += counts[i];
          if (total > 256) fail("invalid JPEG Huffman table");
          const std::uint8_t* symbols = segment.take(static_cast<std::size_t>(total));
          ((info >> 4U) != 0 ? ac_tables : dc_tables)[info & 15U].build(counts, symbols, total);
        }
        break;
      case 0xC0: case 0xC1: case 0xC2: {
        if (frame) fail("multiple JPEG frames");
        progressive = marker == 0xC2;
        if (segment.u8() != 8) return std::nullopt;  // 12-bit: vw's decoder
        height = segment.be16();
        width = segment.be16();
        if (width == 0 || height == 0 || static_cast<std::uint64_t>(width) * height > (1ULL << 28)) fail("bad JPEG size");
        const int count = segment.u8();
        if (count != 1 && count != 3) return std::nullopt;  // CMYK: vw's decoder
        components.resize(static_cast<std::size_t>(count));
        for (Component& component : components) {
          component.id = segment.u8();
          const unsigned sampling = segment.u8();
          component.h = static_cast<int>(sampling >> 4U);
          component.v = static_cast<int>(sampling & 15U);
          component.quant = segment.u8();
          if (component.h < 1 || component.h > 4 || component.v < 1 || component.v > 4 || component.quant > 3)
            fail("invalid JPEG component");
          hmax = std::max(hmax, component.h);
          vmax = std::max(vmax, component.v);
        }
        mcus_wide = (width + 8 * hmax - 1) / (8 * hmax);
        mcus_high = (height + 8 * vmax - 1) / (8 * vmax);
        for (Component& component : components) {
          component.blocks_wide = mcus_wide * component.h;
          component.blocks_high = mcus_high * component.v;
          const std::size_t blocks = static_cast<std::size_t>(component.blocks_wide) * component.blocks_high;
          component.coefficients.assign(blocks * 64U, 0);
          component.lengths.assign(blocks, 64);
        }
        frame = true;
        break;
      }
      case 0xC3: case 0xC5: case 0xC6: case 0xC7: case 0xC9: case 0xCA: case 0xCB:
      case 0xCD: case 0xCE: case 0xCF:
        return std::nullopt;
      case 0xDD:
        restart_interval = segment.be16();
        break;
      case 0xEE:
        if (segment.left() >= 12) {
          const std::uint8_t* data = segment.take(12);
          if (std::memcmp(data, "Adobe", 5) == 0) adobe = data[11];
        }
        break;
      case 0xDA: {
        if (!frame) fail("JPEG scan before frame");
        const int count = segment.u8();
        if (count < 1 || count > 4) fail("invalid JPEG scan");
        std::vector<Component*> scan;
        for (int i = 0; i < count; ++i) {
          const int id = segment.u8();
          const unsigned tables = segment.u8();
          const auto found = std::ranges::find_if(components, [id](const Component& c) { return c.id == id; });
          if (found == components.end() || (tables >> 4U) > 3 || (tables & 15U) > 3) fail("invalid JPEG scan");
          found->dc_table = static_cast<int>(tables >> 4U);
          found->ac_table = static_cast<int>(tables & 15U);
          scan.push_back(&*found);
        }
        const int start = segment.u8();
        const int stop = segment.u8();
        const unsigned approximation = segment.u8();
        const int high = static_cast<int>(approximation >> 4U);
        const int low = static_cast<int>(approximation & 15U);
        if (progressive && (start > stop || stop > 63 || (start == 0 && stop != 0) || (start > 0 && count != 1) || low > 13))
          fail("invalid progressive JPEG scan");

        Bits bits(bytes, reader.pos());
        int eob_run = 0;
        for (Component* component : scan) component->pred = 0;
        const auto decode_block = [&](Component& c, std::int16_t* coef, std::uint8_t& length) {
          if (!progressive) {
            c.pred += bits.receive(bits.decode(dc_tables[static_cast<std::size_t>(c.dc_table)]));
            coef[0] = static_cast<std::int16_t>(c.pred);
            const Huffman& ac = ac_tables[static_cast<std::size_t>(c.ac_table)];
            int k = 1;
            while (k < 64) {
              const int rs = bits.decode(ac);
              const int run = rs >> 4, size = rs & 15;
              if (size == 0) {
                if (run != 15) break;
                k += 16;
                continue;
              }
              k += run;
              if (k > 63) fail("corrupt JPEG");
              coef[zigzag[static_cast<std::size_t>(k++)]] = static_cast<std::int16_t>(bits.receive(size));
            }
            length = static_cast<std::uint8_t>(std::min(k, 64));
            return;
          }
          if (start == 0) {
            if (high == 0) {
              c.pred += bits.receive(bits.decode(dc_tables[static_cast<std::size_t>(c.dc_table)]));
              coef[0] = static_cast<std::int16_t>(c.pred * (1 << low));
            } else if (bits.bits(1) != 0) {
              coef[0] = static_cast<std::int16_t>(coef[0] | (1 << low));
            }
            return;
          }
          const Huffman& ac = ac_tables[static_cast<std::size_t>(c.ac_table)];
          if (high == 0) {
            if (eob_run > 0) {
              --eob_run;
              return;
            }
            for (int k = start; k <= stop;) {
              const int rs = bits.decode(ac);
              const int run = rs >> 4, size = rs & 15;
              if (size == 0) {
                if (run < 15) {
                  eob_run = (1 << run) - 1 + static_cast<int>(bits.bits(run));
                  break;
                }
                k += 16;
                continue;
              }
              k += run;
              if (k > 63) fail("corrupt JPEG");
              coef[zigzag[static_cast<std::size_t>(k++)]] = static_cast<std::int16_t>(bits.receive(size) * (1 << low));
            }
            return;
          }
          const int plus = 1 << low, minus = -plus;
          const auto refine = [&](std::int16_t& value) {
            if (bits.bits(1) != 0 && (value & plus) == 0) value = static_cast<std::int16_t>(value + (value >= 0 ? plus : minus));
          };
          int k = start;
          if (eob_run <= 0) {
            while (k <= stop) {
              const int rs = bits.decode(ac);
              int run = rs >> 4;
              int value = 0;
              if ((rs & 15) == 0) {
                if (run < 15) {
                  eob_run = (1 << run) + static_cast<int>(bits.bits(run));
                  break;
                }
              } else {
                value = bits.bits(1) != 0 ? plus : minus;
              }
              while (k <= stop) {
                std::int16_t& current = coef[zigzag[static_cast<std::size_t>(k++)]];
                if (current != 0) {
                  refine(current);
                } else {
                  if (run == 0) {
                    if (value != 0) current = static_cast<std::int16_t>(value);
                    break;
                  }
                  --run;
                }
              }
            }
          }
          if (eob_run > 0) {
            for (; k <= stop; ++k) {
              std::int16_t& current = coef[zigzag[static_cast<std::size_t>(k)]];
              if (current != 0) refine(current);
            }
            --eob_run;
          }
        };
        const auto block = [&](Component& c, int bx, int by) {
          const std::size_t index = static_cast<std::size_t>(by) * static_cast<std::size_t>(c.blocks_wide) + static_cast<std::size_t>(bx);
          decode_block(c, c.coefficients.data() + index * 64U, c.lengths[index]);
        };
        int counter = 0;
        const auto restart = [&] {
          if (restart_interval != 0 && counter == restart_interval) {
            bits.restart();
            for (Component* component : scan) component->pred = 0;
            eob_run = 0;
            counter = 0;
          }
        };
        if (count == 1) {
          Component& c = *scan[0];
          const int blocks_wide = ((width * c.h + hmax - 1) / hmax + 7) / 8;
          const int blocks_high = ((height * c.v + vmax - 1) / vmax + 7) / 8;
          for (int by = 0; by < blocks_high; ++by)
            for (int bx = 0; bx < blocks_wide; ++bx) {
              restart();
              block(c, bx, by);
              ++counter;
            }
        } else {
          for (int my = 0; my < mcus_high; ++my)
            for (int mx = 0; mx < mcus_wide; ++mx) {
              restart();
              for (Component* c : scan)
                for (int v = 0; v < c->v; ++v)
                  for (int h = 0; h < c->h; ++h) block(*c, mx * c->h + h, my * c->v + v);
              ++counter;
            }
        }
        reader.seek(bits.end());
        break;
      }
      default:
        break;
    }
  }
  if (!frame) return std::nullopt;

  // Dequantize and IDCT each block into its component's padded plane.
  for (Component& c : components) {
    const std::size_t stride = static_cast<std::size_t>(c.blocks_wide) * 8U;
    c.samples.assign(stride * static_cast<std::size_t>(c.blocks_high) * 8U, 0);
    const auto& table = quant[static_cast<std::size_t>(c.quant)];
    std::array<std::int32_t, 64> block{};
    for (int by = 0; by < c.blocks_high; ++by)
      for (int bx = 0; bx < c.blocks_wide; ++bx) {
        const std::size_t index = static_cast<std::size_t>(by) * c.blocks_wide + bx;
        const std::int16_t* coef = c.coefficients.data() + index * 64U;
        for (std::size_t i = 0; i < 64; ++i) block[i] = static_cast<std::int32_t>(coef[i]) * table[i];
        std::int16_t* out = c.samples.data() + static_cast<std::size_t>(by) * 8U * stride + static_cast<std::size_t>(bx) * 8U;
        const int length = progressive ? 64 : c.lengths[index];
        if (progressive) idct_full(block.data(), out, stride);
        else if (length <= 1) idct_1x1(block.data(), out, stride);
        else if (length <= 10) idct_4x4(block.data(), out, stride);
        else idct_full(block.data(), out, stride);
      }
    c.coefficients = {};
  }

  // Chroma up to the luma's padded size.
  const int full_width = mcus_wide * hmax * 8;
  std::vector<std::vector<std::int16_t>> planes;
  for (Component& c : components) {
    const int w = c.blocks_wide * 8;
    const int h = c.blocks_high * 8;
    const int fx = hmax / c.h;
    const int fy = vmax / c.v;
    if (fx == 1 && fy == 1) planes.push_back(std::move(c.samples));
    else if (fx == 2 && fy == 1) planes.push_back(upsample_rows(c.samples, w, h));
    else if (fx == 1 && fy == 2) planes.push_back(upsample_columns(c.samples, w, h));
    else if (fx == 2 && fy == 2) planes.push_back(upsample_rows(upsample_columns(c.samples, w, h), w, h * 2));
    else planes.push_back(upsample_nearest(c.samples, w, h, fx, fy));
  }

  RgbaImage image{width, height, std::vector<std::array<std::uint8_t, 4>>(static_cast<std::size_t>(width) * height)};
  const bool rgb = components.size() == 3 &&
                   ((components[0].id == 'R' && components[1].id == 'G' && components[2].id == 'B') || adobe == 0);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      const std::size_t at = static_cast<std::size_t>(y) * full_width + x;
      auto& out = image.pixels[static_cast<std::size_t>(y) * width + x];
      if (components.size() == 1) {
        const auto g = static_cast<std::uint8_t>(planes[0][at]);
        out = {g, g, g, 255};
      } else if (rgb) {
        out = {static_cast<std::uint8_t>(planes[0][at]), static_cast<std::uint8_t>(planes[1][at]),
               static_cast<std::uint8_t>(planes[2][at]), 255};
      } else {
        // zune's BT.601 with 14 bits of precision.
        const std::int32_t cb = planes[1][at] - 128;
        const std::int32_t cr = planes[2][at] - 128;
        const std::int32_t y0 = planes[0][at] * 16384 + 8191;
        const auto c = [](std::int32_t v) { return static_cast<std::uint8_t>(std::clamp(v >> 14, 0, 255)); };
        out = {c(y0 + cr * 22970), c(y0 + cr * -11700 + cb * -5638), c(y0 + cb * 29032), 255};
      }
    }
  return image;
} catch (const std::exception&) {
  return std::nullopt;
}

}  // namespace blx::material
