#include "server.hpp"

#include <chrono>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "peer_communicator.hpp"

static long long now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

KVServer::KVServer(int port, const std::string& store_file, const ClusterManager& cluster)
    : port(port), store(store_file), cluster(cluster) {}

const ClusterManager::Peer* KVServer::find_peer(int id) const {
  for (const auto& peer : cluster.get_peers()) {
    if (peer.second == id) return &peer;
  }
  return nullptr;
}

// ---- Cluster helpers --------------------------------------------------------------------

int KVServer::majority() const {
  int nodes = static_cast<int>(cluster.get_peers().size()) + 1;
  return nodes / 2 + 1;
}

// Rank for elections: more data wins; the port breaks ties. True if (v1, id1) beats (v2, id2).
static bool outranks(uint64_t v1, int id1, uint64_t v2, int id2) {
  return v1 != v2 ? v1 > v2 : id1 > id2;
}

// Talks to all peers in parallel, so one dead peer doesn't delay the others.
std::vector<std::optional<std::string>> KVServer::ask_peers(const std::string& cmd) {
  const auto& peers = cluster.get_peers();
  std::vector<std::optional<std::string>> replies(peers.size());
  std::vector<std::thread> threads;
  for (size_t i = 0; i < peers.size(); ++i) {
    threads.emplace_back([&, i] {
      replies[i] = PeerCommunicator::request(peers[i].first, peers[i].second, cmd);
    });
  }
  for (auto& t : threads) t.join();
  return replies;
}

// A write is acknowledged only once a majority of the cluster (this node included) has it.
// We replicate FIRST and apply here SECOND: if the majority isn't there, nothing is applied,
// so a node cut off from the others can't pile up writes that nobody else has.
std::string KVServer::commit(const std::string& repl_cmd, const std::function<void()>& apply) {
  int acks = 1;  // ourselves
  for (const auto& reply : ask_peers(repl_cmd)) {
    if (reply && *reply == "OK") ++acks;
  }
  if (acks < majority()) {
    return "NO_QUORUM\n";
  }
  apply();
  return "OK\n";
}

// ---- Leader election (Bully algorithm, ranked by how much data a node has) --------------

// Only one election at a time per node: the atomic exchange lets exactly one caller win.
void KVServer::trigger_election() {
  if (election_in_progress.exchange(true)) return;
  election_started_ms = now_ms();
  std::thread(&KVServer::start_election, this).detach();
}

void KVServer::start_election() {
  uint64_t my_version = store.version();
  std::cout << "[node " << port << "] starting election (version " << my_version << ")" << std::endl;

  // Ask EVERY peer, not just higher IDs: a node with a lower ID may hold more data.
  // A peer answers OK if it outranks us (and then runs its own election), NO if it doesn't.
  int reachable = 0;
  bool higher_responded = false;
  for (const auto& reply : ask_peers("ELECTION " + std::to_string(port) + " " + std::to_string(my_version))) {
    if (!reply) continue;
    ++reachable;
    if (*reply == "OK") higher_responded = true;
  }

  if (higher_responded) {
    std::cout << "[node " << port << "] a better-ranked node is alive, waiting for its COORDINATOR" << std::endl;
    // election_in_progress stays true until COORDINATOR arrives (or heartbeat_loop times it out).
  } else if (1 + reachable >= majority()) {
    declare_leader();
  } else {
    // Cut off from the rest: leading would mean accepting writes nobody else can see.
    std::cout << "[node " << port << "] can only reach " << reachable << " peer(s), no majority: not leading" << std::endl;
    election_in_progress = false;  // the heartbeat will try again
  }
}

void KVServer::declare_leader() {
  leader_id = port;
  election_in_progress = false;
  uint64_t version = store.version();
  std::cout << "[node " << port << "] I am the leader (version " << version << ")" << std::endl;
  ask_peers("COORDINATOR " + std::to_string(port) + " " + std::to_string(version));
}

// ---- Catch-up sync ----------------------------------------------------------------------

// Ask a peer for everything it has ("DUMP": "<version> key value key value ...") and make our
// store match. We only copy from a peer that has at least as much data as we do: never go backwards.
KVServer::SyncResult KVServer::sync_from(const ClusterManager::Peer& peer) {
  auto reply = PeerCommunicator::request(peer.first, peer.second, "DUMP");
  if (!reply) return SyncResult::Failed;

  std::istringstream in(*reply);
  uint64_t peer_version = 0;
  if (!(in >> peer_version)) return SyncResult::Failed;
  if (peer_version < store.version()) return SyncResult::PeerBehind;

  KVStore::Snapshot data;
  std::string key, value;
  while (in >> key >> value) {
    data[key] = value;
  }

  if (!store.replace_all(data, peer_version)) return SyncResult::Unchanged;
  std::cout << "[node " << port << "] synced " << data.size() << " keys (version " << peer_version
            << ") from " << peer.second << std::endl;
  return SyncResult::Synced;
}

