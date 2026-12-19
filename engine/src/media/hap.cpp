#include "media/hap.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace prism::media {

namespace {
std::uint32_t be32(const std::uint8_t* p) { return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3]; }
std::uint16_t be16(const std::uint8_t* p) { return static_cast<std::uint16_t>((p[0] << 8) | p[1]); }
std::uint64_t be64(const std::uint8_t* p) { return (std::uint64_t(be32(p)) << 32) | be32(p + 4); }
std::uint32_t le32(const std::uint8_t* p) { return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24); }
std::string fourcc(const std::uint8_t* p) { return std::string(reinterpret_cast<const char*>(p), 4); }

using Visit = std::function<void(const std::string&, std::size_t, std::size_t)>;

void atoms(const std::vector<std::uint8_t>& bytes, std::size_t start, std::size_t end, const Visit& visit) {
  for (std::size_t offset = start; offset + 8 <= end;) {
    std::uint64_t size = be32(&bytes[offset]);
    std::size_t header = 8;
    const std::string type = fourcc(&bytes[offset + 4]);
    if (size == 1) {
      if (offset + 16 > end) throw MediaError("Damaged MOV atom " + type + ".");
      size = be64(&bytes[offset + 8]);
      header = 16;
    } else if (size == 0) {
      size = end - offset;
    }
    if (size < header || offset + size > end) throw MediaError("Damaged MOV atom " + type + ".");
    visit(type, offset + header, offset + static_cast<std::size_t>(size));
    offset += static_cast<std::size_t>(size);
  }
}

struct Track {
  std::uint32_t timescale = 0, width = 0, height = 0;
  std::string handler, fourcc;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> stts, stsc;
  std::vector<std::uint32_t> sizes;
  std::vector<std::uint64_t> chunks;
};

Track parseTrack(const std::vector<std::uint8_t>& b, std::size_t start, std::size_t end) {
  Track track;
  auto need = [&](std::size_t at, std::size_t length) { if (at + length > b.size()) throw MediaError("Damaged MOV track."); };
  Visit visit = [&](const std::string& type, std::size_t from, std::size_t to) {
    static const char* containers[] = {"moov", "trak", "mdia", "minf", "stbl"};
    for (const char* name : containers) if (type == name) { atoms(b, from, to, visit); return; }
    if (type == "mdhd") {
      need(from, 24);
      track.timescale = be32(&b[from + (b[from] == 1 ? 20 : 12)]);
    } else if (type == "hdlr") {
      need(from, 12);
      if (fourcc(&b[from + 4]) != "dhlr") track.handler = fourcc(&b[from + 8]);  // media, not data, handler
    } else if (type == "stsd") {
      need(from, 8);
      if (be32(&b[from + 4]) < 1) return;
      const std::size_t entry = from + 8;
      need(entry, 36);
      track.fourcc = fourcc(&b[entry + 4]);
      track.width = be16(&b[entry + 32]);
      track.height = be16(&b[entry + 34]);
    } else if (type == "stts" || type == "stsc") {
      need(from, 8);
      const std::uint32_t count = be32(&b[from + 4]);
      const std::size_t step = type == "stts" ? 8 : 12;
      need(from + 8, static_cast<std::size_t>(count) * step);
      auto& list = type == "stts" ? track.stts : track.stsc;
      for (std::uint32_t i = 0; i < count; ++i) list.emplace_back(be32(&b[from + 8 + i * step]), be32(&b[from + 12 + i * step]));
    } else if (type == "stsz") {
      need(from, 12);
      const std::uint32_t fixed = be32(&b[from + 4]), count = be32(&b[from + 8]);
      if (!fixed) need(from + 12, static_cast<std::size_t>(count) * 4);
      track.sizes.resize(count);
      for (std::uint32_t i = 0; i < count; ++i) track.sizes[i] = fixed ? fixed : be32(&b[from + 12 + i * 4]);
    } else if (type == "stco" || type == "co64") {
      need(from, 8);
      const std::uint32_t count = be32(&b[from + 4]);
      const bool wide = type == "co64";
      need(from + 8, static_cast<std::size_t>(count) * (wide ? 8 : 4));
      track.chunks.resize(count);
      for (std::uint32_t i = 0; i < count; ++i) track.chunks[i] = wide ? be64(&b[from + 8 + i * 8]) : be32(&b[from + 8 + i * 4]);
    }
  };
  atoms(b, start, end, visit);
  return track;
}
}  // namespace

