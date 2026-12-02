#pragma once
#include <stddef.h>
#include <stdint.h>

namespace twoguide {

constexpr bool sameText(const char* a, const char* b) {
  if (!a || !b) return false;
  for (size_t i = 0;; ++i) {
    if (a[i] != b[i]) return false;
    if (a[i] == '\0') return true;
  }
}
constexpr bool validReplayCommand(const char* status, const char* action,
    const char* device, const char* expectedDevice, const char* policy,
    const char* scope, int version) {
  return version == 1 && sameText(status, "success") &&
    sameText(action, "REARM_NARRATION") && sameText(device, expectedDevice) &&
    sameText(policy, "once_per_round") && scope && scope[0] != '\0';
}
constexpr bool validVoiceReplayRearm(const char* status, const char* action,
    const char* device, const char* expectedDevice, bool beaconRearmed, int version) {
  return beaconRearmed && version == 1 && sameText(status, "success") &&
    sameText(action, "PLAY_VOICE_REPLY") && sameText(device, expectedDevice);
}

enum class WifiRetryAction { None, Reconnect, Disconnect };
class WifiRetry {
 public:
  constexpr void started(uint32_t now) { phase_ = Phase::Connecting; since_ = now; }
  constexpr void manual(uint32_t now) { phase_ = Phase::Waiting; since_ = now; wait_ = 250; nextWait_ = 2000; }
  constexpr void failed(uint32_t now) {
    phase_ = Phase::Waiting; since_ = now; wait_ = nextWait_;
    nextWait_ = nextWait_ < 15000 ? nextWait_ * 2 : 30000;
  }
  constexpr WifiRetryAction poll(uint32_t now, bool online, bool associated) {
    if (online) { phase_ = Phase::Online; nextWait_ = 2000; return WifiRetryAction::None; }
    if (phase_ == Phase::Online) { failed(now); return WifiRetryAction::None; }
    if (phase_ == Phase::Connecting && static_cast<uint32_t>(now - since_) >= (associated ? 30000U : 12000U)) {
      failed(now); return WifiRetryAction::Disconnect;
    }
    if (phase_ == Phase::Waiting && static_cast<uint32_t>(now - since_) >= wait_) {
      started(now); return WifiRetryAction::Reconnect;
    }
    return WifiRetryAction::None;
  }
 private:
  enum class Phase { Idle, Connecting, Waiting, Online };
  Phase phase_ = Phase::Idle;
  uint32_t since_ = 0, wait_ = 2000, nextWait_ = 2000;
};

struct SdContentVersion {
  char code[4] = {};
  char version[17] = {};
  uint32_t declaredSize = 0;
  uint32_t fileSize = 0;
};

// Exported line: three decimal code digits | 16 hex version digits | WAV size.
// Metadata is deliberately reported as declared, never as verified file bytes.
constexpr bool parseSdVersion(const char* line, size_t length, SdContentVersion& out) {
  out = {};
  if (!line) return false;
  while (length && (line[length - 1] == '\n' || line[length - 1] == '\r')) --length;
  if (length < 22 || line[3] != '|' || line[20] != '|') return false;
  for (size_t i = 0; i < 3; ++i) {
    if (line[i] < '0' || line[i] > '9') return false;
    out.code[i] = line[i];
  }
  if (out.code[0] == '0' && out.code[1] == '0' && out.code[2] == '0') return false;
  for (size_t i = 0; i < 16; ++i) {
    const char c = line[i + 4];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    out.version[i] = c;
  }
  uint32_t bytes = 0;
  for (size_t i = 21; i < length; ++i) {
    const char c = line[i];
    if (c < '0' || c > '9' || bytes > (UINT32_MAX - (c - '0')) / 10U) return false;
    bytes = bytes * 10U + (c - '0');
  }
  if (bytes < 44) return false;
  out.declaredSize = bytes;
  return true;
}
}  // namespace twoguide
