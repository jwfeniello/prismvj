#include "output/dmx_input.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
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
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#endif

namespace prism::output {

namespace {
using json::Value;

constexpr std::size_t kMaxUniverses = 512;
constexpr double kSourceTimeoutMs = 2500;  // E1.31 network data loss timeout

bool isIpv4(const Value* v) {
  static const std::regex pattern(R"(^(?:(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]\d|\d)\.){3}(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]\d|\d)$)");
  return v && v->isString() && std::regex_match(v->asString(), pattern);
}
bool isInt(const Value* v, double min, double max) {
  if (!v || !v->isNumber()) return false;
  const double n = v->asNumber();
  return std::isfinite(n) && n == std::floor(n) && n >= min && n <= max;
}
const Value* get(const Value& object, const char* key) { return object.isObject() ? object.find(key) : nullptr; }
bool undefinedOrNull(const Value* v) { return !v || v->isNull(); }
// !!value
bool truthy(const Value* v, bool fallback) {
  if (!v) return fallback;
  if (v->isNull()) return false;
  if (v->isBool()) return v->asBool();
  if (v->isNumber()) return v->asNumber() != 0 && !std::isnan(v->asNumber());
  if (v->isString()) return !v->asString().empty();
  return true;
}
double number(const Value& object, const char* key, double fallback) {
  const Value* v = get(object, key);
  if (!v) return fallback;
  return v->isNumber() ? v->asNumber() : NAN;
}
std::string text(const Value& object, const char* key, const char* fallback) {
  const Value* v = get(object, key);
  return v && v->isString() ? v->asString() : fallback;
}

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

// The first non-loopback IPv4 address: the one a route to the outside uses
// (connecting a UDP socket sends nothing).
std::string routedIpv4() {
  winsock();
  const SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == kNoSocket) return "127.0.0.1";
  sockaddr_in remote{};
  remote.sin_family = AF_INET;
  remote.sin_port = htons(53);
  inet_pton(AF_INET, "192.0.2.1", &remote.sin_addr);
  std::string out = "127.0.0.1";
  if (::connect(s, reinterpret_cast<sockaddr*>(&remote), sizeof remote) == 0) {
    sockaddr_in local{};
    socklen_t size = sizeof local;
    char buffer[INET_ADDRSTRLEN] = {};
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&local), &size) == 0 && inet_ntop(AF_INET, &local.sin_addr, buffer, sizeof buffer) &&
        std::string(buffer) != "0.0.0.0" && std::string(buffer).rfind("127.", 0) != 0)
      out = buffer;
  }
  closeSocket(s);
  return out;
}

std::string hex(const Bytes& bytes) {
  std::string out;
  char digits[3];
  for (const auto b : bytes) { std::snprintf(digits, sizeof digits, "%02x", b); out += digits; }
  return out;
}
}  // namespace

DmxInput::DmxInput(const Value& options) {
  const Value* protocol = get(options, "protocol");
  if (!protocol) protocol_ = "artnet";
  else if (protocol->isString() && (protocol->asString() == "artnet" || protocol->asString() == "sacn")) protocol_ = protocol->asString();
  else throw std::out_of_range("DMX protocol must be \"artnet\" or \"sacn\".");
  const bool artnet = protocol_ == "artnet";
  const Value* port = get(options, "port");
  const Value defaultPort(artnet ? kArtnetPort : kE131Port);
  if (undefinedOrNull(port)) port = &defaultPort;
  if (!(port->isNumber() && port->asNumber() == 0) && !isInt(port, 1024, 65535)) throw std::out_of_range("Invalid DMX input port.");
  port_ = static_cast<int>(port->asNumber());
  const Value* bind = get(options, "bindAddress");
  if (!bind) bindAddress_ = "0.0.0.0";
  else if (isIpv4(bind)) bindAddress_ = bind->asString();
  else throw std::out_of_range("Invalid DMX bind address.");
  const double min = artnet ? 0 : 1, max = artnet ? 0x7fff : 63999;
  if (const Value* universes = get(options, "universes"); !undefinedOrNull(universes)) {
    bool valid = universes->isArray() && universes->asArray().size() <= 64;
    if (valid) for (const Value& u : universes->asArray()) valid = valid && isInt(&u, min, max);
    if (!valid)
      throw std::out_of_range("DMX input universes must be up to 64 values in " + std::to_string(int(min)) + ".." + std::to_string(int(max)) + ".");
    filtered_ = true;
    for (const Value& u : universes->asArray()) {
      const int value = static_cast<int>(u.asNumber());
      if (std::find(universes_.begin(), universes_.end(), value) == universes_.end()) universes_.push_back(value);
    }
  }
  const Value* budget = get(options, "maxPacketsPerSecond");
  const Value defaultBudget(20000);
  if (!budget) budget = &defaultBudget;
  if (!isInt(budget, 1, 1e6)) throw std::out_of_range("Invalid DMX packet budget.");
  maxPacketsPerSecond_ = static_cast<int>(budget->asNumber());
  reuseAddr_ = truthy(get(options, "reuseAddr"), false);
  multicast_ = truthy(get(options, "multicast"), true);
  if (const Value* reply = get(options, "pollReply"); truthy(reply, false)) {
    if (reply->isObject()) pollReply_ = *reply;
    else if (reply->isArray()) pollReply_ = json::Object{};
    else if (reply->isBool()) pollReply_ = json::Object{};
  }
  if (pollReply_) {
    const Value* ip = get(*pollReply_, "ip");
    if (ip && !isIpv4(ip)) throw std::out_of_range("Invalid ArtPollReply IP.");
  }
  localAddress = [this] { return bindAddress_ != "0.0.0.0" ? bindAddress_ : routedIpv4(); };
}

