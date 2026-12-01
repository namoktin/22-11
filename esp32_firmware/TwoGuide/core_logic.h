#pragma once
#include <stddef.h>
#include <stdint.h>

namespace twoguide {

constexpr int hexDigit(char c) {
  return c >= '0' && c <= '9' ? c - '0' :
         c >= 'a' && c <= 'f' ? c - 'a' + 10 :
         c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

constexpr bool parseUuid(const char* text, size_t length, uint8_t* out) {
  if (!text || !out || length != 36) return false;
  size_t byte = 0;
  for (size_t i = 0; i < length;) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (text[i++] != '-') return false;
      continue;
    }
    const int hi = hexDigit(text[i++]);
    const int lo = hexDigit(text[i++]);
    if (hi < 0 || lo < 0) return false;
    out[byte++] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return byte == 16;
}

struct IBeacon {
  uint8_t uuid[16] = {};
  uint16_t major = 0;
  uint16_t minor = 0;
  int8_t measuredPower = 0;
};

// BLE manufacturer bytes include Apple company ID (little endian), 02 15,
// 16 UUID bytes, big-endian major/minor, and signed power measured at 1 m.
constexpr bool parseIBeacon(const uint8_t* data, size_t length, IBeacon& out) {
  if (!data || length != 25 || data[0] != 0x4c || data[1] != 0x00 ||
      data[2] != 0x02 || data[3] != 0x15) return false;
  for (size_t i = 0; i < 16; ++i) out.uuid[i] = data[i + 4];
  out.major = static_cast<uint16_t>((data[20] << 8) | data[21]);
  out.minor = static_cast<uint16_t>((data[22] << 8) | data[23]);
  out.measuredPower = static_cast<int8_t>(data[24]);
  return true;
}

constexpr int artifactFor(const IBeacon& beacon, const uint8_t* uuid, uint16_t major) {
  if (!uuid || beacon.major != major || beacon.minor < 1 || beacon.minor > 4) return -1;
  for (size_t i = 0; i < 16; ++i) if (uuid[i] != beacon.uuid[i]) return -1;
  return beacon.minor;
}

// Custom service family: 7D3A0001..0004-6D8F-4B31-9C62-1A2B3C4D5E6F.
// Compare the complete 128-bit identifier; only its fourth byte is the route.
constexpr int artifactForServiceUuid(const uint8_t* uuid, const uint8_t* base) {
  if (!uuid || !base || uuid[3] < 1 || uuid[3] > 4) return -1;
  for (size_t i = 0; i < 16; ++i) {
    if (i != 3 && uuid[i] != base[i]) return -1;
  }
  return uuid[3];
}

// A packet must identify one artifact, even if it has multiple service fields.
constexpr int mergeServiceArtifact(int current, int candidate) {
  if (current == -2) return -2;
  if (candidate < 0) return current;
  return current < 0 || current == candidate ? candidate : -2;
}

enum class SwitchEvent { None, Start, Stop };

class MicSwitch {
 public:
  constexpr void begin(bool closed, uint32_t now) {
    raw_ = stable_ = closed;
    changed_ = now;
    armed_ = !closed;  // Booting with ON held must not upload automatically.
  }
  constexpr SwitchEvent poll(bool closed, uint32_t now, uint32_t debounceMs) {
    if (closed != raw_) {
      raw_ = closed;
      changed_ = now;
    }
    if (raw_ == stable_ || static_cast<uint32_t>(now - changed_) < debounceMs)
      return SwitchEvent::None;
    stable_ = raw_;
    if (!stable_) {
      armed_ = true;
      return SwitchEvent::Stop;
    }
    if (!armed_) return SwitchEvent::None;
    armed_ = false;
    return SwitchEvent::Start;
  }
  constexpr bool enabled() const { return stable_; }

 private:
  bool raw_ = false;
  bool stable_ = false;
  bool armed_ = true;
  uint32_t changed_ = 0;
};

constexpr bool shouldSendRecording(uint32_t samples, uint32_t sampleRate,
                                   uint32_t minMs, bool heardSpeech, bool cancelled) {
  return !cancelled && heardSpeech && samples >= (sampleRate * minMs / 1000U);
}

constexpr bool parseChunkSize(const char* text, size_t length, size_t& size) {
  if (!text || !length) return false;
  size = 0;
  size_t digits = 0;
  for (size_t i = 0; i < length && text[i] != ';'; ++i) {
    const int digit = hexDigit(text[i]);
    if (digit < 0 || size > (static_cast<size_t>(-1) - digit) / 16U) return false;
    size = size * 16U + digit;
    ++digits;
  }
  return digits > 0;
}

}  // namespace twoguide
