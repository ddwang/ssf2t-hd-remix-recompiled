// Cross-platform loopback-only (127.0.0.1) NDJSON TCP server for the test RPC harness.
// Windows uses WinSock2; POSIX uses BSD sockets. Accept and client reads poll in short slices
// so Stop() interrupts cleanly and joins the worker thread without hanging.
#include "test_rpc/loopback_server.h"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>

#if !defined(_WIN32)
#include <cerrno>
#include <poll.h>
#endif

#include "online/net_addr.h"
#include "test_rpc/atomic_file.h"

namespace ssf2t::test_rpc {
namespace {

using SocketHandle = online::net::SocketHandle;
constexpr SocketHandle kInvalidSocket = online::net::kNoSocket;
void CloseSocket(SocketHandle socket_handle) { online::net::CloseSocket(socket_handle); }

constexpr int kPollSliceMs = 50;

// Returns >0 if readable, 0 on timeout, <0 on error (retrying EINTR internally on POSIX).
int PollReadable(SocketHandle fd, int timeout_ms) {
  pollfd pfd{};
  pfd.fd = fd;
  pfd.events = POLLIN;
#if defined(_WIN32)
  const int ready = WSAPoll(&pfd, 1, timeout_ms);
#else
  int ready = 0;
  do {
    ready = poll(&pfd, 1, timeout_ms);
  } while (ready < 0 && errno == EINTR);
#endif
  if (ready <= 0) return ready;
  return (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0 ? 1 : 0;
}

}  // namespace

LoopbackServer::~LoopbackServer() { Stop(); }

bool LoopbackServer::Start(const LoopbackServerConfig& config, LineHandler handler, std::string* error) {
  if (running_.load()) {
    if (error != nullptr) *error = "LoopbackServer is already running";
    return false;
  }

  config_ = config;
  handler_ = std::move(handler);
  stop_requested_.store(false);
  bound_port_.store(0);

  if (!online::net::SocketsReady()) {
    if (error != nullptr) *error = "WSAStartup failed";
    return false;
  }

  SocketHandle fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  auto fail = [&](const std::string& message) {
    if (fd != kInvalidSocket) CloseSocket(fd);
    if (error != nullptr) *error = message;
    return false;
  };
  if (fd == kInvalidSocket) {
    return fail("socket() failed");
  }

  const int reuse = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(config.port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    return fail("bind(127.0.0.1:" + std::to_string(config.port) + ") failed");
  }
  if (::listen(fd, 16) != 0) {
    return fail("listen() failed");
  }

  sockaddr_in bound{};
  socklen_t bound_len = sizeof(bound);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
    bound_port_.store(ntohs(bound.sin_port));
  } else {
    bound_port_.store(config.port);
  }

  if (!config.port_file.empty()) {
    const std::string text = std::to_string(bound_port_.load()) + "\n";
    std::string file_error;
    if (!WriteFileAtomic(config.port_file, text.data(), text.size(), nullptr, 0, &file_error)) {
      return fail(file_error);
    }
  }

  listen_socket_ = static_cast<intptr_t>(fd);
  running_.store(true);
  thread_ = std::thread(&LoopbackServer::RunLoop, this);
  return true;
}

void LoopbackServer::Stop() {
  stop_requested_.store(true);
  running_.store(false);

  if (thread_.joinable()) {
    thread_.join();
  }

  if (!config_.port_file.empty()) {
    std::error_code ec;
    std::filesystem::remove(config_.port_file, ec);
  }
}

void LoopbackServer::RunLoop() {
  const SocketHandle fd = static_cast<SocketHandle>(listen_socket_);
  while (!stop_requested_.load() && fd != kInvalidSocket) {
    if (PollReadable(fd, kPollSliceMs) <= 0) {
      continue;
    }

    sockaddr_in client_addr{};
    socklen_t client_len = sizeof(client_addr);
    const SocketHandle client = ::accept(fd, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
    if (client == kInvalidSocket) {
      continue;
    }

    HandleClient(static_cast<intptr_t>(client));
    CloseSocket(client);
  }

  if (fd != kInvalidSocket) {
    CloseSocket(fd);
    listen_socket_ = -1;
  }
  running_.store(false);
}

void LoopbackServer::HandleClient(intptr_t client_socket) {
  const SocketHandle client = static_cast<SocketHandle>(client_socket);

  const int timeout_ms = config_.io_timeout_ms > 0 ? config_.io_timeout_ms : 1;
#if defined(_WIN32)
  const DWORD recv_timeout = static_cast<DWORD>(timeout_ms);
  ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recv_timeout), sizeof(recv_timeout));
#else
  timeval recv_timeout{};
  recv_timeout.tv_sec = timeout_ms / 1000;
  recv_timeout.tv_usec = static_cast<long>((timeout_ms % 1000) * 1000);
  ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &recv_timeout, sizeof(recv_timeout));
#endif

  std::string buffer;
  size_t scan_pos = 0;
  char chunk[4096];

  while (!stop_requested_.load()) {
    const int ready = PollReadable(client, kPollSliceMs);
    if (ready == 0) continue;
    if (ready < 0) break;

    const auto received = ::recv(client, chunk, static_cast<int>(sizeof(chunk)), 0);
#if !defined(_WIN32)
    if (received < 0 && errno == EINTR) continue;
#endif
    if (received <= 0) break;

    buffer.append(chunk, static_cast<size_t>(received));

    size_t offset = 0;
    for (;;) {
      const size_t newline = buffer.find('\n', scan_pos);
      if (newline == std::string::npos) {
        if (buffer.size() - offset > config_.max_line_bytes) {
          return;  // oversized line: drop the connection
        }
        break;
      }

      size_t line_end = newline;
      if (line_end > offset && buffer[line_end - 1] == '\r') {
        --line_end;
      }
      const size_t line_len = line_end - offset;
      if (line_len > config_.max_line_bytes) {
        return;  // oversized line: drop the connection
      }

      const std::string_view line(buffer.data() + offset, line_len);
      offset = newline + 1;
      scan_pos = offset;

      std::string reply;
      if (handler_) {
        try {
          reply = handler_(line);
        } catch (...) {
          return;  // never let a handler exception escape the I/O thread
        }
      }
      if (reply.empty()) {
        continue;
      }

      reply.push_back('\n');
      size_t sent = 0;
      while (sent < reply.size()) {
        const auto written = ::send(client, reply.data() + sent, static_cast<int>(reply.size() - sent), 0);
        if (written <= 0) return;
        sent += static_cast<size_t>(written);
      }
    }

    if (offset == buffer.size()) {
      buffer.clear();
    } else if (offset > 0) {
      buffer.erase(0, offset);
    }
    scan_pos = buffer.size();
  }
}

}  // namespace ssf2t::test_rpc
