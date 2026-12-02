#pragma once
#include <stddef.h>
#include <stdint.h>

namespace twoguide {

constexpr bool deadlinePending(uint32_t deadline, uint32_t now) {
  return deadline != 0 && static_cast<int32_t>(deadline - now) > 0;
}
constexpr uint32_t deadlineAfter(uint32_t now, uint32_t duration) {
  const uint32_t deadline = now + duration;
  return deadline == 0 ? 1 : deadline; // Zero is the unblocked sentinel.
}

// Symmetric 20% trimming and true median absolute deviation. Neither weak nor
// strong outliers get preferential treatment. Bounded to the scan buffer size.
constexpr float robustRssi(const int8_t* samples, size_t count) {
  if (!samples || count == 0) return -100.0f;
  if (count > 48) count = 48;
  float values[48] = {}, deviations[48] = {};
  for (size_t i = 0; i < count; ++i) {
    values[i] = samples[i];
    for (size_t j = i; j > 0 && values[j] < values[j - 1]; --j) {
      const float tmp = values[j]; values[j] = values[j - 1]; values[j - 1] = tmp;
    }
  }
  const float median = (values[(count - 1) / 2] + values[count / 2]) * 0.5f;
  if (count <= 3) return median;
  for (size_t i = 0; i < count; ++i) {
    deviations[i] = values[i] >= median ? values[i] - median : median - values[i];
    for (size_t j = i; j > 0 && deviations[j] < deviations[j - 1]; --j) {
      const float tmp = deviations[j]; deviations[j] = deviations[j - 1]; deviations[j - 1] = tmp;
    }
  }
  const float mad = (deviations[(count - 1) / 2] + deviations[count / 2]) * 0.5f;
  const float gate = mad * 3.0f > 3.5f ? mad * 3.0f : 3.5f;
  const size_t trim = count / 5;
  float sum = 0;
  size_t kept = 0;
  for (size_t i = trim; i < count - trim; ++i) {
    const float delta = values[i] >= median ? values[i] - median : median - values[i];
    if (delta <= gate) { sum += values[i]; ++kept; }
  }
  return kept ? sum / kept : median;
}

constexpr float normalizedRssi(float rssi, float powerAtOneMetre) {
  return rssi - powerAtOneMetre;
}

struct BeaconCalibration {
  char identity[18];
  uint8_t family[16];
  float powerAtOneMetre;
};

constexpr bool calibrationMatches(const BeaconCalibration& entry, const char* identity,
                                    const uint8_t* family) {
  if (!identity || !family || !entry.identity[0] ||
      !(entry.powerAtOneMetre >= -95 && entry.powerAtOneMetre <= -25)) return false;
  bool terminated = false;
  for (size_t i = 0; i < 18; ++i) {
    if (entry.identity[i] != identity[i]) return false;
    if (!identity[i]) { terminated = true; break; }
  }
  if (!terminated) return false;
  for (size_t i = 0; i < 16; ++i) if (entry.family[i] != family[i]) return false;
  return true;
}

struct BeaconObservation {
  int32_t artifact = -1;
  bool fresh = false;
  uint8_t samples = 0;
  float score = -200;
  float distance = -1;
  bool blocked = false;
};

struct HandoverSettings {
  float enterMetres = 2.0f;
  float exitMetres = 2.5f;
  float advantageDb = 4.0f;
  uint32_t acquireMs = 5000;
  uint32_t switchMs = 2000;
  uint32_t missingMs = 2500;
  uint32_t leaveMs = 2000;
  uint8_t minSamples = 2;
  uint8_t minScans = 3;
  bool nearestOnly = false;
};

// Starting consumes the track even when interrupted. Departure never clears it.
class NarrationRound {
 public:
  constexpr explicit NarrationRound(uint8_t allowed = 0x03) : allowed_(allowed) {}
  constexpr bool canStart(int32_t artifact) const {
    return artifact >= 1 && artifact <= 4 && (allowed_ & (1U << (artifact - 1))) &&
      !(started_ & (1U << (artifact - 1)));
  }
  constexpr bool markStarted(int32_t artifact) {
    if (!canStart(artifact)) return false;
    started_ |= 1U << (artifact - 1); return true;
  }
  constexpr void reset() { started_ = 0; }
  constexpr void rearmMask(uint8_t mask) {
    if (mask == 0 || (mask & 0x0F) == 0x0F) started_ = 0;
    else started_ &= static_cast<uint8_t>(~mask);
  }
  constexpr uint8_t startedMask() const { return started_; }
 private:
  uint8_t allowed_, started_ = 0;
};

constexpr float fadeOutGain(uint32_t frame, uint32_t frames) {
  return frames == 0 || frame >= frames ? 0.0f :
    static_cast<float>(frames - frame - 1U) / static_cast<float>(frames);
}

// All state is owned by the audio/main task. Identity is an artifact number,
// never an index into the scanner's recyclable tracker array.
class BeaconHandover {
 public:
  constexpr explicit BeaconHandover(HandoverSettings settings = {}) : settings_(settings) {}
  constexpr int32_t anchor() const { return anchor_; }
  constexpr int32_t candidate() const { return candidate_; }
  constexpr uint32_t candidateSince() const { return candidateSince_; }
  constexpr void resetCandidate() { candidate_ = -1; scans_ = 0; }
  constexpr void reset() { anchor_ = -1; resetCandidate(); leaving_ = false; polled_ = false; }
  constexpr void resume(uint32_t now) {
    resetCandidate(); leaving_ = false; polled_ = false; anchorSeenMs_ = now;
  }
  constexpr void commit(int32_t artifact, uint32_t now) {
    anchor_ = artifact; anchorSeenMs_ = now; anchorScore_ = -200;
    resetCandidate(); leaving_ = false;
  }

