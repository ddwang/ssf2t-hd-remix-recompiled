// Authoritative conformance tests for src/test_rpc/png_encoder.{h,cpp} (W1-png).
// Workers must NOT weaken or delete checks in this file.

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "test_rpc/contracts.h"
#include "test_rpc/png_encoder.h"
#include "updater/third_party/miniz/miniz.h"

namespace {

using namespace ssf2t::test_rpc;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

uint32_t ReadBE32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

void TestCrcAndBase64() {
  const uint8_t check_str[] = "123456789";
  Check(PngCrc32(check_str, 9) == 0xCBF43926u, "IEEE CRC32 of '123456789' == 0xCBF43926");
  Check(Base64Encode(reinterpret_cast<const uint8_t*>(""), 0) == "", "base64 empty");
  Check(Base64Encode(reinterpret_cast<const uint8_t*>("f"), 1) == "Zg==", "base64 'f'");
  Check(Base64Encode(reinterpret_cast<const uint8_t*>("fo"), 2) == "Zm8=", "base64 'fo'");
  Check(Base64Encode(reinterpret_cast<const uint8_t*>("foo"), 3) == "Zm9v", "base64 'foo'");
  Check(Base64Encode(reinterpret_cast<const uint8_t*>("foobar"), 6) == "Zm9vYmFy", "base64 'foobar'");
}

void TestCropFrame() {
  FrameImage img;
  img.width = 4;
  img.height = 4;
  img.bgra = false;
  img.pixels.resize(4 * 4 * 4);
  for (uint32_t y = 0; y < 4; ++y) {
    for (uint32_t x = 0; x < 4; ++x) {
      const size_t i = (y * 4 + x) * 4;
      img.pixels[i + 0] = uint8_t(x * 10);
      img.pixels[i + 1] = uint8_t(y * 10);
      img.pixels[i + 2] = 99;
      img.pixels[i + 3] = 255;
    }
  }

  std::string err;
  auto cropped = CropFrame(img, {1, 2, 2, 2}, &err);
  Check(cropped.has_value() && cropped->width == 2 && cropped->height == 2, "valid crop 2x2");
  if (cropped) {
    Check(cropped->pixels[0] == 10 && cropped->pixels[1] == 20, "cropped top-left pixel exact");
    Check(cropped->pixels[(1 * 2 + 1) * 4 + 0] == 20 && cropped->pixels[(1 * 2 + 1) * 4 + 1] == 30,
          "cropped bottom-right pixel exact");
  }

  Check(!CropFrame(img, {3, 0, 2, 2}, &err).has_value(), "out-of-bounds width rejected");
  Check(!CropFrame(img, {0, 0, 0, 2}, &err).has_value(), "zero width rejected");
}

void VerifyPngStructureAndPixels(const std::vector<uint8_t>& png, uint32_t expected_w, uint32_t expected_h,
                                 const std::vector<uint8_t>& expected_rgba) {
  static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
  Check(png.size() > 33 && std::memcmp(png.data(), kSig, 8) == 0, "PNG 8-byte signature valid");
  if (png.size() <= 33) return;

  size_t pos = 8;
  bool saw_ihdr = false;
  bool saw_iend = false;
  std::vector<uint8_t> idat;

  while (pos + 12 <= png.size()) {
    const uint32_t len = ReadBE32(png.data() + pos);
    const char type[5] = {char(png[pos + 4]), char(png[pos + 5]), char(png[pos + 6]), char(png[pos + 7]), '\0'};
    Check(pos + 12 + len <= png.size(), "chunk fits inside PNG");
    if (pos + 12 + len > png.size()) return;
    const uint32_t crc = ReadBE32(png.data() + pos + 8 + len);
    const uint32_t computed = PngCrc32(png.data() + pos + 4, 4 + len);
    Check(crc == computed, "chunk CRC32 matches");

    const uint8_t* data = png.data() + pos + 8;
    if (std::strcmp(type, "IHDR") == 0) {
      saw_ihdr = true;
      Check(len == 13, "IHDR length 13");
      Check(ReadBE32(data) == expected_w && ReadBE32(data + 4) == expected_h, "IHDR dimensions match");
      Check(data[8] == 8 && data[9] == 6, "IHDR 8-bit RGBA (color type 6)");
    } else if (std::strcmp(type, "IDAT") == 0) {
      idat.insert(idat.end(), data, data + len);
    } else if (std::strcmp(type, "IEND") == 0) {
      saw_iend = true;
      Check(len == 0, "IEND length 0");
    }
    pos += 12 + len;
  }

  Check(saw_ihdr && saw_iend && pos == png.size(), "IHDR + IEND present and exact end");

  // Decompress IDAT via miniz and verify raw scanlines (filter byte 0 + RGBA pixels).
  const size_t stride = size_t(expected_w) * 4;
  std::vector<uint8_t> raw(expected_h * (1 + stride));
  mz_ulong raw_len = mz_ulong(raw.size());
  const int rc = mz_uncompress(raw.data(), &raw_len, idat.data(), mz_ulong(idat.size()));
  Check(rc == MZ_OK && raw_len == raw.size(), "IDAT decompresses cleanly via miniz");
  if (rc == MZ_OK && raw_len == raw.size()) {
    bool pixels_ok = true;
    for (uint32_t y = 0; y < expected_h; ++y) {
      const uint8_t filter = raw[y * (1 + stride)];
      if (filter != 0) {
        pixels_ok = false;
        break;
      }
      if (std::memcmp(raw.data() + y * (1 + stride) + 1, expected_rgba.data() + y * stride, stride) != 0) {
        pixels_ok = false;
        break;
      }
    }
    Check(pixels_ok, "decompressed PNG scanlines match expected RGBA pixels");
  }
}

void TestEncodeRgbaAndBgra() {
  // 2x2 BGRA image -> should swizzle to RGBA in PNG!
  FrameImage bgra;
  bgra.width = 2;
  bgra.height = 2;
  bgra.bgra = true;
  bgra.pixels = {
      10, 20, 30, 255,  // B=10, G=20, R=30, A=255
      40, 50, 60, 128,  // B=40, G=50, R=60, A=128
      70, 80, 90, 200,
      1,  2,  3,  255,
  };
  const std::vector<uint8_t> expected_rgba = {
      30, 20, 10, 255,
      60, 50, 40, 128,
      90, 80, 70, 200,
      3,  2,  1,  255,
  };

  std::vector<uint8_t> png;
  std::string err;
  Check(EncodePng(bgra, png, &err), "EncodePng succeeds for BGRA");
  VerifyPngStructureAndPixels(png, 2, 2, expected_rgba);

  // Invalid image rejected
  FrameImage bad;
  bad.width = 4;
  bad.height = 4;
  bad.pixels.resize(10);
  Check(!EncodePng(bad, png, &err) && !err.empty(), "undersized pixel buffer rejected");
}

}  // namespace

int main() {
  TestCrcAndBase64();
  TestCropFrame();
  TestEncodeRgbaAndBgra();
  if (g_failures == 0) {
    std::printf("PASS test_rpc_png_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