// Before joining an election, a (re)starting node copies the current leader's data, if the leader
// has at least as much as we do. If nobody is leading yet, there is nothing to copy.
void KVServer::sync_at_startup() {
  for (const auto& peer : cluster.get_peers()) {
    auto who = PeerCommunicator::request(peer.first, peer.second, "WHO_LEADER");
    if (who && *who == std::to_string(peer.second)) {  // this peer says it is the leader
      sync_from(peer);
      return;
    }
  }
}

// Every 3 seconds: make sure there is a leader, and that the leader is still answering.
void KVServer::heartbeat_loop() {
  sync_at_startup();   // catch up on anything we missed while we were down
  trigger_election();  // then find out who leads (or become leader)

  while (true) {
    std::this_thread::sleep_for(std::chrono::seconds(3));

    // An election that never got its COORDINATOR (the better node died mid-election): give up and retry.
    if (election_in_progress && now_ms() - election_started_ms > 10000) {
      std::cout << "[node " << port << "] election timed out, retrying" << std::endl;
      election_in_progress = false;
      leader_id = -1;
    }

    int leader = leader_id;
    if (leader == -1) {
      trigger_election();
    } else if (leader != port) {
      const auto* peer = find_peer(leader);
      auto reply = peer ? PeerCommunicator::request(peer->first, peer->second, "PING") : std::nullopt;
      if (!reply || *reply != "PONG") {
        std::cout << "[node " << port << "] leader " << leader << " is not answering" << std::endl;
        int expected = leader;
        leader_id.compare_exchange_strong(expected, -1);  // only if it wasn't already replaced
        trigger_election();
      } else if (sync_from(*peer) == SyncResult::PeerBehind) {
        // The leader has less data than we do (it came back stale). We outrank it: take over.
        std::cout << "[node " << port << "] the leader is behind me, challenging it" << std::endl;
        trigger_election();
      }
    }
  }
}

// send() may write fewer bytes than asked, so loop until everything is out.
static bool send_all(SOCKET s, const std::string& data) {
  size_t sent = 0;
  while (sent < data.size()) {
    int n = send(s, data.c_str() + sent, static_cast<int>(data.size() - sent), 0);
    if (n == SOCKET_ERROR) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

void KVServer::run() {
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    throw std::runtime_error("WSAStartup failed");
  }

  SOCKET server_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd == INVALID_SOCKET) {
    WSACleanup();
    throw std::runtime_error("socket() failed");
  }

  // Lets you restart the server right away without "address already in use".
  int yes = 1;
  setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(static_cast<u_short>(port));

  if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
    closesocket(server_fd);
    WSACleanup();
    throw std::runtime_error("bind() failed on port " + std::to_string(port));
  }
  if (listen(server_fd, SOMAXCONN) == SOCKET_ERROR) {
    closesocket(server_fd);
    WSACleanup();
    throw std::runtime_error("listen() failed");
  }

  std::cout << "KVServer listening on port " << port << "..." << std::endl;

  std::thread(&KVServer::heartbeat_loop, this).detach();

  while (true) {
    SOCKET client_socket = accept(server_fd, nullptr, nullptr);
    if (client_socket == INVALID_SOCKET) continue;
    std::thread(&KVServer::handle_client, this, client_socket).detach();
  }
}

