#pragma once

#include <string>

#include "test_rpc/contracts.h"

namespace ssf2t::test_rpc {

// Captures the client area of a native OS window handle (HWND on Windows) into `out` (BGRA or RGBA 8-bit).
// Returns false and populates `error` when `native_window_handle` is null, the window is minimized/zero-sized,
// or platform capture is unavailable.
bool CaptureNativeWindowClientArea(void* native_window_handle, FrameImage& out, std::string* error = nullptr);

}  // namespace ssf2t::test_rpc
