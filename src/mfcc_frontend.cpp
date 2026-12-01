#include "mfcc_frontend.h"
#include "mfcc_tables.h"
#include <cmath>
#include <cstring>

bool MfccFrontend::begin() {
  size_t bytes = sizeof(fftConfig_);
  fftState_ = kiss_fft_float::kiss_fftr_alloc(512, 0, fftConfig_, &bytes);
  initialized_ = fftState_ != nullptr;
  return initialized_;
}

bool MfccFrontend::process(const int16_t *pcm, size_t samples, float scale,
                           int zeroPoint, float *features, int8_t *quantized,
                           MfccStats &stats) {
  stats = {};
  if (!initialized_ || !pcm || !features || !quantized || samples == 0 ||
      samples > 16000 || !std::isfinite(scale) || scale <= 0) return false;
  int maximum = -32768;
  float squares = 0;
  for (size_t i = 0; i < samples; ++i) {
    if (pcm[i] > maximum) maximum = pcm[i];
    squares += float(pcm[i]) * pcm[i]; // Diagnostic RMS only; not part of normalization.
  }
  stats.maximum = maximum;
  stats.pcmRms = sqrt(squares / samples);
  stats.guarded = maximum <= 0;
  // Defined-domain behavior matches upstream positive-max normalization.
  // Extension for zero/negative maxima: a zero waveform, never 0/0 or inversion.
  for (size_t frame = 0; frame < 49; ++frame) {
    memset(fft_, 0, sizeof(fft_));
    for (size_t n = 0; n < 480; ++n) {
      const size_t index = frame * 320 + n;
      const float normalized = !stats.guarded && index < samples ?
                               float(pcm[index]) / float(maximum) : 0.0f;
      fft_[n] = normalized * kMfccWindow[n];
    }
    // Bundled TFLM floating-point KissFFT: unnormalized 512-point real FFT.
    // Using a real FFT also reduces near-null-bin residue versus ESP-DSP CFFT.
    kiss_fft_float::kiss_fftr(fftState_, fft_, spectrum_);
    for (size_t bin = 0; bin < 257; ++bin) {
      const float real = spectrum_[bin].r, imag = spectrum_[bin].i;
      magnitude_[bin] = sqrtf(real*real + imag*imag); // Magnitude, NOT power.
    }
    memset(mel_, 0, sizeof(mel_));
    for (size_t i = 0; i < kMfccMelEntryCount; ++i) {
      const auto &entry = kMfccMelEntries[i];
      mel_[entry.band] += magnitude_[entry.bin] * entry.weight;
    }
    for (float &energy : mel_) energy = logf(energy + 1e-6f); // Addition, not a clamp.
    for (size_t c = 0; c < 10; ++c) {
      float coefficient = 0;
      // TF MFCC's HTK DCT-II scaling includes sqrt(2/40) for c=0 as well.
      // Non-DC basis vectors sum to zero. Centering is algebraically identical
      // and avoids cancellation residue for constant log-mel (silence).
      const float center = c ? mel_[0] : 0.0f;
      for (size_t band = 0; band < 40; ++band) coefficient += (mel_[band]-center) * kMfccDct[band*10+c];
      const size_t index = frame*10+c;
      features[index] = coefficient;
      const float affine = coefficient / scale + float(zeroPoint);
      if (!std::isfinite(affine) || fabsf(affine) > 1e8f) return false;
      if (affine < -128 || affine > 127) ++stats.outOfRange;
      const int32_t truncated = int32_t(affine);
      if (truncated < -128 || truncated > 127) ++stats.wrapped;
      // Reproduce NumPy 1.26's int8 cast used by upstream evaluation: truncate
      // toward zero, then modulo 256. Avoid implementation-defined narrowing.
      quantized[index] = int8_t(((truncated + 128) % 256 + 256) % 256 - 128);
    }
  }
  return true;
}
