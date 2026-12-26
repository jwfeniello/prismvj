// When a display refreshes: a thread that waits for each refresh of it.
#pragma once

#include <memory>

#include "output/pace.h"

namespace prism::output {

class DisplayClock {
 public:
  DisplayClock();
  ~DisplayClock();
  DisplayClock(const DisplayClock&) = delete;
  DisplayClock& operator=(const DisplayClock&) = delete;

  // The display with this window (an HWND), or the primary one.
  void follow(void* window);
  // Period 0 while it is not known: no display, one that sleeps, or one whose
  // refreshes come at no steady rate.
  Refresh refresh() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prism::output
