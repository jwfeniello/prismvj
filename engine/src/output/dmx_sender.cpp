#include "output/dmx_sender.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <random>
#include <regex>
#include <stdexcept>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#endif

namespace prism::output {

namespace {
constexpr std::size_t kMaxUniverses = 512;

double nowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
bool isIpv4(const std::string& ip) {
  static const std::regex pattern(R"(^(?:(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]\d|\d)\.){3}(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]\d|\d)$)");
  return std::regex_match(ip, pattern);
}
bool isBroadcast(const std::string& host) { return host == "255.255.255.255" || (host.size() >= 4 && host.compare(host.size() - 4, 4, ".255") == 0); }
bool isMulticast(const std::string& host) {
  const int first = std::atoi(host.c_str());
  return first >= 224 && first <= 239;
}
std::string validateHost(const std::string& host, const std::string& protocol) {
  if (!isIpv4(host) || host == "0.0.0.0" || (protocol == "artnet" && isMulticast(host))) throw std::out_of_range("Invalid DMX target host.");
  return host;
}
std::pair<int, int> universeRange(const std::string& protocol) { return protocol == "sacn" ? std::pair{1, 63999} : std::pair{0, 0x7fff}; }

#ifdef _WIN32
struct Winsock {
  Winsock() { WSADATA data; WSAStartup(MAKEWORD(2, 2), &data); }
  ~Winsock() { WSACleanup(); }
};
void closeSocket(SocketHandle s) { closesocket(s); }
#else
void closeSocket(SocketHandle s) { close(s); }
#endif
}  // namespace

DmxSender::DmxSender(Options options) : options_(std::move(options)) {
  if (options_.protocol != "artnet" && options_.protocol != "sacn") throw std::out_of_range("DMX protocol must be \"artnet\" or \"sacn\".");
  const bool artnet = options_.protocol == "artnet";
  if (options_.host.empty() || options_.host == "multicast") defaultHost_ = artnet ? "255.255.255.255" : "";
  else defaultHost_ = validateHost(options_.host, options_.protocol);
  if (options_.port == 0) options_.port = artnet ? kArtnetPort : kE131Port;
  if (options_.port < 1024 || options_.port > 65535) throw std::out_of_range("Invalid DMX target port.");
  if (!std::isfinite(options_.rate) || options_.rate < 1 || options_.rate > 1000) throw std::out_of_range("DMX rate must be 1..1000 Hz.");
  if (options_.keepAliveMs == 0) options_.keepAliveMs = artnet ? 1000 : 800;
  if (options_.keepAliveMs < 10 || options_.keepAliveMs > 10000) throw std::out_of_range("DMX keep-alive must be 10..10000 ms.");
  if (options_.priority < 0 || options_.priority > 200) throw std::out_of_range("sACN priority must be 0..200.");
  if (options_.sourceName.size() > 256 * 3) throw std::domain_error("Invalid DMX source name.");
  if (options_.cid && options_.cid->size() != 16) throw std::domain_error("sACN CID must be 16 bytes.");
  if (!isIpv4(options_.bindAddress)) throw std::out_of_range("Invalid DMX bind address.");
  if (options_.localPort != 0 && (options_.localPort < 1024 || options_.localPort > 65535)) throw std::out_of_range("Invalid DMX local port.");
  if (!options_.cid) {
    std::random_device random;
    Bytes cid(16);
    for (auto& b : cid) b = static_cast<std::uint8_t>(random() & 0xff);
    cid[6] = static_cast<std::uint8_t>((cid[6] & 0x0f) | 0x40);  // a version 4 UUID, like crypto.randomUUID
    cid[8] = static_cast<std::uint8_t>((cid[8] & 0x3f) | 0x80);
    options_.cid = cid;
  }
}

DmxSender::~DmxSender() { stop(); }

bool DmxSender::active() const {
  std::lock_guard lock(mutex_);
  return running_;
}

DmxSender::Stats DmxSender::stats() const {
  std::lock_guard lock(mutex_);
  return stats_;
}

std::string DmxSender::lastError() const {
  std::lock_guard lock(mutex_);
  return lastError_;
}

void DmxSender::start() {
  stop();
#ifdef _WIN32
  static Winsock winsock;
#endif
  const SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == kNoSocket) throw std::runtime_error("Cannot open a UDP socket for DMX output.");
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_port = htons(static_cast<std::uint16_t>(options_.localPort));
  inet_pton(AF_INET, options_.bindAddress.c_str(), &local.sin_addr);
  if (::bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local) != 0) {
    closeSocket(s);
    throw std::runtime_error("Cannot bind the DMX output socket to " + options_.bindAddress + ".");
  }
  if (options_.protocol == "sacn" && options_.bindAddress != "0.0.0.0") {
    in_addr address{};
    inet_pton(AF_INET, options_.bindAddress.c_str(), &address);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&address), sizeof address);
  }
  std::lock_guard lock(mutex_);
  socket_ = static_cast<std::intptr_t>(s);
  broadcast_ = false;
  for (auto& [key, entry] : entries_) { (void)key; entry.dirty = true; }
  running_ = true;
  stopping_ = false;
  worker_ = std::thread([this] { run(); });
}

void DmxSender::stop() {
  {
    std::lock_guard lock(mutex_);
    if (!running_) return;
    stopping_ = true;
  }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
  std::lock_guard lock(mutex_);
  if (options_.protocol == "sacn") {
    // E1.31 6.2.6: announce stream termination three times.
    for (const std::string& key : order_) {
      Entry& entry = entries_[key];
      if (entry.sentLength < 0) continue;
      for (int i = 0; i < 3; ++i) transmit(entry, kE131Terminated);
    }
  }
  for (auto& [key, entry] : entries_) { (void)key; entry.sentLength = -1; }
  closeSocket(static_cast<SocketHandle>(socket_));
  socket_ = -1;
  running_ = false;
}

