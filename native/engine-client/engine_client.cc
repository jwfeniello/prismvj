// N-API client for the native engine's shared-memory channels
// (docs/engine-protocol.md): the shared clock, the status block and the CPU
// frame ring. The
// control pipe needs no addon; Node's net module speaks it directly
// (electron/engine-host.cjs).
//
// Electron's V8 sandbox forbids external ArrayBuffers, so every read copies
// into a buffer that JavaScript owns.
#include <node_api.h>

#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "platform/clock.h"
#include "platform/shared_memory.h"
#include "status/frame_ring_layout.h"
#include "status/status_layout.h"

namespace {

using prism::platform::SharedMemory;
namespace status = prism::status;

struct FramesHandle {
  SharedMemory memory;
  std::vector<std::uint8_t> copy;
};

struct StatusHandle {
  SharedMemory memory;
  std::vector<std::uint8_t> copy = std::vector<std::uint8_t>(status::kBlockSize);
};

napi_value fail(napi_env env, const std::string& message) {
  napi_throw_error(env, nullptr, message.c_str());
  return nullptr;
}

bool stringArg(napi_env env, napi_value value, std::string& out) {
  size_t length = 0;
  if (napi_get_value_string_utf8(env, value, nullptr, 0, &length) != napi_ok) return false;
  out.resize(length);
  return napi_get_value_string_utf8(env, value, out.data(), length + 1, &length) == napi_ok;
}

void setNumber(napi_env env, napi_value object, const char* key, double value) {
  napi_value number;
  napi_create_double(env, value, &number);
  napi_set_named_property(env, object, key, number);
}

napi_value Now(napi_env env, napi_callback_info) {
  napi_value result;
  napi_create_double(env, prism::platform::now(), &result);
  return result;
}

// openStatus(name) -> handle. Read-only view of the engine's status block.
napi_value OpenStatus(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1];
  napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
  std::string name;
  if (argc < 1 || !stringArg(env, argv[0], name)) return fail(env, "openStatus(name) needs the status block name.");
  try {
    auto handle = std::make_unique<StatusHandle>();
    handle->memory = SharedMemory::open(name, status::kBlockSize);
    if (status::get<std::uint32_t>(handle->memory.data(), status::offset::magic) != status::kMagic) {
      return fail(env, "Shared memory " + name + " is not a PrismVJ status block.");
    }
    napi_value external;
    napi_create_external(env, handle.get(), [](napi_env, void* data, void*) { delete static_cast<StatusHandle*>(data); }, nullptr, &external);
    handle.release();
    return external;
  } catch (const std::exception& problem) {
    return fail(env, problem.what());
  }
}

// readStatus(handle) -> { sequence, time, frame, fps, cpuMs, gpuMs, revision,
// missedPresents, voices, meters, spectra, tail, block } or null when the
// writer kept the block busy.
napi_value ReadStatus(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1];
  napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
  void* data = nullptr;
  if (argc < 1 || napi_get_value_external(env, argv[0], &data) != napi_ok || !data) return fail(env, "readStatus(handle) needs a handle from openStatus.");
  auto* handle = static_cast<StatusHandle*>(data);
  napi_value result;
  if (!status::readConsistent(handle->memory.data(), handle->copy.data())) {
    napi_get_null(env, &result);
    return result;
  }
  const std::uint8_t* block = handle->copy.data();
  if (status::get<std::uint32_t>(block, status::offset::version) != status::kLayoutVersion) return fail(env, "Status block layout version mismatch.");
  napi_create_object(env, &result);
  setNumber(env, result, "sequence", static_cast<double>(status::get<std::uint64_t>(block, status::offset::sequence)));
  setNumber(env, result, "time", status::get<double>(block, status::offset::time));
  setNumber(env, result, "frame", static_cast<double>(status::get<std::uint64_t>(block, status::offset::frame)));
  setNumber(env, result, "fps", status::get<float>(block, status::offset::fps));
  setNumber(env, result, "cpuMs", status::get<float>(block, status::offset::cpuMs));
  setNumber(env, result, "gpuMs", status::get<float>(block, status::offset::gpuMs));
  setNumber(env, result, "revision", status::get<float>(block, status::offset::revision));
  setNumber(env, result, "missedPresents", status::get<std::uint32_t>(block, status::offset::missed));
  setNumber(env, result, "voices", status::get<std::uint32_t>(block, status::offset::voices));
  setNumber(env, result, "meters", status::get<std::uint32_t>(block, status::offset::meters));
  setNumber(env, result, "spectra", status::get<std::uint32_t>(block, status::offset::spectra));
  const auto at = status::get<std::uint32_t>(block, status::offset::tailOffset);
  const auto length = status::get<std::uint32_t>(block, status::offset::tailLength);
  if (at < status::offset::arrays || at > status::kBlockSize || length > status::kBlockSize - at) return fail(env, "Status block tail is out of range.");
  napi_value tail;
  napi_create_string_utf8(env, reinterpret_cast<const char*>(block + at), length, &tail);
  napi_set_named_property(env, result, "tail", tail);
  // The binary arrays (voices, meters, spectra) for callers that decode them.
  napi_value copy;
  void* bytes = nullptr;
  napi_create_buffer_copy(env, at, block, &bytes, &copy);
  napi_set_named_property(env, result, "block", copy);
  return result;
}

