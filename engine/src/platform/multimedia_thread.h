#pragma once

// Puts the thread it is made on above all ordinary threads, for as long as it
// lives: for the few that must be in time (frames, sound). A thread with
// THREAD_PRIORITY_HIGHEST still waits for any program's busier ones.

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <avrt.h>
#endif

#include <cstdio>

namespace prism::platform {

class MultimediaThread {
 public:
  MultimediaThread() {
#ifdef _WIN32
    DWORD task = 0;
    handle_ = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    if (!handle_) std::fprintf(stderr, "prism-engine: no multimedia scheduling (error %lu)\n", GetLastError());
#endif
  }
  ~MultimediaThread() {
#ifdef _WIN32
    if (handle_) AvRevertMmThreadCharacteristics(handle_);
#endif
  }
  MultimediaThread(const MultimediaThread&) = delete;
  MultimediaThread& operator=(const MultimediaThread&) = delete;

 private:
#ifdef _WIN32
  HANDLE handle_ = nullptr;
#endif
};

}  // namespace prism::platform
