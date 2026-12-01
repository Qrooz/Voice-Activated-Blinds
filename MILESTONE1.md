# Standalone inference and hardware verification

Milestone 1 is implemented, built, uploaded to COM5 and verified on the ESP32-S3.
The board is currently running the standalone fixture test. It does not read the
microphone, compute MFCCs, recognize live speech, use a network or control motors.

## Framework and dependencies

Arduino is retained. No ESP-IDF migration and no additional lib_deps were needed.
The installed platform espressif32 8.0.0 selects Arduino 3.3.12
(framework-arduinoespressif32 4.30312.261024) and ESP32-S3 libraries 3.3.12,
built on ESP-IDF v5.5.5. These libraries already contain TFLite Micro, FlatBuffers
and ESP-NN. The firmware's linker map confirms ESP32-S3 ESP-NN convolution,
depthwise convolution and fully connected kernels are linked. The prior analysis
that treated official component packaging as an integration obstacle was too
cautious for this particular installed framework bundle.

The model stays as a constant, 16-byte-aligned flash array. Only six operator
registrations are enabled. Input, output, model version and quantization are
checked before invocation. The tensor arena is explicitly allocated in internal
RAM with 16-byte alignment and guard bytes; it does not depend on PSRAM.

## Files and environments

- src/main.cpp: startup memory diagnostics, explicit PSRAM allocation/pattern
  checks, model setup, tensor metadata, fixed-fixture inference, and soak checks.
- src/kws_assets.cpp and include/kws_assets.h: generated model and fixture arrays.
- examples/microphone_test/main.cpp: exact copy of the previous working I2S test.
  SHA-256: 6dbee60e2741d224674f5fa690f3d1783485c7af4f9064318005122a3c7c05a1.
- platformio.ini: common Arduino board settings and two source-filtered environments.
  kws_standalone is the default; freenove_esp32_s3_wroom selects the preserved mic.
- model_analysis/milestone1_serial.log: captured on-board startup and 110 successful
  invocations, including the initial 100-invocation soak result.
- tools/capture_serial.py: optional UART log capture using PlatformIO's pyserial.

app_reference was not modified. Default flash partitions and serial/USB settings
remain as before. Do not add another TFLite library: that risks duplicate symbols
or mismatched headers against the already bundled runtime.

## Verified assets and fixture limitations

The original 53,936-byte model is model_analysis/kws_ref_model.tflite.
SHA-256: aeea436800704fce17b17292e4412630ad856e9d777c044c64ef748a880bd0ae.
Source:
https://github.com/mlcommons/tiny/tree/master/benchmark/training/keyword_spotting/trained_models

The input is the upstream prequantized 490-byte feature tensor, not generated
audio or new MFCC preprocessing. Its pinned source and SHA-256 are in
model_analysis/fixture_manifest.json; the original source/license notice is
preserved in model_analysis/upstream_kws_input_data.cc.txt and generated arrays.

Fixture revision: 4addd0fa08d216e20637637874e084895f289da4.
https://github.com/mlcommons/tiny/blob/4addd0fa08d216e20637637874e084895f289da4/benchmark/reference_submissions/keyword_spotting/kws/kws_input_data.cc

Upstream supplies no golden scores or semantic label for this fixture. The test
therefore compares subsequent invocations against the first observed output;
it is a repeatability/integration check, not independent numerical parity or
recognition-accuracy validation. Observed output is on=0.99609375 (raw 127),
all other scores 0 (raw -128). The quantized sum is 0.99609375 rather than 1.
Do not reinterpret this as a recognized live microphone command.

tools/prepare_kws_assets.py checks the model hash, verifies the pinned fixture
hash, and regenerates the arrays using Python's standard library. Checked-in
arrays make normal firmware builds offline; rerunning the script with the
manifest present also needs no network. Only first-time fixture acquisition
uses network access. This is a build asset operation, not cloud inference.

## Measured results (COM5)

| Check | Observed result |
| --- | --- |
| PSRAM detected | Yes, 8,388,608 bytes |
| Free PSRAM | 8,384,788 bytes |
| PSRAM test | PASS: explicit external 262,144-byte allocation, two address-dependent patterns |
| Internal heap at startup | 355,136 free; largest block 294,900 bytes |
| Model initialization | PASS |
| Arena reservation | 98,304 bytes, internal RAM, 16-byte aligned |
| TFLM reported arena use | 35,500 bytes |
| Input | int8 [1,49,10,1], 490 bytes, scale 0.584702909, zero point 83 |
| Output | int8 [1,12], 12 bytes, scale 0.00390625, zero point -128 |
| First 100 invocations | min 17.597 / mean 17.645 / max 18.509 ms |
| Internal heap after inference | 256,272 free; largest block 200,692 bytes |
| Repeated-output comparison | PASS |
| Arena guards / heap integrity | PASS |
| Internal heap delta across soak | 0 bytes |
| Continued operation | 110 invocations recorded without resets/errors |
| Build flash usage | 458,538 bytes; app partition 3,342,336 bytes |
| Build static RAM usage | 22,724 bytes; excludes dynamic arena allocation |

Heap capacities are runtime allocator figures; they need not equal PlatformIO's
static linker RAM budget. Timing measures Invoke only, excluding serial output,
delays, audio acquisition, MFCCs or decision smoothing. The PSRAM test samples
256 KiB and is not a full-device memory test. The soak demonstrates stability
over this finite run and does not claim exhaustive testing.

## Build, upload, and monitor

Open Voice Activated Blinds in VS Code and use a PlatformIO terminal in this
directory. Use the USB-to-UART connector. COM5 is the observed port; change it if
Windows assigns another. Close Serial Monitor before upload.

```powershell
pio run -e kws_standalone
pio run -e kws_standalone --target upload --upload-port COM5
pio device monitor -e kws_standalone --port COM5 --baud 115200
```

Press RESET after opening Monitor to see startup diagnostics. It prints the
first inference and every tenth inference during a 100-run soak, then all scores
once per second indefinitely. Expect MODEL INIT PASS, SOAK PASS, RESOURCE CHECK:
PASS, and stable memory readings. Ctrl+C closes Monitor.

In VS Code, equivalent tasks are PlatformIO > Project Tasks > kws_standalone >
General > Build, Upload, Monitor. The default `pio run` builds kws_standalone.

To restore the exact working microphone program on the device:

```powershell
pio run -e freenove_esp32_s3_wroom
pio run -e freenove_esp32_s3_wroom --target upload --upload-port COM5
pio device monitor -e freenove_esp32_s3_wroom --port COM5 --baud 115200
```

The source filter compiles the preserved examples/microphone_test/main.cpp and
excludes standalone inference/model assets in this environment. Both environments
have been build-checked. Restore the standalone test with its upload command.

For reproducible diagnostics with the PlatformIO-installed Python:

```powershell
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe tools/prepare_kws_assets.py
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe tools/capture_serial.py --port COM5 --seconds 25 --reset
```

The capture command resets the board via RTS and replaces the serial log. It
must have exclusive access to the port. There are no Python package dependencies
for asset generation; capture uses pyserial already installed by PlatformIO.

The next milestone is frontend parity testing, followed by separate capture and
inference tasks. This milestone has not implemented either of those stages.
