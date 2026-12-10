#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "test_rpc/contracts.h"

namespace ssf2t::test_rpc {

// Standard IEEE 802.3 CRC-32 (used by PNG chunks).
uint32_t PngCrc32(const uint8_t* data, size_t length);

// Base64 encodes arbitrary binary data (standard alphabet, '=' padding).
std::string Base64Encode(const uint8_t* data, size_t length);
inline std::string Base64Encode(const std::vector<uint8_t>& data) {
  return Base64Encode(data.data(), data.size());
}

// Crops `src` to `rect`. Returns std::nullopt and sets `error` if rect is empty or out of bounds.
std::optional<FrameImage> CropFrame(const FrameImage& src, const CropRect& rect, std::string* error = nullptr);

// Encodes `image` (RGBA8 or BGRA8) into a valid PNG byte stream (8-bit truecolor+alpha, color type 6)
// compressed with zlib via miniz (`mz_compress`). Returns false and sets `error` on invalid image dimensions/buffer.
bool EncodePng(const FrameImage& image, std::vector<uint8_t>& out_png, std::string* error = nullptr);

}  // namespace ssf2t::test_rpc
