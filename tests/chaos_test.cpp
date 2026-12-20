// Fault-injection test for the cluster.
//
// Starts 3 real kvstore_server processes, keeps a client writing the whole time, and repeatedly
// kills a node (the leader, or a random one) and restarts it. At the end, with every node back up,
// it checks the things a replicated store must guarantee:
//
//   1. all nodes agree on one leader
//   2. all nodes hold identical data
//   3. every write the client was told "OK" for is still there        (no acknowledged write lost)
//   4. nothing is there that no client ever tried to write            (no phantom data)
//
// Fault types (--faults):
//   single   one node dies (usually the leader), then comes back          (default)
//   double   the leader and one more node die together: only a minority survives
//   outage   all three die and come back in a random order
//   cascade  two nodes die; the lone survivor keeps taking writes; then IT dies, and the two
//            stale nodes come back first, before the survivor does
//   rolling  one node dies and falls behind; the other two keep committing writes, then BOTH die;
//            the stale node (the highest ID) comes back first, with only one of them
//   all      a random mix of the above
//
// Usage: kvstore_chaos [--server path] [--rounds N] [--seed S] [--dir base_dir]
//                      [--faults single|double|outage|cascade|rolling|all] [--write-ms N]
// Exit code: 0 = all checks passed, 1 = a check failed, 2 = could not run the test.
// The seed is printed so a failing run can be repeated (timing still varies a little).

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "peer_communicator.hpp"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Data = std::map<std::string, std::string>;

static const char* HOST = "127.0.0.1";
static const std::vector<int> PORTS = {12451, 12452, 12453};
static std::string g_server_exe;
static fs::path g_workdir;
static const Clock::time_point g_start = Clock::now();

static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static void say(const std::string& msg) {
  static std::mutex m;
  std::lock_guard<std::mutex> lock(m);
  auto secs = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - g_start).count();
  std::cout << "[" << secs << "s] " << msg << std::endl;
}

// ---- Process control --------------------------------------------------------------------

struct Node {
  int port = 0;
  std::string peers;
  PROCESS_INFORMATION pi{};
  bool alive = false;

