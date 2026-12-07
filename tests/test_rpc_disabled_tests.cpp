// Release-hygiene guard: SSF2T_ENABLE_TEST_RPC must default to OFF in CMakeLists.txt, and no production
// source file outside src/test_rpc/ may reference test_rpc headers or symbols without #ifdef SSF2T_ENABLE_TEST_RPC.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

int g_failures = 0;

void Check(bool condition, const char* what) {
  if (condition) return;
  std::printf("FAIL %s\n", what);
  ++g_failures;
}

std::string ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void CheckCmakeDefaultsOff(const fs::path& root) {
  const std::string cmake = ReadText(root / "CMakeLists.txt");
  const std::regex opt_re(R"(option\(\s*SSF2T_ENABLE_TEST_RPC\s+\"[^\"]*\"\s+OFF\s*\))");
  Check(std::regex_search(cmake, opt_re), "CMakeLists.txt defines option(SSF2T_ENABLE_TEST_RPC ... OFF)");
}

void CheckProductionSourcesGuarded(const fs::path& root) {
  const fs::path test_rpc_dir = fs::weakly_canonical(root / "src" / "test_rpc");
  for (const auto& entry : fs::recursive_directory_iterator(root / "src")) {
    if (!entry.is_regular_file()) continue;
    const std::string ext = entry.path().extension().string();
    if (ext != ".h" && ext != ".cpp") continue;
    const fs::path canon = fs::weakly_canonical(entry.path());
    if (canon.string().rfind(test_rpc_dir.string(), 0) == 0) continue;

    const std::string text = ReadText(entry.path());
    if (text.find("test_rpc/") != std::string::npos || text.find("test_rpc::") != std::string::npos) {
      const bool guarded = text.find("SSF2T_ENABLE_TEST_RPC") != std::string::npos;
      if (!guarded) {
        std::printf("FAIL unguarded test_rpc reference in %s\n", entry.path().string().c_str());
        ++g_failures;
      }
    }
  }
}

}  // namespace

int main() {
  const fs::path root = fs::path(SSF2T_SOURCE_DIR);
  CheckCmakeDefaultsOff(root);
  CheckProductionSourcesGuarded(root);
  if (g_failures == 0) {
    std::printf("PASS test_rpc_disabled_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
