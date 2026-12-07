// CRC-32 for PNG chunks, RFC 4648 Base64, frame cropping, and
// miniz-compressed PNG encoding (8-bit RGBA, color type 6) for the Test RPC bridge.

#include "test_rpc/png_encoder.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "guest_memory.h"
#include "online/websocket_frame.h"
#include "test_rpc/contracts.h"
#include "updater/third_party/miniz/miniz.h"

namespace ssf2t::test_rpc {
namespace {

constexpr uint8_t kPngSignature[8] = {137, 80, 78, 71, 13, 10, 26, 10};

void AppendBE32(std::vector<uint8_t>& out, uint32_t value) {
  uint8_t bytes[4];
  StoreBE32(bytes, 0, value);
  out.insert(out.end(), bytes, bytes + 4);
}

void AppendChunk(std::vector<uint8_t>& out, const char (&type)[5], const uint8_t* data, size_t data_len) {
  AppendBE32(out, static_cast<uint32_t>(data_len));
  const size_t crc_start = out.size();
  out.insert(out.end(), reinterpret_cast<const uint8_t*>(type), reinterpret_cast<const uint8_t*>(type) + 4);
  if (data_len != 0) {
    out.insert(out.end(), data, data + data_len);
  }
  AppendBE32(out, PngCrc32(out.data() + crc_start, out.size() - crc_start));
}

}  // namespace

uint32_t PngCrc32(const uint8_t* data, size_t length) {
  if (data == nullptr || length == 0) {
    return 0;
  }
  return static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, data, length));
}

std::string Base64Encode(const uint8_t* data, size_t length) { return online::ws::Base64(data, length); }

std::optional<FrameImage> CropFrame(const FrameImage& src, const CropRect& rect, std::string* error) {
  if (src.width == 0 || src.height == 0) {
    SetError(error, "source image is empty");
    return std::nullopt;
  }
  const uint64_t expected_bytes = static_cast<uint64_t>(src.width) * static_cast<uint64_t>(src.height) * 4u;
  if (src.pixels.size() != expected_bytes) {
    SetError(error, "source pixel buffer size does not match image dimensions");
    return std::nullopt;
  }
  if (rect.width == 0 || rect.height == 0) {
    SetError(error, "crop rect has zero width or height");
    return std::nullopt;
  }
  if (static_cast<uint64_t>(rect.x) + static_cast<uint64_t>(rect.width) > static_cast<uint64_t>(src.width) ||
      static_cast<uint64_t>(rect.y) + static_cast<uint64_t>(rect.height) > static_cast<uint64_t>(src.height)) {
    SetError(error, "crop rect is out of bounds");
    return std::nullopt;
  }

  FrameImage out;
  out.width = rect.width;
  out.height = rect.height;
  out.bgra = src.bgra;
  out.pixels.resize(static_cast<size_t>(rect.width) * static_cast<size_t>(rect.height) * 4u);
  const size_t dst_stride = static_cast<size_t>(rect.width) * 4u;
  const size_t src_stride = static_cast<size_t>(src.width) * 4u;
  for (uint32_t row = 0; row < rect.height; ++row) {
    const size_t src_offset = (static_cast<size_t>(rect.y) + row) * src_stride + static_cast<size_t>(rect.x) * 4u;
    std::memcpy(out.pixels.data() + static_cast<size_t>(row) * dst_stride, src.pixels.data() + src_offset, dst_stride);
  }
  return out;
}

bool EncodePng(const FrameImage& image, std::vector<uint8_t>& out_png, std::string* error) {
  if (image.width == 0 || image.height == 0) {
    SetError(error, "image has zero width or height");
    return false;
  }
  const uint64_t expected_bytes = static_cast<uint64_t>(image.width) * static_cast<uint64_t>(image.height) * 4u;
  if (image.pixels.size() != expected_bytes) {
    SetError(error, "pixel buffer size does not match image dimensions");
    return false;
  }

  const size_t src_stride = static_cast<size_t>(image.width) * 4u;
  const size_t row_bytes = src_stride + 1;  // filter byte + RGBA pixels
  if (row_bytes > SIZE_MAX / image.height) {
    SetError(error, "image dimensions produce an oversized row buffer");
    return false;
  }
  const size_t scanline_count = static_cast<size_t>(image.height);
  std::vector<uint8_t> raw(scanline_count * row_bytes);

  if (image.bgra) {
    for (size_t y = 0; y < scanline_count; ++y) {
      uint8_t* dst = raw.data() + y * row_bytes + 1;  // raw[y * row_bytes] stays 0 (PNG filter None)
      const uint8_t* src_row = image.pixels.data() + y * src_stride;
      for (size_t x = 0; x < src_stride; x += 4) {
        dst[x + 0] = src_row[x + 2];
        dst[x + 1] = src_row[x + 1];
        dst[x + 2] = src_row[x + 0];
        dst[x + 3] = src_row[x + 3];
      }
    }
  } else {
    for (size_t y = 0; y < scanline_count; ++y) {
      std::memcpy(raw.data() + y * row_bytes + 1, image.pixels.data() + y * src_stride, src_stride);
    }
  }

  if (raw.size() > std::numeric_limits<mz_ulong>::max()) {
    SetError(error, "image is too large to compress");
    return false;
  }
  std::vector<uint8_t> compressed(static_cast<size_t>(mz_compressBound(static_cast<mz_ulong>(raw.size()))));
  mz_ulong compressed_len = static_cast<mz_ulong>(compressed.size());
  const int rc = mz_compress(compressed.data(), &compressed_len, raw.data(), static_cast<mz_ulong>(raw.size()));
  if (rc != MZ_OK) {
    SetError(error, "mz_compress failed to compress PNG scanlines");
    return false;
  }
  compressed.resize(static_cast<size_t>(compressed_len));

  std::vector<uint8_t> png;
  png.reserve(8u + 12u + 13u + 12u + compressed.size() + 12u);
  png.insert(png.end(), kPngSignature, kPngSignature + 8);

  uint8_t ihdr[13] = {};
  StoreBE32(ihdr, 0, image.width);
  StoreBE32(ihdr, 4, image.height);
  ihdr[8] = 8;   // bit depth
  ihdr[9] = 6;   // color type: truecolor with alpha
  ihdr[10] = 0;  // compression: deflate
  ihdr[11] = 0;  // filter method: general
  ihdr[12] = 0;  // interlace: none
  AppendChunk(png, "IHDR", ihdr, sizeof(ihdr));
  AppendChunk(png, "IDAT", compressed.data(), compressed.size());
  AppendChunk(png, "IEND", nullptr, 0);

  out_png = std::move(png);
  return true;
}

}  // namespace ssf2t::test_rpc