MediaFile::MediaFile(const std::string& path) {
#ifdef _WIN32
  // UTF-8 path to the wide API.
  const int length = MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), nullptr, 0);
  std::wstring wide(static_cast<std::size_t>(std::max(0, length)), L'\0');
  if (length > 0) MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), wide.data(), length);
  file_ = length > 0 ? _wfopen(wide.c_str(), L"rb") : nullptr;
#else
  file_ = std::fopen(path.c_str(), "rb");
#endif
  if (!file_) throw MediaError("Cannot open " + path + ".");
#ifdef _WIN32
  _fseeki64(file_, 0, SEEK_END);
  size_ = static_cast<std::uint64_t>(_ftelli64(file_));
#else
  fseeko(file_, 0, SEEK_END);
  size_ = static_cast<std::uint64_t>(ftello(file_));
#endif
}

MediaFile::~MediaFile() { if (file_) std::fclose(file_); }

std::vector<std::uint8_t> MediaFile::read(std::uint64_t offset, std::uint64_t length) {
  if (offset > size_) return {};
  length = std::min<std::uint64_t>(length, size_ - offset);
  std::vector<std::uint8_t> out(static_cast<std::size_t>(length));
#ifdef _WIN32
  _fseeki64(file_, static_cast<long long>(offset), SEEK_SET);
#else
  fseeko(file_, static_cast<off_t>(offset), SEEK_SET);
#endif
  const std::size_t got = std::fread(out.data(), 1, out.size(), file_);
  out.resize(got);
  return out;
}

