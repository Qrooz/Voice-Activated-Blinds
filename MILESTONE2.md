# Model-specific PCM-to-MFCC implementation and board comparison

Implemented and tested on the ESP32-S3 on COM5. Status is deliberately qualified:
all 45 comparisons (15 PCM fixtures, three repeats) produce bit-identical int8
model inputs and bit-identical output scores. Fourteen fixtures pass the original
strict float-feature limits; the one-LSB periodic fixture does not. The firmware
therefore still prints SUITE FAIL (three failures, one per repeat), and the host
report exits nonzero. Limits were not loosened or the failing fixture removed.
This is not an unqualified float-level validation pass or a recognition-accuracy
claim. See the discrepancy and model behavior sections before using live audio.

No continuous recognition, microphone connection to inference, or motor control
was implemented. All model Invoke calls execute on the ESP32; the host only
generates features, coefficient tables and reports.

## Exact reference specification

MLCommons source revision: 4addd0fa08d216e20637637874e084895f289da4.
Sources are retained, unmodified, in model_analysis/mfcc; sources.json records
their full URLs and SHA-256 values.

https://github.com/mlcommons/tiny/blob/4addd0fa08d216e20637637874e084895f289da4/benchmark/training/keyword_spotting/get_dataset.py
https://github.com/mlcommons/tiny/blob/4addd0fa08d216e20637637874e084895f289da4/benchmark/training/keyword_spotting/keras_model.py
https://github.com/mlcommons/tiny/blob/4addd0fa08d216e20637637874e084895f289da4/benchmark/training/keyword_spotting/eval_quantized_model.py

The host executes the original get_preprocess_audio_func and prepare_model_settings
function bodies by selecting them with Python AST. This avoids unused dataset,
plotting and training imports; it is not a reimplementation of the reference
feature operations. is_training=False disables augmentation. TensorFlow CPU
2.15.1 and NumPy 1.26.4 are pinned, with oneDNN disabled. Host model inference is
not used, including for score comparisons.

1. Signed mono PCM16, 16 kHz, at most 16,000 samples. Cast to float32.
2. Divide by the maximum positive sample of the original clip. This is NOT
   abs-peak, RMS, per-frame or fixed 32768 normalization.
3. Zero-pad short clips to 16,000 AFTER normalization. The upstream two-sample
   padding and offset cancel each other; no actual time shift occurs in evaluation.
4. 480-sample (30 ms) periodic Hann window, 320-sample (20 ms) hop, no end padding:
   49 frames, covering through sample 15839. The final 160 samples are unused by
   framing but still participate in whole-clip normalization.
5. Unnormalized 512-point forward real FFT of each zero-padded frame; keep 257
   bins, take magnitudes (not power).
6. TensorFlow's float32 40-band HTK mel matrix, 20..4000 Hz. Triangular slopes
   are linear in mel, not Hz. DC is excluded by TensorFlow's matrix construction.
7. Natural logarithm of mel magnitude + 1e-6; this is an additive stabilizer,
   not a max/floor operation.
8. DCT-II with HTK scaling sqrt(2/40) for all coefficients, INCLUDING coefficient
   zero. Keep coefficients 0..9, no lifter, deltas, pre-emphasis or mean normalization.
9. Row-major frame*10+coefficient layout, NHWC int8 [1,49,10,1].

The exact model is still 53,936 bytes with SHA-256
aeea436800704fce17b17292e4412630ad856e9d777c044c64ef748a880bd0ae.
Input scale=0.5847029089927673, zero point=83. Output is int8 [1,12], scale=1/256,
zero point=-128. Both tensor contracts are checked against the loaded model.

IMPORTANT CORRECTION TO EARLIER ANALYSIS: upstream quantized evaluation computes
np.array(features/input_scale + input_zero_point, dtype=np.int8). With the pinned
NumPy this truncates toward zero, then wraps modulo 256 if necessary. It does
not round to nearest or saturate. Firmware explicitly reproduces this behavior
without relying on C++ signed narrowing behavior. The generator asserts agreement
between NumPy's original cast and explicit truncation/modulo arithmetic.

The report distinguishes affine values outside [-128,127] from integer values
that actually wrap after truncation. No clipping is silently added. The asymmetric
stress case wraps 49 values; deterministic noise wraps 2. All other fixtures have
zero actual wraps. Some other inputs have affine values slightly below -128 but
truncate to -128 and therefore do not wrap. This legacy behavior is a real
deployment concern for out-of-distribution audio; a safer saturation scheme
would change the tested specification and requires separate evaluation.

## Embedded implementation

src/mfcc_frontend.cpp and include/mfcc_frontend.h expose a single-caller frontend
accepting PCM16 and producing 490 float MFCCs plus 490 quantized values. There
are no process-time allocations and no 16,000-float temporary waveform. The
maximum is scanned once, and framing divides samples using that same maximum.

