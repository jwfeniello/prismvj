#include "logic/prolink_client.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <mstcpip.h>
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
#endif

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr double kAnnounceInterval = 1500, kDeviceTimeout = 5000, kPreciseTimeout = 1000, kRetryLookup = 30000;

const Value* get(const Value& v, const char* key) { return v.isObject() ? v.find(key) : nullptr; }
double num(const Value& v, const char* key) { const Value* f = get(v, key); return f && f->isNumber() ? f->asNumber() : 0; }
std::string str(const Value& v, const char* key) { const Value* f = get(v, key); return f && f->isString() ? f->asString() : ""; }
bool flag(const Value& v, const char* key) { const Value* f = get(v, key); return f && f->isBool() && f->asBool(); }
Value orNull(const Value* v) { return v ? *v : Value(); }
bool truthy(const Value& v) { return v.isBool() ? v.asBool() : v.isNumber() ? v.asNumber() != 0 && !std::isnan(v.asNumber()) : v.isString() ? !v.asString().empty() : !v.isNull(); }
double jsRound(double value) { return std::floor(value + 0.5); }
std::string slot(double value) {
  if (value == 0) return "empty";
  if (value == 1) return "cd";
  if (value == 2) return "sd";
  if (value == 3) return "usb";
  if (value == 4) return "rekordbox";
  return "other";
}
std::string integer(double n) {
  if (n == std::floor(n) && std::fabs(n) < 1e15) return std::to_string(static_cast<long long>(n));
  return json::serialize(Value(n));
}
std::vector<int> macOf(const Value& iface) {
  std::vector<int> out;
  if (const Value* mac = get(iface, "mac"); mac && mac->isArray())
    for (const Value& part : mac->asArray()) out.push_back(part.isNumber() ? static_cast<int>(part.asNumber()) : 0);
  return out;
}
}  // namespace

ProLinkState::ProLinkState(const Value& options) {
  if (const Value* n = get(options, "number")) {
    if (!n->isNumber() || n->asNumber() != std::floor(n->asNumber()) || n->asNumber() < 1 || n->asNumber() > 15)
      throw std::out_of_range("Pro DJ Link device number must be 1-15.");
    number_ = static_cast<int>(n->asNumber());
  }
  if (const Value* name = get(options, "name"); name && name->isString()) name_ = name->asString().substr(0, 20);
  Object ports{{"announce", 50000}, {"beat", 50001}, {"status", 50002}, {"db", 12523}};
  if (const Value* given = get(options, "ports"); given && given->isObject())
    for (const auto& [key, value] : given->asObject()) ports[key] = value;
  ports_ = ports;
  if (const Value* lookups = get(options, "lookups")) lookups_ = truthy(*lookups);
}

void ProLinkState::reset() {
  devices_.clear();
  players_.clear();
  iface_ = Value();
}

ProLinkState::Device* ProLinkState::device(int number) {
  for (auto& d : devices_) if (d.number == number) return &d;
  return nullptr;
}
const ProLinkState::Device* ProLinkState::device(int number) const {
  for (const auto& d : devices_) if (d.number == number) return &d;
  return nullptr;
}

ProLinkState::Events ProLinkState::tick(double now, const std::function<Value()>& interfaces) {
  Events out;
  tickInto(out, now, interfaces);
  return out;
}

void ProLinkState::tickInto(Events& out, double now, const std::function<Value()>& interfaces) {
  for (auto it = devices_.begin(); it != devices_.end();) {
    if (now - it->seen > kDeviceTimeout) {
      const int gone = it->number;
      players_.erase(std::remove_if(players_.begin(), players_.end(), [&](const Player& p) { return p.number == gone; }), players_.end());
      it = devices_.erase(it);
    } else {
      ++it;
    }
  }
  // Announce ourselves once we know which interface the players are on.
  if (iface_.isNull() && !devices_.empty()) {
    const Value ip(devices_.front().ip);
    iface_ = interfaceFor(&ip, interfaces());
  }
  if (!iface_.isNull() && sending_) {
    const Bytes packet = makeAnnounce(number_, name_, macOf(iface_), str(iface_, "address"));
    std::vector<std::string> targets{str(iface_, "broadcast")};
    for (const auto& d : devices_) if (std::find(targets.begin(), targets.end(), d.ip) == targets.end()) targets.push_back(d.ip);
    for (const auto& address : targets) out.push_back({Event::Announce, Object{{"address", address}}, packet});
  }
  out.push_back({Event::State, snapshot(now), {}});
}

