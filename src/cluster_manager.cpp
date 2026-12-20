#include "cluster_manager.hpp"

#include <sstream>
#include <stdexcept>

ClusterManager::ClusterManager(const std::vector<Peer>& peers) : peer_addresses(peers) {}

const std::vector<ClusterManager::Peer>& ClusterManager::get_peers() const {
    return peer_addresses;
}

ClusterManager ClusterManager::parse(const std::string& peer_list) {
    std::vector<Peer> peers;
    std::istringstream list(peer_list);
    std::string entry;
    while (std::getline(list, entry, ',')) {
        if (entry.empty()) continue;
        size_t colon = entry.rfind(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 == entry.size()) {
            throw std::invalid_argument("bad peer '" + entry + "', expected host:port");
        }
        int port = std::stoi(entry.substr(colon + 1));
        peers.emplace_back(entry.substr(0, colon), port);
    }
    return ClusterManager(peers);
}
