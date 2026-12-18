// prism-engine: the PrismVJ native engine process (docs/cpp-port-plan.md).
// Milestone 1A skeleton: serves the control pipe and answers the handshake.
//
//   prism-engine --pipe <name> [--test-mode] [--parent <pid>]
//
// The first line on stdout is "listening <address>", so the process that
// started the engine knows where to connect. With --parent, the engine exits
// when that process does.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <thread>

#include "ipc/pipe.h"
#include "ipc/session.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

void watchParent(unsigned long pid) {
  std::thread([pid] {
#ifdef _WIN32
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!parent) std::_Exit(3);
    WaitForSingleObject(parent, INFINITE);
    std::_Exit(0);
#else
    while (getppid() == static_cast<pid_t>(pid)) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    std::_Exit(0);
#endif
  }).detach();
}

int usage() {
  std::fprintf(stderr, "usage: prism-engine --pipe <name> [--test-mode] [--parent <pid>]\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::string pipeName;
  prism::ipc::EngineInfo info;
  info.version = PRISM_ENGINE_VERSION;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--pipe" && i + 1 < argc) pipeName = argv[++i];
    else if (arg == "--test-mode") info.testMode = true;
    else if (arg == "--parent" && i + 1 < argc) watchParent(std::strtoul(argv[++i], nullptr, 10));
    else if (arg == "--version") { std::printf("prism-engine %s\n", PRISM_ENGINE_VERSION); return 0; }
    else return usage();
  }
  if (pipeName.empty()) return usage();

  try {
    prism::ipc::PipeServer server(pipeName);
    std::printf("listening %s\n", server.address().c_str());
    std::fflush(stdout);
    // One client at a time; after it leaves, wait for the next (an Electron
    // reload reconnects to the same engine, which keeps its outputs running).
    while (server.accept()) {
      prism::ipc::Session session(info);
      prism::protocol::FrameReader reader;
      std::uint8_t buffer[64 * 1024];
      bool connected = true;
      while (connected && session.open()) {
        const std::size_t got = server.read(buffer, sizeof buffer);
        if (got == 0) break;
        try {
          reader.feed(buffer, got);
          while (auto message = reader.next()) {
            for (const auto& out : session.handle(*message)) {
              const auto bytes = prism::protocol::encode(out.type, out.body);
              if (!server.write(bytes.data(), bytes.size())) { connected = false; break; }
            }
            if (!connected || !session.open()) break;
          }
        } catch (const std::exception& problem) {
          // A broken frame header cannot be resynchronized: drop the client.
          std::fprintf(stderr, "prism-engine: closing client: %s\n", problem.what());
          break;
        }
      }
      server.disconnect();
    }
  } catch (const std::exception& problem) {
    std::fprintf(stderr, "prism-engine: %s\n", problem.what());
    return 1;
  }
  return 0;
}
