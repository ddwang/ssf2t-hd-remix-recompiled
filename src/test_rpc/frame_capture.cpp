// Client-area capture of a native OS window for the Test RPC bridge:
// GDI screenshot via PrintWindow (BitBlt fallback), returned as 32-bit BGRA pixels.
// Conformance: tests/test_rpc_capture_tests.cpp.

#include "test_rpc/frame_capture.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <windows.h>

// Present in the Windows 8.1+ SDK; defined locally so older headers still build.
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#endif

namespace ssf2t::test_rpc {
namespace {

#if defined(_WIN32)

// Owns the window DC, memory DC and compatible bitmap opened for one capture, releasing them
// in destructor order so every early-return path stays leak-free.
struct GdiCapture {
  HWND hwnd = nullptr;
  HDC window_dc = nullptr;
  HDC memory_dc = nullptr;
  HBITMAP bitmap = nullptr;
  HBITMAP original_bitmap = nullptr;

  GdiCapture() = default;

  ~GdiCapture() {
    if (memory_dc != nullptr && original_bitmap != nullptr) {
      SelectObject(memory_dc, original_bitmap);
    }
    if (bitmap != nullptr) {
      DeleteObject(bitmap);
    }
    if (memory_dc != nullptr) {
      DeleteDC(memory_dc);
    }
    if (window_dc != nullptr) {
      ReleaseDC(hwnd, window_dc);
    }
  }

  GdiCapture(const GdiCapture&) = delete;
  GdiCapture& operator=(const GdiCapture&) = delete;
};

#endif  // _WIN32

}  // namespace

bool CaptureNativeWindowClientArea(void* native_window_handle, FrameImage& out, std::string* error) {
  out = FrameImage{};
#if defined(_WIN32)
  if (native_window_handle == nullptr) {
    SetError(error, "native_window_handle is null");
    return false;
  }

  const HWND hwnd = static_cast<HWND>(native_window_handle);
  if (!IsWindow(hwnd)) {
    SetError(error, "native_window_handle is not a valid window");
    return false;
  }

  RECT client_rect{};
  if (!GetClientRect(hwnd, &client_rect)) {
    SetError(error, "GetClientRect failed on the target window");
    return false;
  }
  const int width = client_rect.right - client_rect.left;
  const int height = client_rect.bottom - client_rect.top;
  if (width <= 0 || height <= 0) {
    // A minimized or hidden window reports a zero-sized client rectangle.
    SetError(error, "target window has a zero-sized client area (minimized or hidden?)");
    return false;
  }

  GdiCapture gdi;
  gdi.hwnd = hwnd;
  gdi.window_dc = GetDC(hwnd);
  if (gdi.window_dc == nullptr) {
    SetError(error, "GetDC failed on the target window");
    return false;
  }
  gdi.memory_dc = CreateCompatibleDC(gdi.window_dc);
  if (gdi.memory_dc == nullptr) {
    SetError(error, "CreateCompatibleDC failed");
    return false;
  }
  gdi.bitmap = CreateCompatibleBitmap(gdi.window_dc, width, height);
  if (gdi.bitmap == nullptr) {
    SetError(error, "CreateCompatibleBitmap failed");
    return false;
  }
  gdi.original_bitmap = static_cast<HBITMAP>(SelectObject(gdi.memory_dc, gdi.bitmap));
  if (gdi.original_bitmap == nullptr) {
    SetError(error, "SelectObject failed on the memory device context");
    return false;
  }

  // PW_RENDERFULLCONTENT lets the window paint even when it is occluded or off-screen;
  // fall back to a straight BitBlt for windows that reject PrintWindow.
  const bool painted = PrintWindow(hwnd, gdi.memory_dc, PW_CLIENTONLY | PW_RENDERFULLCONTENT) ||
                       BitBlt(gdi.memory_dc, 0, 0, width, height, gdi.window_dc, 0, 0, SRCCOPY);
  if (!painted) {
    SetError(error, "could not paint the target window into the capture bitmap");
    return false;
  }

  BITMAPINFO bitmap_info{};
  BITMAPINFOHEADER& header = bitmap_info.bmiHeader;
  header.biSize = sizeof(header);
  header.biWidth = width;
  header.biHeight = -height;  // Negative height = top-down rows, matching the buffer layout.
  header.biPlanes = 1;
  header.biBitCount = 32;
  header.biCompression = BI_RGB;

  // GetDIBits requires the bitmap not to be selected into a device context.
  SelectObject(gdi.memory_dc, gdi.original_bitmap);
  gdi.original_bitmap = nullptr;

  std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
  const int scanlines =
      GetDIBits(gdi.memory_dc, gdi.bitmap, 0, static_cast<UINT>(height), pixels.data(), &bitmap_info, DIB_RGB_COLORS);
  if (scanlines != height) {
    SetError(error, "GetDIBits could not read the captured bitmap");
    return false;
  }

  // GDI 32bpp BI_RGB DIBs leave the 4th byte as 0; force opaque alpha so encoded PNGs are visible.
  for (size_t i = 3; i < pixels.size(); i += 4) {
    pixels[i] = 255;
  }

  out.width = static_cast<uint32_t>(width);
  out.height = static_cast<uint32_t>(height);
  out.bgra = true;
  out.pixels = std::move(pixels);
  return true;
#else
  (void)native_window_handle;
  SetError(error, "native window capture is only available on Windows");
  return false;
#endif
}

}  // namespace ssf2t::test_rpc