Movie demuxMovie(MediaFile& file) {
  std::uint64_t offset = 0;
  std::vector<std::uint8_t> moov;
  const std::uint64_t fileSize = file.size();
  while (offset + 8 <= fileSize) {
    const std::vector<std::uint8_t> header = file.read(offset, 16);
    if (header.size() < 8) break;
    std::uint64_t size = be32(header.data());
    const std::string type = fourcc(&header[4]);
    if (size == 1 && header.size() >= 16) size = be64(&header[8]);
    else if (size == 0) size = fileSize - offset;
    if (size < 8) throw MediaError("Damaged MOV file.");
    if (type == "moov") {
      if (size > 512ull * 1024 * 1024) throw MediaError("The MOV header is too large.");
      moov = file.read(offset, size);
      break;
    }
    offset += size;
  }
  if (moov.empty()) throw MediaError("The MOV file has no movie header.");
  std::vector<Track> tracks;
  atoms(moov, 0, moov.size(), [&](const std::string& type, std::size_t from, std::size_t to) {
    if (type == "moov") atoms(moov, from, to, [&](const std::string& child, std::size_t start, std::size_t end) { if (child == "trak") tracks.push_back(parseTrack(moov, start, end)); });
    if (type == "cmov") throw MediaError("Compressed MOV headers are not supported.");
  });
  const auto video = std::find_if(tracks.begin(), tracks.end(), [](const Track& track) { return track.handler == "vide" && !track.sizes.empty(); });
  if (video == tracks.end()) throw MediaError("The MOV file has no video track.");
  const Track& t = *video;
  if (t.sizes.empty() || t.chunks.empty() || t.stsc.empty() || t.stts.empty() || !t.timescale) throw MediaError("The MOV video track has no frame index.");
  Movie movie;
  movie.fourcc = t.fourcc;
  movie.width = t.width;
  movie.height = t.height;
  movie.count = static_cast<std::uint32_t>(t.sizes.size());
  movie.sizes = t.sizes;
  movie.offsets.assign(movie.count, 0);
  movie.times.assign(static_cast<std::size_t>(movie.count) + 1, 0);
  // sampleTable(): chunk runs to sample offsets, durations to times.
  std::size_t sample = 0;
  for (std::size_t entry = 0; entry < t.stsc.size() && sample < movie.count; ++entry) {
    const auto [first, perChunk] = t.stsc[entry];
    const std::uint64_t last = entry + 1 < t.stsc.size() ? t.stsc[entry + 1].first - 1 : t.chunks.size();
    for (std::uint64_t chunk = first; chunk <= last && sample < movie.count; ++chunk) {
      if (chunk < 1 || chunk > t.chunks.size()) throw MediaError("The MOV frame index is damaged.");
      std::uint64_t at = t.chunks[chunk - 1];
      for (std::uint32_t i = 0; i < perChunk && sample < movie.count; ++i, ++sample) { movie.offsets[sample] = at; at += movie.sizes[sample]; }
    }
  }
  if (sample != movie.count) throw MediaError("The MOV frame index is incomplete.");
  std::uint64_t time = 0;
  std::size_t index = 0;
  for (const auto& [repeat, delta] : t.stts) {
    for (std::uint32_t i = 0; i < repeat && index < movie.count; ++i) { movie.times[index++] = static_cast<double>(time) / t.timescale; time += delta; }
  }
  while (index < movie.count) movie.times[index++] = static_cast<double>(time) / t.timescale;
  movie.times[movie.count] = static_cast<double>(time) / t.timescale;
  movie.duration = movie.times[movie.count];
  movie.frameRate = movie.duration > 0 ? movie.count / movie.duration : 30;
  movie.hasAudio = std::any_of(tracks.begin(), tracks.end(), [](const Track& track) { return track.handler == "soun" && !track.sizes.empty(); });
  return movie;
}

std::uint32_t frameAt(const std::vector<double>& times, std::uint32_t count, double time) {
  if (!count) return 0;
  std::uint32_t low = 0, high = count - 1;
  const double t = time + 1e-7;
  while (low < high) {
    const std::uint32_t middle = (low + high + 1) >> 1;
    if (times[middle] <= t) low = middle; else high = middle - 1;
  }
  return low;
}

std::size_t snappyDecompress(const std::uint8_t* input, std::size_t offset, std::size_t end, std::vector<std::uint8_t>& output, std::size_t outputOffset) {
  std::uint64_t length = 0;
  std::size_t i = offset;
  for (int shift = 0;; shift += 7) {
    if (i >= end || shift >= 35) throw MediaError("Corrupt Snappy length.");
    const std::uint8_t byte = input[i++];
    length += static_cast<std::uint64_t>(byte & 0x7f) << shift;
    if (!(byte & 0x80)) break;
  }
  const std::size_t limit = outputOffset + static_cast<std::size_t>(length);
  if (limit > output.size()) throw MediaError("Snappy data is larger than its texture.");
  std::size_t o = outputOffset;
  while (i < end) {
    const std::uint8_t tag = input[i++];
    const int type = tag & 3;
    if (type == 0) {
      std::size_t size = (tag >> 2) + 1;
      if (size > 60) {
        const std::size_t bytes = size - 60;
        if (i + bytes > end) throw MediaError("Corrupt Snappy literal.");
        size = 0;
        for (std::size_t k = 0; k < bytes; ++k) size |= static_cast<std::size_t>(input[i + k]) << (8 * k);
        size += 1;
        i += bytes;
      }
      if (i + size > end || o + size > limit) throw MediaError("Corrupt Snappy literal.");
      std::memcpy(output.data() + o, input + i, size);
      i += size;
      o += size;
      continue;
    }
    std::size_t size, distance;
    if (type == 1) {
      if (i + 1 > end) throw MediaError("Corrupt Snappy copy.");
      size = ((tag >> 2) & 7) + 4;
      distance = (static_cast<std::size_t>(tag >> 5) << 8) | input[i++];
    } else if (type == 2) {
      if (i + 2 > end) throw MediaError("Corrupt Snappy copy.");
      size = (tag >> 2) + 1;
      distance = input[i] | (input[i + 1] << 8);
      i += 2;
    } else {
      if (i + 4 > end) throw MediaError("Corrupt Snappy copy.");
      size = (tag >> 2) + 1;
      distance = le32(input + i);
      i += 4;
    }
    if (!distance || distance > o - outputOffset || o + size > limit) throw MediaError("Corrupt Snappy copy.");
    // Overlapping copies repeat the last `distance` bytes, so copy forward.
    for (std::size_t from = o - distance, stop = o + size; o < stop;) output[o++] = output[from++];
  }
  if (o != limit) throw MediaError("Truncated Snappy data.");
  return static_cast<std::size_t>(length);
}

