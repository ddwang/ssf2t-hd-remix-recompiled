// Release-hygiene guard: SSF2T_ENABLE_TEST_RPC must default to OFF in CMakeLists.txt, and no production
// source file outside src/test_rpc/ may reference test_rpc headers or symbols without #ifdef SSF2T_ENABLE_TEST_RPC.

#include <algorithm>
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

// 1-based numbers of the lines that include a test_rpc header or name a test_rpc:: symbol outside an #if block guarded
// by SSF2T_ENABLE_TEST_RPC (the guarded branch only: an #else or #elif of the guard is not guarded).
std::vector<int> UnguardedTestRpcLines(const std::string& text) {
  static const std::regex guard(R"(^\s*#\s*(ifdef\s+SSF2T_ENABLE_TEST_RPC|if\s+(defined\s*\(?\s*)?SSF2T_ENABLE_TEST_RPC)\b)");
  static const std::regex opens(R"(^\s*#\s*if)");
  static const std::regex branches(R"(^\s*#\s*(else|elif))");
  static const std::regex closes(R"(^\s*#\s*endif)");
  static const std::regex reference(R"(^\s*#\s*include\s*"test_rpc/|test_rpc::)");
  std::vector<bool> blocks;  // per open #if: whether its current branch is the guarded one
  std::vector<int> unguarded;
  std::istringstream lines(text);
  std::string line;
  for (int number = 1; std::getline(lines, line); ++number) {
    if (std::regex_search(line, guard)) {
      blocks.push_back(true);
      continue;
    }
    if (std::regex_search(line, opens)) blocks.push_back(false);
    else if (std::regex_search(line, branches) && !blocks.empty()) blocks.back() = false;
    else if (std::regex_search(line, closes) && !blocks.empty()) blocks.pop_back();
    const bool guarded = std::find(blocks.begin(), blocks.end(), true) != blocks.end();
    if (!guarded && std::regex_search(line, reference)) {
      unguarded.push_back(number);
    }
  }
  return unguarded;
}

void CheckGuardScanner() {
  Check(UnguardedTestRpcLines("#ifdef SSF2T_ENABLE_TEST_RPC\n#include \"test_rpc/a.h\"\n#endif\n").empty(),
        "a reference inside the guard is guarded");
  Check(UnguardedTestRpcLines("#ifdef SSF2T_ENABLE_TEST_RPC\nx();\n#endif\ntest_rpc::Start();\n") == std::vector<int>{4},
        "a reference after the guard is not guarded, even when the file mentions the guard");
  Check(UnguardedTestRpcLines("#ifdef SSF2T_ENABLE_TEST_RPC\n#else\ntest_rpc::Start();\n#endif\n") == std::vector<int>{3},
        "the #else branch of the guard is not guarded");
  Check(UnguardedTestRpcLines("#if defined(SSF2T_ENABLE_TEST_RPC)\n#if X\ntest_rpc::Start();\n#endif\n#endif\n").empty(),
        "nested blocks inside the guard are guarded");
  Check(UnguardedTestRpcLines("#include \"test_rpc/a.h\"\n").size() == 1, "an unguarded include is found");
  Check(UnguardedTestRpcLines("const char* folder = \"src/test_rpc/\";\n").empty(), "a path in a string is no reference");
}

void CheckProductionSourcesGuarded(const fs::path& root) {
  const fs::path test_rpc_dir = fs::weakly_canonical(root / "src" / "test_rpc");
  for (const auto& entry : fs::recursive_directory_iterator(root / "src")) {
    if (!entry.is_regular_file()) continue;
    const std::string ext = entry.path().extension().string();
    if (ext != ".h" && ext != ".cpp") continue;
    const fs::path canon = fs::weakly_canonical(entry.path());
    if (canon.string().rfind(test_rpc_dir.string(), 0) == 0) continue;

    for (const int line : UnguardedTestRpcLines(ReadText(entry.path()))) {
      std::printf("FAIL unguarded test_rpc reference at %s:%d\n", entry.path().generic_string().c_str(), line);
      ++g_failures;
    }
  }
}

}  // namespace

int main() {
  const fs::path root = fs::path(SSF2T_SOURCE_DIR);
  CheckCmakeDefaultsOff(root);
  CheckGuardScanner();
  CheckProductionSourcesGuarded(root);
  if (g_failures == 0) {
    std::printf("PASS test_rpc_disabled_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