Float Hann/mel tables are exported directly by TensorFlow and stored in flash.
The sparse mel matrix only retains nonzero entries. DCT coefficients are the
analytical DCT-II matrix rounded to float32. Nonzero coefficients subtract a
constant mel offset before accumulation, an algebraically equivalent operation
that avoids cancellation residue for constant log-mel silence. Coefficient zero
uses the uncentered values. This does not subtract cepstral means.

The FFT is the floating-point KissFFT real transform bundled with the existing
Arduino TFLite Micro library. Its state uses an aligned fixed 8192-byte buffer;
initialization fails explicitly if that storage is insufficient. No FFT library
was installed. Earlier ESP-DSP complex-FFT measurements are retained for the
discrepancy investigation; the final implementation uses bundled KissFFT.

The validation environment uses -ffp-contract=off for consistent frontend operation
ordering. The bundled inference library retains its own compiled optimizations.

## Silence and edge policy

The original normalization produces NaNs for all-zero input, and can invert
negative-only input. For maximum<=0, the extension normalizes to an all-zero
waveform and continues the same feature pipeline. The guarded host reference
changes ONLY the division expression to
tf.math.divide_no_nan(waveform, tf.maximum(tf.reduce_max(waveform),0.0)).
For every positive-maximum fixture the generator asserts bit-identical guarded
and unmodified upstream features. For guarded fixtures it records whether the
unmodified upstream result was finite; those comparisons are clearly against
the documented extension, not claimed parity with invalid upstream output.

Very quiet audio with a positive maximum uses the original normalization. No
arbitrary gain floor or silence threshold is introduced. A one-LSB signal can
therefore be amplified strongly; a future recognition decision needs a raw-volume
gate. PCM16 excludes NaN/Inf input by type, and feature/affine results are checked
for finiteness. Null, empty and oversized inputs are rejected; short inputs test
post-normalization zero padding.

## Reproducible fixtures

Five recorded samples: up/down/stop from the official Speech Commands v0.02 test
archive; yes/no from pinned TensorFlow Micro test audio. Exact archive member names,
WAV hashes and download URLs are in model_analysis/mfcc/sources.json. Synthetic
tests: quiet_up (PCM rounded after division by 1000), silence, negative DC,
nonpositive extrema, one-LSB periodic sequence [1,0,-1,0], impulse, asymmetric
extrema, seeded noise (NumPy PCG64 seed 20261117), two tones (437 and 1733 Hz),
and a 12,000-sample short_up clip. There are 15 fixtures total.

The generator retains test_*.wav, *.npz (PCM, raw upstream float features,
guarded features, quantized tensor), and reference_manifest.json with hashes.
Regeneration on the development computer was checked: the coefficient source,
fixture source and reference manifest were byte-identical on the second run.
Generated src/mfcc_fixtures.cpp contains PCM and expected features/tensors in
flash so every board run is self-contained; it does not consume PSRAM for fixtures.
src/mfcc_tables.cpp contains parameter tables, not expected output features.

## Numerical results and limitations

Predeclared limits: maximum float absolute error <=0.005; float RMSE <=0.001;
at most 10 changed quantized entries with maximum change 1; maximum score change
<=2/256; matching predicted classes, finite values, matching wrap/range counts,
arena guards and heap integrity. Quantization differences are measured in actual
signed int8 values, not modulo distance. Each fixture is processed three times.

| Fixture/group | Worst float max error | Worst RMSE | Changed int8 values | Score changes |
| --- | ---: | ---: | ---: | ---: |
| Five recorded words | 0.000030518 | 0.000005219 | 0/490 each | 0 |
| Quiet/short speech | 0.000030518 | 0.000007990 | 0/490 each | 0 |
| Silence/negative/nonpositive policy | 0.000030518 | 0.000009732 | 0/490 each | 0 |
| Impulse | 0.000030518 | 0.000009533 | 0/490 | 0 |
| Asymmetric stress | 0.000911713 | 0.000463197 | 0/490 | 0 |
| Two tones | 0.000606537 | 0.000214369 | 0/490 | 0 |
| Seeded noise | 0.000005722 | 0.000000810 | 0/490 | 0 |
| One-LSB periodic | **0.039031982** | **0.018723377** | **0/490** | **0** |

Float strict result: 14/15 fixtures pass, repeated three times. The one-LSB
fixture fails; retain this limitation. Its maximum error is about 0.0668 of one
input quantization step, and on this fixture it crosses no quantization boundary.
All 22,050 int8 entries compared across 45 runs match, and all 540 output scores
match exactly. These are finite-fixture observations, not a guarantee that all
possible PCM signals yield identical tensors.

