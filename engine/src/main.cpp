// prism-engine: the PrismVJ native engine process (docs/cpp-port-plan.md).
//
//   prism-engine --pipe <name> [--status <shm-name>] [--frames <shm-name>] [--catalog <fx-catalog.json>] [--shader-cache <dir>] [--async-compile|--sync-compile] [--test-mode] [--parent <pid>]
//
// The first line on stdout is "listening <address>", so the process that
// started the engine knows where to connect. With --parent, the engine exits
// when that process does. Outside test mode the engine runs its own frame loop
// and publishes the status block after every frame; in test mode it renders
// only on test.render.
#include <algorithm>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <thread>

#include "core/engine.h"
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
  std::fprintf(stderr, "usage: prism-engine --pipe <name> [--status <shm-name>] [--test-mode] [--no-gpu] [--adapter hardware|software] [--video-decoder auto|cpu|gpu] [--parent <pid>]\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::string pipeName;
  prism::core::Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--pipe" && i + 1 < argc) pipeName = argv[++i];
    else if (arg == "--status" && i + 1 < argc) options.statusName = argv[++i];
    else if (arg == "--frames" && i + 1 < argc) options.framesName = argv[++i];
    else if (arg == "--catalog" && i + 1 < argc) options.catalogPath = argv[++i];
    else if (arg == "--shader-cache" && i + 1 < argc) options.shaderCache = argv[++i];
    else if (arg == "--async-compile") options.asyncCompile = 1;
    else if (arg == "--max-media" && i + 1 < argc) options.maxMedia = static_cast<std::size_t>(std::max(1, std::atoi(argv[++i])));
    else if (arg == "--sync-compile") options.asyncCompile = 0;
    else if (arg == "--test-mode") options.testMode = true;
    else if (arg == "--hidden-outputs") options.hiddenOutputs = true;
    else if (arg == "--no-gpu") options.gpu = false;
    else if (arg == "--adapter" && i + 1 < argc) options.adapter = argv[++i];
    else if (arg == "--video-decoder" && i + 1 < argc) options.videoDecoder = argv[++i];
    else if (arg == "--parent" && i + 1 < argc) { options.parentPid = std::strtoul(argv[++i], nullptr, 10); watchParent(options.parentPid); }
    else if (arg == "--version") { std::printf("prism-engine %s\n", PRISM_ENGINE_VERSION); return 0; }
    else return usage();
  }
  if (pipeName.empty()) return usage();
#ifdef PRISM_HAS_GPU
  if (options.catalogPath.empty()) options.catalogPath = prism::core::Catalog::defaultPath(argv[0]);
#endif

  try {
    prism::core::Engine engine(options);
    const prism::ipc::EngineInfo info = engine.info(PRISM_ENGINE_VERSION);
    std::atomic<bool> stop{false};
    std::thread frames;
    if (!options.testMode) frames = std::thread([&] { engine.run(stop); });

    prism::ipc::PipeServer server(pipeName);
    std::printf("listening %s\n", server.address().c_str());
    std::fflush(stdout);
    // One client at a time; after it leaves, wait for the next (an Electron
    // reload reconnects to the same engine, which keeps its outputs running).
    while (server.accept()) {
      prism::ipc::Session session(info, &engine.handlers());
      prism::protocol::FrameReader reader;
      std::uint8_t buffer[64 * 1024];
      bool connected = true;
      engine.setEventWaker([&server] { server.wake(); });
      // Events raised outside commands go out once the client said hello.
      auto flushEvents = [&] {
        if (!session.greeted()) return true;
        for (const auto& event : engine.takeEvents()) {
          const auto bytes = prism::protocol::encode(event.type, event.body);
          if (!server.write(bytes.data(), bytes.size())) return false;
        }
        return true;
      };
      while (connected && session.open()) {
        std::size_t got = 0;
        if (!server.readOrWake(buffer, sizeof buffer, got)) break;
        if (!flushEvents()) break;
        if (got == 0) continue;
        try {
          reader.feed(buffer, got);
          while (auto message = reader.next()) {
            for (const auto& out : session.handle(*message)) {
              const auto bytes = prism::protocol::encode(out.type, out.body);
              if (!server.write(bytes.data(), bytes.size())) { connected = false; break; }
            }
            if (!connected || !session.open()) break;
          }
          if (connected && !flushEvents()) connected = false;
        } catch (const std::exception& problem) {
          // A broken frame header cannot be resynchronized: drop the client.
          std::fprintf(stderr, "prism-engine: closing client: %s\n", problem.what());
          break;
        }
      }
      engine.setEventWaker(nullptr);
      server.disconnect();
    }
    stop = true;
    if (frames.joinable()) frames.join();
  } catch (const std::exception& problem) {
    std::fprintf(stderr, "prism-engine: %s\n", problem.what());
    return 1;
  }
  return 0;
}
