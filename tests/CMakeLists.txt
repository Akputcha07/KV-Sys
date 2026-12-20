add_executable(tests test_kvstore.cpp)
target_link_libraries(tests PRIVATE kvstore_lib Catch2::Catch2WithMain)

include(CTest)
include(Catch)
catch_discover_tests(tests)
target_link_options(tests PRIVATE -static)

# Fault-injection test: starts real nodes, kills and restarts them while a client writes.
# Slow (a few minutes), so it is labelled; run it with:  ctest -L chaos
add_executable(kvstore_chaos chaos_test.cpp)
target_link_libraries(kvstore_chaos PRIVATE kvstore_lib)
add_dependencies(kvstore_chaos kvstore_server)
target_link_options(kvstore_chaos PRIVATE -static)
add_test(NAME chaos COMMAND kvstore_chaos --server $<TARGET_FILE:kvstore_server> --rounds 4)
set_tests_properties(chaos PROPERTIES TIMEOUT 900 LABELS chaos)
