#pragma once

// Threads for tasks that end by themselves. A std::thread that has ended keeps
// its handle (and, on Linux, its stack) until it is joined, so an ended one is
// joined when the next task starts, not only at the end of the program.

#include <atomic>
#include <cstddef>
#include <list>
#include <memory>
#include <thread>
#include <utility>

namespace prism::platform {

// Used from one thread at a time.
class TaskThreads {
 public:
  TaskThreads() = default;
  TaskThreads(const TaskThreads&) = delete;
  TaskThreads& operator=(const TaskThreads&) = delete;
  ~TaskThreads() { join(); }

  template <typename Task>
  void start(Task task) {
    tasks_.remove_if([](Entry& entry) {
      if (!entry.ended->load(std::memory_order_acquire)) return false;
      entry.thread.join();
      return true;
    });
    auto ended = std::make_shared<std::atomic<bool>>(false);
    tasks_.push_back({std::thread([task = std::move(task), ended]() mutable {
                        task();
                        ended->store(true, std::memory_order_release);
                      }),
                      ended});
  }
  // Waits for all of them.
  void join() {
    for (Entry& entry : tasks_) entry.thread.join();
    tasks_.clear();
  }
  // Not yet joined, ended or not.
  std::size_t size() const { return tasks_.size(); }

 private:
  struct Entry {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> ended;
  };
  std::list<Entry> tasks_;
};

}  // namespace prism::platform