void DmxInput::reset() { state_.clear(); }

DmxInput::Result DmxInput::receive(const std::uint8_t* packet, std::size_t length, const std::string& address, int port, double time) {
  Result result;
  if (time - budgetAt_ >= 1000) { budgetAt_ = time; budget_ = 0; }
  if (++budget_ > maxPacketsPerSecond_) { stats_.rejected++; return result; }
  if (protocol_ == "artnet") {
    const auto message = decodeArtNet(packet, length);
    if (!message) { stats_.rejected++; return result; }
    stats_.received++;
    if (message->opcode == kOpDmx) accept(result, message->universe, message->data, message->sequence ? message->sequence : -1, address, 100, time, address);
    else if (message->opcode == kOpPoll) { result.poll = true; result.replies = pollReplies(result.errors); }
    else stats_.ignored++;
    (void)port;
    return result;
  }
  const auto message = decodeE131(packet, length);
  if (!message) { stats_.rejected++; return result; }
  stats_.received++;
  if (message->preview || message->startCode != 0) { stats_.ignored++; return result; }
  const std::string key = address + "|" + hex(message->cid);
  if (message->terminated) {
    const auto found = state_.find(message->universe);
    if (found != state_.end() && found->second.owner == key) { found->second.owner.reset(); found->second.lastSequence.reset(); }
    return result;
  }
  accept(result, message->universe, message->data, message->sequence, address, message->priority, time, key);
  return result;
}

void DmxInput::accept(Result& result, int universe, const Bytes& data, int sequence, const std::string& source, int priority, double time, const std::string& key) {
  if (filtered_ && std::find(universes_.begin(), universes_.end(), universe) == universes_.end()) { stats_.ignored++; return; }
  auto found = state_.find(universe);
  if (found == state_.end()) {
    if (state_.size() >= kMaxUniverses) { stats_.ignored++; return; }
    found = state_.emplace(universe, Universe{}).first;
  }
  Universe& state = found->second;
  const bool fresh = state.owner.has_value() && time - state.seen < kSourceTimeoutMs;
  if (fresh && *state.owner != key && priority < state.priority) { stats_.ignored++; return; }
  if (fresh && *state.owner == key && sequence >= 0 && state.lastSequence) {
    const int diff = static_cast<std::int8_t>(static_cast<std::uint8_t>((sequence - *state.lastSequence + 256) & 0xff));
    if (diff <= 0 && diff > -20) { stats_.ignored++; return; }  // late or duplicate packet
  }
  if (state.owner != key) state.lastSequence.reset();
  state.owner = key;
  state.priority = priority;
  state.seen = time;
  if (sequence >= 0) state.lastSequence = sequence;  // Art-Net sequence 0 (passed as -1) disables re-ordering
  bool changed = state.length != static_cast<long>(data.size());
  for (std::size_t i = 0; !changed && i < data.size(); ++i) changed = state.data[i] != data[i];
  if (!changed) return;
  state.data.fill(0);
  std::copy(data.begin(), data.end(), state.data.begin());
  state.length = static_cast<long>(data.size());
  stats_.emitted++;
  Dmx event;
  event.universe = universe;
  event.data = state.data;
  event.length = data.size();
  event.source = source;
  event.sequence = std::max(0, sequence);
  event.priority = priority;
  result.dmx = event;
}

