// Standalone C++ fake-game server binary used for Layer 4 cross-language C++ <-> Python MCP integration tests.
// Links all real C++ Test RPC modules and speaks the exact same CLI flags as the real game.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>

#include "../tests/test_rpc_fake_bridge.h"
#include "test_rpc/loopback_server.h"
#include "test_rpc/rpc_dispatcher.h"

int main(int argc, char** argv) {
  using namespace ssf2t::test_rpc;
  using ssf2t::test_rpc::testing::FakeBridgeOptions;
  using ssf2t::test_rpc::testing::FakeRuntimeBridge;

  uint16_t port = 0;
  std::filesystem::path port_file;
  std::string token;
  std::filesystem::path log_file;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg.starts_with("--test_rpc_port=")) {
      port = static_cast<uint16_t>(std::atoi(std::string(arg.substr(16)).c_str()));
    } else if (arg.starts_with("--test_rpc_port_file=")) {
      port_file = std::string(arg.substr(21));
    } else if (arg.starts_with("--test_rpc_token=")) {
      token = std::string(arg.substr(17));
    } else if (arg.starts_with("--log_file=")) {
      log_file = std::string(arg.substr(11));
    }
  }

  if (!log_file.empty()) {
    std::error_code ec;
    if (!log_file.parent_path().empty()) std::filesystem::create_directories(log_file.parent_path(), ec);
    std::ofstream out(log_file, std::ios::binary | std::ios::trunc);
    out << "cpp_fake_game_boot_1\ncpp_fake_game_boot_2\n";
  }

  std::atomic<bool> quit{false};
  FakeBridgeOptions opts;
  opts.build_info.version = "0.4.0-crosslang";
  opts.build_info.build_config = "TestRpc";
  opts.build_info.guest = GuestImageKind::kBase013;
  opts.build_info.pid = 7777;
  opts.build_info.uptime_ms = 1234;
  opts.memory = {0xDE, 0xAD, 0xBE, 0xEF, 0x11, 0x22, 0x33, 0x44};
  opts.frame_rgba = {20, 140, 220, 255};
  opts.log_lines = {"cpp_log_1", "cpp_log_2", "cpp_log_3"};
  opts.checksum_prefix = 0x55AA0000u;
  opts.on_quit = [&quit] { quit.store(true); };

  FakeRuntimeBridge bridge(std::move(opts));
  RpcDispatcherConfig dcfg;
  dcfg.auth_token = token;
  RpcDispatcher dispatcher(bridge, dcfg);
  bridge.SetDispatcher(&dispatcher);
  dispatcher.OnFrameTick(bridge.ReadState());

  LoopbackServer server;
  LoopbackServerConfig scfg;
  scfg.port = port;
  scfg.port_file = port_file;
  std::string err;
  if (!server.Start(scfg, [&](std::string_view line) { return dispatcher.HandleLine(line); }, &err)) {
    std::fprintf(stderr, "LoopbackServer start failed: %s\n", err.c_str());
    return 1;
  }

  while (!quit.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  dispatcher.CancelWaiters();
  server.Stop();
  return 0;
}