ProLinkState::Events ProLinkState::announce(const std::uint8_t* data, std::size_t length, const std::string& remote, double now, const std::function<Value()>& interfaces) {
  Events out;
  const Value parsed = parseAnnounce(data, length);
  if (parsed.isNull() || num(parsed, "number") < 1) return out;
  const int number = static_cast<int>(num(parsed, "number"));
  const std::string ip = str(parsed, "ip");
  const bool joined = !iface_.isNull();
  if (joined && ip == str(iface_, "address") && number == number_) return out;  // our own echo
  if (number == number_ && (!joined || ip != str(iface_, "address")))
    out.push_back({Event::Warning, Object{{"message", "Device number " + std::to_string(number_) + " is also used by " + str(parsed, "name") + ". Pick another in Settings."}}, {}});
  Device* known = device(number);
  const bool wasKnown = known != nullptr;
  if (!known) { devices_.push_back({}); known = &devices_.back(); }
  known->number = number;
  known->name = str(parsed, "name");
  known->type = str(parsed, "type");
  known->ip = !ip.empty() ? ip : remote;
  known->mac = orNull(get(parsed, "mac"));
  known->seen = now;
  // Join as soon as the first player shows up.
  if (!joined) tickInto(out, now, interfaces);
  else if (!wasKnown) out.push_back({Event::State, snapshot(now), {}});
  return out;
}

ProLinkState::Player& ProLinkState::player(int number, const std::string& name, double now) {
  for (auto& p : players_) if (p.number == number) return p;
  Player p;
  p.number = number;
  const Device* d = device(number);
  p.name = !name.empty() ? name : d && !d->name.empty() ? d->name : "Player " + std::to_string(number);
  p.positionAt = now;
  players_.push_back(p);
  return players_.back();
}

std::string ProLinkState::trackKey(const Player& p) const {
  return integer(p.trackDevice) + ":" + integer(p.trackSlot) + ":" + integer(p.trackType) + ":" + integer(p.trackId);
}

ProLinkState::Events ProLinkState::status(const std::uint8_t* data, std::size_t length, double now) {
  Events out;
  const Value s = parseStatus(data, length);
  if (s.isNull() || num(s, "device") == number_) return out;
  Player& p = player(static_cast<int>(num(s, "device")), str(s, "name"), now);
  const bool changed = num(s, "trackId") != p.trackId || num(s, "trackDevice") != p.trackDevice || num(s, "trackSlot") != p.trackSlot;
  if (changed) { p.precise = 0; p.length = Value(); p.position = 0; p.positionAt = now; }
  if (!str(s, "name").empty()) p.name = str(s, "name");
  p.trackId = num(s, "trackId");
  p.trackDevice = num(s, "trackDevice");
  p.trackSlot = num(s, "trackSlot");
  p.trackType = num(s, "trackType");
  p.playState = str(s, "playState");
  p.playing = flag(s, "playing") || p.playState == "playing" || p.playState == "looping";
  p.onAir = flag(s, "onAir");
  p.master = flag(s, "master");
  p.sync = flag(s, "sync");
  p.trackBpm = orNull(get(s, "trackBpm"));
  p.pitch = num(s, "pitch");
  p.beatInBar = num(s, "beatInBar");
  const Value beat = orNull(get(s, "beat"));
  // Without CDJ-3000 position packets the playhead is estimated from the beat count.
  const bool beatChanged = beat.isNull() ? !p.beat.isNull() : (p.beat.isNull() || p.beat.asNumber() != beat.asNumber());
  if (now - p.precise > kPreciseTimeout && beatChanged) {
    p.position = truthy(beat) && truthy(p.trackBpm) ? (beat.asNumber() - 1) * 60 / p.trackBpm.asNumber() : 0;
    p.positionAt = now;
  }
  p.beat = beat;
  if (changed && p.trackId && lookups_) lookup(out, p, now);
  return out;
}

