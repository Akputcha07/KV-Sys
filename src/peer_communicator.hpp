#ifndef KV_PEER_COMMUNICATOR_HPP
#define KV_PEER_COMMUNICATOR_HPP

#include <optional>
#include <string>

// Talks to another node over a short-lived connection.
// No retries: if the peer is down or slow, the call just reports failure.
class PeerCommunicator {
public:
    // Sends one command and returns the peer's one-line reply (without the newline),
    // or std::nullopt if the peer couldn't be reached or didn't answer.
    static std::optional<std::string> request(const std::string& host, int port, const std::string& cmd,
                                              int timeout_ms = 1000);

    // Fire and forget: true if the peer answered at all, false if it couldn't be reached.
    static bool send_command(const std::string& host, int port, const std::string& cmd);
};

#endif // KV_PEER_COMMUNICATOR_HPP
