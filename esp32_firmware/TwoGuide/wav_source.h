#pragma once
#include <stddef.h>
#include <stdint.h>

namespace twoguide {

constexpr uint16_t wavLe16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
constexpr uint32_t wavLe32(const uint8_t* p) {
  return p[0] | (static_cast<uint32_t>(p[1]) << 8) |
      (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
constexpr bool wavTag(const uint8_t* p, const char* tag) {
  for (size_t i = 0; i < 4; ++i) if (p[i] != static_cast<uint8_t>(tag[i])) return false;
  return true;
}

// Reader is fs::File on the board, a fault-injecting reader in compile-time
// tests. The network WAV parser is separate because streaming sizes may differ.
template <class Reader, class Info>
constexpr bool parsePcmWav(Reader& file, Info& info) {
  info = Info{};
  uint8_t riff[12] = {};
  if (!file || !file.seek(0) || file.read(riff, 12) != 12 ||
      !wavTag(riff, "RIFF") || !wavTag(riff + 8, "WAVE")) return false;
  const uint32_t size = static_cast<uint32_t>(file.size());
  uint32_t pos = 12;
  bool format = false, data = false;
  while (pos <= size && size - pos >= 8) {
    uint8_t chunk[8] = {};
    if (!file.seek(pos) || file.read(chunk, 8) != 8) return false;
    const uint32_t bytes = wavLe32(chunk + 4);
    if (wavTag(chunk, "fmt ")) {
      uint8_t fmt[16] = {};
      if (bytes < 16 || file.read(fmt, 16) != 16) return false;
      info.audioFormat = wavLe16(fmt);
      info.numChannels = wavLe16(fmt + 2);
      info.sampleRate = wavLe32(fmt + 4);
      info.bitsPerSample = wavLe16(fmt + 14);
      format = true;
    } else if (wavTag(chunk, "data")) {
      info.dataOffset = pos + 8;
      const uint32_t available = size - info.dataOffset;
      info.dataSize = bytes <= available ? bytes : available;
      data = true;
    }
    if (format && data) break;
    const uint64_t next = static_cast<uint64_t>(pos) + 8 + bytes + (bytes & 1U);
    if (next > size) return false;
    pos = static_cast<uint32_t>(next);
  }
  return format && data && info.audioFormat == 1 &&
      (info.numChannels == 1 || info.numChannels == 2) &&
      (info.bitsPerSample == 8 || info.bitsPerSample == 16 || info.bitsPerSample == 24) &&
      info.sampleRate >= 8000 && info.sampleRate <= 96000;
}

template <class Reader, class Info>
constexpr bool preparePcmWav(Reader& file, Info& info, uint8_t* buffer,
                              size_t capacity, uint32_t& buffered) {
  buffered = 0;
  if (!buffer || !parsePcmWav(file, info) || !file.seek(info.dataOffset)) return false;
  const uint32_t frameBytes = info.numChannels * (info.bitsPerSample / 8U);
  size_t want = info.dataSize < capacity ? info.dataSize : capacity;
  want -= want % frameBytes;
  if (want < frameBytes || file.read(buffer, want) != want) return false;
  buffered = static_cast<uint32_t>(want);
  return true;
}

}  // namespace twoguide