void ProLinkState::lookup(Events& out, const Player& p, double now) {
  const std::string key = trackKey(p);
  for (const auto& [k, entry] : tracks_)
    if (k == key && (truthy(entry.track) || now - entry.at < kRetryLookup)) return;
  if (pending_.count(key)) return;
  const Device* host = device(static_cast<int>(p.trackDevice));
  if (!host || p.trackDevice != std::floor(p.trackDevice)) host = device(p.number);
  // Only rekordbox-analysed tracks (type 1) have database entries.
  if (!host || p.trackType != 1) return;
  pending_[key] = host->name;
  out.push_back({Event::Lookup, Object{{"key", key}, {"host", host->ip}, {"dbPort", orNull(get(ports_, "db"))}, {"ourNumber", number_},
                                       {"slot", p.trackSlot}, {"trackType", p.trackType}, {"trackId", p.trackId}}, {}});
}

ProLinkState::Events ProLinkState::lookupDone(const std::string& key, const Value& track, const std::string& error, double now) {
  Events out;
  const auto host = pending_.find(key);
  const std::string hostName = host != pending_.end() ? host->second : "";
  Track entry;
  entry.at = now;
  if (error.empty()) entry.track = track;
  else {
    entry.error = error;
    out.push_back({Event::Warning, Object{{"message", "Track details from " + hostName + ": " + error}}, {}});
  }
  auto existing = std::find_if(tracks_.begin(), tracks_.end(), [&](const auto& t) { return t.first == key; });
  if (existing != tracks_.end()) existing->second = entry;
  else {
    tracks_.push_back({key, entry});
    if (tracks_.size() > 500) tracks_.erase(tracks_.begin());
  }
  if (host != pending_.end()) pending_.erase(host);
  out.push_back({Event::State, snapshot(now), {}});
  return out;
}

ProLinkState::Events ProLinkState::beat(const std::uint8_t* data, std::size_t length, double now) {
  Events out;
  const Value b = parseBeat(data, length);
  if (b.isNull() || num(b, "device") == number_) return out;
  Player& p = player(static_cast<int>(num(b, "device")), str(b, "name"), now);
  if (str(b, "kind") == "position") {
    p.position = num(b, "positionMs") / 1000;
    p.positionAt = p.precise = now;
    p.length = num(b, "length") ? Value(num(b, "length")) : Value();
    p.pitch = num(b, "pitch");
    return out;
  }
  p.pitch = num(b, "pitch");
  const double bpm = num(b, "bpm");
  if (bpm > 0 && bpm < 1000) p.trackBpm = bpm;
  p.beatInBar = num(b, "beatInBar");
  out.push_back({Event::Beat, Object{{"player", num(b, "device")}, {"beatInBar", p.beatInBar}, {"bpm", bpm * (1 + p.pitch / 100)}, {"master", p.master}}, {}});
  return out;
}

Value ProLinkState::snapshot(double now) const {
  std::vector<const Player*> shown;
  for (const auto& p : players_) if (device(p.number) || now - p.positionAt < kDeviceTimeout) shown.push_back(&p);
  std::stable_sort(shown.begin(), shown.end(), [](const Player* a, const Player* b) { return a->number < b->number; });
  Array players;
  for (const Player* p : shown) {
    const double rate = 1 + p->pitch / 100;
    const Track* entry = nullptr;
    const std::string key = trackKey(*p);
    for (const auto& [k, t] : tracks_) if (k == key) entry = &t;
    const bool hasBpm = truthy(p->trackBpm);
    players.push_back(Object{
        {"number", p->number}, {"name", p->name}, {"playing", p->playing}, {"playState", p->playState}, {"onAir", p->onAir}, {"master", p->master},
        {"sync", p->sync}, {"trackId", p->trackId}, {"slot", slot(p->trackSlot)}, {"trackBpm", p->trackBpm}, {"pitch", jsRound(p->pitch * 100) / 100},
        {"bpm", hasBpm ? Value(jsRound(p->trackBpm.asNumber() * rate * 100) / 100) : Value()}, {"beatInBar", p->beatInBar}, {"beat", p->beat},
        {"position", std::max(0.0, p->position + (p->playing ? (now - p->positionAt) / 1000 * rate : 0))}, {"precise", now - p->precise < kPreciseTimeout},
        {"length", p->length}, {"track", entry && truthy(entry->track) ? entry->track : Value()},
        {"lookupError", entry && entry->error && !entry->error->empty() ? Value(*entry->error) : Value()}});
  }
  std::vector<const Device*> sorted;
  for (const auto& d : devices_) sorted.push_back(&d);
  std::stable_sort(sorted.begin(), sorted.end(), [](const Device* a, const Device* b) { return a->number < b->number; });
  Array devices;
  for (const Device* d : sorted) devices.push_back(Object{{"number", d->number}, {"name", d->name}, {"type", d->type}, {"ip", d->ip}});
  const std::string address = str(iface_, "address");
  return Object{{"running", running_}, {"number", number_}, {"joined", !iface_.isNull()}, {"address", address.empty() ? Value() : Value(address)},
                {"devices", devices}, {"players", players}, {"at", now}};
}

