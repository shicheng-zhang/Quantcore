cmake_minimum_required(VERSION 3.24)
project(NexusEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Removed -fno-exceptions and -fno-rtti to support ixwebsocket internals.
# Portable by default; pass -DNEXUS_NATIVE=ON to tune for the build CPU.
option(NEXUS_NATIVE "Build for the current CPU (-march=native)" OFF)
if(NEXUS_NATIVE)
  set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -mtune=native -flto -DNDEBUG")
else()
  set(CMAKE_CXX_FLAGS_RELEASE "-O3 -flto -DNDEBUG")
endif()

find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)

include(FetchContent)

FetchContent_Declare(json GIT_REPOSITORY https://github.com/nlohmann/json.git GIT_TAG v3.11.3)
FetchContent_MakeAvailable(json)

FetchContent_Declare(ixwebsocket GIT_REPOSITORY https://github.com/machinezone/IXWebSocket.git GIT_TAG v11.4.4)
set(USE_TLS ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(ixwebsocket)

add_executable(nexus_core src/main.cpp)
target_include_directories(nexus_core PRIVATE include)
target_link_libraries(nexus_core PRIVATE ixwebsocket nlohmann_json::nlohmann_json OpenSSL::SSL OpenSSL::Crypto ZLIB::ZLIB pthread)

# Dependency-free unit tests for the order book. Build with:
#   cmake --build <builddir> --target test_lob
enable_testing()
add_executable(test_lob tests/test_lob.cpp)
target_include_directories(test_lob PRIVATE include)
target_compile_options(test_lob PRIVATE -Wall -Wextra)
add_test(NAME lob COMMAND test_lob)

# Microbenchmark for queue + order book (run manually, not part of ctest).
add_executable(bench_core tests/bench_core.cpp)
target_include_directories(bench_core PRIVATE include)
target_compile_options(bench_core PRIVATE -Wall -Wextra)
