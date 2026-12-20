#ifndef KV_CLUSTER_MANAGER_HPP
#define KV_CLUSTER_MANAGER_HPP

#include <string>
#include <utility>
#include <vector>

// Knows which other nodes exist. Just a list of host:port pairs.
class ClusterManager {
public:
    using Peer = std::pair<std::string, int>;

    ClusterManager() = default;
    explicit ClusterManager(const std::vector<Peer>& peers);

    // Parses "127.0.0.1:12346,127.0.0.1:12347". Throws std::invalid_argument on a bad entry.
    static ClusterManager parse(const std::string& peer_list);

    const std::vector<Peer>& get_peers() const;

private:
    std::vector<Peer> peer_addresses;
};

#endif // KV_CLUSTER_MANAGER_HPP