The first ESP-DSP complex FFT implementation had one-LSB max error 0.0840771,
also with identical quantization/scores. Switching to bundled real KissFFT reduced
the error to 0.039032, but not below the original float threshold. Near-null
spectral bins are sensitive to transform roundoff, and log(mel+1e-6) magnifies
that error. TensorFlow's CPU FFT path and the embedded FFT have different floating
point implementation details. Porting the entire desktop FFT backend just to
reproduce numerical residue is not justified by these unchanged model inputs;
the strict float discrepancy remains reported rather than hidden by a tolerance
change. Logs/results_esp_dsp.json retain the earlier comparison.

## Prediction comparison is not accuracy validation

Both reference and generated tensors are invoked on the same ESP32 interpreter;
all twelve dequantized scores and argmax classes are logged for each path. For
the recorded samples, both paths predict up for up (0.98828125), yes for yes,
unknown for down, unknown for stop, and go for no. Guarded silence also predicts
unknown. Thus matching preprocessing does NOT establish reliable up/down/stop
recognition with this model. The false rejections are present in the upstream
reference-feature path too, so they cannot be attributed to the embedded frontend.
A broader on-device labeled-sample evaluation is needed before continuous
recognition; retraining or a better pretrained model may still be necessary.

## Measured time and memory

Final 45-run measurements, including normal/synthetic/guarded inputs:

- Preprocessing: 34.609..43.117 ms; mean 41.132 ms.
- Generated-tensor Invoke: 17.539..17.556 ms; mean 17.549 ms.
- Preprocessing plus its Invoke: 52.158..60.671 ms; mean 58.681 ms.
- Timing excludes JSON/Serial output, comparison calculations, deliberate yields
  and the extra reference-tensor inference. It includes diagnostic PCM RMS.
- Frontend object: 13,504 bytes; float output: 1,960; int8 output: 490 bytes.
- Arena: 98,304 bytes reserved in internal RAM, 35,500 reported used.
- Internal heap after initialization and after tests: 240,352 bytes free,
  largest block 184,308; observed minimum during tests 240,116.
- PSRAM: 8,388,608 total, 8,384,788 free; no PSRAM needed for this frontend.
- Internal/PSRAM heap deltas: zero. All heap-integrity and arena-guard checks pass.
- Stack minimum reported after tests: 5,164 bytes free in the Arduino loop task.
- Final build: 984,142 flash bytes, 38,644 static RAM bytes. Dynamic arena is extra.

No continuous-capture latency claim is made; task scheduling and capture loss
must be tested when the microphone is connected in a later milestone.

## Build, upload and reproduce

Existing Arduino framework is retained; no lib_deps were added. The default
kws_standalone environment is unchanged. The microphone source hash is unchanged,
and both older environments have been build-checked successfully.

```powershell
pio run -e mfcc_validation
pio run -e mfcc_validation --target upload --upload-port COM5
pio device monitor -e mfcc_validation --port COM5 --baud 115200
```

Press RESET after opening Monitor. Tests run once per boot. Expect 45 RESULT
JSON records and the qualified SUITE FAIL described above. Do not interpret it
as a model initialization or memory failure. Close Monitor before upload/log capture.

To generate the reference artifacts again (host preprocessing ONLY):

```powershell
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe -m venv .venv-mfcc
& .\.venv-mfcc\Scripts\python.exe -m pip install -r tools/requirements-mfcc-lock.txt
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe tools/fetch_mfcc_sources.py
& .\.venv-mfcc\Scripts\python.exe tools/generate_mfcc_fixtures.py
```

The isolated venv is ignored by git. Minimal top-level dependencies are also in
tools/requirements-mfcc.txt. Source/WAV acquisition checks the saved hashes; the
retained source/audio files make normal regeneration offline. TensorFlow is used
for reference feature operations only; code contains no host Interpreter.Invoke.

To capture and aggregate on-board comparisons:

```powershell
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe tools/capture_serial.py --port COM5 --seconds 15 --reset --output model_analysis/mfcc/serial.log
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe tools/summarize_mfcc.py
```

The summary exits 1 while strict float validation fails. Its results.json reports
strict_float_pass=false, exact_tensor_parity=true and exact_score_parity=true.
Both raw scores and numerical comparisons are retained; no manual log editing
is needed. Capture resets the board via RTS and replaces the specified log.

Restore the prior tests by uploading their preserved environments:

```powershell
pio run -e kws_standalone --target upload --upload-port COM5
pio run -e freenove_esp32_s3_wroom --target upload --upload-port COM5
```

app_reference was not modified. The connected board is currently left running
the MFCC validation firmware, idle after finishing its fixed tests.