// ---------------------------------------------------------------- sockets

namespace {
#ifdef _WIN32
struct Winsock {
  Winsock() { WSADATA data; WSAStartup(MAKEWORD(2, 2), &data); }
  ~Winsock() { WSACleanup(); }
};
void winsock() { static Winsock instance; }
void closeSocket(SocketHandle s) { closesocket(s); }
int lastError() { return WSAGetLastError(); }
bool refused(int error) { return error == WSAECONNREFUSED; }
int pollOne(SocketHandle s, short events, int timeoutMs) { WSAPOLLFD entry{s, events, 0}; return WSAPoll(&entry, 1, timeoutMs); }
constexpr short kReadable = POLLRDNORM, kWritable = POLLWRNORM;
#else
void winsock() {}
void closeSocket(SocketHandle s) { close(s); }
int lastError() { return errno; }
bool refused(int error) { return error == ECONNREFUSED; }
int pollOne(SocketHandle s, short events, int timeoutMs) { pollfd entry{s, events, 0}; return ::poll(&entry, 1, timeoutMs); }
constexpr short kReadable = POLLIN, kWritable = POLLOUT;
#endif

double nowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// A TCP connection with Reader's semantics: each read waits at most `timeout`.
class Connection {
 public:
  Connection(const std::string& host, int port, int timeoutMs) : timeout_(timeoutMs) {
    winsock();
    socket_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_ == kNoSocket) throw std::runtime_error("Player did not accept a connection.");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1) { close(); throw std::runtime_error("Player did not accept a connection."); }
#ifdef _WIN32
    u_long nonBlocking = 1;
    ioctlsocket(socket_, FIONBIO, &nonBlocking);
    // As libuv does: no SYN retries on loopback, so a closed port is refused at once.
    if (host.rfind("127.", 0) == 0) {
      TCP_INITIAL_RTO_PARAMETERS rto{};
      rto.Rtt = TCP_INITIAL_RTO_UNSPECIFIED_RTT;
      rto.MaxSynRetransmissions = TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS;
      DWORD unused = 0;
      WSAIoctl(socket_, SIO_TCP_INITIAL_RTO, &rto, sizeof rto, nullptr, 0, &unused, nullptr, nullptr);
    }
#else
    fcntl(socket_, F_SETFL, fcntl(socket_, F_GETFL) | O_NONBLOCK);
#endif
    if (::connect(socket_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) {
      // select(), not poll: WSAPoll does not report a refused connection.
      fd_set writable, failed;
      FD_ZERO(&writable);
      FD_ZERO(&failed);
      FD_SET(socket_, &writable);
      FD_SET(socket_, &failed);
      timeval wait{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
      if (::select(static_cast<int>(socket_) + 1, nullptr, &writable, &failed, &wait) <= 0) { close(); throw std::runtime_error("Player did not accept a connection."); }
      int error = 0;
      socklen_t size = sizeof error;
      getsockopt(socket_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size);
      if (error) {
        close();
        if (refused(error)) throw std::runtime_error("connect ECONNREFUSED " + host + ":" + std::to_string(port));
        throw std::runtime_error("Player did not accept a connection.");
      }
    }
  }
  ~Connection() { close(); }
  void close() { if (socket_ != kNoSocket) { closeSocket(socket_); socket_ = kNoSocket; } }
  void write(const Bytes& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
      if (pollOne(socket_, kWritable, timeout_) <= 0) throw std::runtime_error("Player did not answer in time.");
      const auto n = ::send(socket_, reinterpret_cast<const char*>(data.data() + sent), static_cast<int>(data.size() - sent), 0);
      if (n <= 0) throw std::runtime_error("Player closed the connection.");
      sent += static_cast<std::size_t>(n);
    }
  }
  // Waits for more bytes until the deadline.
  void fill(double deadline) {
    const double left = deadline - nowMs();
    if (left <= 0) throw std::runtime_error("Player did not answer in time.");
    if (pollOne(socket_, kReadable, static_cast<int>(std::ceil(left))) <= 0) throw std::runtime_error("Player did not answer in time.");
    char chunk[8192];
    const auto n = ::recv(socket_, chunk, sizeof chunk, 0);
    if (n <= 0) throw std::runtime_error("Player closed the connection.");
    buffer_.insert(buffer_.end(), chunk, chunk + n);
    if (buffer_.size() > 4 * 1024 * 1024) throw std::runtime_error("Too much data from player.");
  }
  Bytes read(std::size_t count) {
    const double deadline = nowMs() + timeout_;
    while (buffer_.size() < count) fill(deadline);
    Bytes out(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(count));
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(count));
    return out;
  }
  // One number field (u8, u16 or u32).
  double field() {
    const int type = read(1)[0];
    if (type == 0x0f) return read(1)[0];
    if (type == 0x10) { const Bytes b = read(2); return b[0] << 8 | b[1]; }
    if (type == 0x11) { const Bytes b = read(4); return double(std::uint32_t(b[0]) << 24 | std::uint32_t(b[1]) << 16 | std::uint32_t(b[2]) << 8 | b[3]); }
    throw std::runtime_error("Unexpected data from player.");
  }
  Value message() {
    const double deadline = nowMs() + timeout_;
    while (true) {
      if (auto decoded = decodeDbMessage(buffer_.data(), buffer_.size())) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(decoded->consumed));
        return decoded->message;
      }
      fill(deadline);
    }
  }

 private:
  SocketHandle socket_ = kNoSocket;
  int timeout_;
  Bytes buffer_;
};

