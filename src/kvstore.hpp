#ifndef KV_STORE_HPP
#define KV_STORE_HPP

#pragma once
#include <optional>
#include <string>
#include <cstdint>
#include <mutex>
#include <unordered_map>

class KVStore {
public:
    explicit KVStore(const std::string& path = "kvstore.log");
    void put(const std::string& key, const std::string& value);
    std::optional<std::string> get(const std::string& key) const;
    bool del(const std::string& key);

    using Snapshot = std::unordered_map<std::string, std::string>;

    // How many changes this store has applied. Nodes compare these to see who has the most data:
    // it is saved in the log, so it survives a restart.
    uint64_t version() const;

    // A copy of everything currently stored (used to send our state to another node).
    // If `version_out` is given, it receives the version that matches the copy.
    Snapshot snapshot(uint64_t* version_out = nullptr) const;

    // Make our contents and version exactly equal to another node's, and rewrite the log so it
    // survives a restart. Returns false (and touches nothing) if we already match.
    bool replace_all(const Snapshot& data, uint64_t new_version);

private:
    void append_log(const std::string& op, const std::string& key, const std::string& value);
    void load_from_log();

    mutable std::mutex mtx;  // server threads share one store; this keeps them from colliding
    std::unordered_map<std::string, std::string> dict;
    std::string logPath  = "kvstore.log";
    uint64_t ver = 0;
};

#endif // KV_STORE_HPP