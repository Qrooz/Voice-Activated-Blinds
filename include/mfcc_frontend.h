#pragma once
#include <stddef.h>
#include <stdint.h>
#include "signal/src/kiss_fft_wrappers/kiss_fft_float.h"

struct MfccStats {
  int maximum = 0;
  bool guarded = false;
  float pcmRms = 0;
  size_t wrapped = 0;
  size_t outOfRange = 0;
};

// Stateful scratch storage; one caller at a time. No processing-time allocation.
class MfccFrontend {
 public:
  bool begin();
  // 1..16000 signed PCM16 samples. Short clips are zero padded AFTER normalization.
  // Output index is frame*10+coefficient: NHWC [1,49,10,1].
  bool process(const int16_t *pcm, size_t samples, float scale, int zeroPoint,
               float *features, int8_t *quantized, MfccStats &stats);
 private:
  alignas(16) float fft_[512] = {};
  alignas(16) kiss_fft_float::kiss_fft_cpx spectrum_[257] = {};
  alignas(16) uint8_t fftConfig_[8192] = {};
  kiss_fft_float::kiss_fftr_cfg fftState_ = nullptr;
  float magnitude_[257] = {};
  float mel_[40] = {};
  bool initialized_ = false;
};
