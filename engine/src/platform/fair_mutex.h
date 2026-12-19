// A mutex that serves its waiters in order. The engine's frame loop takes its
// lock again right after giving it back when frames take longer than their
// slot; with std::mutex the control thread could then wait for seconds.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace prism::platform {

class FairMutex {
 public:
  void lock() {
    std::unique_lock guard(mutex_);
    const std::uint64_t ticket = next_++;
    turn_.wait(guard, [&] { return ticket == serving_; });
  }
  void unlock() {
    {
      std::lock_guard guard(mutex_);
      ++serving_;
    }
    turn_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable turn_;
  std::uint64_t next_ = 0, serving_ = 0;
};

}  // namespace prism::platform
