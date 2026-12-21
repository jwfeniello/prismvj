// Decoded-frame cache with a background decoder for GPU-codec movies
// (GpuVideoPlayer.request/_evict/closest in reference/gpu-video/player.js): the frame
// at the playhead plus up to `ahead` frames in the playback direction decode
// on a worker thread, at most `maxFrames` stay decoded, and while the wanted
// frame is still decoding the one the playhead passed most recently is shown.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "media/hap.h"

namespace prism::media {

class FramePrefetcher {
 public:
  using Decode = std::function<VideoFrame(std::size_t index)>;
  FramePrefetcher(Decode decode, std::size_t count, std::size_t maxFrames = 12);
  ~FramePrefetcher();
  FramePrefetcher(const FramePrefetcher&) = delete;
  FramePrefetcher& operator=(const FramePrefetcher&) = delete;

  struct Request {
    std::size_t index = 0;
    int direction = 1;
    std::size_t step = 1, ahead = 0, first = 0, last = 0;
    bool wrap = true;
  };
  // The wanted list: index first, then the frames ahead (wrapping inside
  // first..last when looping). Frames no longer wanted stop being queued.
  void request(const Request& request);
  std::vector<std::size_t> wanted() const;

  // A decoded frame, or null while it is still decoding.
  std::shared_ptr<const VideoFrame> frame(std::size_t index) const;
  // Decodes on the calling thread (deterministic test rendering). Throws.
  std::shared_ptr<const VideoFrame> decodeNow(std::size_t index);
  // closest(): among decoded frames and `presented`, the one the playhead
  // passed most recently in `direction`; -1 when none.
  std::int64_t closest(std::size_t index, int direction, std::int64_t presented) const;
  // Marks the shown frame so eviction keeps it.
  void presented(std::size_t index);
  // The last background decode error, cleared by the next good decode.
  std::string takeError();
  std::vector<std::size_t> decodedFrames() const;

 private:
  void run();
  void evict();
  Decode decode_;
  std::size_t count_, maxFrames_;
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<std::size_t> wanted_;
  std::map<std::size_t, std::shared_ptr<const VideoFrame>> frames_;
  std::set<std::size_t> decoding_;
  std::int64_t presented_ = -1;
  std::string error_;
  bool stop_ = false;
  std::thread worker_;
};

}  // namespace prism::media
