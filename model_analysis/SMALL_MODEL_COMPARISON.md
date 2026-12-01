# Small on-device KWS recommendation

Update: standalone deployment and runtime PSRAM verification now pass; see
../MILESTONE1.md and milestone1_serial.log. Statements below about unmeasured
runtime requirements describe the earlier investigation stage.

Recommendation: MLCommons MLPerf Tiny quantized DS-CNN, kws_ref_model.tflite,
with TensorFlow Lite Micro and ESP-NN. No firmware/configuration/reference files
were changed during this investigation. No firmware was uploaded.

## Artifact verification

Downloaded source:
https://raw.githubusercontent.com/mlcommons/tiny/master/benchmark/training/keyword_spotting/trained_models/kws_ref_model.tflite

Published MD5 matched: 618aeb155673dae92fa6a7f26608add5

Recorded SHA-256: aeea436800704fce17b17292e4412630ad856e9d777c044c64ef748a880bd0ae

File size: 53,936 bytes (52.67 KiB). Weights and activations are quantized.
Input: int8 [1,49,10,1], scale 0.5847029089927673, zero point 83.
Output: int8 [1,12], scale 1/256, zero point -128.

Verified output ordering in upstream kws_model_settings.cc and get_dataset.py:
down, go, left, no, off, on, right, stop, up, yes, silence, unknown.
Thus down=0, stop=7, up=8; these are not the original Google CNN's indices.

The local inspect_tflite.py helper reads the flatbuffer without TensorFlow or
third-party Python packages. It confirms only Conv2D, DepthwiseConv2D,
AveragePool2D, Reshape, FullyConnected and Softmax operators.
Calculated convolution/FC MACs: 2,656,768 per window, excluding frontend,
pooling, nonlinearities and quantization overhead. Largest int8 tensor: 8,000
bytes. This is NOT the full arena requirement. The upstream reference allocates
200 KiB conservatively; its allocation is not a measurement of minimum usage.
An initial 64-100 KiB arena is an engineering budget to validate and tune, not a
verified requirement. Keep the arena in internal RAM when possible.

## Exact frontend to port

Sources:
https://github.com/mlcommons/tiny/blob/master/benchmark/training/keyword_spotting/get_dataset.py
https://github.com/mlcommons/tiny/blob/master/benchmark/training/keyword_spotting/kws_util.py

16 kHz mono, 16,000 samples, 30 ms/480-sample periodic Hann window,
20 ms/320-sample hop, 512-point FFT, no trailing frame padding: 49 frames.
Use FFT magnitudes, TensorFlow-compatible 40-band mel weights at 20..4000 Hz,
natural log(mel+1e-6), TensorFlow MFCC DCT scaling, and first 10 coefficients.
Correction established in Milestone 2: the pinned upstream quantized evaluation
uses np.array(feature/scale+zero_point,dtype=np.int8), which truncates toward
zero and wraps modulo 256 rather than rounding/saturating. The matching frontend
reproduces that legacy behavior explicitly and reports range/wrap counts.
Dequantize scores using (int8_value+128)/256. See ../MILESTONE2.md for tests and
the remaining strict float-level discrepancy.

Important: upstream MFCC preprocessing divides the waveform by its maximum
positive sample, not by 32768 and not by maximum absolute magnitude. A faithful
port must reproduce that behavior for ordinary speech windows and explicitly
handle zero/near-zero/nonpositive maxima without dividing by zero. Use a
documented silence policy and test it. This normalization means features cannot
simply be reused across sliding windows without accounting for window gain.

All operations are implementable on the S3: FFT via ESP-DSP or another pinned
portable FFT, static mel/DCT/window tables, floating-point log/sqrt, then int8
inference. No TensorFlow runtime is needed for preprocessing on the device.
Port accuracy must be checked against deterministic upstream feature fixtures;
that validation is host tooling, not deployed laptop inference. The existing
Google frontend, generic MFCC libraries and micro_speech microfrontend are not
interchangeable with this pipeline.

## Alternatives

Silicon Labs MLTK keyword_spotting: existing quantized DS-CNN, ~53.7 kB,
2.657 M MACs, supports yes/no/up/down/left/right/on/off/stop/go/unknown/background.
Its input is [1,50,10,1] with float I/O wrappers around int8 inference and its
frontend is a configured TensorFlow microfrontend, NOT the MLCommons MFCC
pipeline. Published runtime figures are ~21.4 kB metadata and ~37.6 kB with
the Silicon Labs MVP accelerator. Those numbers and its 36.5 ms timing are NOT
ESP32-S3 measurements. Portability requires the exact frontend configuration
and portable TFLM kernels; do not import its platform accelerator dependencies.
https://siliconlabs.github.io/mltk/docs/python_api/models/tinyml/keyword_spotting.html

