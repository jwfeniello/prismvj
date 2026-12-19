// The shared monotonic clock (docs/engine-protocol.md, "Clock"): seconds as a
// double, from QueryPerformanceCounter on Windows and CLOCK_MONOTONIC
// elsewhere. The client addon reads the same clock, so stamps from the UI and
// the engine compare directly.
#pragma once

namespace prism::platform {

double now();

}  // namespace prism::platform