Bytes u32Field(std::uint32_t value) { return {0x11, std::uint8_t(value >> 24), std::uint8_t(value >> 16), std::uint8_t(value >> 8), std::uint8_t(value)}; }
double messageType(const Value& m) { return num(m, "type"); }
}  // namespace

Value queryTrack(const std::string& host, int dbPort, int ourNumber, int slot, int trackType, double trackId, int timeoutMs) {
  int port = 0;
  {
    Connection lookup(host, dbPort, timeoutMs);
    Bytes request{0, 0, 0, 0x0f};
    const char* name = "RemoteDBServer";
    request.insert(request.end(), name, name + std::strlen(name) + 1);
    lookup.write(request);
    const Bytes answer = lookup.read(2);
    port = answer[0] << 8 | answer[1];
  }
  Connection socket(host, port, timeoutMs);
  socket.write(u32Field(1));
  if (socket.field() != 1) throw std::runtime_error("Player refused the database connection.");
  socket.write(dbMessage(0xfffffffe, 0x0000, {static_cast<std::uint32_t>(ourNumber)}));
  if (messageType(socket.message()) != 0x4000) throw std::runtime_error("Player refused our device number for track lookups.");
  const std::uint32_t descriptor = static_cast<std::uint32_t>(ourNumber) << 24 | 1u << 16 | static_cast<std::uint32_t>(slot) << 8 | static_cast<std::uint32_t>(trackType);
  socket.write(dbMessage(1, 0x2002, {descriptor, static_cast<std::uint32_t>(trackId)}));
  const Value answer = socket.message();
  if (messageType(answer) != 0x4000) throw std::runtime_error("Track not found on the player.");
  const Value* args = get(answer, "args");
  const double count = args && args->isArray() && args->asArray().size() > 1 && args->asArray()[1].isNumber() ? args->asArray()[1].asNumber() : 0;
  const int total = static_cast<int>(std::min(64.0, std::isfinite(count) ? count : 0));
  Array items;
  if (total > 0) {
    socket.write(dbMessage(2, 0x3000, {descriptor, 0, static_cast<std::uint32_t>(total), 0, static_cast<std::uint32_t>(total), 0x0c}));
    if (messageType(socket.message()) != 0x4001) throw std::runtime_error("Unexpected menu from player.");
    for (int index = 0; index < total; ++index) {
      const Value item = socket.message();
      items.push_back(item);
      if (messageType(item) != 0x4101) break;
    }
  }
  socket.write(dbMessage(3, 0x0100, {}));
  return trackFromItems(trackId, items);
}

