#include "kvstore.hpp"
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <sstream>


KVStore::KVStore(const std::string& path) : logPath(path) {
    // Make sure a folder like "logs/" exists, otherwise the first write fails.
    auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);
    load_from_log();
}

void KVStore::put(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lock(mtx);
    append_log("PUT", key, value);
    dict[key] = value;
    ++ver;
}

std::optional<std::string> KVStore::get(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mtx);
    auto it = dict.find(key);
    if (it == dict.end()) return std::nullopt;
    return it->second;
}

bool KVStore::del(const std::string& key) {
    std::lock_guard<std::mutex> lock(mtx);
    if (dict.count(key) == 0) return false;
    append_log("DEL", key, "");
    dict.erase(key);
    ++ver;
    return true;
}

uint64_t KVStore::version() const {
    std::lock_guard<std::mutex> lock(mtx);
    return ver;
}

KVStore::Snapshot KVStore::snapshot(uint64_t* version_out) const {
    std::lock_guard<std::mutex> lock(mtx);
    if (version_out) *version_out = ver;
    return dict;
}

bool KVStore::replace_all(const Snapshot& data, uint64_t new_version) {
    std::lock_guard<std::mutex> lock(mtx);
    if (data == dict && new_version == ver) return false;

    // Write the new log beside the old one, then swap it in, so a crash halfway
    // never leaves us with a half-written log. The last line records the version.
    const std::string tmpPath = logPath + ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::trunc);
        if (!out) throw std::runtime_error("Failed to open " + tmpPath);
        for (const auto& [key, value] : data) {
            out << "PUT " << key << ' ' << value << '\n';
        }
        // After the PUT lines, so on reload it overrides the count those lines add up to.
        out << "VERSION " << new_version << '\n';
        out.flush();
        if (!out) throw std::runtime_error("Failed to write " + tmpPath);
    }
    std::filesystem::rename(tmpPath, logPath);  // replaces the old log
    dict = data;
    ver = new_version;
    return true;
}

void KVStore::append_log(const std::string& op, const std::string& key, const std::string& value){
    std::ofstream file(logPath, std::ios::app);
    if(!file){
        throw std::runtime_error("Failed to open " + logPath);
    } else {
        file << op << ' ' << key << ' ' << value << '\n';
    }
}

void KVStore::load_from_log(){
    std::string line;
    std::ifstream in(logPath);

    while(std::getline(in, line)){
        std::istringstream iss(line);
        std::string op, key, value;
        iss >> op >> key;

        if(op == "VERSION"){
            ver = std::stoull(key);  // written by replace_all, after its PUT lines: the true version from here on
        } else if(op == "PUT"){
            iss >> value;
            dict[key] = value;
            ++ver;
        } else if(op == "DEL"){
            dict.erase(key);
            ++ver;
        }
    }
}