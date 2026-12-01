#pragma once
#include <stddef.h>
#include <stdint.h>
// TF 2.15.1 float32 periodic Hann and sparse HTK mel matrix; analytical DCT-II.
struct MfccMelEntry { uint16_t bin; uint16_t band; float weight; };
extern const float kMfccWindow[480];
extern const MfccMelEntry kMfccMelEntries[];
extern const size_t kMfccMelEntryCount;
extern const float kMfccDct[400]; // [40 mel bands][10 coefficients]
