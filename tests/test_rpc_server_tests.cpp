// Authoritative conformance tests for src/test_rpc/loopback_server.{h,cpp} (W1-net).
// Workers must NOT weaken or delete checks in this file.

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

#include "../tests/test_rpc_socket_client.h"
#include "test_rpc/loopback_server.h"

namespace {

using namespace ssf2t::test_rpc;
using ssf2t::test_rpc::testing::CloseSock;
using ssf2t::test_rpc::testing::ConnectLoopback;
using ssf2t::test_rpc::testing::kBadSock;
using ssf2t::test_rpc::testing::SendLineAndReadReply;
using ssf2t::test_rpc::testing::Sock;
namespace fs = std::filesystem;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

void TestEphemeralBindPortFileAndNdjson() {
  const fs::path port_file = fs::temp_directory_path() / "ssf2t_test_rpc_server_port.txt";
  std::error_code ec;
  fs::remove(port_file, ec);

  LoopbackServer server;
  LoopbackServerConfig cfg;
  cfg.port = 0;
  cfg.port_file = port_file;
  cfg.max_line_bytes = 256;
  cfg.io_timeout_ms = 500;

  std::string err;
  const bool started = server.Start(
      cfg,
      [](std::string_view line) -> std::string {
        if (line == "silent") return {};
        return std::string("echo:") + std::string(line);
      },
      &err);
  Check(started && server.IsRunning() && server.BoundPort() != 0, "server starts on ephemeral port");
  if (!started) return;

  // Verify port file was written with exact port
  {
    std::ifstream in(port_file);
    int file_port = 0;
    in >> file_port;
    Check(file_port == int(server.BoundPort()), "port_file contains exact bound port");
  }

  // Client 1: multiple requests on one persistent connection
  {
    Sock c = ConnectLoopback(server.BoundPort());
    Check(c != kBadSock, "client 1 connects to 127.0.0.1");
    if (c != kBadSock) {
      Check(SendLineAndReadReply(c, "hello") == "echo:hello", "first NDJSON echo");
      Check(SendLineAndReadReply(c, "world") == "echo:world", "second NDJSON echo on same socket");
      CloseSock(c);
    }
  }

  // Client 2: sequential second client after client 1 disconnects
  {
    Sock c = ConnectLoopback(server.BoundPort());
    Check(c != kBadSock, "client 2 connects");
    if (c != kBadSock) {
      Check(SendLineAndReadReply(c, "second-client") == "echo:second-client", "second client echo");
      CloseSock(c);
    }
  }

  // Oversized line must not crash server; subsequent client still works
  {
    Sock c = ConnectLoopback(server.BoundPort());
    if (c != kBadSock) {
      const std::string big(512, 'x');
      const std::string wire = big + "\n";
      send(c, wire.data(), int(wire.size()), 0);
      CloseSock(c);
    }
    Sock c2 = ConnectLoopback(server.BoundPort());
    Check(c2 != kBadSock, "server stays healthy after oversized line");
    if (c2 != kBadSock) {
      Check(SendLineAndReadReply(c2, "alive") == "echo:alive", "server replies after oversized line");
      CloseSock(c2);
    }
  }

  server.Stop();
  Check(!server.IsRunning(), "server stopped cleanly");
  Check(!fs::exists(port_file), "Stop removes port_file");
  server.Stop();  // idempotent
}

// after_line runs once the line's reply is sent, so an action it triggers (the game's quit) never outruns the reply.
// It waits for the client to hold the reply: had it run before the send, the client could not get one meanwhile.
void TestAfterLineRunsAfterReplySent() {
  std::mutex mu;
  std::condition_variable cv;
  bool client_has_reply = false;
  bool reply_came_first = false;
  int calls = 0;

  LoopbackServer server;
  LoopbackServerConfig cfg;
  cfg.io_timeout_ms = 500;
  cfg.after_line = [&] {
    std::unique_lock lock(mu);
    reply_came_first = cv.wait_for(lock, std::chrono::seconds(2), [&] { return client_has_reply; });
    ++calls;
    cv.notify_all();
  };
  std::string err;
  const bool started = server.Start(
      cfg, [](std::string_view line) { return std::string("echo:") + std::string(line); }, &err);
  Check(started, "after_line server starts");
  if (!started) return;

  Sock c = ConnectLoopback(server.BoundPort());
  Check(c != kBadSock, "after_line client connects");
  if (c != kBadSock) {
    Check(SendLineAndReadReply(c, "quit") == "echo:quit", "reply arrives while after_line waits");
    std::unique_lock lock(mu);
    client_has_reply = true;
    cv.notify_all();
    cv.wait_for(lock, std::chrono::seconds(3), [&] { return calls > 0; });
    Check(calls == 1 && reply_came_first, "after_line runs once, after the reply is sent");
    lock.unlock();
    CloseSock(c);
  }
  server.Stop();
}

}  // namespace

int main() {
  ssf2t::test_rpc::testing::InitSocketsForTest();
  TestEphemeralBindPortFileAndNdjson();
  TestAfterLineRunsAfterReplySent();
#if defined(_WIN32)
  WSACleanup();
#endif
  if (g_failures == 0) {
    std::printf("PASS test_rpc_server_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