void KVServer::handle_client(SOCKET client_socket) {
  char buffer[1024];
  std::string pending;  // bytes received but not yet a full line

  bool open = true;
  while (open) {
    int valread = recv(client_socket, buffer, sizeof(buffer), 0);
    if (valread <= 0) break;
    pending.append(buffer, static_cast<size_t>(valread));

    // TCP is a stream: one recv can hold half a command or several commands.
    // Handle only complete lines, and keep the remainder for next time.
    size_t newline;
    while (open && (newline = pending.find('\n')) != std::string::npos) {
      std::string line = pending.substr(0, newline);
      pending.erase(0, newline + 1);
      if (!line.empty() && line.back() == '\r') line.pop_back();  // telnet / PowerShell send \r\n
      if (line.empty()) continue;

      std::istringstream iss(line);
      std::string cmd, key, value;
      iss >> cmd >> key;

      // Writes only go through the leader. Others tell the client who to ask.
      auto not_leader = [&]() {
        if (leader_id == -1) trigger_election();
        return "NOT_LEADER " + std::to_string(leader_id.load()) + "\n";
      };

      std::string response;
      if (cmd == "PUT") {
        iss >> value;
        if (key.empty() || value.empty()) {
          response = "ERROR USAGE: PUT <key> <value>\n";
        } else if (leader_id != port) {
          response = not_leader();
        } else {
          std::lock_guard<std::mutex> write_lock(write_mu);
          if (leader_id != port) {
            response = not_leader();
          } else {
            response = commit("REPL_PUT " + key + " " + value, [&] { store.put(key, value); });
          }
        }
      } else if (cmd == "GET") {
        if (key.empty()) {
          response = "ERROR USAGE: GET <key>\n";
        } else {
          auto val = store.get(key);
          response = (val ? *val : "NOT_FOUND") + std::string("\n");
        }
      } else if (cmd == "DEL") {
        if (key.empty()) {
          response = "ERROR USAGE: DEL <key>\n";
        } else if (leader_id != port) {
          response = not_leader();
        } else {
          std::lock_guard<std::mutex> write_lock(write_mu);
          if (leader_id != port) {
            response = not_leader();
          } else if (!store.get(key)) {
            response = "NOT_FOUND\n";
          } else {
            response = commit("REPL_DEL " + key, [&] { store.del(key); });
          }
        }
      } else if (cmd == "REPL_PUT") {
        // From the leader: apply it. Never forwarded again, or nodes would echo forever.
        iss >> value;
        if (key.empty() || value.empty()) {
          response = "ERROR USAGE: REPL_PUT <key> <value>\n";
        } else {
          store.put(key, value);
          response = "OK\n";
        }
      } else if (cmd == "REPL_DEL") {
        if (key.empty()) {
          response = "ERROR USAGE: REPL_DEL <key>\n";
        } else {
          store.del(key);
          response = "OK\n";
        }
      } else if (cmd == "ELECTION") {
        // "ELECTION <id> <version>": a node is asking whether anyone outranks it. If we do, say OK and
        // take over by running our own election (the "bully" part). Answer first, so the sender isn't left waiting.
        int sender_id = -1;
        uint64_t sender_version = 0;
        iss >> value;
        try {
          sender_id = std::stoi(key);
          sender_version = std::stoull(value);
        } catch (...) {}
        if (outranks(store.version(), port, sender_version, sender_id)) {
          response = "OK\n";
          trigger_election();
        } else {
          response = "NO\n";
        }
      } else if (cmd == "COORDINATOR") {
        // "COORDINATOR <id> <version>": a node claims leadership.
        int announced = -1;
        uint64_t announced_version = 0;
        iss >> value;
        try {
          announced = std::stoi(key);
          announced_version = std::stoull(value);
        } catch (...) {}
        if (announced < 0) {
          response = "ERROR USAGE: COORDINATOR <id> <version>\n";
        } else if (outranks(store.version(), port, announced_version, announced)) {
          // The announcer has less data than me (or is lower on a tie): its claim is wrong.
          // Don't accept it; take over with my own election instead.
          std::cout << "[node " << port << "] rejecting COORDINATOR " << announced << " (I outrank it)" << std::endl;
          response = "IGNORED\n";
          if (leader_id == port) {
            leader_id = -1;  // re-announce myself
          }
          trigger_election();
        } else {
          leader_id = announced;
          election_in_progress = false;
          std::cout << "[node " << port << "] leader is now " << leader_id << std::endl;
          response = "OK\n";
        }
      } else if (cmd == "DUMP") {
        // Our whole state on one line: "<version> key value key value ...".
        uint64_t version = 0;
        auto data = store.snapshot(&version);
        std::string all = std::to_string(version);
        for (const auto& [k, v] : data) {
          all += ' ' + k + ' ' + v;
        }
        response = all + "\n";
      } else if (cmd == "PING") {
        response = "PONG\n";
      } else if (cmd == "WHO_LEADER") {
        response = std::to_string(leader_id.load()) + "\n";
      } else if (cmd == "QUIT") {
        open = false;
        break;
      } else {
        response = "ERROR UNKNOWN COMMAND\n";
      }

      if (!send_all(client_socket, response)) {
        open = false;
      }
    }
  }
  closesocket(client_socket);
}
