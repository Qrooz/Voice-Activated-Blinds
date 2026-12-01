#include "command_events.h"
#include <cmath>

namespace {
constexpr int modelIndex[3] = {8, 0, 7}; // Actual MLCommons labels: up, down, stop.
}

const char *commandName(Command command) {
  switch (command) {
    case Command::Up: return "up";
    case Command::Down: return "down";
    case Command::Stop: return "stop";
    default: return "none";
  }
}

void CommandDetector::clearConfirmation() {
  candidate_ = Command::None;
  matches_ = background_ = 0;
}

CommandDecision CommandDetector::update(const float scores[12], uint64_t nowMs,
                                       uint64_t endSample, uint32_t epoch, bool stopBypassLatch) {
  CommandDecision decision;
  const bool consecutive = havePrevious_ && epoch == previousEpoch_ &&
                           endSample == previousSample_ + 3200;
  if (havePrevious_ && !consecutive) {
    decision.gap = true;
    clearConfirmation();
    // Missing predictions do not prove quiet/background. Preserve latches and
    // restart fallback evidence, rather than rearming because time passed.
    for (int i = 0; i < 3; ++i) if (latched_[i]) lastActiveMs_[i] = nowMs;
  }
  havePrevious_ = true; previousSample_ = endSample; previousEpoch_ = epoch;
  int best = 0;
  for (int i = 0; i < 12; ++i) {
    if (!std::isfinite(scores[i])) { clearConfirmation(); return decision; }
    if (scores[i] > scores[best]) best = i;
  }
  const bool background = (best == 10 || best == 11) && scores[best] >= config.backgroundThreshold;
  background_ = background ? background_ + 1 : 0;
  if (background_ >= config.backgroundMatches) {
    for (int i = 0; i < 3; ++i) if (latched_[i]) {
      latched_[i] = false; decision.backgroundRearmed |= uint8_t(1u << i);
    }
    background_ = config.backgroundMatches;
  }
  const float thresholds[3] = {config.upThreshold, config.downThreshold, config.stopThreshold};
  Command qualified = Command::None;
  for (int i = 0; i < 3; ++i) {
    const bool active = best == modelIndex[i] && scores[best] >= thresholds[i];
    if (latched_[i] && config.fallbackMs && nowMs >= lastActiveMs_[i] && nowMs >= lastEmitMs_[i] &&
        nowMs - lastActiveMs_[i] >= config.fallbackMs && nowMs - lastEmitMs_[i] >= config.fallbackMs) {
      latched_[i] = false; decision.fallbackRearmed |= uint8_t(1u << i);
    }
    if (active) { lastActiveMs_[i] = nowMs; qualified = Command(i); }
  }
  // STOP needs one global-winning, high-score window; it bypasses movement
  // confirmation and other commands' latches/cooldowns. It has its own latch.
  if (qualified == Command::None || (latched_[int(qualified)] && !(stopBypassLatch && qualified == Command::Stop))) {
    candidate_ = Command::None; matches_ = 0;
    return decision;
  }
  if (qualified != candidate_ || !consecutive) {
    candidate_ = qualified; matches_ = 1; minimumScore_ = scores[best];
    firstMs_ = nowMs; firstSample_ = endSample;
  } else {
    ++matches_;
    if (scores[best] < minimumScore_) minimumScore_ = scores[best];
  }
  const unsigned required = qualified == Command::Stop ? 1 : config.movementMatches;
  if (matches_ >= required) {
    decision.event = qualified;
    decision.score = scores[best]; decision.minimumScore = minimumScore_;
    decision.matches = matches_; decision.firstEvidenceMs = firstMs_; decision.firstEvidenceSample = firstSample_;
    latched_[int(qualified)] = true; lastEmitMs_[int(qualified)] = nowMs;
    // A new movement makes STOP eligible again, even if an earlier STOP was
    // latched. In particular stop -> up -> stop must never wait for background.
    if (qualified != Command::Stop && latched_[int(Command::Stop)]) {
      latched_[int(Command::Stop)] = false;
      decision.stopRearmedByMovement = true;
    }
    candidate_ = Command::None; matches_ = 0;
  }
  return decision;
}
