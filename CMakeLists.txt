cmake_minimum_required(VERSION 3.16)
project(distribkvstore LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Shared library: everything except the main() files
add_library(kvstore_lib
  src/kvstore.cpp
  src/server.cpp
  src/cluster_manager.cpp
  src/peer_communicator.cpp
)
target_include_directories(kvstore_lib PUBLIC src)
if(WIN32)
  target_link_libraries(kvstore_lib PUBLIC ws2_32)   # Winsock
endif()

# Executables, each with its own main()
add_executable(kvstore src/main.cpp)
target_link_libraries(kvstore PRIVATE kvstore_lib)

add_executable(kvstore_server src/server_main.cpp)
target_link_libraries(kvstore_server PRIVATE kvstore_lib)

add_executable(kvstore_client src/client.cpp)
target_link_libraries(kvstore_client PRIVATE kvstore_lib)

# Link the compiler runtime statically so a mismatched MinGW DLL on PATH can't break them
if(MINGW)
  target_link_options(kvstore PRIVATE -static)
  target_link_options(kvstore_server PRIVATE -static)
  target_link_options(kvstore_client PRIVATE -static)
endif()

# Tests
include(FetchContent)
FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG        v3.5.2
)
FetchContent_MakeAvailable(Catch2)

enable_testing()
add_subdirectory(tests)