Value networkInterfaces() {
  Array out;  // [[name, entries]...] in system order
#ifdef _WIN32
  ULONG size = 16 * 1024;
  std::vector<std::uint8_t> buffer(size);
  auto* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
  if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, list, &size) == ERROR_BUFFER_OVERFLOW) {
    buffer.resize(size);
    list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, list, &size) != NO_ERROR) return out;
  }
  for (auto* adapter = list; adapter; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp) continue;
    char mac[18] = "00:00:00:00:00:00";
    if (adapter->PhysicalAddressLength == 6)
      std::snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", adapter->PhysicalAddress[0], adapter->PhysicalAddress[1], adapter->PhysicalAddress[2],
                    adapter->PhysicalAddress[3], adapter->PhysicalAddress[4], adapter->PhysicalAddress[5]);
    Array entries;
    for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
      const auto* address = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
      if (address->sin_family != AF_INET) continue;
      char text[INET_ADDRSTRLEN] = {};
      inet_ntop(AF_INET, &address->sin_addr, text, sizeof text);
      const std::uint32_t mask = unicast->OnLinkPrefixLength ? ~0u << (32 - unicast->OnLinkPrefixLength) : 0;
      char maskText[INET_ADDRSTRLEN] = {};
      in_addr maskAddress{};
      maskAddress.s_addr = htonl(mask);
      inet_ntop(AF_INET, &maskAddress, maskText, sizeof maskText);
      entries.push_back(Object{{"address", text}, {"netmask", maskText}, {"family", "IPv4"}, {"internal", adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK}, {"mac", mac}});
    }
    if (entries.empty()) continue;
    int length = WideCharToMultiByte(CP_UTF8, 0, adapter->FriendlyName, -1, nullptr, 0, nullptr, nullptr);
    std::string name(length > 0 ? length - 1 : 0, '\0');
    if (length > 1) WideCharToMultiByte(CP_UTF8, 0, adapter->FriendlyName, -1, name.data(), length, nullptr, nullptr);
    out.push_back(Array{name.empty() ? std::string(adapter->AdapterName) : name, entries});
  }
#else
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return out;
  for (ifaddrs* entry = list; entry; entry = entry->ifa_next) {
    if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET || !entry->ifa_netmask) continue;
    char text[INET_ADDRSTRLEN] = {}, maskText[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(entry->ifa_addr)->sin_addr, text, sizeof text);
    inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(entry->ifa_netmask)->sin_addr, maskText, sizeof maskText);
    auto group = std::find_if(out.begin(), out.end(), [&](const Value& pair) { return pair.asArray()[0].asString() == entry->ifa_name; });
    if (group == out.end()) { out.push_back(Array{std::string(entry->ifa_name), Array{}}); group = out.end() - 1; }
    json::mutableArray((*json::mutableArray(*group))[1])->push_back(Object{{"address", text}, {"netmask", maskText}, {"family", "IPv4"},
                                                    {"internal", (entry->ifa_flags & IFF_LOOPBACK) != 0}, {"mac", "00:00:00:00:00:00"}});
  }
  freeifaddrs(list);
#endif
  return out;
}

ProLinkClient::ProLinkClient(const Value& options, std::function<void(const ProLinkState::Event&)> onEvent)
    : state_(options), onEvent_(std::move(onEvent)) {
  if (const Value* bind = get(options, "bindAddress"); bind && bind->isString()) bindAddress_ = bind->asString();
  if (const Value* fixed = get(options, "interfaces"); fixed && fixed->isArray()) fixedInterfaces_ = *fixed;
}

ProLinkClient::~ProLinkClient() { stop(); }

Value ProLinkClient::interfaces() const { return fixedInterfaces_ ? *fixedInterfaces_ : networkInterfaces(); }

void ProLinkClient::start() {
  if (running_) return;
  winsock();
  const char* names[3] = {"announce", "beat", "status"};
  for (int i = 0; i < 3; ++i) {
    const SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    const int yes = 1;
    bool ok = s != kNoSocket;
    if (ok) {
      ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
      ::setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), sizeof yes);
      sockaddr_in local{};
      local.sin_family = AF_INET;
      local.sin_port = htons(static_cast<std::uint16_t>(num(state_.ports(), names[i])));
      inet_pton(AF_INET, bindAddress_.c_str(), &local.sin_addr);
      ok = ::bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local) == 0;
    }
    if (!ok) {
      const int error = lastError();
      if (s != kNoSocket) closeSocket(s);
      stop();
      throw std::runtime_error("Pro DJ Link ports are busy or blocked (bind error " + std::to_string(error) + " on port " + integer(num(state_.ports(), names[i])) + ").");
    }
    sockets_[i] = static_cast<std::intptr_t>(s);
  }
  {
    std::lock_guard lock(mutex_);
    state_.setRunning(true);
    state_.setSending(true);
  }
  running_ = true;
  worker_ = std::thread([this] { run(); });
}

