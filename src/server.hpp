#ifndef KV_SERVER_HPP
#define KV_SERVER_HPP

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "cluster_manager.hpp"
#include "kvstore.hpp"

class KVServer {
public:
    KVServer(int port,
             const std::string& store_file = "logs/store.log",
             const ClusterManager& cluster = ClusterManager());
    void run();

private:
    int port;                 // this node's ID
    KVStore store;
    ClusterManager cluster;

    // Leader election. Nodes are ranked by (version, port): the node holding the most data wins,
    // and the port only breaks ties. A node may only lead if it can reach a majority of the cluster.
    std::atomic<int> leader_id{-1};                // -1 = no leader known
    std::atomic<bool> election_in_progress{false};
    std::atomic<long long> election_started_ms{0};

    // Serialises client writes, so the leader applies them in the same order it replicates them.
    std::mutex write_mu;

    void handle_client(SOCKET client_socket);

    // Ask every peer the same question at once; the result has one entry per peer
    // (std::nullopt = that peer didn't answer).
    std::vector<std::optional<std::string>> ask_peers(const std::string& cmd);
    int majority() const;   // how many nodes (counting this one) make a majority

    // Replicates `repl_cmd` to the peers and only applies it here if a majority has it.
    // Returns the reply line to send the client ("OK\n", "NO_QUORUM\n", ...).
    std::string commit(const std::string& repl_cmd, const std::function<void()>& apply);

    void trigger_election();                       // starts one in the background, if none is running
    void start_election();                         // runs the election (caller already set the flag)
    void declare_leader();
    void heartbeat_loop();
    const ClusterManager::Peer* find_peer(int id) const;

    // Catch-up: copy another node's state over ours, but only if it has at least as much data.
    enum class SyncResult { Synced, Unchanged, PeerBehind, Failed };
    SyncResult sync_from(const ClusterManager::Peer& peer);
    void sync_at_startup();
};

#endif // KV_SERVER_HPP
