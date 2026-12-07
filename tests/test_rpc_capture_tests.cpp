// Authoritative conformance tests for src/test_rpc/frame_capture.{h,cpp} (W2-frame-capture).
// Workers must NOT weaken or delete checks in this file.

#include <cstdio>
#include <string>

#include "test_rpc/contracts.h"
#include "test_rpc/frame_capture.h"

namespace {

using namespace ssf2t::test_rpc;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

void TestNullHandleRejected() {
  FrameImage img;
  std::string err;
  Check(!CaptureNativeWindowClientArea(nullptr, img, &err), "null handle returns false");
  Check(!err.empty(), "null handle sets descriptive error");
  Check(img.width == 0 && img.height == 0 && img.pixels.empty(), "output stays empty on failure");
}

}  // namespace

int main() {
  TestNullHandleRejected();
  if (g_failures == 0) {
    std::printf("PASS test_rpc_capture_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
