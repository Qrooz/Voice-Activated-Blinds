# Reference model deployment analysis

Update: the smaller MLCommons DS-CNN has now been deployed with the bundled
Arduino TFLM/ESP-NN runtime. See ../MILESTONE1.md for measured results; this
document records the earlier analysis of the original Google CNN.

Firmware and app_reference are unchanged by this analysis.

## Verified assets

Source: https://storage.googleapis.com/download.tensorflow.org/models/speech_commands_v0.02.zip

Archive SHA-256: c3ec4fea3158eb111f1d932336351edfe8bd515bb6e87aad4f25dbad0a600d0c

The archive was downloaded outside app_reference and its checksum verified.
GraphDef size: 3,771,239 bytes. Labels, in output order:

    _silence_, _unknown_, yes, no, up, down, left, right, on, off, stop, go

Run `C:\Users\Cruz\.platformio\penv\Scripts\python.exe model_analysis/inspect_graph.py`
to inspect the actual graph without TensorFlow. The helper is an inspection tool,
not a general protobuf implementation or inference engine.

## Audio and frontend contract

- 16,000 mono samples per window, 16 kHz, normalized float waveform.
- Reference adapter bypasses DecodeWav, feeds decoded_sample_data:0 [16000,1]
  and decoded_sample_data:1 scalar 16000; reads labels_softmax:0.
- AudioSpectrogram: window_size=320 (20 ms), stride=160 (10 ms),
  magnitude_squared=true. No trailing frame padding: 99 frames.
- TensorFlow spectrogram implementation: periodic Hann and 512-point FFT.
- Mfcc: 40 filterbank channels, 20..4000 Hz, 40 DCT coefficients.
- Feature dimensions: [1,99,40], reshaped to [1,99,40,1] for the CNN.
- TensorFlow's legacy MFCC filterbank sums FFT magnitudes (sqrt of the power
  spectrum), then applies a natural log with 1e-12 floor and its DCT scaling.
  A generic power-mel MFCC or the micro_speech frontend is not interchangeable.
- Preserve current I2S pins, Philips timing, stereo 32-bit slots, left selection,
  and PCM16 arithmetic conversion. Normalize PCM16 using pcm / 32768.0f.
  Do not normalize each window to its peak or introduce automatic gain silently.

Frontend sources:
https://github.com/tensorflow/tensorflow/blob/master/tensorflow/core/kernels/spectrogram.cc
https://github.com/tensorflow/tensorflow/blob/master/tensorflow/core/kernels/mfcc.cc
https://github.com/tensorflow/tensorflow/blob/master/tensorflow/core/kernels/mfcc_mel_filterbank.cc

## Resource implications

Configured board: Freenove ESP32-S3 WROOM N8R8, 240 MHz, 8 MiB flash,
8 MiB octal PSRAM. These capacities are configuration assumptions, not a live
hardware memory measurement. PSRAM may be absent without failing startup in
this framework configuration; firmware must explicitly check it.

ESP32-S3 has 512 KiB physical internal SRAM; PlatformIO reports 320 KiB for
the application RAM budget. Free heap is smaller and must be measured at runtime.

Current default_8MB.csv has two 0x330000-byte application slots (3,342,336
bytes each). The unconverted float graph alone exceeds one slot. A float model
embedded in the application would require a different partition layout.

Graph weight shapes:
- First convolution: [20,8,1,64], 64 biases.
- Second convolution: [10,4,64,64], 64 biases.
- Fully connected: [64000,12], 12 biases.

Total: 942,220 float parameters, 3,768,880 raw parameter bytes.
First float activation: 99*40*64*4 = 1,013,760 bytes.
Pooled float activation: 50*20*64*4 = 256,000 bytes.
An arena must account for overlapping live activations, scratch, and metadata;
these numbers are not an arena allocation measurement. Float inference needs
PSRAM. Full integer weights would occupy roughly 0.94 MB plus int32 biases,
scales and flatbuffer metadata; first activation is 253,440 bytes, still leaving
little internal RAM for other work.

Convolution/FC estimate: approximately 205 million MACs per window. At a
200 ms hop, approximately 1.03 billion MACs/s would be required. Real-time
throughput cannot be assumed, particularly with PSRAM. Hardware benchmarking
must precede a promise of five inferences per second.

## Recommended deployment sequence

Reuse the existing weights first, via TensorFlow Lite Micro, with the legacy
frontend implemented separately. Export the neural-network suffix with MFCC
input, excluding DecodeWav, AudioSpectrogram, and Mfcc. Do not rely on Select TF
Ops/Flex, which is not an embedded Micro solution. Validate matching frontend
features and final scores on deterministic WAV fixtures against the frozen graph.

Create a float conversion as the parity baseline. Prefer a fully int8 converted
model with representative, correctly scaled speech/noise/silence calibration
features for deployment. Preserve all 12 outputs and evaluate quantization error.
Do not use arbitrary calibration values merely to obtain a compilable model.

Espressif's esp-tflite-micro plus ESP-NN is a suitable runtime candidate, but its
official packaging is an ESP-IDF component, not a drop-in Arduino lib_deps entry.
Verify Arduino 3.3.12 / IDF runtime compatibility and the build integration in a
separate environment before changing the working environment. ESP-DL is another
option but requires conversion/quantization to .espdl and provides no direct
way to execute the original .pb or its legacy audio preprocessing.

If the original CNN misses the latency budget, use a smaller int8 DS-CNN trained
or verified for these actual 12 labels with a documented frontend. This would be
an explicit model replacement, requiring accuracy validation. The stock four-class
micro_speech model is not an up/down/stop replacement.

Continuous integration design:
- Keep the working I2S acquisition in a dedicated capture task; never block it
  for an entire inference. Its eight 256-frame DMA buffers hold only ~128 ms.
- Maintain a one-second PCM ring and take consistent snapshots on 3200-sample
  boundaries (200 ms hop, 80% overlap). Use synchronization for ring access.
- Use a bounded newest-window queue, report dropped inference windows, and
  distinguish them from capture overruns. If throughput is insufficient, report
  actual cadence; do not accumulate increasingly stale audio.
- Reset window validity after capture loss; wait for a complete contiguous window.
- Report all-class argmax and score; accept up/down/stop only if the true winner
  passes an adjustable threshold/margin. Other words map to non-command, while
  trained silence and unknown remain distinct outputs. Scores are not calibrated
  real-world probabilities.
- Add an adjustable cooldown and background-based rearming to prevent a held
  utterance from repeatedly triggering through overlapping windows.
- Print frontend/invoke/total latency, ring/queue losses, arena bytes, free internal
  heap, largest internal block, and total/free PSRAM. Measure runtime memory
  around initialization and inference. Keep Serial output rate bounded.

## Current status

Analysis and verified original assets only. No runtime dependency was installed,
no model was converted, and no KWS firmware is claimed to be implemented or
benchmarked. TensorFlow is not installed in PlatformIO's Python environment;
conversion belongs in a separate host virtual environment. Host tools may prepare
the model and fixtures; deployed inference must remain entirely on the ESP32-S3.
