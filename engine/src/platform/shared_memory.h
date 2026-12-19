// Named shared memory that only the current user can open: a Windows file
// mapping in the Local\ namespace with an owner-only access list, or a POSIX
// shm_open object with mode 0600. Used for the status block and the CPU
// monitor ring (docs/engine-protocol.md).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace prism::platform {

class SharedMemory {
 public:
  // Creates a new region (fails if the name exists) or opens one read-only.
  static SharedMemory create(const std::string& name, std::size_t size);
  static SharedMemory open(const std::string& name, std::size_t size);

  SharedMemory() = default;
  ~SharedMemory();
  SharedMemory(SharedMemory&& other) noexcept;
  SharedMemory& operator=(SharedMemory&& other) noexcept;
  SharedMemory(const SharedMemory&) = delete;
  SharedMemory& operator=(const SharedMemory&) = delete;

  std::uint8_t* data() const { return data_; }
  std::size_t size() const { return size_; }
  explicit operator bool() const { return data_ != nullptr; }

  // The OS-level name a reader passes to open(): Local\<name> or /<name>.
  static std::string osName(const std::string& name);

 private:
  void release();
  std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
  bool owner_ = false;
  std::string name_;
#ifdef _WIN32
  void* mapping_ = nullptr;  // HANDLE
#endif
};

}  // namespace prism::platform
