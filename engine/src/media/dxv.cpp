// Resolume DXV texture decompression: a port of reference/gpu-video/dxv.js, itself
// ported from FFmpeg's libavcodec/dxv.c and lzf.c:
//   Copyright (C) 2015 Vittorio Giovara <vittorio.giovara@gmail.com>
//   Copyright (C) 2018 Paul B Mahol
// This file is free software; you can redistribute it and/or modify it under
// the terms of the GNU Lesser General Public License as published by the Free
// Software Foundation; either version 2.1 of the License, or (at your option)
// any later version. It is distributed WITHOUT ANY WARRANTY; see the GNU
// Lesser General Public License for details.
//
// Returns the DXT/BC blocks themselves for upload as compressed textures:
// DXT1 and DXT5 (premultiplied alpha), or for high quality (YCG6/YG10) a
// full-size BC4 luma plane (BC5 luma + alpha for YG10) and a half-size BC5
// CoCg plane.
#include "media/dxv.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace prism::media {

namespace {
constexpr std::uint32_t tag(const char* t) {
  return (std::uint32_t(std::uint8_t(t[0])) << 24) | (std::uint32_t(std::uint8_t(t[1])) << 16) | (std::uint32_t(std::uint8_t(t[2])) << 8) | std::uint8_t(t[3]);
}
constexpr std::uint32_t DXT1 = tag("DXT1"), DXT5 = tag("DXT5"), YCG6 = tag("YCG6"), YG10 = tag("YG10");

[[noreturn]] void invalid() { throw MediaError("The DXV frame is damaged."); }

// FFmpeg's bytestream2 reader: reads past the end yield zero.
struct Reader {
  const std::uint8_t* bytes;
  std::size_t position, end;
  std::size_t left() const { return end - position; }
  std::uint32_t byte() { if (position < end) return bytes[position++]; position = end; return 0; }
  std::uint32_t u16() {
    if (end - position < 2) { position = end; return 0; }
    const std::uint32_t v = bytes[position] | (bytes[position + 1] << 8);
    position += 2;
    return v;
  }
  std::uint32_t u32() {
    if (end - position < 4) { position = end; return 0; }
    const std::uint32_t v = std::uint32_t(bytes[position]) | (std::uint32_t(bytes[position + 1]) << 8) | (std::uint32_t(bytes[position + 2]) << 16) | (std::uint32_t(bytes[position + 3]) << 24);
    position += 4;
    return v;
  }
  std::uint32_t peek() const { return position < end ? bytes[position] : 0; }
  void skip(std::size_t count) { position = std::min(end, position + count); }
  void seek(std::int64_t to) { position = static_cast<std::size_t>(std::clamp<std::int64_t>(to, 0, static_cast<std::int64_t>(end))); }
};

std::uint32_t rl16(const std::vector<std::uint8_t>& b, std::size_t p) { return b[p] | (b[p + 1] << 8); }
std::uint32_t rl32(const std::uint8_t* b, std::size_t p) { return std::uint32_t(b[p]) | (std::uint32_t(b[p + 1]) << 8) | (std::uint32_t(b[p + 2]) << 16) | (std::uint32_t(b[p + 3]) << 24); }
std::uint32_t rl32(const std::vector<std::uint8_t>& b, std::size_t p) { return rl32(b.data(), p); }
void wl16(std::vector<std::uint8_t>& b, std::size_t p, std::uint32_t v) { b[p] = std::uint8_t(v); b[p + 1] = std::uint8_t(v >> 8); }
void wl32(std::vector<std::uint8_t>& b, std::size_t p, std::uint32_t v) { b[p] = std::uint8_t(v); b[p + 1] = std::uint8_t(v >> 8); b[p + 2] = std::uint8_t(v >> 16); b[p + 3] = std::uint8_t(v >> 24); }
std::uint32_t hash16(std::uint32_t v) { return (0x9E3779B1u * (v & 0xFFFF)) >> 24; }
std::uint32_t hash24(const std::vector<std::uint8_t>& b, std::size_t p) { return (0x9E3779B1u * (rl32(b, p) & 0xFFFFFF)) >> 24; }

// Normal quality: 32-bit elements copied from the stream or from earlier
// output, selected by 2-bit opcodes.
void decompressDxt1(Reader& reader, std::uint32_t* out, std::size_t total) {
  std::uint32_t value = 0, state = 0, op = 0;
  std::size_t index = 0, pos = 2;
  out[0] = reader.u32();
  out[1] = reader.u32();
  auto checkpoint = [&] {
    if (state == 0) {
      if (reader.left() < 4) invalid();
      value = reader.u32();
      state = 16;
    }
    op = value & 3; value >>= 2; state--;
    if (op == 1) index = 2;
    else if (op == 2) { index = (reader.byte() + 2) * 2; if (index > pos) invalid(); }
    else if (op == 3) { index = (reader.u16() + 0x102) * 2; if (index > pos) invalid(); }
  };
  while (pos + 2 <= total) {
    checkpoint();
    if (op) { out[pos] = out[pos - index]; pos++; out[pos] = out[pos - index]; pos++; }
    else {
      checkpoint();
      out[pos] = op ? out[pos - index] : reader.u32(); pos++;
      checkpoint();
      out[pos] = op ? out[pos - index] : reader.u32(); pos++;
    }
  }
}

void decompressDxt5(Reader& reader, std::uint32_t* out, std::size_t total) {
  std::uint32_t value = 0, state = 0, op = 0, run = 0;
  std::size_t index = 0, pos = 4;
  for (int i = 0; i < 4; ++i) out[i] = reader.u32();
  auto checkpoint = [&] {
    if (state == 0) {
      if (reader.left() < 4) invalid();
      value = reader.u32();
      state = 16;
    }
    op = value & 3; value >>= 2; state--;
    if (op == 1) index = 4;
    else if (op == 2) { index = (reader.byte() + 2) * 4; if (index > pos) invalid(); }
    else if (op == 3) { index = (reader.u16() + 0x102) * 4; if (index > pos) invalid(); }
  };
  auto copy = [&](std::size_t from) { out[pos] = out[pos - from]; pos++; out[pos] = out[pos - from]; pos++; };
  while (pos + 2 <= total) {
    if (run) { run--; copy(4); }
    else {
      if (reader.left() < 1) invalid();
      if (state == 0) { value = reader.u32(); state = 16; }
      op = value & 3; value >>= 2; state--;
      if (op == 0) {
        // Long copy of whole blocks.
        std::uint32_t count = reader.byte() + 1;
        if (count == 256) { std::uint32_t probe; do { probe = reader.u16(); count += probe; } while (probe == 0xFFFF); }
        while (count && pos + 4 <= total) { copy(4); copy(4); count--; }
        continue;
      }
      if (op == 1) {
        run = reader.byte();
        if (run == 255) { std::uint32_t probe; do { probe = reader.u16(); run += probe; } while (probe == 0xFFFF); }
        copy(4);
      } else if (op == 2) {
        index = 8 + 4 * static_cast<std::size_t>(reader.u16());
        if (index > pos || pos - index + 2 > total) invalid();
        copy(index);
      } else { out[pos++] = reader.u32(); out[pos++] = reader.u32(); }
    }
    checkpoint();
    if (pos + 2 > total) invalid();
    if (op) {
      if (index > pos || pos - index + 2 > total) invalid();
      copy(index);
    } else {
      checkpoint();
      if (op && (index > pos || pos - index + 2 > total)) invalid();
      out[pos] = op ? out[pos - index] : reader.u32(); pos++;
      checkpoint();
      out[pos] = op ? out[pos - index] : reader.u32(); pos++;
    }
  }
}

// Old DXV (version 1/2) LZF stream.
void decompressLzf(Reader& reader, std::vector<std::uint8_t>& out) {
  const std::uint8_t* bytes = reader.bytes;
  const std::size_t end = reader.end;
  std::size_t i = reader.position, length = 0;
  while (end - i > 2) {
    const std::uint32_t s = bytes[i++];
    if (s < 32) {
      const std::size_t size = s + 1;
      if (i + size > end) invalid();
      const std::size_t room = length < out.size() ? std::min(size, out.size() - length) : 0;
      if (room) std::memcpy(out.data() + length, bytes + i, room);
      i += size;
      length += size;
    } else {
      std::size_t size = 2 + (s >> 5);
      std::size_t distance = ((s & 0x1f) << 8) + 1;
      if (size == 9) { size += bytes[i++]; distance += bytes[i++]; }
      else distance += bytes[i++];
      if (distance > length) invalid();
      for (std::size_t from = length - distance, stop = length + size; length < stop; length++, from++) if (length < out.size()) out[length] = out[from];
    }
  }
}

// High quality opcode tables: a canonical prefix code over opcodes 0-255.
int fillLengthTable(Reader& reader, std::array<std::uint32_t, 256>& table) {
  std::uint32_t half = 512, bits = 1023, left = 1024;
  int lshift = 30, rshift = 10, counter = 0;
  std::uint32_t mask = reader.u32() >> 2;
  while (left) {
    if (counter >= 256) invalid();
    const std::uint32_t value = bits & mask;
    left = left - value;
    mask >>= rshift;
    lshift -= rshift;
    table[static_cast<std::size_t>(counter++)] = value;
    if (lshift < 16) {
      if (reader.left() == 0) invalid();
      mask = mask + (reader.u16() << lshift);
      lshift += 16;
    }
    if (left < half) { half >>= 1; bits >>= 1; rshift--; }
  }
  while (counter > 0 && !table[static_cast<std::size_t>(counter - 1)]) counter--;
  if (counter <= 0) invalid();
  std::fill(table.begin() + counter, table.end(), 0u);
  if (lshift >= 16) reader.seek(static_cast<std::int64_t>(reader.position) - 2);
  return counter;
}

struct OpcodeTable { std::array<std::uint8_t, 1024> value1{}, value2{}; std::array<std::int32_t, 1024> next{}; };

int clz32(std::uint32_t v) { if (!v) return 32; int n = 0; while (!(v & 0x80000000u)) { v <<= 1; n++; } return n; }

OpcodeTable fillOpcodeTable(const std::array<std::uint32_t, 256>& lengths, int elements) {
  std::array<std::uint32_t, 256> sums{};
  OpcodeTable table;
  sums[0] = lengths[0];
  for (int i = 0; i < elements - 1; ++i) sums[static_cast<std::size_t>(i + 1)] = lengths[static_cast<std::size_t>(i + 1)] + sums[static_cast<std::size_t>(i)];
  std::uint32_t k = 0, j = 2, x = 0;
  if (!sums[0]) do { k++; } while (k < 256 && !sums[k]);
  for (int i = 1024; i > 0; --i) {
    table.value1[x] = static_cast<std::uint8_t>(k);
    while (k < 256 && j > sums[k]) k++;
    x = (x - 383) & 0x3FF;
    j++;
  }
  sums.fill(0);
  for (int i = 0; i < elements; ++i) sums[static_cast<std::size_t>(i)] = lengths[static_cast<std::size_t>(i)];
  for (std::size_t i = 0; i < 1024; ++i) {
    const std::uint32_t symbol = table.value1[i], count = sums[symbol]++;
    const int width = 31 - clz32(count);
    if (width > 10) invalid();
    table.value2[i] = static_cast<std::uint8_t>(10 - width);
    table.next[i] = static_cast<std::int32_t>(static_cast<std::uint32_t>(count) << table.value2[i]) - 1024;
  }
  return table;
}

void readOpcodes(Reader& reader, const std::array<std::uint32_t, 256>& lengths, std::vector<std::uint8_t>& destination, std::size_t size, int elements) {
  const OpcodeTable table = fillOpcodeTable(lengths, elements);
  const std::uint8_t* bytes = reader.bytes;
  const std::size_t source = reader.position;
  const std::uint32_t sizeInBits = reader.u32();
  const std::int64_t endOffset = static_cast<std::int64_t>((static_cast<std::uint64_t>(sizeInBits) + 7) / 8) - 4;
  if (endOffset <= 0 || static_cast<std::int64_t>(reader.left()) < endOffset) invalid();
  auto at = [&](std::int64_t offset) {
    // rl32 within the frame; bytes past the end read as zero.
    std::uint32_t v = 0;
    for (int b = 0; b < 4; ++b) {
      const std::size_t p = source + static_cast<std::size_t>(offset) + static_cast<std::size_t>(b);
      if (p < reader.end) v |= std::uint32_t(bytes[p]) << (8 * b);
    }
    return v;
  };
  std::int64_t offset = endOffset;
  std::uint32_t next = at(endOffset);
  const int rshift = static_cast<int>((((sizeInBits & 0xFF) - 1) & 7) + 15);
  int lshift = 32 - rshift;
  std::int64_t index = (next >> rshift) & 0x3FF;
  for (std::size_t i = 0; i < size; ++i) {
    destination[i] = table.value1[static_cast<std::size_t>(index)];
    const int width = table.value2[static_cast<std::size_t>(index)], sum = width + lshift;
    // ((next << lshift) >>> 0) >>> 1 >>> (31 - width)
    const std::uint32_t shifted = lshift >= 32 ? 0u : (next << lshift);
    const std::uint32_t x = (shifted >> 1) >> (31 - width);
    offset -= sum >> 3;
    lshift = sum & 7;
    index = static_cast<std::int64_t>(x) + table.next[static_cast<std::size_t>(index)];
    if (offset < 0 || offset > endOffset || index < 0 || index > 1023) invalid();
    next = at(offset);
  }
  reader.skip(static_cast<std::size_t>(endOffset));
}

std::size_t decompressOpcodes(Reader& reader, std::vector<std::uint8_t>& destination, std::size_t size) {
  const std::size_t start = reader.position;
  const std::uint32_t flag = reader.peek();
  if ((flag & 3) == 0) {
    reader.skip(1);
    if (reader.left() < size) invalid();
    std::memcpy(destination.data(), reader.bytes + reader.position, size);
    reader.skip(size);
  } else if ((flag & 3) == 1) {
    reader.skip(1);
    std::fill(destination.begin(), destination.begin() + static_cast<std::ptrdiff_t>(size), static_cast<std::uint8_t>(reader.byte()));
  } else {
    std::array<std::uint32_t, 256> lengths{};
    const int elements = fillLengthTable(reader, lengths);
    readOpcodes(reader, lengths, destination, size, elements);
  }
  return reader.position - start;
}

struct Cursor { std::size_t dst = 0; std::int64_t state = 0; std::size_t op = 0, opSize = 0; };
using Table = std::array<std::int64_t, 256>;
Table tables() { Table table; table.fill(-1); return table; }

// One 8-byte BC4 block per call. State carries runs between calls; tab0 and
// tab1 remember recent endpoint pairs and index triples by hash.
void cgo(Reader& reader, std::vector<std::uint8_t>& tex, std::size_t size, const std::vector<std::uint8_t>& ops, Cursor& cursor, Table& tab0, Table& tab1, std::size_t offset) {
  const std::size_t dst = cursor.dst, back = 8 + offset;
  auto table = [&](const Table& list, std::uint32_t key) { const std::int64_t found = list[key]; if (found < 0) invalid(); return static_cast<std::size_t>(found); };
  auto behind = [&] { const std::size_t distance = back * (reader.u16() + 1); if (distance > dst) invalid(); return dst - distance; };
  auto repeat = [&] { wl32(tex, dst, rl32(tex, dst - back)); wl32(tex, dst + 4, rl32(tex, dst - back + 4)); };
  if (dst < back) invalid();
  if (cursor.state <= 0) {
    if (cursor.op >= cursor.opSize) invalid();
    const std::uint8_t opcode = ops[cursor.op++];
    if (!opcode) {
      std::uint32_t v = reader.byte();
      if (v == 255) { std::uint32_t probe; do { if (reader.left() == 0) invalid(); probe = reader.u16(); v += probe; } while (probe == 0xFFFF); }
      repeat();
      cursor.state = static_cast<std::int64_t>(v) + 4;
      repeat();
      cursor.state--;
    } else {
      std::size_t t0, t1, t3;
      std::uint32_t v;
      switch (opcode) {
        case 1: repeat(); break;
        case 2:
          t0 = behind(); v = rl32(tex, t0);
          wl32(tex, dst, v); wl32(tex, dst + 4, rl32(tex, t0 + 4));
          tab0[hash16(v)] = static_cast<std::int64_t>(dst); tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 3:
          wl32(tex, dst, reader.u32()); wl32(tex, dst + 4, reader.u32());
          tab0[hash16(rl16(tex, dst))] = static_cast<std::int64_t>(dst); tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 4:
          t3 = table(tab1, reader.byte());
          wl16(tex, dst, reader.u16()); wl16(tex, dst + 2, rl16(tex, t3)); tex[dst + 4] = tex[t3 + 2];
          wl16(tex, dst + 5, reader.u16()); tex[dst + 7] = static_cast<std::uint8_t>(reader.byte());
          tab0[hash16(rl16(tex, dst))] = static_cast<std::int64_t>(dst); break;
        case 5:
          t3 = table(tab1, reader.byte());
          wl16(tex, dst, reader.u16()); wl16(tex, dst + 2, reader.u16()); tex[dst + 4] = static_cast<std::uint8_t>(reader.byte());
          wl16(tex, dst + 5, rl16(tex, t3)); tex[dst + 7] = tex[t3 + 2];
          tab0[hash16(rl16(tex, dst))] = static_cast<std::int64_t>(dst); tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 6:
          t0 = table(tab1, reader.byte()); t1 = table(tab1, reader.byte());
          wl16(tex, dst, reader.u16()); wl16(tex, dst + 2, rl16(tex, t0)); tex[dst + 4] = tex[t0 + 2];
          wl16(tex, dst + 5, rl16(tex, t1)); tex[dst + 7] = tex[t1 + 2];
          tab0[hash16(rl16(tex, dst))] = static_cast<std::int64_t>(dst); break;
        case 7:
          t0 = behind();
          wl16(tex, dst, reader.u16()); wl16(tex, dst + 2, rl16(tex, t0 + 2)); wl32(tex, dst + 4, rl32(tex, t0 + 4));
          tab0[hash16(rl16(tex, dst))] = static_cast<std::int64_t>(dst); tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 8:
          t1 = table(tab0, reader.byte());
          wl16(tex, dst, rl16(tex, t1)); wl16(tex, dst + 2, reader.u16()); wl32(tex, dst + 4, reader.u32());
          tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 9:
          t1 = table(tab0, reader.byte()); t3 = table(tab1, reader.byte());
          wl16(tex, dst, rl16(tex, t1)); wl16(tex, dst + 2, rl16(tex, t3)); tex[dst + 4] = tex[t3 + 2];
          wl16(tex, dst + 5, reader.u16()); tex[dst + 7] = static_cast<std::uint8_t>(reader.byte());
          tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 10:
          t1 = table(tab0, reader.byte()); t3 = table(tab1, reader.byte());
          wl16(tex, dst, rl16(tex, t1)); wl16(tex, dst + 2, reader.u16()); tex[dst + 4] = static_cast<std::uint8_t>(reader.byte());
          wl16(tex, dst + 5, rl16(tex, t3)); tex[dst + 7] = tex[t3 + 2];
          tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 11:
          t0 = table(tab0, reader.byte()); t3 = table(tab1, reader.byte()); t1 = table(tab1, reader.byte());
          wl16(tex, dst, rl16(tex, t0)); wl16(tex, dst + 2, rl16(tex, t3)); tex[dst + 4] = tex[t3 + 2];
          wl16(tex, dst + 5, rl16(tex, t1)); tex[dst + 7] = tex[t1 + 2]; break;
        case 12:
          t1 = table(tab0, reader.byte()); t0 = behind();
          wl16(tex, dst, rl16(tex, t1)); wl16(tex, dst + 2, rl16(tex, t0 + 2)); wl32(tex, dst + 4, rl32(tex, t0 + 4));
          tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 13:
          wl16(tex, dst, rl16(tex, dst - back)); wl16(tex, dst + 2, reader.u16()); wl32(tex, dst + 4, reader.u32());
          tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 14:
          t3 = table(tab1, reader.byte());
          wl16(tex, dst, rl16(tex, dst - back)); wl16(tex, dst + 2, rl16(tex, t3)); tex[dst + 4] = tex[t3 + 2];
          wl16(tex, dst + 5, reader.u16()); tex[dst + 7] = static_cast<std::uint8_t>(reader.byte());
          tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 15:
          t3 = table(tab1, reader.byte());
          wl16(tex, dst, rl16(tex, dst - back)); wl16(tex, dst + 2, reader.u16()); tex[dst + 4] = static_cast<std::uint8_t>(reader.byte());
          wl16(tex, dst + 5, rl16(tex, t3)); tex[dst + 7] = tex[t3 + 2];
          tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        case 16:
          t3 = table(tab1, reader.byte()); t1 = table(tab1, reader.byte());
          wl16(tex, dst, rl16(tex, dst - back)); wl16(tex, dst + 2, rl16(tex, t3)); tex[dst + 4] = tex[t3 + 2];
          wl16(tex, dst + 5, rl16(tex, t1)); tex[dst + 7] = tex[t1 + 2]; break;
        case 17:
          t0 = behind();
          wl16(tex, dst, rl16(tex, dst - back)); wl16(tex, dst + 2, rl16(tex, t0 + 2)); wl32(tex, dst + 4, rl32(tex, t0 + 4));
          tab1[hash24(tex, dst + 2)] = static_cast<std::int64_t>(dst + 2); break;
        default: break;
      }
    }
  } else {
    repeat();
    cursor.state--;
  }
  if (dst + 8 > size) invalid();
  cursor.dst = dst + 8;
}

// Two interleaved BC4 streams forming one BC5 texture (CoCg, or Y and alpha).
void decompressCocg(Reader& reader, std::vector<std::uint8_t>& tex, std::vector<std::uint8_t>& ops0, std::vector<std::uint8_t>& ops1, std::size_t max0, std::size_t max1) {
  const std::int64_t opOffset = static_cast<std::int32_t>(reader.u32());
  const std::uint32_t size0 = reader.u32(), size1 = reader.u32();
  const std::size_t dataStart = reader.position;
  if (opOffset < 12 || opOffset - 12 > static_cast<std::int64_t>(reader.left()) || size0 > max0 || size1 > max1) invalid();
  reader.skip(static_cast<std::size_t>(opOffset - 12));
  const std::size_t skip0 = decompressOpcodes(reader, ops0, size0), skip1 = decompressOpcodes(reader, ops1, size1);
  reader.seek(static_cast<std::int64_t>(dataStart));
  for (std::size_t i = 0; i < 16; i += 4) wl32(tex, i, reader.u32());
  Table tab0 = tables(), tab1 = tables(), tab2 = tables(), tab3 = tables();
  tab0[hash16(rl16(tex, 0))] = 0; tab1[hash24(tex, 2)] = 2; tab2[hash16(rl16(tex, 8))] = 8; tab3[hash24(tex, 10)] = 10;
  Cursor first{16, 0, 0, size0}, second{0, 0, 0, size1};
  while (first.dst + 10 < tex.size()) {
    cgo(reader, tex, tex.size(), ops0, first, tab0, tab1, 8);
    second.dst = first.dst;
    cgo(reader, tex, tex.size(), ops1, second, tab2, tab3, 8);
    first.dst = second.dst;
  }
  reader.seek(static_cast<std::int64_t>(dataStart) - 12 + opOffset + static_cast<std::int64_t>(skip0 + skip1));
}

void decompressY(Reader& reader, std::vector<std::uint8_t>& tex, std::vector<std::uint8_t>& ops, std::size_t max) {
  const std::int64_t opOffset = static_cast<std::int32_t>(reader.u32());
  const std::uint32_t size = reader.u32();
  const std::size_t dataStart = reader.position;
  if (opOffset < 8 || opOffset - 8 > static_cast<std::int64_t>(reader.left()) || size > max) invalid();
  reader.skip(static_cast<std::size_t>(opOffset - 8));
  const std::size_t skip = decompressOpcodes(reader, ops, size);
  reader.seek(static_cast<std::int64_t>(dataStart));
  const std::uint32_t v = reader.u32();
  wl32(tex, 0, v);
  wl32(tex, 4, reader.u32());
  Table tab0 = tables(), tab1 = tables();
  tab0[hash16(v)] = 0;
  tab1[hash24(tex, 2)] = 2;
  Cursor cursor{8, 0, 0, size};
  while (cursor.dst < tex.size()) cgo(reader, tex, tex.size(), ops, cursor, tab0, tab1, 0);
  reader.seek(static_cast<std::int64_t>(dataStart) + opOffset + static_cast<std::int64_t>(skip) - 8);
}
}  // namespace

