#pragma once
#include <stddef.h>
#include <stdint.h>
struct MfccFixture {
  const char *name;
  const int16_t *pcm;
  size_t samples;
  const float *reference;
  const int8_t *quantized;
  bool guarded;
  size_t wraps;
  size_t outOfRange;
};
extern const MfccFixture kMfccFixtures[];
extern const size_t kMfccFixtureCount;
