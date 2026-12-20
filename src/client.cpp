#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include <iostream>
#include <string>

// Read from the socket until one full line (ending in '\n') has arrived.
static bool read_line(SOCKET s, std::string& pending, std::string& line) {
  while (true) {
    size_t nl = pending.find('\n');
    if (nl != std::string::npos) {
      line = pending.substr(0, nl);
      pending.erase(0, nl + 1);
      return true;
    }
    char buf[1024];
    int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) return false;
    pending.append(buf, static_cast<size_t>(n));
  }
}

int main(int argc, char* argv[]) {
  std::string ip = (argc > 1) ? argv[1] : "127.0.0.1";
  int port = (argc > 2) ? std::stoi(argv[2]) : 12345;

  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::cerr << "WSAStartup failed\n";
    return 1;
  }

  SOCKET sock = socket(AF_INET, SOCK_STREAM, 0);
  if (sock == INVALID_SOCKET) {
    std::cerr << "socket() failed\n";
    WSACleanup();
    return 1;
  }

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<u_short>(port));
  if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
    std::cerr << "Invalid IP address: " << ip << "\n";
    closesocket(sock);
    WSACleanup();
    return 1;
  }

  if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
    std::cerr << "Could not connect to " << ip << ":" << port << "\n";
    closesocket(sock);
    WSACleanup();
    return 1;
  }

  std::string input, pending, reply;
  while (std::cout << "> ", std::getline(std::cin, input)) {
    if (input.empty()) continue;
    std::string out = input + "\n";
    if (send(sock, out.c_str(), static_cast<int>(out.size()), 0) == SOCKET_ERROR) break;

    if (input == "QUIT") break;  // the server closes without replying to QUIT

    if (!read_line(sock, pending, reply)) {
      std::cout << "Server closed the connection.\n";
      break;
    }
    std::cout << reply << "\n";
  }

  closesocket(sock);
  WSACleanup();
  return 0;
}