bool DmxSender::send(int universe, const std::uint8_t* data, std::size_t length, const std::string& host) {
  const auto [min, max] = universeRange(options_.protocol);
  if (universe < min || universe > max) throw std::out_of_range("Universe must be " + std::to_string(min) + ".." + std::to_string(max) + ".");
  if (length > 512) throw std::domain_error("DMX data must be a Uint8Array of at most 512 bytes.");
  const std::string target = host.empty() ? "" : validateHost(host, options_.protocol);
  const std::string key = target + "|" + std::to_string(universe);
  bool changed;
  {
    std::lock_guard lock(mutex_);
    auto found = entries_.find(key);
    if (found == entries_.end()) {
      if (entries_.size() >= kMaxUniverses) throw std::out_of_range("Too many DMX universes.");
      Entry entry;
      entry.universe = universe;
      entry.host = target;
      found = entries_.emplace(key, entry).first;
      order_.push_back(key);
    }
    Entry& entry = found->second;
    std::copy_n(data, length, entry.data.begin());
    if (length < entry.length) std::fill(entry.data.begin() + static_cast<std::ptrdiff_t>(length), entry.data.begin() + static_cast<std::ptrdiff_t>(entry.length), std::uint8_t(0));
    entry.length = length;
    changed = entry.sentLength != static_cast<long>(entry.length) || !std::equal(entry.data.begin(), entry.data.begin() + static_cast<std::ptrdiff_t>(length), entry.sent.begin());
    entry.dirty = changed;
  }
  if (changed) wake_.notify_all();
  return changed;
}

void DmxSender::sendPacket(const Bytes& packet, const std::string& host) {
  const SocketHandle s = static_cast<SocketHandle>(socket_);
  if (isBroadcast(host) && !broadcast_) {
    const int on = 1;
    if (setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on) == 0) broadcast_ = true;
  }
  sockaddr_in target{};
  target.sin_family = AF_INET;
  target.sin_port = htons(static_cast<std::uint16_t>(options_.port));
  inet_pton(AF_INET, host.c_str(), &target.sin_addr);
  const auto sent = ::sendto(s, reinterpret_cast<const char*>(packet.data()), static_cast<int>(packet.size()), 0, reinterpret_cast<sockaddr*>(&target), sizeof target);
  if (sent < 0 || static_cast<std::size_t>(sent) != packet.size()) {
    stats_.errors++;
    lastError_ = "DMX output could not send to " + host + ".";
  }
}

// #transmit(): Art-Net sequences run 1..255 (0 would disable re-ordering),
// sACN sequences wrap at 256. Called with the mutex held.
void DmxSender::transmit(Entry& entry, int packetOptions) {
  const Bytes data(entry.data.begin(), entry.data.begin() + static_cast<std::ptrdiff_t>(entry.length));
  Bytes packet;
  if (options_.protocol == "artnet") {
    entry.sequence = entry.sequence % 255 + 1;
    packet = encodeArtDmx(entry.universe, entry.sequence, 0, data);
  } else {
    entry.sequence = (entry.sequence + 1) & 0xff;
    E131 frame;
    frame.universe = entry.universe;
    frame.sequence = entry.sequence;
    frame.priority = options_.priority;
    frame.sourceName = options_.sourceName;
    frame.cid = *options_.cid;
    frame.data = data;
    frame.options = packetOptions;
    packet = encodeE131(frame);
  }
  const std::string host = !entry.host.empty() ? entry.host : !defaultHost_.empty() ? defaultHost_ : e131MulticastAddress(entry.universe);
  entry.sent = entry.data;
  entry.sentLength = static_cast<long>(entry.length);
  entry.dirty = false;
  entry.lastSent = nowMs();
  stats_.sent++;
  sendPacket(packet, host);
}

void DmxSender::run() {
  std::unique_lock lock(mutex_);
  const double period = 1000.0 / options_.rate, tick = std::max(5, options_.keepAliveMs / 4);
  double nextKeepAlive = nowMs() + tick;
  while (!stopping_) {
    const double now = nowMs();
    const bool dirty = std::any_of(entries_.begin(), entries_.end(), [](const auto& item) { return item.second.dirty; });
    if (dirty && now >= lastFlush_ + period) {
      for (const std::string& key : order_) if (entries_[key].dirty) transmit(entries_[key], 0);
      lastFlush_ = now;
    }
    if (now >= nextKeepAlive) {
      for (const std::string& key : order_) {
        Entry& entry = entries_[key];
        if (!entry.dirty && entry.sentLength >= 0 && now - entry.lastSent >= options_.keepAliveMs) {
          stats_.keepAlive++;
          transmit(entry, 0);
        }
      }
      nextKeepAlive = now + tick;
    }
    const bool pending = std::any_of(entries_.begin(), entries_.end(), [](const auto& item) { return item.second.dirty; });
    const double wakeAt = pending ? std::min(nextKeepAlive, std::max(now, lastFlush_ + period)) : nextKeepAlive;
    wake_.wait_for(lock, std::chrono::duration<double, std::milli>(std::max(0.0, wakeAt - nowMs())), [&] {
      if (stopping_) return true;
      // Woken early by send(): a newly dirty universe that may go out now.
      return std::any_of(entries_.begin(), entries_.end(), [](const auto& item) { return item.second.dirty; }) && nowMs() >= lastFlush_ + period;
    });
  }
}

}  // namespace prism::output
