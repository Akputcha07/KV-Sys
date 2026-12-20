#include <catch2/catch_test_macros.hpp>
#include <cstdio>
#include "kvstore.hpp"

TEST_CASE("put and get") {
    std::remove("test_store.log");          // start from a clean file
    KVStore store("test_store.log");

    store.put("a", "1");
    REQUIRE(store.get("a").value() == "1");
    REQUIRE_FALSE(store.get("missing").has_value());
}

TEST_CASE("del") {
    std::remove("test_store.log");
    KVStore store("test_store.log");

    store.put("a", "1");
    REQUIRE(store.del("a") == true);
    REQUIRE_FALSE(store.get("a").has_value());
    REQUIRE(store.del("a") == false);       // already gone
}

TEST_CASE("state survives a restart") {
    std::remove("test_store.log");
    {
        KVStore store("test_store.log");
        store.put("name", "sam");
        store.put("city", "austin");
        store.del("city");
    }                                       // store destroyed, like the program exiting

    KVStore reopened("test_store.log");     // constructor replays the log
    REQUIRE(reopened.get("name").value() == "sam");
    REQUIRE_FALSE(reopened.get("city").has_value());
}

TEST_CASE("Basic KVStore operations") {
  KVStore store("test_store.log");
  store.put("a", "1");
  REQUIRE(store.get("a").value() == "1");
  store.put("b", "2");
  REQUIRE(store.get("b") == std::make_optional(std::string("2")));
  REQUIRE(store.del("a") == true);
  REQUIRE_FALSE(store.get("a").has_value());
}

TEST_CASE("replace_all copies another store's state, including deletions") {
    std::remove("test_store.log");
    KVStore store("test_store.log");
    store.put("keep", "old");
    store.put("gone", "x");

    KVStore::Snapshot incoming{{"keep", "new"}, {"added", "1"}};
    REQUIRE(store.replace_all(incoming, 7) == true);

    REQUIRE(store.get("keep").value() == "new");
    REQUIRE(store.get("added").value() == "1");
    REQUIRE_FALSE(store.get("gone").has_value());
    REQUIRE(store.snapshot() == incoming);

    // Already identical (same data, same version): nothing to do.
    REQUIRE(store.replace_all(incoming, 7) == false);
}

TEST_CASE("replace_all survives a restart") {
    std::remove("test_store.log");
    {
        KVStore store("test_store.log");
        store.put("a", "1");
        store.replace_all({{"b", "2"}}, 10);
        store.put("c", "3");  // appends after the rewritten log
    }
    KVStore reopened("test_store.log");
    REQUIRE_FALSE(reopened.get("a").has_value());
    REQUIRE(reopened.get("b").value() == "2");
    REQUIRE(reopened.get("c").value() == "3");
}


TEST_CASE("version counts applied changes") {
    std::remove("test_store.log");
    KVStore store("test_store.log");
    REQUIRE(store.version() == 0);

    store.put("a", "1");
    store.put("a", "2");
    REQUIRE(store.version() == 2);

    REQUIRE(store.del("a") == true);
    REQUIRE(store.version() == 3);

    REQUIRE(store.del("a") == false);  // nothing was deleted, so nothing changed
    REQUIRE(store.version() == 3);

    uint64_t v = 0;
    store.snapshot(&v);
    REQUIRE(v == 3);
}

TEST_CASE("version survives a restart, including after replace_all") {
    std::remove("test_store.log");
    {
        KVStore store("test_store.log");
        store.put("a", "1");
        store.put("b", "2");
        REQUIRE(store.version() == 2);
    }
    {
        KVStore reopened("test_store.log");
        REQUIRE(reopened.version() == 2);  // counted from the log lines

        reopened.replace_all({{"x", "9"}}, 50);  // adopt another node's state and version
        reopened.put("y", "8");
        REQUIRE(reopened.version() == 51);
    }
    KVStore again("test_store.log");
    REQUIRE(again.version() == 51);          // VERSION header + one later change
    REQUIRE(again.get("x").value() == "9");
    REQUIRE(again.get("y").value() == "8");
}

TEST_CASE("replace_all adopts a new version even when the data is the same") {
    std::remove("test_store.log");
    KVStore store("test_store.log");
    store.put("a", "1");                       // version 1
    REQUIRE(store.replace_all({{"a", "1"}}, 5) == true);
    REQUIRE(store.version() == 5);
}
