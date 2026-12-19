// Control-pipe server: a Windows named pipe that only the current user can
// open, or a Unix domain socket in a directory with mode 0700
// (docs/engine-protocol.md, "Channels"). One client at a time.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace prism::ipc {

class PipeServer {
 public:
  // `name` is the random per-launch name from --pipe. On Linux and macOS a
  // name containing '/' is used as the socket path as is.
  explicit PipeServer(std::string name);
  ~PipeServer();
  PipeServer(const PipeServer&) = delete;
  PipeServer& operator=(const PipeServer&) = delete;

  // The address clients connect to: \\.\pipe\<name>, or the socket path.
  const std::string& address() const { return address_; }

  // Blocks until a client connects. Returns false if the server failed.
  bool accept();
  // Reads up to `size` bytes; returns 0 when the client has gone.
  std::size_t read(std::uint8_t* data, std::size_t size);
  // Like read, but wake() from any thread makes it return early with got = 0
  // (bytes that had already arrived are still returned). False when the
  // client has gone.
  bool readOrWake(std::uint8_t* data, std::size_t size, std::size_t& got);
  // Thread-safe: interrupts a readOrWake (or makes the next one return at once).
  void wake();
  // Writes everything; returns false when the client has gone.
  bool write(const std::uint8_t* data, std::size_t size);
  // Ends the current client connection; accept() may be called again.
  void disconnect();

 private:
  std::string name_, address_;
#ifdef _WIN32
  void* pipe_ = nullptr;  // HANDLE, overlapped
  void* readEvent_ = nullptr, *writeEvent_ = nullptr, *wakeEvent_ = nullptr;
#else
  int listener_ = -1, client_ = -1;
  int wake_[2] = {-1, -1};  // self-pipe
#endif
};

}  // namespace prism::ipc