  // Called once per completed scan; a missing/weak/tied scan breaks the hold.
  // Returning a proposal does not commit it: the player must prepare the file.
  constexpr int32_t poll(const BeaconObservation* observations, size_t count,
                         uint32_t now, bool playing) {
    if (polled_ && static_cast<uint32_t>(now - lastPollMs_) > settings_.missingMs) {
      resetCandidate(); leaving_ = false;
    }
    lastPollMs_ = now; polled_ = true;
    const BeaconObservation* incumbent = nullptr;
    const BeaconObservation* nearest = nullptr;
    for (size_t i = 0; i < count; ++i) {
      const auto& b = observations[i];
      if (b.artifact == anchor_ && usable(b) && (!incumbent || b.score > incumbent->score)) incumbent = &b;
      if (usable(b) && b.distance <= settings_.enterMetres &&
          (!nearest || b.score > nearest->score ||
           (b.score == nearest->score && b.artifact == anchor_))) nearest = &b;
    }
    if (incumbent) {
      anchorSeenMs_ = now; anchorScore_ = incumbent->score;
      if (incumbent->distance > settings_.exitMetres) {
        if (!leaving_) { leaving_ = true; leaveSince_ = now; }
      } else {
        leaving_ = false;
      }
    } else {
      leaving_ = false;  // A gap is handled by missingMs, not an invented distance.
    }
    const bool departed = anchor_ > 0 &&
        ((incumbent && leaving_ && static_cast<uint32_t>(now - leaveSince_) >= settings_.leaveMs) ||
         (!incumbent && static_cast<uint32_t>(now - anchorSeenMs_) > settings_.missingMs));
    if (departed && !playing) { anchor_ = -1; resetCandidate(); leaving_ = false; }

    const BeaconObservation* best = nullptr;
    for (size_t i = 0; i < count; ++i) {
      const auto& b = observations[i];
      // A consumed nearest track must not cause a farther track to start.
      if (settings_.nearestOnly && (!nearest || b.artifact != nearest->artifact)) continue;
      if (!usable(b) || b.blocked || b.artifact == anchor_ || b.distance > settings_.enterMetres) continue;
      if (anchor_ > 0 && !departed &&
          (anchorScore_ == -200 || b.score < anchorScore_ + settings_.advantageDb)) continue;
      if (!best || b.score > best->score ||
          (b.score == best->score && (b.artifact == candidate_ ||
           (best->artifact != candidate_ && b.artifact < best->artifact)))) best = &b;
    }
    if (!best) { resetCandidate(); return -1; }
    if (candidate_ != best->artifact) {
      candidate_ = best->artifact; candidateSince_ = now; scans_ = 1;
      return -1;
    }
    if (scans_ < 255) ++scans_;
    const uint32_t hold = anchor_ > 0 ? settings_.switchMs : settings_.acquireMs;
    return scans_ >= settings_.minScans && static_cast<uint32_t>(now - candidateSince_) >= hold
        ? candidate_ : -1;
  }

 private:
  constexpr bool usable(const BeaconObservation& b) const {
    return b.artifact > 0 && b.fresh && b.samples >= settings_.minSamples &&
           b.distance > 0 && b.distance <= 100 && b.score > -200 && b.score < 200;
  }
  HandoverSettings settings_;
  int32_t anchor_ = -1, candidate_ = -1;
  uint32_t anchorSeenMs_ = 0, candidateSince_ = 0, lastPollMs_ = 0, leaveSince_ = 0;
  float anchorScore_ = -200;
  uint8_t scans_ = 0;
  bool polled_ = false, leaving_ = false;
};

}  // namespace twoguide