namespace {
const std::map<int, std::string>& textureFormats() {
  static const std::map<int, std::string> formats{{0xB, "dxt1"}, {0xE, "dxt5"}, {0xF, "ycocg"}, {0xC, "bc7"}, {0x1, "bc4"}, {0x2, "bc6u"}, {0x3, "bc6s"}};
  return formats;
}

struct Section { int type = 0; std::size_t start = 0, end = 0; };

Section section(const std::vector<std::uint8_t>& b, std::size_t offset, std::size_t limit) {
  if (offset + 4 > limit) throw MediaError("Truncated HAP section.");
  std::size_t size = b[offset] | (b[offset + 1] << 8) | (b[offset + 2] << 16), header = 4;
  const int type = b[offset + 3];
  if (size == 0) {
    if (offset + 8 > limit) throw MediaError("Truncated HAP section.");
    size = le32(&b[offset + 4]);
    header = 8;
  }
  const std::size_t start = offset + header, end = start + size;
  if (end > limit) throw MediaError("Truncated HAP section.");
  return {type, start, end};
}

std::size_t chunked(const std::vector<std::uint8_t>& b, std::size_t start, std::size_t end, std::vector<std::uint8_t>& output) {
  const Section instructions = section(b, start, end);
  if (instructions.type != 0x01) throw MediaError("HAP chunk instructions are missing.");
  std::vector<std::uint8_t> compressors;
  std::vector<std::uint32_t> sizes, offsets;
  bool hasOffsets = false;
  for (std::size_t offset = instructions.start; offset < instructions.end;) {
    const Section part = section(b, offset, instructions.end);
    const std::size_t length = part.end - part.start;
    if (part.type == 0x02) compressors.assign(b.begin() + static_cast<std::ptrdiff_t>(part.start), b.begin() + static_cast<std::ptrdiff_t>(part.end));
    else if (part.type == 0x03) { sizes.clear(); for (std::size_t k = 0; k + 4 <= length; k += 4) sizes.push_back(le32(&b[part.start + k])); }
    else if (part.type == 0x04) { hasOffsets = true; offsets.clear(); for (std::size_t k = 0; k + 4 <= length; k += 4) offsets.push_back(le32(&b[part.start + k])); }
    offset = part.end;
  }
  if (compressors.empty() || sizes.size() != compressors.size() || (hasOffsets && offsets.size() != sizes.size())) throw MediaError("HAP chunk table is damaged.");
  std::size_t source = instructions.end, written = 0;
  for (std::size_t k = 0; k < sizes.size(); ++k) {
    const std::size_t from = hasOffsets ? instructions.end + offsets[k] : source, to = from + sizes[k];
    source += sizes[k];
    if (to > end) throw MediaError("HAP chunk is truncated.");
    if (compressors[k] == 0x0B) written += snappyDecompress(b.data(), from, to, output, written);
    else if (compressors[k] == 0x0A) {
      if (written + sizes[k] > output.size()) throw MediaError("HAP chunk is larger than its texture.");
      std::memcpy(output.data() + written, b.data() + from, sizes[k]);
      written += sizes[k];
    } else {
      throw MediaError("Unsupported HAP chunk compressor.");
    }
  }
  return written;
}

Plane texture(const std::vector<std::uint8_t>& b, const Section& part, std::uint32_t width, std::uint32_t height) {
  const auto found = textureFormats().find(part.type & 0x0F);
  if (found == textureFormats().end()) throw MediaError("Unsupported HAP texture format.");
  Plane plane;
  plane.format = found->second;
  const std::size_t expected = textureBytes(plane.format, width, height);
  const int compressor = part.type & 0xF0;
  if (compressor == 0xA0) {
    if (part.end - part.start < expected) throw MediaError("HAP texture is truncated.");
    plane.data.assign(b.begin() + static_cast<std::ptrdiff_t>(part.start), b.begin() + static_cast<std::ptrdiff_t>(part.start + expected));
  } else if (compressor == 0xB0) {
    // The output holds the larger of the declared and expected size.
    std::uint64_t declared = 0;
    for (std::size_t i = part.start, shift = 0; i < part.end && shift < 35; ++i, shift += 7) {
      declared += static_cast<std::uint64_t>(b[i] & 0x7f) << shift;
      if (!(b[i] & 0x80)) break;
    }
    plane.data.assign(std::max<std::size_t>(expected, static_cast<std::size_t>(declared)), 0);
    if (snappyDecompress(b.data(), part.start, part.end, plane.data) < expected) throw MediaError("HAP texture is truncated.");
    plane.data.resize(expected);
  } else if (compressor == 0xC0) {
    plane.data.assign(expected, 0);
    if (chunked(b, part.start, part.end, plane.data) < expected) throw MediaError("HAP texture is truncated.");
  } else {
    throw MediaError("Unsupported HAP compressor.");
  }
  plane.width = (width + 3) / 4 * 4;
  plane.height = (height + 3) / 4 * 4;
  plane.extentWidth = width;
  plane.extentHeight = height;
  return plane;
}
}  // namespace

