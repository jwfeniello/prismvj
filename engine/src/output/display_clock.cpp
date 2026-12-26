#include "output/display_clock.h"

#ifdef _WIN32
#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "platform/clock.h"

namespace prism::output {

namespace {
using Microsoft::WRL::ComPtr;

HMONITOR primary() { return MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY); }

ComPtr<IDXGIOutput> outputOf(HMONITOR monitor) {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return nullptr;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
    ComPtr<IDXGIOutput> output;
    for (UINT k = 0; adapter->EnumOutputs(k, output.ReleaseAndGetAddressOf()) == S_OK; ++k) {
      DXGI_OUTPUT_DESC desc{};
      if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) return output;
    }
  }
  return nullptr;
}
}  // namespace

struct DisplayClock::Impl {
  std::atomic<HMONITOR> monitor{primary()};
  std::atomic<bool> stopping{false};
  mutable std::mutex mutex;
  Refresh known;
  HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::thread thread;

  void tell(const Refresh& refresh) {
    std::lock_guard lock(mutex);
    known = refresh;
  }

  void run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (!stopping) {
      const HMONITOR followed = monitor;
      if (const auto output = outputOf(followed)) listen(*output.Get(), followed);
      tell({});
      WaitForSingleObject(stop, 2000);  // no display, or one that sleeps: again later
    }
  }

  // Until the display changes or stops refreshing steadily.
  void listen(IDXGIOutput& output, HMONITOR followed) {
    constexpr int kSteady = 60;  // refreshes before anything is told
    double begin = 0, last = 0, period = 0;
    int count = 0, strange = 0;
    while (!stopping && monitor == followed) {
      if (FAILED(output.WaitForVBlank())) return;
      const double at = platform::now();
      if (count == 0) { begin = last = at; count = 1; continue; }
      if (count <= kSteady) {
        if (at - last < 0.002 || at - last > 0.05) return;
        last = at;
        if (count++ == kSteady) period = (at - begin) / kSteady;
        continue;
      }
      // Woken late now and then: the refresh was when it was expected.
      const double refreshes = std::max(1.0, std::round((at - last) / period)), expected = last + refreshes * period, off = at - expected;
      if (at - last < period * 0.5 || std::abs(off) > 0.002) {
        if (++strange > 30) return;
        if (at - last >= period * 0.5) last = expected;
        continue;
      }
      strange = std::max(0, strange - 1);
      last = expected + off * 0.05;
      period += off * 0.0005 / refreshes;
      tell({last, period});
    }
  }
};

DisplayClock::DisplayClock() : impl_(std::make_unique<Impl>()) {
  impl_->thread = std::thread([d = impl_.get()] { d->run(); });
}

DisplayClock::~DisplayClock() {
  impl_->stopping = true;
  SetEvent(impl_->stop);
  impl_->thread.join();
  CloseHandle(impl_->stop);
}

void DisplayClock::follow(void* window) {
  const HMONITOR found = window ? MonitorFromWindow(static_cast<HWND>(window), MONITOR_DEFAULTTOPRIMARY) : primary();
  impl_->monitor = found;
}

Refresh DisplayClock::refresh() const {
  std::lock_guard lock(impl_->mutex);
  // Old news when the thread no longer hears of any.
  return platform::now() - impl_->known.last < 1 ? impl_->known : Refresh{};
}

}  // namespace prism::output

#else

namespace prism::output {
struct DisplayClock::Impl {};
DisplayClock::DisplayClock() = default;
DisplayClock::~DisplayClock() = default;
void DisplayClock::follow(void*) {}
Refresh DisplayClock::refresh() const { return {}; }
}  // namespace prism::output

#endif
