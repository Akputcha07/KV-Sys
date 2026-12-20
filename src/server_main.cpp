#include "server.hpp"

#include <exception>
#include <iostream>
#include <string>

// Usage: kvstore_server [port] [peers] [log_path]
//   peers     comma-separated host:port list, e.g. 127.0.0.1:12346,127.0.0.1:12347
//   log_path  defaults to logs/store_<port>.log so nodes on one machine don't share a log
int main(int argc, char* argv[]) {
  try {
    int port = (argc > 1) ? std::stoi(argv[1]) : 12345;
    ClusterManager cluster = (argc > 2) ? ClusterManager::parse(argv[2]) : ClusterManager();
    std::string log_path = (argc > 3) ? argv[3] : "logs/store_" + std::to_string(port) + ".log";

    KVServer server(port, log_path, cluster);
    server.run();
  } catch (const std::exception& e) {
    std::cerr << "Error: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