ESP-SR MultiNet7 English (mn7_en): pretrained command recognizer supporting
custom text commands, including a mechanism to configure up/down/stop; this is
not a fixed verified 12-class KWS classifier. Isolated-word accuracy for this
exact trio has not been demonstrated here. English acoustic data is listed as
2.61 MB on GitHub, with additional grammar/model packing and AFE assets required.
Published benchmark: 18 KB internal RAM, 2920 KB PSRAM, 11 ms computation per
32 ms frame for MultiNet7, excluding AFE. One published low-cost mono/reference
AFE configuration adds 60.1 KB internal and 739.7 KB PSRAM (configuration-specific,
not a minimum). End-to-end command detection delay is distinct from per-frame
compute time. MultiNet's advertised delay is within 500 ms. MACs are not published
in these sources. Commands use AFE-processed 16 kHz signed PCM16; AFE is supplied.
https://docs.espressif.com/projects/esp-sr/en/latest/esp32s3/benchmark/README.html
https://docs.espressif.com/projects/esp-sr/en/latest/esp32s3/speech_command_recognition/README.html
https://github.com/espressif/esp-sr/blob/master/model/multinet_model/mn7_en/mn7_data

The installed Arduino framework already contains ESP_SR and enables
CONFIG_MODEL_IN_FLASH and CONFIG_SR_MN_EN_MULTINET7_QUANT. This is useful,
but the default project partition table has no model partition. The high-level
ESP_SR wrapper owns an I2SClass and is not a drop-in consumer of our existing
low-level capture stream. Low-level AFE/MultiNet integration would preserve it.

ESP-DL is another possible inference runtime but converting this already-small
TFLite model to .espdl introduces extra conversion/validation with no demonstrated
benefit for this project. Prefer TFLM initially. Stock micro_speech only recognizes
yes/no/unknown/silence; it is not an up/down/stop solution.

## Recommended integration and acceptance checks

- Retain the current 16 kHz I2S clocks, pins, left slot, signed conversion and
  IRAM-safe overflow callback. Move reads into a dedicated capture task.
- Keep a 16,000-sample PCM16 ring (32,000 bytes) and separate snapshot buffer
  (32,000 bytes). Copy under bounded synchronization; process outside the lock.
- Start with a 200 ms/3200-sample inference hop and a bounded latest-window job.
  Never wait for inference inside capture or print from an ISR.
- Use a pinned TFLM build with ESP-NN. The official Espressif package is an
  ESP-IDF component, not a generic Arduino lib_deps entry. Verify a compatible
  local Arduino port/build first; if needed, use a separate ESP-IDF environment,
  retaining the existing Arduino microphone-test environment and driver logic.
- Estimate tens of milliseconds for optimized inference as a planning assumption,
  not an observed benchmark. Require frontend+inference comfortably below the
  200 ms hop under actual capture load. The model itself does not guarantee this.
- Keep all 12 outputs; accept only the true argmax up/down/stop when threshold,
  margin, temporal agreement and cooldown/rearming pass. Do not renormalize the
  three target scores or force all audio into those commands.
- Verify features and scores on fixtures, then measure local speakers/noise,
  missed-command rate and false commands/hour. Dataset accuracy is insufficient
  evidence of reliable always-listening behavior.
- Report invocation and frontend time separately, arena allocation/usage,
  free/largest internal heap, PSRAM size/free bytes, capture overruns, and
  skipped inference windows. Total response also includes window alignment,
  speech duration and temporal decision delay.

## Runtime PSRAM status

COM5 is the attached CH343 USB-to-UART device. Passive reading of the installed
firmware confirmed n=6400, rate=16000/s and changing levels. Firmware does not
expose PSRAM telemetry, so 8 MB detection/usability is NOT runtime-confirmed.
The configured framework enables octal PSRAM but also SPIRAM_IGNORE_NOTFOUND;
a working microphone therefore does not prove PSRAM was detected.

To verify in the next firmware stage, print psramFound(), ESP.getPsramSize(),
ESP.getFreePsram(), and heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM).
Allocate a buffer explicitly with MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT, write and
verify a deterministic pattern, then free it. Check total size is 8,388,608 bytes
and the pattern passes. Do not infer usability solely from a size query.
No diagnostic firmware was flashed because this stage explicitly requests
recommendation before changing the working code. The small DS-CNN should not
need PSRAM if its internal arena and total application budget are validated.

## Custom training fallback

Not required to begin: an appropriate pretrained model exists. If its accuracy
is insufficient, training a small DS-CNN for up/down/stop/unknown/silence is
practical using Speech Commands v2 with speaker-separated train/validation/test
sets, diverse unknown words, background noise and recordings from this mic.
Use one shared frontend definition, representative int8 calibration (or QAT),
and evaluate false triggers on long continuous non-command recordings. Training
and model export can run on a workstation; all deployed inference stays on-device.
