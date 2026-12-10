#pragma once

// Shared loopback TCP client helpers for the Test RPC server/dispatcher tests,
// following the tests/test_rpc_fake_bridge.h precedent.

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <cstdint>
#include <string>

namespace ssf2t::test_rpc::testing {

#if defined(_WIN32)
using Sock = SOCKET;
inline constexpr Sock kBadSock = INVALID_SOCKET;
inline void CloseSock(Sock s) { closesocket(s); }
#else
using Sock = int;
inline constexpr Sock kBadSock = -1;
inline void CloseSock(Sock s) { close(s); }
#endif

inline void InitSocketsForTest() {
#if defined(_WIN32)
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
}

inline Sock ConnectLoopback(uint16_t port) {
  Sock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kBadSock) return kBadSock;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    CloseSock(s);
    return kBadSock;
  }
  return s;
}

// Sends one NDJSON line and reads the reply line (without its terminator).
// Returns an empty string when the send fails or the peer closes without replying.
inline std::string SendLineAndReadReply(Sock s, const std::string& line) {
  const std::string wire = line + "\n";
  size_t sent = 0;
  while (sent < wire.size()) {
    const auto n = send(s, wire.data() + sent, int(wire.size() - sent), 0);
    if (n <= 0) return {};
    sent += size_t(n);
  }
  std::string reply;
  char ch = 0;
  while (true) {
    const auto n = recv(s, &ch, 1, 0);
    if (n <= 0) break;
    if (ch == '\n') break;
    if (ch != '\r') reply.push_back(ch);
  }
  return reply;
}

}  // namespace ssf2t::test_rpc::testing
