# Distributed KV Store (C++)

A small replicated key-value store in C++17 for Windows (Winsock). A cluster of nodes keeps one
shared dataset, elects a leader, and survives nodes being killed and restarted. A fault-injection
test kills real server processes while a client writes, then checks that no acknowledged write was lost.

> **Credit.** The first version of this project follows Stefan Mikic's series
> *Building a Distributed Key-Value Store in C++* (smikic.com): the in-memory store, the append-only
> log, the TCP server and the Bully-style leader election. Everything listed under
> [Beyond the tutorial](#beyond-the-tutorial) was added afterwards.

## What it does

- `PUT` / `GET` / `DEL` over a plain text TCP protocol (usable with the bundled client or any TCP tool).
- **Durable:** every change is appended to a log file before it is applied, and replayed on startup.
- **Replicated:** the leader copies each write to the other nodes.
- **Leader election:** nodes pick a leader, and pick a new one when it dies.
- **Quorum writes:** a write is only acknowledged once a majority of the cluster has it.

## Build

Needs CMake 3.16+ and a C++17 MinGW-w64 compiler. Catch2 is downloaded on the first configure, so that
step needs internet access.

```powershell
cmake -S . -B build
cmake --build build
```

This produces, in `build/`:

| Program | Purpose |
|---|---|
| `kvstore_server.exe` | one cluster node |
| `kvstore_client.exe` | interactive command-line client |
| `kvstore.exe` | single-process demo of the store (no network) |
| `tests/tests.exe` | unit tests (Catch2) |
| `tests/kvstore_chaos.exe` | fault-injection test |

## Run a 3-node cluster

```powershell
# usage: kvstore_server [port] [peers] [log_path]
.\build\kvstore_server.exe 12345 127.0.0.1:12346,127.0.0.1:12347
.\build\kvstore_server.exe 12346 127.0.0.1:12345,127.0.0.1:12347
.\build\kvstore_server.exe 12347 127.0.0.1:12345,127.0.0.1:12346

.\build\kvstore_client.exe 127.0.0.1 12347
> PUT hello world
OK
> GET hello
world
```

Each node stores its data in `logs/store_<port>.log` under the folder it was started from.
Writes must go to the leader. A follower answers `NOT_LEADER <port>`, naming the node to ask instead.
`GET` works on any node, but a follower may be a moment behind.

### Replies

| Reply | Meaning |
|---|---|
| `OK` | done, and a majority of the cluster has it |
| `NOT_FOUND` | no such key |
| `NOT_LEADER <port>` | ask that node (`-1` means no leader is known yet) |
| `NO_QUORUM` | the leader could not reach a majority, so nothing was applied |

## How it works

**Log.** `put` and `del` append `PUT key value` / `DEL key` to the log, then update the in-memory map.
Startup replays the file. A `VERSION n` line (written after a full-state sync) sets the change counter.

**Version.** Each store counts the changes it has applied. The count is saved in the log, so it survives
restarts. It is the measure of "how much data does this node have".

**Election.** Nodes are ranked by `(version, port)`: the node with the most data wins, and the port only
breaks ties. A node starting an election asks every peer whether it outranks them; a better-ranked peer
answers `OK` and runs its own election. A node may declare itself leader only if it can reach a majority
of the cluster. A node that receives a `COORDINATOR` announcement from someone it outranks rejects it.

**Writes.** The leader sends the write to every peer in parallel *first*, and applies it locally only
if a majority acknowledged. If not, the client gets `NO_QUORUM` and nothing is applied, so a node cut off
from the others cannot build up writes nobody else has.

**Catch-up.** A restarting node copies the current leader's state before it runs an election, and a
follower compares notes with the leader every 3 seconds. A node only copies from a peer with at least as
much data as it has, so syncing never goes backwards.

## Tests

```powershell
.\build\tests\tests.exe        # unit tests: store, log replay, versions, state replacement
ctest --test-dir build -L chaos   # fault injection (a few minutes)
```

### Fault-injection test

`kvstore_chaos.exe` starts 3 real server processes, keeps a client writing the whole time, and kills and
restarts nodes. At the end it checks that:

1. all nodes agree on one leader,
2. all nodes hold identical data,
3. every write the client was told `OK` for is still present,
4. no data exists that nobody wrote.

```powershell
.\build\tests\kvstore_chaos.exe --rounds 6 --faults all --write-ms 20 --seed 42
```

| `--faults` | What happens |
|---|---|
| `single` | one node dies (usually the leader), then comes back (default) |
| `double` | the leader and one more node die together, leaving a minority |
| `outage` | all three die and come back in a random order |
| `cascade` | two nodes die, the lone survivor keeps being asked for writes, then it dies and the two stale nodes return first |
| `rolling` | one node falls behind, the two up-to-date nodes then both die, and the stale node (highest ID) returns first |
| `all` | a random mix |

The seed is printed, so a run can be repeated. Timing still varies between runs.

## What testing found

The first version of the fault-injection test passed everything, and that result was misleading: the test
client gave up after one second, and a write through a lone node takes longer, so those writes were never
counted as acknowledged and could not show up as lost. After the client was made patient, the `cascade`
fault failed:

```
FAIL: 1 acknowledged write(s) lost
      k96 (acked v96, missing)
```

The cause was two design choices combined: a lone node could acknowledge writes with no one to copy them
to, and the leader's data always overwrote everyone else's, even when the leader was the stale one.

The fix was the quorum rule and version-ranked elections described above. To check that the ranking is what
protects the data, it was switched off temporarily (highest port always wins) and the `rolling` test was
re-run: **36 acknowledged writes were lost**. With the ranking on, the same seed passes.

Passing runs with the final code: `cascade` (seed 21), `rolling` (seeds 31, 32), and `all` with 6 rounds
(seeds 41, 42, 43).

## Beyond the tutorial

- `ClusterManager`, `PeerCommunicator` with connect and read timeouts, parallel peer requests
- Versioned log, atomic state replacement (write a temp file, then rename)
- Quorum writes and majority-gated leadership
- Version-ranked election, with rejection of stale `COORDINATOR` claims
- Catch-up sync for restarting nodes and ongoing sync for followers
- Unit tests for the store, and the fault-injection harness

## Limits

This is a learning project, not a database.

- **Not Raft.** There is no replicated log or commit index. Sync copies the whole store. A write that
  reaches some followers but not a majority is reported as failed to the client but may still appear later.
- **Windows only** (Winsock); a node's ID is its port, which only works as an ID on one machine.
- **Keys and values cannot contain spaces**, and every command is one line.
- **Sync sends the whole store**, which is fine for small data and wrong for large data.
- **Failover takes seconds** (3 s heartbeat plus election time).
- **Tested faults are process kills on one machine.** Network partitions, slow nodes, clock problems and
  disk errors are not tested.
- No authentication or encryption.
