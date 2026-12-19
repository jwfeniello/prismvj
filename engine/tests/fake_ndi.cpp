// A stand-in for the NDI runtime in tests: senders and receivers meet in a
// map, in this process. Only the functions the engine calls exist.
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Processing.NDI.Lib.h"

namespace {
struct Picture {
  std::vector<std::uint8_t> bytes;
  int width = 0, height = 0;
  std::uint64_t number = 0;
};
std::mutex lock;
std::condition_variable changed;
std::map<std::string, Picture> pictures;  // by sender name
struct Peer {
  std::string name;
  std::uint64_t seen = 0;
};
std::vector<std::string> names;
std::vector<NDIlib_source_t> sources;

bool initialize() { return true; }
void destroy() {}
const char* version() { return "fake"; }
NDIlib_send_instance_t sendCreate(const NDIlib_send_create_t* create) {
  std::lock_guard guard(lock);
  pictures[create->p_ndi_name];
  return reinterpret_cast<NDIlib_send_instance_t>(new Peer{create->p_ndi_name});
}
void sendDestroy(NDIlib_send_instance_t instance) {
  auto* peer = reinterpret_cast<Peer*>(instance);
  std::lock_guard guard(lock);
  pictures.erase(peer->name);
  delete peer;
}
void sendVideo(NDIlib_send_instance_t instance, const NDIlib_video_frame_v2_t* frame) {
  std::lock_guard guard(lock);
  Picture& picture = pictures[reinterpret_cast<Peer*>(instance)->name];
  picture.width = frame->xres;
  picture.height = frame->yres;
  picture.bytes.assign(frame->p_data, frame->p_data + static_cast<std::size_t>(frame->line_stride_in_bytes) * static_cast<std::size_t>(frame->yres));
  ++picture.number;
  changed.notify_all();
}
NDIlib_recv_instance_t receiveCreate(const NDIlib_recv_create_v3_t* create) { return reinterpret_cast<NDIlib_recv_instance_t>(new Peer{create->source_to_connect_to.p_ndi_name}); }
void receiveDestroy(NDIlib_recv_instance_t instance) { delete reinterpret_cast<Peer*>(instance); }
NDIlib_frame_type_e receive(NDIlib_recv_instance_t instance, NDIlib_video_frame_v2_t* video, NDIlib_audio_frame_v2_t*, NDIlib_metadata_frame_t*, std::uint32_t timeout) {
  auto* peer = reinterpret_cast<Peer*>(instance);
  std::unique_lock guard(lock);
  const auto ready = [&] { const auto found = pictures.find(peer->name); return found != pictures.end() && found->second.number > peer->seen; };
  if (!changed.wait_for(guard, std::chrono::milliseconds(timeout), ready)) return NDIlib_frame_type_none;
  const Picture& picture = pictures[peer->name];
  peer->seen = picture.number;
  *video = NDIlib_video_frame_v2_t();
  video->xres = picture.width;
  video->yres = picture.height;
  video->FourCC = NDIlib_FourCC_video_type_RGBX;
  video->line_stride_in_bytes = picture.width * 4;
  video->p_data = new std::uint8_t[picture.bytes.size()];
  std::copy(picture.bytes.begin(), picture.bytes.end(), video->p_data);
  return NDIlib_frame_type_video;
}
void freeVideo(NDIlib_recv_instance_t, const NDIlib_video_frame_v2_t* video) { delete[] video->p_data; }
int connections(NDIlib_recv_instance_t instance) {
  std::lock_guard guard(lock);
  return pictures.count(reinterpret_cast<Peer*>(instance)->name) ? 1 : 0;
}
NDIlib_find_instance_t findCreate(const NDIlib_find_create_t*) { return reinterpret_cast<NDIlib_find_instance_t>(&names); }
const NDIlib_source_t* findSources(NDIlib_find_instance_t, std::uint32_t* count) {
  std::lock_guard guard(lock);
  names.clear();
  sources.clear();
  for (const auto& [name, picture] : pictures) names.push_back(name);
  for (const std::string& name : names) sources.emplace_back(name.c_str(), nullptr);
  *count = static_cast<std::uint32_t>(sources.size());
  return sources.data();
}
}  // namespace

extern "C" __declspec(dllexport) const NDIlib_v6* NDIlib_v6_load() {
  static NDIlib_v6 lib = [] {
    NDIlib_v6 out = {};
    out.initialize = initialize;
    out.destroy = destroy;
    out.version = version;
    out.send_create = sendCreate;
    out.send_destroy = sendDestroy;
    out.send_send_video_v2 = sendVideo;
    out.recv_create_v3 = receiveCreate;
    out.recv_destroy = receiveDestroy;
    out.recv_capture_v2 = receive;
    out.recv_free_video_v2 = freeVideo;
    out.recv_get_no_connections = connections;
    out.find_create_v2 = findCreate;
    out.find_get_current_sources = findSources;
    return out;
  }();
  return &lib;
}
