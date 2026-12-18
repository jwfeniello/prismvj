# PrismVJ native engine (docs/cpp-port-plan.md, milestone 1A).
#
# This is the skeleton: the protocol framing, a small JSON reader/writer and
# the control-pipe server with the hello handshake (docs/engine-protocol.md).
# Rendering (Diligent, D3D11), media and outputs arrive in later milestones,
# together with vcpkg for third-party libraries. Until then the project has no
# dependencies beyond the C++20 standard library and the OS.
#
#   cmake -S engine -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build <build>
#   ctest --test-dir <build> --output-on-failure
cmake_minimum_required(VERSION 3.24)
project(prism_engine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /EHsc)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# Protocol: framing and JSON, shared by the engine and (later) the N-API client.
add_library(prism_protocol STATIC
  src/protocol/frame.cpp
  src/protocol/json.cpp
)
target_include_directories(prism_protocol PUBLIC src)

# Control pipe: Windows named pipe or Unix domain socket.
add_library(prism_ipc STATIC
  src/ipc/pipe.cpp
  src/ipc/session.cpp
)
target_link_libraries(prism_ipc PUBLIC prism_protocol)
if(WIN32)
  target_link_libraries(prism_ipc PUBLIC advapi32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(prism_ipc PUBLIC Threads::Threads)
endif()

add_executable(prism-engine src/main.cpp)
target_link_libraries(prism-engine PRIVATE prism_ipc)
target_compile_definitions(prism-engine PRIVATE PRISM_ENGINE_VERSION="${PROJECT_VERSION}")

enable_testing()
add_executable(prism_engine_tests tests/protocol_tests.cpp)
target_link_libraries(prism_engine_tests PRIVATE prism_ipc)
target_compile_definitions(prism_engine_tests PRIVATE PRISM_ENGINE_VERSION="${PROJECT_VERSION}")
add_test(NAME protocol COMMAND prism_engine_tests)
