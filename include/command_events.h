#pragma once
#include <stdint.h>

enum class Command : int { None = -1, Up = 0, Down = 1, Stop = 2 };
const char *commandName(Command command);

struct CommandConfig {
  float upThreshold = 0.70f;
  float downThreshold = 0.70f;
  float stopThreshold = 0.85f;
  unsigned movementMatches = 2;
  unsigned backgroundMatches = 2;
  float backgroundThreshold = 0.60f;
  uint32_t fallbackMs = 2000; // 0 disables fallback. Per-command quiet interval.
};

struct CommandDecision {
  Command event = Command::None;
  float score = 0;
  float minimumScore = 0;
  unsigned matches = 0;
  uint64_t firstEvidenceMs = 0;
  uint64_t firstEvidenceSample = 0;
  uint8_t backgroundRearmed = 0;
  uint8_t fallbackRearmed = 0;
  bool gap = false;
  bool stopRearmedByMovement = false;
};

// Pure event policy: no audio/model changes, Arduino dependencies or wall-clock reads.
class CommandDetector {
 public:
  CommandConfig config;
  CommandDecision update(const float scores[12], uint64_t nowMs,
                         uint64_t endSample, uint32_t epoch, bool stopBypassLatch = false);
  void clearConfirmation(); // Config changes preserve duplicate-suppression latches.
  bool armed(Command command) const { return command != Command::None && !latched_[int(command)]; }
 private:
  bool latched_[3] = {};
  uint64_t lastActiveMs_[3] = {}, lastEmitMs_[3] = {};
  Command candidate_ = Command::None;
  unsigned matches_ = 0, background_ = 0;
  float minimumScore_ = 0;
  uint64_t firstMs_ = 0, firstSample_ = 0, previousSample_ = 0;
  uint32_t previousEpoch_ = 0;
  bool havePrevious_ = false;
};
