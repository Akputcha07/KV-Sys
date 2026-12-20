#include "peer_communicator.hpp"

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

// Requires WSAStartup to have been called already (KVServer::run does that).
std::optional<std::string> PeerCommunicator::request(const std::string& host, int port, const std::string& cmd,
                                                     int timeout_ms) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
    return std::nullopt;
  }

  SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (s == INVALID_SOCKET) {
    freeaddrinfo(res);
    return std::nullopt;
  }

  // Don't let a stuck peer freeze whatever triggered this call.
  DWORD timeout = static_cast<DWORD>(timeout_ms);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

  // Windows can take ~2 s to report a refused connection, which would make every dead peer slow.
  // Connect in non-blocking mode and give up after 500 ms instead (plenty for a LAN or localhost).
  u_long nonblocking = 1;
  ioctlsocket(s, FIONBIO, &nonblocking);
  bool ok = true;
  if (connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen)) == SOCKET_ERROR) {
    ok = false;
    if (WSAGetLastError() == WSAEWOULDBLOCK) {
      fd_set writable, failed;
      FD_ZERO(&writable);
      FD_ZERO(&failed);
      FD_SET(s, &writable);
      FD_SET(s, &failed);
      timeval tv{0, 500 * 1000};
      if (select(0, nullptr, &writable, &failed, &tv) > 0 && FD_ISSET(s, &writable)) {
        int err = 0;
        int len = sizeof(err);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
        ok = (err == 0);
      }
    }
  }
  freeaddrinfo(res);
  nonblocking = 0;
  ioctlsocket(s, FIONBIO, &nonblocking);  // back to blocking, with the send/receive timeouts above
  if (!ok) {
    closesocket(s);
    return std::nullopt;
  }

  std::string line = cmd + "\n";
  size_t sent = 0;
  while (ok && sent < line.size()) {
    int n = send(s, line.c_str() + sent, static_cast<int>(line.size() - sent), 0);
    if (n == SOCKET_ERROR) ok = false;
    else sent += static_cast<size_t>(n);
  }

  std::string reply;
  bool got_reply = false;
  if (ok) {
    // Say we're done sending, then read the peer's reply. Closing straight away
    // can reset the connection before the peer has read the command.
    shutdown(s, SD_SEND);
    char buf[256];
    int n;
    while ((n = recv(s, buf, sizeof(buf), 0)) > 0) {
      reply.append(buf, static_cast<size_t>(n));
    }
    size_t nl = reply.find('\n');
    if (nl != std::string::npos) {
      reply.erase(nl);
      got_reply = true;
    }
    if (got_reply && !reply.empty() && reply.back() == '\r') reply.pop_back();
  }

  closesocket(s);
  if (!got_reply) return std::nullopt;
  return reply;
}

bool PeerCommunicator::send_command(const std::string& host, int port, const std::string& cmd) {
  return request(host, port, cmd).has_value();
}
