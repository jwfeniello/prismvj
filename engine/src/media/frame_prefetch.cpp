#include "media/frame_prefetch.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace prism::media {

FramePrefetcher::FramePrefetcher(Decode decode, std::size_t count, std::size_t maxFrames)
    : decode_(std::move(decode)), count_(count), maxFrames_(std::max<std::size_t>(1, maxFrames)) {
  worker_ = std::thread([this] { run(); });
}

FramePrefetcher::~FramePrefetcher() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  wake_.notify_all();
  worker_.join();
}

void FramePrefetcher::request(const Request& request) {
  std::vector<std::size_t> wanted{request.index};
  const std::int64_t first = static_cast<std::int64_t>(request.first), last = static_cast<std::int64_t>(std::max(request.first, request.last));
  const std::int64_t span = last - first + 1;
  for (std::size_t k = 1; k <= request.ahead; ++k) {
    std::int64_t next = static_cast<std::int64_t>(request.index) + request.direction * static_cast<std::int64_t>(request.step * k);
    if (next < first || next > last) {
      if (!request.wrap || span <= 0) break;
      next = first + (((next - first) % span) + span) % span;
    }
    if (std::find(wanted.begin(), wanted.end(), static_cast<std::size_t>(next)) == wanted.end()) wanted.push_back(static_cast<std::size_t>(next));
  }
  {
    std::lock_guard lock(mutex_);
    wanted_ = std::move(wanted);
    evict();
  }
  wake_.notify_all();
}

std::vector<std::size_t> FramePrefetcher::wanted() const {
  std::lock_guard lock(mutex_);
  return wanted_;
}

std::shared_ptr<const VideoFrame> FramePrefetcher::frame(std::size_t index) const {
  std::lock_guard lock(mutex_);
  const auto found = frames_.find(index);
  return found != frames_.end() ? found->second : nullptr;
}

std::shared_ptr<const VideoFrame> FramePrefetcher::decodeNow(std::size_t index) {
  if (auto ready = frame(index)) return ready;
  auto decoded = std::make_shared<const VideoFrame>(decode_(index));
  std::lock_guard lock(mutex_);
  frames_[index] = decoded;
  evict();
  return decoded;
}

std::int64_t FramePrefetcher::closest(std::size_t index, int direction, std::int64_t presented) const {
  std::lock_guard lock(mutex_);
  std::int64_t best = -1, bestDistance = INT64_MAX;
  auto consider = [&](std::int64_t frame) {
    const std::int64_t passed = (static_cast<std::int64_t>(index) - frame) * (direction < 0 ? -1 : 1);
    const std::int64_t distance = passed >= 0 ? passed : static_cast<std::int64_t>(count_) - passed;
    if (distance < bestDistance) { best = frame; bestDistance = distance; }
  };
  for (const auto& [frame, decoded] : frames_) { (void)decoded; consider(static_cast<std::int64_t>(frame)); }
  if (presented >= 0) consider(presented);
  return best;
}

void FramePrefetcher::presented(std::size_t index) {
  std::lock_guard lock(mutex_);
  presented_ = static_cast<std::int64_t>(index);
}

std::string FramePrefetcher::takeError() {
  std::lock_guard lock(mutex_);
  return std::exchange(error_, {});
}

std::vector<std::size_t> FramePrefetcher::decodedFrames() const {
  std::lock_guard lock(mutex_);
  std::vector<std::size_t> out;
  for (const auto& [frame, decoded] : frames_) { (void)decoded; out.push_back(frame); }
  return out;
}

// _evict(): over the limit, drop frames that are neither wanted nor shown.
void FramePrefetcher::evict() {
  for (auto item = frames_.begin(); item != frames_.end() && frames_.size() > maxFrames_;) {
    const bool keep = std::find(wanted_.begin(), wanted_.end(), item->first) != wanted_.end() || static_cast<std::int64_t>(item->first) == presented_;
    item = keep ? std::next(item) : frames_.erase(item);
  }
}

void FramePrefetcher::run() {
  std::unique_lock lock(mutex_);
  while (true) {
    std::int64_t next = -1;
    wake_.wait(lock, [&] {
      if (stop_) return true;
      for (std::size_t index : wanted_)
        if (!frames_.count(index) && !decoding_.count(index)) { next = static_cast<std::int64_t>(index); return true; }
      return false;
    });
    if (stop_) return;
    const auto index = static_cast<std::size_t>(next);
    decoding_.insert(index);
    lock.unlock();
    std::shared_ptr<const VideoFrame> decoded;
    std::string failure;
    try {
      decoded = std::make_shared<const VideoFrame>(decode_(index));
    } catch (const std::exception& problem) {
      failure = problem.what();
    }
    lock.lock();
    decoding_.erase(index);
    if (decoded) {
      // A frame that stopped being wanted while it decoded is still kept, like
      // the JavaScript player; eviction trims the cache.
      frames_[index] = decoded;
      error_.clear();
      evict();
    } else {
      error_ = failure;
      // Do not retry a failing frame until it is requested again.
      wanted_.erase(std::remove(wanted_.begin(), wanted_.end(), index), wanted_.end());
    }
  }
}

}  // namespace prism::media
