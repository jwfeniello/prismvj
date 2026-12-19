#include "logic/osc_input.h"

#include <regex>
#include <stdexcept>
#include <vector>

#include "logic/osc.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#endif

namespace prism::logic {

namespace {
#ifdef _WIN32
struct Winsock {
  Winsock() { WSADATA data; WSAStartup(MAKEWORD(2, 2), &data); }
  ~Winsock() { WSACleanup(); }
};
void winsock() { static Winsock instance; }
void closeSocket(SocketHandle s) { closesocket(s); }
#else
void winsock() {}
void closeSocket(SocketHandle s) { close(s); }
#endif
}  // namespace

OscReceiver::OscReceiver(int port, std::string bindAddress, Handler handler) : port_(port), bindAddress_(std::move(bindAddress)), handler_(std::move(handler)) {
  static const std::regex ipv4(R"(^(?:(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]\d|\d)\.){3}(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]\d|\d)$)");
  if (port_ != 0 && (port_ < 1024 || port_ > 65535)) throw std::out_of_range("Invalid OSC input port.");
  if (!std::regex_match(bindAddress_, ipv4)) throw std::out_of_range("Invalid OSC bind address.");
}

OscReceiver::~OscReceiver() { stop(); }

void OscReceiver::start() {
  stop();
  winsock();
  const SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == kNoSocket) throw std::runtime_error("Cannot open a UDP socket for OSC input.");
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_port = htons(static_cast<std::uint16_t>(port_));
  inet_pton(AF_INET, bindAddress_.c_str(), &local.sin_addr);
  if (::bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local) != 0) {
    closeSocket(s);
    throw std::runtime_error("OSC input port " + std::to_string(port_) + " is busy or blocked.");
  }
  socket_ = static_cast<std::intptr_t>(s);
  running_ = true;
  worker_ = std::thread([this] { run(); });
}

void OscReceiver::stop() {
  running_ = false;
  if (worker_.joinable()) worker_.join();
  if (socket_ != -1) { closeSocket(static_cast<SocketHandle>(socket_)); socket_ = -1; }
}

int OscReceiver::boundPort() const {
  if (socket_ == -1) return 0;
  sockaddr_in local{};
  socklen_t size = sizeof local;
  if (::getsockname(static_cast<SocketHandle>(socket_), reinterpret_cast<sockaddr*>(&local), &size) != 0) return 0;
  return ntohs(local.sin_port);
}

void OscReceiver::run() {
  const SocketHandle s = static_cast<SocketHandle>(socket_);
  std::vector<std::uint8_t> buffer(65536);
  while (running_) {
#ifdef _WIN32
    WSAPOLLFD entry{s, POLLRDNORM, 0};
    const int ready = WSAPoll(&entry, 1, 50);
#else
    pollfd entry{s, POLLIN, 0};
    const int ready = ::poll(&entry, 1, 50);
#endif
    if (ready <= 0) continue;
    sockaddr_in remote{};
    socklen_t size = sizeof remote;
    const auto got = ::recvfrom(s, reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()), 0, reinterpret_cast<sockaddr*>(&remote), &size);
    if (got < 0) continue;
    char address[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &remote.sin_addr, address, sizeof address);
    ++packets_;
    try {
      const json::Value messages = parseOSC(buffer.data(), static_cast<std::size_t>(got));
      for (const json::Value& message : messages.asArray()) {
        ++messages_;
        if (handler_) handler_(message, address, ntohs(remote.sin_port));
      }
    } catch (const std::exception&) {
      ++rejected_;
    }
  }
}

}  // namespace prism::logic
