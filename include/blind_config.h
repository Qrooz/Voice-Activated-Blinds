#pragma once
#include <stdint.h>
// Independently measured, full 0->100 and 100->0 energized travel times.
constexpr uint32_t kBlindUpTravelMs = 4000;
constexpr uint32_t kBlindDownTravelMs = 4000;
constexpr uint32_t kBlindMaxContinuousMs = 6000;
constexpr uint32_t kBlindReversePauseMs = 200;
static_assert(kBlindUpTravelMs > 0 && kBlindDownTravelMs > 0, "Travel times must be positive");
static_assert(kBlindUpTravelMs < kBlindMaxContinuousMs && kBlindDownTravelMs < kBlindMaxContinuousMs,
              "Independent safety timeout must exceed each full travel time");