std::size_t textureBytes(const std::string& format, std::uint32_t width, std::uint32_t height) {
  const std::size_t blocks = static_cast<std::size_t>((width + 3) / 4) * ((height + 3) / 4);
  const bool eight = format == "dxt1" || format == "bc4";
  return blocks * (eight ? 8 : 16);
}

bool isHapFourcc(const std::string& fourcc) {
  return fourcc.size() == 4 && fourcc.rfind("Hap", 0) == 0 && std::string("15YMA7H").find(fourcc[3]) != std::string::npos;
}

bool hapHasAlpha(const std::string& fourcc) { return fourcc == "Hap5" || fourcc == "HapM" || fourcc == "Hap7"; }

VideoFrame decodeHapFrame(const std::vector<std::uint8_t>& bytes, std::uint32_t width, std::uint32_t height) {
  VideoFrame frame;
  const Section top = section(bytes, 0, bytes.size());
  if (top.type != 0x0D) {
    frame.planes.push_back(texture(bytes, top, width, height));
  } else {
    for (std::size_t offset = top.start; offset < top.end;) {
      const Section part = section(bytes, offset, top.end);
      frame.planes.push_back(texture(bytes, part, width, height));
      offset = part.end;
    }
    if (frame.planes.empty()) throw MediaError("HAP frame has no textures.");
  }
  // hapLayout(): how the planes combine into RGBA.
  const std::string& color = frame.planes[0].format;
  const bool alpha = frame.planes.size() > 1;
  if (color == "ycocg") frame.layout = alpha ? "ycocg-alpha" : "ycocg";
  else if (color == "bc4") frame.layout = "matte";
  else if (color == "dxt1" || color == "bc6u" || color == "bc6s") frame.layout = "rgb";
  else frame.layout = "rgba";
  return frame;
}

}  // namespace prism::media
