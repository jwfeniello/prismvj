#include "engine_status.h"

#include "protocol/json.h"

namespace prism::ui {

bool EngineStatus::open(const QString& name, QString* error) {
  try {
    memory_ = platform::SharedMemory::open(name.toStdString(), status::kBlockSize);
    copy_.resize(status::kBlockSize);
    return true;
  } catch (const std::exception& problem) {
    memory_ = {};
    if (error) *error = QString::fromUtf8(problem.what());
    return false;
  }
}

std::optional<Levels> EngineStatus::read() {
  if (!memory_ || !status::readConsistent(memory_.data(), copy_.data())) return std::nullopt;
  return parse(copy_.data());
}

std::optional<Levels> EngineStatus::parse(const std::uint8_t* block) {
  using namespace status;
  if (status::get<std::uint32_t>(block, offset::magic) != kMagic || status::get<std::uint32_t>(block, offset::version) != kLayoutVersion) return std::nullopt;
  const std::size_t meters = status::get<std::uint32_t>(block, offset::meters), spectra = status::get<std::uint32_t>(block, offset::spectra);
  const std::size_t at = status::get<std::uint32_t>(block, offset::tailOffset), length = status::get<std::uint32_t>(block, offset::tailLength);
  if (meters > kMaxMeters || spectra > kMaxSpectra || spectrumAt(meters, spectra) > at || at > kBlockSize || length > kBlockSize - at) return std::nullopt;
  json::Value tail;
  try { tail = json::parse(std::string_view(reinterpret_cast<const char*>(block + at), length)); } catch (const std::exception&) { return std::nullopt; }
  const auto names = [&](const char* key, std::size_t count) {
    std::vector<std::string> out;
    if (const json::Value* list = tail.find(key); list && list->isArray())
      for (const json::Value& item : list->asArray()) if (item.isString()) out.push_back(item.asString());
    out.resize(std::min(out.size(), count));
    return out;
  };
  Levels levels;
  levels.frame = status::get<std::uint64_t>(block, offset::frame);
  levels.time = status::get<double>(block, offset::time);
  levels.fps = status::get<float>(block, offset::fps);
  levels.cpuMs = status::get<float>(block, offset::cpuMs);
  levels.gpuMs = status::get<float>(block, offset::gpuMs);
  levels.missed = status::get<std::uint32_t>(block, offset::missed);
  std::size_t index = 0;
  for (const std::string& id : names("meters", meters)) {
    Levels::Meter& meter = levels.meters[id];
    for (std::size_t c = 0; c < 2; ++c) {
      meter.peak[c] = status::get<float>(block, meterAt(index) + c * sizeof(float));
      meter.rms[c] = status::get<float>(block, meterAt(index) + (2 + c) * sizeof(float));
    }
    ++index;
  }
  if (const json::Value* timecode = tail.find("timecode"); timecode && timecode->isObject()) {
    const json::Value *locked = timecode->find("locked"), *seconds = timecode->find("seconds"), *label = timecode->find("label"), *fps = timecode->find("fps");
    levels.timecode.emplace();
    levels.timecode->locked = locked && locked->isBool() && locked->asBool();
    if (seconds && seconds->isNumber()) levels.timecode->seconds = seconds->asNumber();
    if (fps && fps->isNumber()) levels.timecode->fps = fps->asNumber();
    if (label && label->isString()) levels.timecode->label = QString::fromStdString(label->asString());
  }
  index = 0;
  for (const std::string& source : names("spectra", spectra)) {
    std::vector<double>& bands = levels.spectra.bands[source];
    for (std::size_t i = 0; i < kSpectrumFloats; ++i) bands.push_back(status::get<float>(block, spectrumAt(meters, index) + i * sizeof(float)));
    ++index;
  }
  return levels;
}

}  // namespace prism::ui