std::vector<Bytes> DmxInput::pollReplies(std::vector<std::string>& errors) {
  std::vector<Bytes> out;
  if (!pollReply_) return out;
  // Universes grouped by Net/Sub-Net in first-seen order, four ports per reply.
  std::vector<std::pair<int, std::vector<int>>> groups;
  for (const int universe : universes_) {
    auto group = std::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == universe >> 4; });
    if (group == groups.end()) { groups.push_back({universe >> 4, {}}); group = groups.end() - 1; }
    group->second.push_back(universe);
  }
  std::vector<std::vector<int>> chunks;
  for (const auto& [high, list] : groups)
    for (std::size_t i = 0; i < list.size(); i += 4) chunks.emplace_back(list.begin() + i, list.begin() + std::min(list.size(), i + 4));
  if (chunks.empty()) chunks.emplace_back();
  const Value& o = *pollReply_;
  const std::string ip = get(o, "ip") ? get(o, "ip")->asString() : localAddress();
  for (std::size_t index = 0; index < chunks.size(); ++index) {
    try {
      PollReply reply;
      reply.ip = ip;
      reply.port = number(o, "port", kArtnetPort);
      reply.version = number(o, "version", 1);
      reply.shortName = text(o, "shortName", "PrismVJ");
      reply.longName = text(o, "longName", "PrismVJ");
      reply.nodeReport = text(o, "nodeReport", "");
      reply.oem = number(o, "oem", 0xffff);
      reply.estaMan = number(o, "estaMan", 0);
      reply.style = number(o, "style", 0);
      reply.bindIndex = chunks.size() > 1 ? double(index + 1) : 0;
      if (const Value* mac = get(o, "mac"); mac && mac->isArray() && mac->asArray().size() == 6) {
        std::array<std::uint8_t, 6> bytes{};
        for (std::size_t i = 0; i < 6; ++i) bytes[i] = static_cast<std::uint8_t>(mac->asArray()[i].isNumber() ? mac->asArray()[i].asNumber() : 0);
        reply.mac = bytes;
      }
      for (const int universe : chunks[index]) reply.ports.push_back({"output", double(universe)});
      out.push_back(encodeArtPollReply(reply));
    } catch (const std::exception& error) {
      errors.push_back(error.what());
    }
  }
  return out;
}

DmxReceiver::DmxReceiver(const Value& options, Events events) : input_(options), events_(std::move(events)) {}

DmxReceiver::~DmxReceiver() { stop(); }

void DmxReceiver::start() {
  stop();
  winsock();
  const SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == kNoSocket) throw std::runtime_error("Cannot open a UDP socket for DMX input.");
  if (input_.reuseAddr()) {
    const int yes = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
  }
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_port = htons(static_cast<std::uint16_t>(input_.port()));
  inet_pton(AF_INET, input_.bindAddress().c_str(), &local.sin_addr);
  if (::bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local) != 0) {
    closeSocket(s);
    throw std::runtime_error("Cannot bind DMX input to " + input_.bindAddress() + ":" + std::to_string(input_.port()) + ".");
  }
  if (input_.protocol() == "sacn" && input_.multicast() && input_.filtered() && input_.bindAddress().rfind("127.", 0) != 0) {
    for (const int universe : input_.universes()) {
      ip_mreq membership{};
      inet_pton(AF_INET, e131MulticastAddress(universe).c_str(), &membership.imr_multiaddr);
      inet_pton(AF_INET, input_.bindAddress().c_str(), &membership.imr_interface);
      if (::setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&membership), sizeof membership) != 0 && events_.error)
        events_.error("Cannot join the sACN multicast group of universe " + std::to_string(universe) + ".");
    }
  }
  socket_ = static_cast<std::intptr_t>(s);
  running_ = true;
  worker_ = std::thread([this] { run(); });
}

void DmxReceiver::stop() {
  running_ = false;
  if (worker_.joinable()) worker_.join();
  if (socket_ != -1) { closeSocket(static_cast<SocketHandle>(socket_)); socket_ = -1; }
  std::lock_guard<std::mutex> lock(mutex_);
  input_.reset();
}

int DmxReceiver::boundPort() const {
  if (socket_ == -1) return 0;
  sockaddr_in local{};
  socklen_t size = sizeof local;
  if (::getsockname(static_cast<SocketHandle>(socket_), reinterpret_cast<sockaddr*>(&local), &size) != 0) return 0;
  return ntohs(local.sin_port);
}

DmxInput::Stats DmxReceiver::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return input_.stats();
}

void DmxReceiver::run() {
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
    const auto received = ::recvfrom(s, reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()), 0, reinterpret_cast<sockaddr*>(&remote), &size);
    if (received < 0) continue;
    char address[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &remote.sin_addr, address, sizeof address);
    const int port = ntohs(remote.sin_port);
    const double time = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    DmxInput::Result result;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      result = input_.receive(buffer.data(), static_cast<std::size_t>(received), address, port, time);
    }
    if (result.poll && events_.poll) events_.poll(address, port);
    for (const Bytes& reply : result.replies)
      if (::sendto(s, reinterpret_cast<const char*>(reply.data()), static_cast<int>(reply.size()), 0, reinterpret_cast<sockaddr*>(&remote), size) < 0 && events_.error)
        events_.error("Cannot send ArtPollReply.");
    for (const std::string& error : result.errors) if (events_.error) events_.error(error);
    if (result.dmx && events_.dmx) events_.dmx(*result.dmx);
  }
}

}  // namespace prism::output
