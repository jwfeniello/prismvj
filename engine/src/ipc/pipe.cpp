#include "ipc/pipe.h"

#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#else
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace prism::ipc {

#ifdef _WIN32

namespace {
std::wstring widen(const std::string& text) {
  if (text.empty()) return {};
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
  std::wstring out(std::size_t(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), length);
  return out;
}
}  // namespace

PipeServer::PipeServer(std::string name) : name_(std::move(name)), address_("\\\\.\\pipe\\" + name_) {
  if (name_.empty() || name_.size() > 200 || name_.find_first_of("\\/") != std::string::npos) throw std::invalid_argument("bad pipe name");
  // Owner and SYSTEM only. The default descriptor would also let Everyone read.
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;OW)(A;;GA;;;SY)", SDDL_REVISION_1, &descriptor, nullptr))
    throw std::runtime_error("cannot build the pipe security descriptor");
  SECURITY_ATTRIBUTES attributes{sizeof attributes, descriptor, FALSE};
  pipe_ = CreateNamedPipeW(widen(address_).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                           PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 20, 1 << 20, 0, &attributes);
  LocalFree(descriptor);
  if (pipe_ == INVALID_HANDLE_VALUE) { pipe_ = nullptr; throw std::runtime_error("cannot create the control pipe (is the name in use?)"); }
}

PipeServer::~PipeServer() {
  if (pipe_) { DisconnectNamedPipe(pipe_); CloseHandle(pipe_); }
}

bool PipeServer::accept() {
  if (ConnectNamedPipe(pipe_, nullptr)) return true;
  return GetLastError() == ERROR_PIPE_CONNECTED;  // the client was faster than us
}

std::size_t PipeServer::read(std::uint8_t* data, std::size_t size) {
  DWORD got = 0;
  if (!ReadFile(pipe_, data, DWORD(size), &got, nullptr)) return 0;
  return got;
}

bool PipeServer::write(const std::uint8_t* data, std::size_t size) {
  while (size > 0) {
    DWORD sent = 0;
    if (!WriteFile(pipe_, data, DWORD(size), &sent, nullptr)) return false;
    data += sent;
    size -= sent;
  }
  return true;
}

void PipeServer::disconnect() {
  FlushFileBuffers(pipe_);
  DisconnectNamedPipe(pipe_);
}

#else

PipeServer::PipeServer(std::string name) : name_(std::move(name)) {
  if (name_.empty()) throw std::invalid_argument("bad pipe name");
  if (name_.find('/') != std::string::npos) {
    address_ = name_;
  } else {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    std::string directory = runtime && *runtime ? std::string(runtime) + "/prismvj" : "/tmp/prismvj-" + std::to_string(getuid());
    mkdir(directory.c_str(), 0700);
    struct stat info {};
    if (stat(directory.c_str(), &info) != 0 || info.st_uid != getuid() || (info.st_mode & 077) != 0)
      throw std::runtime_error("socket directory is missing or not private: " + directory);
    address_ = directory + "/" + name_ + ".sock";
  }
  sockaddr_un socketAddress{};
  socketAddress.sun_family = AF_UNIX;
  if (address_.size() >= sizeof socketAddress.sun_path) throw std::invalid_argument("socket path is too long");
  std::memcpy(socketAddress.sun_path, address_.c_str(), address_.size() + 1);
  unlink(address_.c_str());
  listener_ = socket(AF_UNIX, SOCK_STREAM, 0);
  if (listener_ < 0 || bind(listener_, reinterpret_cast<sockaddr*>(&socketAddress), sizeof socketAddress) != 0 || listen(listener_, 1) != 0)
    throw std::runtime_error(std::string("cannot create the control socket: ") + std::strerror(errno));
  chmod(address_.c_str(), 0600);
}

PipeServer::~PipeServer() {
  disconnect();
  if (listener_ >= 0) { close(listener_); unlink(address_.c_str()); }
}

bool PipeServer::accept() {
  client_ = ::accept(listener_, nullptr, nullptr);
  return client_ >= 0;
}

std::size_t PipeServer::read(std::uint8_t* data, std::size_t size) {
  while (true) {
    const ssize_t got = ::read(client_, data, size);
    if (got >= 0) return std::size_t(got);
    if (errno != EINTR) return 0;
  }
}

bool PipeServer::write(const std::uint8_t* data, std::size_t size) {
  while (size > 0) {
    const ssize_t sent = ::send(client_, data, size, MSG_NOSIGNAL);
    if (sent < 0) { if (errno == EINTR) continue; return false; }
    data += sent;
    size -= std::size_t(sent);
  }
  return true;
}

void PipeServer::disconnect() {
  if (client_ >= 0) { close(client_); client_ = -1; }
}

#endif

}  // namespace prism::ipc