void ProLinkClient::stop() {
  running_ = false;
  if (worker_.joinable()) worker_.join();
  for (auto& lookup : lookups_) if (lookup.joinable()) lookup.join();
  lookups_.clear();
  for (auto& s : sockets_) if (s != -1) { closeSocket(static_cast<SocketHandle>(s)); s = -1; }
  std::lock_guard lock(mutex_);
  state_.setRunning(false);
  state_.setSending(false);
  state_.reset();
}

Value ProLinkClient::snapshot() const {
  std::lock_guard lock(mutex_);
  return state_.snapshot(nowMs());
}

void ProLinkClient::deliver(const ProLinkState::Events& events) {
  for (const auto& event : events) {
    if (event.kind == ProLinkState::Event::Announce) {
      sockaddr_in target{};
      target.sin_family = AF_INET;
      target.sin_port = htons(static_cast<std::uint16_t>(num(state_.ports(), "announce")));
      if (inet_pton(AF_INET, str(event.body, "address").c_str(), &target.sin_addr) == 1)
        ::sendto(static_cast<SocketHandle>(sockets_[0]), reinterpret_cast<const char*>(event.packet.data()), static_cast<int>(event.packet.size()), 0,
                 reinterpret_cast<sockaddr*>(&target), sizeof target);
      continue;
    }
    if (event.kind == ProLinkState::Event::Lookup) {
      const Value request = event.body;
      lookups_.emplace_back([this, request] {
        Value track;
        std::string error;
        try {
          track = queryTrack(str(request, "host"), static_cast<int>(num(request, "dbPort")), static_cast<int>(num(request, "ourNumber")), static_cast<int>(num(request, "slot")),
                             static_cast<int>(num(request, "trackType")), num(request, "trackId"));
        } catch (const std::exception& problem) {
          error = problem.what();
          if (error.empty()) error = "lookup failed";
        }
        ProLinkState::Events done;
        {
          std::lock_guard lock(mutex_);
          done = state_.lookupDone(str(request, "key"), track, error, nowMs());
        }
        for (const auto& e : done) if (onEvent_) onEvent_(e);
      });
      continue;
    }
    if (onEvent_) onEvent_(event);
  }
}

void ProLinkClient::run() {
  auto interfacesFn = [this] { return interfaces(); };
  double nextTick = nowMs();
  std::vector<std::uint8_t> buffer(2048);
  while (running_) {
    const double now = nowMs();
    if (now >= nextTick) {
      ProLinkState::Events events;
      {
        std::lock_guard lock(mutex_);
        events = state_.tick(now, interfacesFn);
      }
      deliver(events);
      nextTick = now + kAnnounceInterval;
    }
    const int wait = static_cast<int>(std::clamp(nextTick - nowMs(), 1.0, 50.0));
#ifdef _WIN32
    WSAPOLLFD entries[3];
    for (int i = 0; i < 3; ++i) entries[i] = {static_cast<SocketHandle>(sockets_[i]), POLLRDNORM, 0};
    const int ready = WSAPoll(entries, 3, wait);
#else
    pollfd entries[3];
    for (int i = 0; i < 3; ++i) entries[i] = {static_cast<SocketHandle>(sockets_[i]), POLLIN, 0};
    const int ready = ::poll(entries, 3, wait);
#endif
    if (ready <= 0) continue;
    for (int i = 0; i < 3; ++i) {
      if (!(entries[i].revents & kReadable)) continue;
      sockaddr_in remote{};
      socklen_t size = sizeof remote;
      const auto got = ::recvfrom(static_cast<SocketHandle>(sockets_[i]), reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()), 0,
                                  reinterpret_cast<sockaddr*>(&remote), &size);
      if (got <= 0) continue;
      char address[INET_ADDRSTRLEN] = {};
      inet_ntop(AF_INET, &remote.sin_addr, address, sizeof address);
      ProLinkState::Events events;
      {
        std::lock_guard lock(mutex_);
        const double t = nowMs();
        if (i == 0) events = state_.announce(buffer.data(), static_cast<std::size_t>(got), address, t, interfacesFn);
        else if (i == 1) events = state_.beat(buffer.data(), static_cast<std::size_t>(got), t);
        else events = state_.status(buffer.data(), static_cast<std::size_t>(got), t);
      }
      deliver(events);
    }
  }
}

}  // namespace prism::logic
