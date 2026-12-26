// When frames are drawn, and which of them a monitor gets.
#pragma once

#include <algorithm>
#include <cmath>

namespace prism::output {

// At most maxRate frames a second, evenly: frames come a little early or late,
// and what counts is the one nearest to when the next is due.
struct MonitorPace {
  double maxRate = 30, due = -1;
  bool ready(double now, double frameRate) const { return maxRate > frameRate * 0.9 || due < 0 || now >= due - 0.5 / frameRate; }
  // A frame left out does not call this: the next one makes up for it.
  void sent(double now) {
    const double gap = 1 / maxRate;
    due = due >= 0 && std::abs(now - due) < gap ? due + gap : now + gap;
  }
};

// A display's refreshes, in seconds of platform::now(). period 0: not known.
struct Refresh {
  double last = 0, period = 0;
};

// Seconds to put a frame due at `next` off by, so that frames keep to the
// display: 59.97 refreshes a second against 60 frames meet every half minute,
// and pictures then come now before, now after the refresh, some shown twice
// and others not at all. Frames begin just after a refresh, with all the time
// to the next for drawing. Never more than 0.3 ms at once, which nobody sees.
// 0 for displays whose rate is not a multiple of the frame rate.
inline double towardsDisplay(double next, double framePeriod, const Refresh& display) {
  constexpr double kAfter = 0.001, kMost = 0.0003;
  if (display.period <= 0) return 0;
  const double refreshes = framePeriod / display.period, whole = std::round(refreshes);
  if (whole < 1 || std::abs(refreshes / whole - 1) > 0.02) return 0;
  const double off = std::remainder(next - kAfter - display.last, display.period);
  return std::clamp(-off * 0.1, -kMost, kMost);
}

}  // namespace prism::output