bool isDxvFourcc(const std::string& fourcc) { return fourcc.rfind("DXD", 0) == 0; }

std::string dxvFormat(const std::vector<std::uint8_t>& bytes) {
  if (bytes.size() < 4) return "";
  const std::uint32_t value = rl32(bytes, 0);
  if (value == DXT1) return "DXT1";
  if (value == DXT5) return "DXT5";
  if (value == YCG6) return "YCG6";
  if (value == YG10) return "YG10";
  const std::uint32_t type = value >> 24;
  const int major = static_cast<int>(type & 0x0F) - 1;
  return (type & 0x40) ? "DXT5" : ((type & 0x20) || major == 1) ? "DXT1" : "";
}

bool dxvHasAlpha(const std::string& format) { return format == "DXT5" || format == "YG10"; }

VideoFrame decodeDxvFrame(const std::vector<std::uint8_t>& bytes, std::uint32_t width, std::uint32_t height) {
  Reader reader{bytes.data(), 0, bytes.size()};
  std::uint32_t format = reader.u32();
  bool raw = false, lzf = false;
  std::size_t size;
  if (format == DXT1 || format == DXT5 || format == YCG6 || format == YG10) {
    reader.skip(2);
    raw = reader.byte() != 0;
    reader.skip(1);
    size = reader.u32();
  } else {
    // Old header: 24-bit size and a type byte.
    const std::uint32_t type = format >> 24;
    const int major = static_cast<int>(type & 0x0F) - 1;
    size = format & 0xFFFFFF;
    raw = (type & 0x80) != 0;
    lzf = !raw;
    format = (type & 0x40) ? DXT5 : ((type & 0x20) || major == 1) ? DXT1 : 0;
    if (!format) throw MediaError("Unsupported DXV header.");
  }
  if (size != reader.left()) throw MediaError("The DXV frame is incomplete.");
  const std::uint32_t codedWidth = (width + 15) / 16 * 16, codedHeight = (height + 3) / 4 * 4;
  const std::size_t blocks = static_cast<std::size_t>(codedWidth / 4) * (codedHeight / 4);
  VideoFrame frame;
  if (format == DXT1 || format == DXT5) {
    Plane plane;
    plane.data.assign(blocks * (format == DXT1 ? 8 : 16), 0);
    if (raw) {
      if (reader.left() < plane.data.size()) invalid();
      std::memcpy(plane.data.data(), bytes.data() + reader.position, plane.data.size());
    } else if (lzf) {
      decompressLzf(reader, plane.data);
    } else {
      // Decoded as 32-bit elements, little-endian like the texture bytes.
      std::vector<std::uint32_t> words(plane.data.size() / 4);
      if (format == DXT1) decompressDxt1(reader, words.data(), words.size());
      else decompressDxt5(reader, words.data(), words.size());
      for (std::size_t i = 0; i < words.size(); ++i) wl32(plane.data, i * 4, words[i]);
    }
    plane.format = format == DXT1 ? "dxt1" : "dxt5";
    plane.width = codedWidth;
    plane.height = codedHeight;
    plane.extentWidth = width;
    plane.extentHeight = height;
    frame.layout = format == DXT1 ? "rgb" : "rgba-premultiplied";
    frame.planes.push_back(std::move(plane));
    return frame;
  }
  // High quality: luma (and alpha) at full size, CoCg at half size.
  const std::uint32_t chromaWidth = codedWidth / 2, chromaHeight = codedHeight / 2 / 4 * 4;
  std::vector<std::uint8_t> tex(blocks * (format == YCG6 ? 8 : 16), 0);
  std::vector<std::uint8_t> ctex(static_cast<std::size_t>(codedWidth / 2 / 4 * codedHeight / 2 / 4) * 16, 0);
  const std::size_t pixels = static_cast<std::size_t>(codedWidth) * codedHeight;
  std::vector<std::uint8_t> ops0(pixels / 16), ops1(pixels / 32), ops2(pixels / 32), ops3(pixels / 16);
  if (raw) {
    if (reader.left() < tex.size()) invalid();
    std::memcpy(tex.data(), bytes.data() + reader.position, tex.size());
  } else {
    if (format == YCG6) decompressY(reader, tex, ops0, ops0.size());
    else decompressCocg(reader, tex, ops0, ops3, ops0.size(), ops3.size());
    decompressCocg(reader, ctex, ops1, ops2, ops1.size(), ops2.size());
  }
  const std::size_t chromaBytes = static_cast<std::size_t>(chromaWidth / 4) * (chromaHeight / 4) * 16;
  if (chromaBytes < ctex.size()) ctex.resize(chromaBytes);
  Plane luma{format == YCG6 ? "bc4" : "bc5", codedWidth, codedHeight, width, height, std::move(tex)};
  Plane chroma{"bc5", chromaWidth, std::max<std::uint32_t>(4, chromaHeight), width / 2, height / 2, std::move(ctex)};
  frame.layout = format == YCG6 ? "ycocg-planar" : "ycocg-planar-alpha";
  frame.planes.push_back(std::move(luma));
  frame.planes.push_back(std::move(chroma));
  return frame;
}

}  // namespace prism::media