  void start() {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    std::string out_path = (g_workdir / ("node_" + std::to_string(port) + ".log")).string();
    HANDLE out = CreateFileA(out_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open " + out_path);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = out;
    si.hStdError = out;

    std::string cmd = "\"" + g_server_exe + "\" " + std::to_string(port) + " " + peers;
    std::vector<char> buf(cmd.begin(), cmd.end());
    buf.push_back('\0');
    std::string cwd = g_workdir.string();  // each node's logs/ folder lives here and survives restarts

    pi = PROCESS_INFORMATION{};
    BOOL ok = CreateProcessA(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                             cwd.c_str(), &si, &pi);
    CloseHandle(out);
    if (!ok) throw std::runtime_error("cannot start " + g_server_exe);
    alive = true;
  }

  void kill() {
    if (!alive) return;
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    alive = false;
  }
};

// ---- Talking to nodes -------------------------------------------------------------------

static std::optional<std::string> ask(int port, const std::string& cmd, int timeout_ms = 1000) {
  return PeerCommunicator::request(HOST, port, cmd, timeout_ms);
}

static std::optional<int> get_leader(int port) {
  auto r = ask(port, "WHO_LEADER");
  if (!r || r->empty()) return std::nullopt;
  try { return std::stoi(*r); } catch (...) { return std::nullopt; }
}

static std::optional<Data> get_dump(int port) {
  auto r = ask(port, "DUMP");
  if (!r) return std::nullopt;
  Data d;
  std::istringstream in(*r);
  unsigned long long version;
  if (!(in >> version)) return std::nullopt;  // the reply starts with the node's version
  std::string k, v;
  while (in >> k >> v) d[k] = v;
  return d;
}

static int highest_port() { return *std::max_element(PORTS.begin(), PORTS.end()); }

// True once every node answers, all agree on one leader (a real node), and all hold identical data.
static bool converged(std::string& why) {
  std::optional<Data> first;
  std::optional<int> agreed;
  for (int p : PORTS) {
    auto leader = get_leader(p);
    if (!leader) { why = "node " + std::to_string(p) + " is not answering"; return false; }
    if (std::find(PORTS.begin(), PORTS.end(), *leader) == PORTS.end()) {
      why = "node " + std::to_string(p) + " has no leader yet (" + std::to_string(*leader) + ")";
      return false;
    }
    if (!agreed) agreed = *leader;
    else if (*leader != *agreed) {
      why = "node " + std::to_string(p) + " thinks the leader is " + std::to_string(*leader) +
            ", others say " + std::to_string(*agreed);
      return false;
    }
    auto d = get_dump(p);
    if (!d) { why = "node " + std::to_string(p) + " would not give its data"; return false; }
    if (!first) first = d;
    else if (*d != *first) { why = "node " + std::to_string(p) + " holds different data"; return false; }
  }
  return true;
}

static bool wait_converged(int timeout_s, std::string& why) {
  auto deadline = Clock::now() + std::chrono::seconds(timeout_s);
  while (Clock::now() < deadline) {
    if (converged(why)) return true;
    sleep_ms(1000);
  }
  return false;
}

// ---- The client that keeps writing -------------------------------------------------------

struct Ledger {
  std::mutex m;
  Data acked;                                             // what we were told OK for (latest per key)
  std::map<std::string, std::set<std::string>> attempted;  // every (key, value) we ever sent
  long long attempts = 0, acks = 0, gave_up = 0;
};

// Sends one PUT, following NOT_LEADER redirects and skipping dead nodes. True only if a node said OK.
static bool put_with_retries(const std::string& key, const std::string& value, int& hint) {
  std::string cmd = "PUT " + key + " " + value;
  int port = hint;
  for (int attempt = 0; attempt < 8; ++attempt) {
    // Patient client: a leader that is replicating to dead peers can take several seconds to answer,
    // and giving up early would hide whether the write was really acknowledged.
    auto r = ask(port, cmd, 15000);
    if (r && *r == "OK") { hint = port; return true; }
    int next = -1;
    if (r && r->rfind("NOT_LEADER ", 0) == 0) {
      try { next = std::stoi(r->substr(11)); } catch (...) {}
    }
    if (next > 0 && std::find(PORTS.begin(), PORTS.end(), next) != PORTS.end() && next != port) {
      port = next;
    } else {
      auto it = std::find(PORTS.begin(), PORTS.end(), port);
      port = PORTS[(static_cast<size_t>(it - PORTS.begin()) + 1) % PORTS.size()];
      sleep_ms(150);  // no leader known yet, or the node is down: give the cluster a moment
    }
  }
  return false;
}

static void writer_loop(Ledger& ledger, std::atomic<bool>& stop, unsigned seed, int write_ms) {
  std::mt19937 rng(seed);
  int hint = PORTS.back();
  long long n = 0, counter = 0;
  while (!stop) {
    std::string key, value;
    if (rng() % 100 < 15) {  // an overwritten key, with an ever-increasing value
      key = "counter";
      value = std::to_string(++counter);
    } else {
      key = "k" + std::to_string(++n);
      value = "v" + std::to_string(n);
    }
    {
      std::lock_guard<std::mutex> lock(ledger.m);
      ledger.attempted[key].insert(value);
      ledger.attempts++;
    }
    bool ok = put_with_retries(key, value, hint);
    {
      std::lock_guard<std::mutex> lock(ledger.m);
      if (ok) { ledger.acked[key] = value; ledger.acks++; }
      else ledger.gave_up++;
    }
    sleep_ms(write_ms);
  }
}

// ---- Final checks -----------------------------------------------------------------------

static int run_checks(Ledger& ledger) {
  int failures = 0;
  auto fail = [&](const std::string& msg) { say("  FAIL: " + msg); failures++; };
  auto pass = [&](const std::string& msg) { say("  PASS: " + msg); };

  // 1 + 2: leader agreement and identical replicas
  std::string why;
  if (converged(why)) {
    pass("all nodes agree on one leader and hold identical data");
  } else {
    fail("cluster did not converge: " + why);
  }

  // The reference copy is the leader's data (the nodes were just checked to be identical).
  int leader_port = get_leader(PORTS.front()).value_or(highest_port());
  auto final_data = get_dump(leader_port);
  if (!final_data) { fail("could not read the leader's data"); return failures + 1; }

  // 3: no acknowledged write lost
  std::vector<std::string> lost;
  {
    std::lock_guard<std::mutex> lock(ledger.m);
    for (const auto& [key, value] : ledger.acked) {
      auto it = final_data->find(key);
      if (it == final_data->end()) { lost.push_back(key + " (acked " + value + ", missing)"); continue; }
      if (key == "counter") {
        // Later increments may legitimately have won, but never an older value.
        if (std::stoll(it->second) < std::stoll(value))
          lost.push_back("counter (acked " + value + ", now " + it->second + ")");
      } else if (it->second != value) {
        lost.push_back(key + " (acked " + value + ", now " + it->second + ")");
      }
    }
  }
  if (lost.empty()) {
    pass("all " + std::to_string(ledger.acked.size()) + " acknowledged keys are present");
  } else {
    fail(std::to_string(lost.size()) + " acknowledged write(s) lost, e.g.:");
    for (size_t i = 0; i < lost.size() && i < 10; ++i) say("        " + lost[i]);
  }

  // 4: no phantom data
  std::vector<std::string> phantoms;
  {
    std::lock_guard<std::mutex> lock(ledger.m);
    for (const auto& [key, value] : *final_data) {
      auto it = ledger.attempted.find(key);
      if (it == ledger.attempted.end() || !it->second.count(value)) phantoms.push_back(key + "=" + value);
    }
  }
  if (phantoms.empty()) {
    pass("no data that nobody wrote");
  } else {
    fail(std::to_string(phantoms.size()) + " entries nobody wrote, e.g. " + phantoms.front());
  }
  return failures;
}

// ---- Main -------------------------------------------------------------------------------

int main(int argc, char* argv[]) {
  int rounds = 4;
  unsigned seed = static_cast<unsigned>(std::chrono::system_clock::now().time_since_epoch().count() % 100000);
  fs::path base = "chaos_runs";
  std::string faults = "single";
  int write_ms = 100;
  g_server_exe = (fs::absolute(fs::path(argv[0])).parent_path() / "kvstore_server.exe").string();

  for (int i = 1; i + 1 < argc; i += 2) {
    std::string flag = argv[i];
    if (flag == "--server") g_server_exe = fs::absolute(argv[i + 1]).string();
    else if (flag == "--rounds") rounds = std::stoi(argv[i + 1]);
    else if (flag == "--seed") seed = static_cast<unsigned>(std::stoul(argv[i + 1]));
    else if (flag == "--dir") base = argv[i + 1];
    else if (flag == "--faults") faults = argv[i + 1];
    else if (flag == "--write-ms") write_ms = std::stoi(argv[i + 1]);
    else { std::cerr << "unknown option " << flag << "\n"; return 2; }
  }
  if (faults != "single" && faults != "double" && faults != "outage" && faults != "cascade" && faults != "rolling" && faults != "all") {
    std::cerr << "--faults must be single, double, outage, cascade, rolling or all\n";
    return 2;
  }
  if (!fs::exists(g_server_exe)) { std::cerr << "server not found: " << g_server_exe << "\n"; return 2; }

  g_workdir = fs::absolute(base / ("run_" + std::to_string(seed)));
  if (fs::exists(g_workdir)) fs::remove_all(g_workdir);  // our own folder from an earlier run with this seed
  fs::create_directories(g_workdir);

  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { std::cerr << "WSAStartup failed\n"; return 2; }

  say("chaos test: seed " + std::to_string(seed) + ", " + std::to_string(rounds) + " rounds, faults: " + faults + ", files in " + g_workdir.string());

  std::vector<Node> nodes(PORTS.size());
  for (size_t i = 0; i < PORTS.size(); ++i) {
    nodes[i].port = PORTS[i];
    std::string peers;
    for (int other : PORTS) {
      if (other == PORTS[i]) continue;
      if (!peers.empty()) peers += ",";
      peers += std::string(HOST) + ":" + std::to_string(other);
    }
    nodes[i].peers = peers;
  }

  Ledger ledger;
  std::atomic<bool> stop_writer{false};
  std::thread writer;
  int failures = 0;

  try {
    for (auto& n : nodes) { n.start(); sleep_ms(3000); }  // staggered, like starting them by hand
    std::string why;
    if (!wait_converged(60, why)) {
      say("cluster never became healthy at startup: " + why);
      for (auto& n : nodes) n.kill();
      return 2;
    }
    say("cluster is up, leader " + std::to_string(highest_port()));

    writer = std::thread(writer_loop, std::ref(ledger), std::ref(stop_writer), seed + 1, write_ms);
    std::mt19937 rng(seed);

    for (int r = 1; r <= rounds; ++r) {
      sleep_ms(3000 + static_cast<int>(rng() % 3000));
      const std::string tag = "round " + std::to_string(r) + ": ";

      // Which fault this round? "all" mixes them.
      std::string fault = faults;
      if (fault == "all") {
        int roll = static_cast<int>(rng() % 100);
        fault = roll < 30 ? "single" : (roll < 45 ? "double" : (roll < 60 ? "outage" : (roll < 80 ? "cascade" : "rolling")));
      }

      // Index of the current leader's node, if anyone will tell us.
      std::optional<size_t> leader_idx;
      for (auto& n : nodes) {
        if (!n.alive) continue;
        if (auto l = get_leader(n.port)) {
          for (size_t i = 0; i < nodes.size(); ++i) if (nodes[i].port == *l) leader_idx = i;
          break;
        }
      }

      if (fault == "rolling") {
        // The stale node is the highest ID on purpose: under a plain "highest ID wins" rule it would
        // take over with old data. Under a "most data wins" rule the fresher survivor must win.
        size_t stale = 0;
        for (size_t i = 0; i < nodes.size(); ++i) if (nodes[i].port > nodes[stale].port) stale = i;
        std::vector<size_t> others;
        for (size_t i = 0; i < nodes.size(); ++i) if (i != stale) others.push_back(i);
        std::shuffle(others.begin(), others.end(), rng);

        say(tag + "rolling fault, killing node " + std::to_string(nodes[stale].port) + " (it will fall behind)");
        nodes[stale].kill();
        sleep_ms(10000);  // the other two keep committing writes without it

        say(tag + "killing the two up-to-date nodes " + std::to_string(nodes[others[0]].port) + " " +
            std::to_string(nodes[others[1]].port));
        for (size_t o : others) { nodes[o].kill(); sleep_ms(200); }
        sleep_ms(1000);

        say(tag + "restarting the STALE node " + std::to_string(nodes[stale].port) + " first");
        nodes[stale].start();
        sleep_ms(1000);
        say(tag + "restarting one up-to-date node " + std::to_string(nodes[others[0]].port));
        nodes[others[0]].start();
        sleep_ms(10000);  // these two now have to decide who leads
        say(tag + "restarting the last node " + std::to_string(nodes[others[1]].port));
        nodes[others[1]].start();
        continue;
      }

      std::vector<size_t> victims;
      if (fault == "single") {
        // Usually the leader (the interesting case), otherwise a random node.
        if (leader_idx && rng() % 100 < 60) victims = {*leader_idx};
        else victims = {static_cast<size_t>(rng() % nodes.size())};
      } else if (fault == "double" || fault == "cascade") {
        // The leader plus one other: only a minority is left alive.
        for (size_t i = 0; i < nodes.size(); ++i) victims.push_back(i);
        std::shuffle(victims.begin(), victims.end(), rng);
        if (leader_idx) {
          victims.erase(std::remove(victims.begin(), victims.end(), *leader_idx), victims.end());
          victims.insert(victims.begin(), *leader_idx);
        }
        victims.resize(2);
      } else {  // outage: everything dies
        for (size_t i = 0; i < nodes.size(); ++i) victims.push_back(i);
        std::shuffle(victims.begin(), victims.end(), rng);
      }

      std::string names;
      for (size_t v : victims) names += " " + std::to_string(nodes[v].port);
      say(tag + fault + " fault, killing:" + names);
      for (size_t v : victims) { nodes[v].kill(); sleep_ms(100 + static_cast<int>(rng() % 400)); }

      if (fault == "cascade") {
        size_t survivor = 0;
        for (size_t i = 0; i < nodes.size(); ++i)
          if (std::find(victims.begin(), victims.end(), i) == victims.end()) survivor = i;

        sleep_ms(14000);  // the survivor is alone now (it needs ~7s just to notice and elect itself): whatever it acknowledges lives only on it
        say(tag + "killing the lone survivor " + std::to_string(nodes[survivor].port));
        nodes[survivor].kill();
        sleep_ms(1000);

        std::shuffle(victims.begin(), victims.end(), rng);
        for (size_t v : victims) {  // the two stale nodes return first
          say(tag + "restarting stale node " + std::to_string(nodes[v].port));
          nodes[v].start();
          sleep_ms(500 + static_cast<int>(rng() % 1000));
        }
        sleep_ms(8000);  // let them elect a leader among themselves
        say(tag + "restarting the survivor " + std::to_string(nodes[survivor].port));
        nodes[survivor].start();
        continue;
      }

      // Down time: long enough for failover (single/double), short for a full outage.
      sleep_ms(fault == "outage" ? 2000 + static_cast<int>(rng() % 3000) : 7000 + static_cast<int>(rng() % 4000));

      std::shuffle(victims.begin(), victims.end(), rng);  // come back in a random order
      for (size_t v : victims) {
        say(tag + "restarting node " + std::to_string(nodes[v].port));
        nodes[v].start();
        sleep_ms(500 + static_cast<int>(rng() % 1500));
      }
    }

    sleep_ms(3000);
    stop_writer = true;
    writer.join();
    {
      std::lock_guard<std::mutex> lock(ledger.m);
      say("client sent " + std::to_string(ledger.attempts) + " writes: " + std::to_string(ledger.acks) +
          " acknowledged, " + std::to_string(ledger.gave_up) + " gave up");
    }

    say("waiting for the cluster to settle...");
    wait_converged(60, why);
    say("checking:");
    failures = run_checks(ledger);
  } catch (const std::exception& e) {
    std::cerr << "test error: " << e.what() << "\n";
    stop_writer = true;
    if (writer.joinable()) writer.join();
    for (auto& n : nodes) n.kill();
    return 2;
  }

  for (auto& n : nodes) n.kill();
  WSACleanup();

  say(failures == 0 ? "RESULT: PASS" : "RESULT: FAIL (" + std::to_string(failures) + " check(s)); node logs in " + g_workdir.string());
  return failures == 0 ? 0 : 1;
}
