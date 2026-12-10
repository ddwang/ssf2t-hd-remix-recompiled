#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>

#include "test_rpc/contracts.h"

namespace ssf2t::test_rpc {

struct LoopbackServerConfig {
  uint16_t port = 0;                          // 0 = OS-assigned ephemeral port
  std::filesystem::path port_file;            // optional: atomically write bound port as ASCII integer
  size_t max_line_bytes = kMaxNdjsonLineBytes;  // lines exceeding this close the connection
  int io_timeout_ms = 2000;                   // socket recv/accept poll timeout
  std::function<void()> after_line;           // optional: runs on the I/O thread after each line's reply is sent
};

// Cross-platform (WinSock2 / POSIX) loopback-only (127.0.0.1) NDJSON TCP server.
// Each received '\n'-terminated line is passed to `LineHandler`; if the handler returns a non-empty string,
// that string plus '\n' is sent back to the client.
class LoopbackServer {
 public:
  using LineHandler = std::function<std::string(std::string_view line)>;

  LoopbackServer() = default;
  ~LoopbackServer();

  LoopbackServer(const LoopbackServer&) = delete;
  LoopbackServer& operator=(const LoopbackServer&) = delete;

  // Starts listening on 127.0.0.1:<config.port> and spawns the background I/O thread.
  // Returns false and populates `error` on bind/listen failure.
  bool Start(const LoopbackServerConfig& config, LineHandler handler, std::string* error = nullptr);

  // Stops the background thread, closes the listening socket, and removes port_file if created.
  // Safe to call multiple times or when not started.
  void Stop();

  bool IsRunning() const { return running_.load(); }
  uint16_t BoundPort() const { return bound_port_.load(); }

 private:
  void RunLoop();
  void HandleClient(intptr_t client_socket);

  LoopbackServerConfig config_{};
  LineHandler handler_;
  std::atomic<bool> running_{false};
  std::atomic<bool> stop_requested_{false};
  std::atomic<uint16_t> bound_port_{0};
  intptr_t listen_socket_ = -1;
  std::thread thread_;
};

}  // namespace ssf2t::test_rpc