// openFrames(name) -> handle. Read-only view of the engine's CPU frame ring.
napi_value OpenFrames(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1];
  napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
  std::string name;
  if (argc < 1 || !stringArg(env, argv[0], name)) return fail(env, "openFrames(name) needs the frame ring name.");
  try {
    auto header = SharedMemory::open(name, prism::ring::kHeader);
    if (prism::ring::get<std::uint32_t>(header.data(), prism::ring::offset::magic) != prism::ring::kMagic) return fail(env, "Shared memory " + name + " is not a PrismVJ frame ring.");
    if (prism::ring::get<std::uint32_t>(header.data(), prism::ring::offset::version) != prism::ring::kLayoutVersion) return fail(env, "Frame ring layout version mismatch.");
    const auto slots = prism::ring::get<std::uint32_t>(header.data(), prism::ring::offset::slots);
    const auto slotBytes = prism::ring::get<std::uint32_t>(header.data(), prism::ring::offset::slotBytes);
    if (!slots || slots > prism::ring::kSlots || slotBytes < prism::ring::kSlotHeader) return fail(env, "Frame ring header is invalid.");
    auto handle = std::make_unique<FramesHandle>();
    handle->memory = SharedMemory::open(name, prism::ring::kHeader + static_cast<std::size_t>(slots) * slotBytes);
    handle->copy.resize(slotBytes - prism::ring::kSlotHeader);
    napi_value external;
    napi_create_external(env, handle.get(), [](napi_env, void* data, void*) { delete static_cast<FramesHandle*>(data); }, nullptr, &external);
    handle.release();
    return external;
  } catch (const std::exception& problem) {
    return fail(env, problem.what());
  }
}

// readFrame(handle) -> { width, height, frame, stamp, slot, pixels } for the
// newest complete frame, or null. Pixels: RGBA8, premultiplied, row 0 first.
napi_value ReadFrame(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1];
  napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
  void* data = nullptr;
  if (argc < 1 || napi_get_value_external(env, argv[0], &data) != napi_ok || !data) return fail(env, "readFrame(handle) needs a handle from openFrames.");
  auto* handle = static_cast<FramesHandle*>(data);
  prism::ring::Snapshot snapshot;
  napi_value result;
  if (!prism::ring::readNewest(handle->memory.data(), handle->copy.data(), handle->copy.size(), snapshot)) {
    napi_get_null(env, &result);
    return result;
  }
  napi_create_object(env, &result);
  setNumber(env, result, "width", snapshot.width);
  setNumber(env, result, "height", snapshot.height);
  setNumber(env, result, "frame", static_cast<double>(snapshot.frame));
  setNumber(env, result, "stamp", snapshot.stamp);
  setNumber(env, result, "slot", snapshot.slot);
  napi_value pixels;
  void* bytes = nullptr;
  napi_create_buffer_copy(env, static_cast<std::size_t>(snapshot.width) * snapshot.height * 4, handle->copy.data(), &bytes, &pixels);
  napi_set_named_property(env, result, "pixels", pixels);
  return result;
}

napi_value Init(napi_env env, napi_value exports) {
  const napi_property_descriptor properties[] = {
      {"now", nullptr, Now, nullptr, nullptr, nullptr, napi_default, nullptr},
      {"openStatus", nullptr, OpenStatus, nullptr, nullptr, nullptr, napi_default, nullptr},
      {"readStatus", nullptr, ReadStatus, nullptr, nullptr, nullptr, napi_default, nullptr},
      {"openFrames", nullptr, OpenFrames, nullptr, nullptr, nullptr, napi_default, nullptr},
      {"readFrame", nullptr, ReadFrame, nullptr, nullptr, nullptr, napi_default, nullptr},
  };
  napi_define_properties(env, exports, sizeof properties / sizeof properties[0], properties);
  napi_value layout;
  napi_create_uint32(env, status::kLayoutVersion, &layout);
  napi_set_named_property(env, exports, "statusLayoutVersion", layout);
  return exports;
}

}  // namespace

NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)
