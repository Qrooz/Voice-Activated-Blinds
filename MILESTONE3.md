# Live keyword recognition diagnostics

The new live_kws PlatformIO environment combines the working I2S capture,
Milestone 2 frontend, and MLCommons DS-CNN. It performs all preprocessing and
inference on the ESP32-S3. Serial carries diagnostic text only. There is no motor
control, cloud processing, threshold, cooldown, minimum-volume gate, or temporal
agreement filter. Model scores do not establish spoken-command accuracy.

## Build, upload, monitor

Use a PlatformIO terminal in Voice Activated Blinds. The USB-to-UART connector
is COM5 on the tested laptop; adjust the port if Windows changes it.

```powershell
pio run -e live_kws
pio run -e live_kws --target upload --upload-port COM5
pio device monitor -e live_kws --port COM5 --baud 115200
```

Close Monitor before upload. Press RESET after opening Monitor for startup logs.
After READY, the first prediction needs one second of capture plus computation.
In VS Code, select PlatformIO > Project Tasks > live_kws > General > Build,
Upload, Monitor. The default environment remains kws_standalone; use `-e live_kws`
explicitly. The connected board is left running live_kws after this milestone.

Monitor commands (type and send):

- `v`: verbose, the default. Every window prints the winning class, timing,
  all twelve scores with raw int8 values, and PCM amplitude statistics.
- `c`: compact. Every window still prints the winning class, score, timing,
  RMS, maximum, normalization guard and wrap count. Full scores are omitted.
- `?` or `h`: help. Output-mode changes never alter inference or filtering.

## Capture and buffering

src/live_kws.cpp keeps the proven hardware settings: VDD=3V3, common GND,
BCLK/SCK=GPIO18, WS=GPIO17, SD/DIN=GPIO16, L/R grounded. Philips I2S at 16 kHz
uses two 32-bit slots (64 clocks/frame). The left slot contains signed 24-bit
microphone data in bits 31..8. Arithmetic shift by 16 discards eight padding
bits and eight low sample bits, producing the same signed PCM16 as the original
microphone test. No native-16-bit microphone assumption or extra gain is used.

A priority-5 capture task pinned to core 0 continuously reads 256-frame blocks.
Arduino loop/preprocessing/inference runs on core 1. The capture task owns a
16,000-sample PCM16 ring exclusively, so no other task can race its writes.
Every 3,200 new samples after initial fill, it copies the ring in chronological
order into one of two separately owned one-second snapshot buffers.

Pointer queues transfer ownership: free -> capture -> pending -> inference ->
free. Inference never reads the mutable ring; capture never writes a buffer held
by inference. Queues and short diagnostic critical sections synchronize tasks.
There is no one-second copy under a critical section or inference-long capture
lock. Ring copying happens only in the capture task while hardware DMA continues.

One pending snapshot is allowed. If inference or Serial output falls behind,
capture replaces an unconsumed pending snapshot with a newer one when possible.
It counts skipped windows and never blocks waiting for inference. This avoids an
ever-growing queue of stale commands. The 200 ms hop is sample-based; DMA block
arrival means publication intervals can alternate around 200 ms even though
end_sample advances by exactly 3,200 when no windows are skipped.

The ring uses 32,000 bytes; the two snapshots use 64,048 bytes including metadata.
Both are allocated explicitly in internal RAM. Model arena is 98,304 bytes plus
64 guard bytes. Capture stack is 6,144 bytes. Allocation and task creation failures
are reported. No processing-time dynamic allocation is added to the frontend.

## Scaling and frontend

PCM16 is passed directly to the unchanged MfccFrontend. Its whole-window positive
maximum normalization supplies the model's trained scaling; do not add a second
normalization or an arbitrary gain. The frontend retains its documented max<=0
guard and legacy truncating/wrapping int8 conversion. Each verbose AUDIO line
reports minimum, maximum, peak, raw RMS, raw mean, near-clipping count, affine
out-of-range values and actual wraps. A nonzero mean is observed, not removed.

The same int8 [1,49,10,1] input contract is checked at startup: scale
0.584702909, zero point 83. Output is int8 [1,12], scale 1/256, zero point -128.
Labels: down, go, left, no, off, on, right, stop, up, yes, silence, unknown.
SCORES prints dequantized values and their raw int8 values in brackets. These
are model softmax scores, not calibrated probabilities of a correct command.

No MFCC source, coefficient table, validation fixture, or strict tolerance was
changed for this milestone. The existing one-LSB strict-float discrepancy remains
reported by the preserved mfcc_validation environment. See MILESTONE2.md.

## Diagnostics

KWS lines include window end_sample, continuity epoch, top class/score,
preprocessing, Invoke and combined milliseconds, snapshot age, RMS and scaling
diagnostics. Combined time excludes serial output and capture of the preceding
one second. age_ms is measured from snapshot publication to result printing;
it is not acoustic-response latency or time since the start of the utterance.

Every five seconds DIAG reports accepted microphone sample count and capture
rate, published snapshots, predictions, RX buffer overruns, read errors, malformed
reads, discarded reads, dropped windows, continuity epoch and last driver error.
The initial rate is zero because there is no measurement interval yet.

- rx_overruns: driver RX queue overflow callback events; actual audio may be lost.
- read_errors/malformed: driver failure or an incomplete stereo frame.
- discarded_reads: reads deliberately discarded while recovering from a gap.
- dropped_windows: scheduled inference snapshots skipped/replaced; this does not
  by itself mean microphone samples were lost.
- epoch: increases when a capture discontinuity is detected. The task discards
  queued old audio, resets ring validity, and waits for a fresh contiguous second.
  Pending snapshots from an earlier epoch are rejected. The accepted-sample count
  cannot estimate the exact number of missing physical samples after an overrun.

The ISR is IRAM-resident, accesses internal DRAM counters, and never prints or
allocates. Capture errors are reported by the foreground diagnostics, not by
Serial calls from the ISR/high-priority capture loop. A persistent driver error
cannot spin without yielding. If enabling I2S fails, the task remains allocated
for safe stack diagnostics and its error is reported.

MEM reports free/largest/minimum internal heap, total/free PSRAM, capture/loop
stack high-water marks, arena guard integrity and heap integrity. Compare
post-startup readings over time. The firmware halts inference if preprocessing,
Invoke, heap integrity or arena guards fail, while preserving the diagnostic
error. Audio-loss handling is data-integrity recovery, not confidence filtering.

## Evaluate with your voice

No labeled physical speech is supplied by the automated hardware test. You must
evaluate actual commands before judging reliability. Keep verbose mode initially.

1. Record 20-30 seconds without deliberate commands. Note which classes win and
   how high their scores are, plus RMS/peak and all diagnostic counters. A quiet
   microphone can still produce high scores because normalization amplifies it.
2. At a fixed distance, such as 20-30 cm, say one word naturally: up, down, or
   stop. Leave about two seconds of quiet afterward. Do not synchronize with
   output lines: overlapping windows provide several alignments per utterance.
3. Repeat each word at least ten times, mixing the order. Record the word,
   distance, attempt number, observed top classes and the target's score in the
   nearby windows. Count one spoken utterance as one trial, not five windows.
4. Note whether the target ever becomes top class around that utterance and what
   wrong class wins if it does not. Also note target scores during quiet gaps.
   Do not choose a threshold from successful trials alone.
5. Repeat at another distance and in expected room noise. Try other words,
   conversation and claps as non-command trials. Record false up/down/stop
   predictions and silence/unknown behavior; do not count those as successful
   recognition merely because scores are high.
6. Require stable 16 kHz capture, no RX overruns/read errors, and stable heap.
   near_clip should normally be zero. If predictions are missed with healthy
   capture, retain all twelve scores before changing microphone scaling.

Repeated predictions while a word occupies overlapping windows are expected;
there is deliberately no cooldown. Raw false positives are also intentionally
visible. This diagnostic program does not emit accepted motor commands.

An optional worksheet (duplicate rows as needed):

| Word/noise | Distance | Attempt | Target ever top? | Target peak score | Competing top class | Notes/counters |
| --- | --- | --- | --- | --- | --- | --- |
| up | | | | | | |
| down | | | | | | |
| stop | | | | | | |
| quiet / other words | | | | | | |

Milestone 2 already showed unknown predictions for selected recorded down/stop
fixtures even with exact reference inputs. This model may need replacement or
retraining if your trials show the same problem. Threshold/cooldown tuning cannot
repair a word that consistently loses to another class.

## Preserve and reproduce

The earlier environments and source filters are retained:

```powershell
pio run -e freenove_esp32_s3_wroom   # Original microphone level test
pio run -e kws_standalone            # Fixed feature-tensor inference
pio run -e mfcc_validation           # Strict fixture comparison, known qualified result
```

Upload one of those with `--target upload --upload-port COM5` to restore it on the
board. The default environment remains kws_standalone. app_reference is untouched.
No new runtime dependencies or framework changes were needed: Arduino 3.3.12
already bundles TFLite Micro and ESP-NN. The new environment retains the same
frontend `-ffp-contract=off` flag used during validation.

For automated capture/queue/timing/memory checks and a c/v switch test:

```powershell
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe tools/test_live_kws.py --port COM5 --seconds 45
```

This resets the board, records UART output, sends c and v one-third/two-thirds
through the run, and saves model_analysis/live_kws/serial.log and results.json.
It performs no host inference and sets speech_tested=false. Normal Serial Monitor
must be closed first. The check requires exact 3,200-sample window advances,
zero reported capture/window losses, complete twelve-class verbose lines,
passing memory checks and successful mode switches. It does not test recovery
from deliberately induced DMA faults or classify labeled human speech.

## Observed hardware run

The firmware was built, uploaded and exercised on COM5 for 45 seconds. This was
unlabeled environmental audio: no controlled spoken command or speaker playback
was provided. speech_tested and known_commands_supplied are false in results.json.

| Check | Observed result |
| --- | --- |
| Predictions | 212 |
| Verbose twelve-class score lines | 138; remaining windows were compact |
| Window end-sample interval | Exactly 3200, all 211 intervals |
| Capture rate after initial report | Approximately 16 kHz (15987.0..16019.2/s per five-second report) |
| RX overruns / read errors / malformed reads | 0 / 0 / 0 |
| Discarded reads / dropped inference windows / epoch changes | 0 / 0 / 0 |
| Preprocessing | Mean 42.211 ms, maximum 42.305 ms |
| Invoke | Mean 18.123 ms, maximum 18.644 ms |
| Combined processing | Mean 60.334 ms, maximum 60.949 ms |
| Snapshot-to-result age | Mean 60.397 ms, maximum 61.013 ms |
| Raw PCM RMS | 44.24..629.28; nonzero, changing audio |
| Settled internal free heap | 114736 bytes; largest block 73716 |
| Startup-to-settled heap change | 244 bytes, settled by the third report and unchanged thereafter |
| Minimum internal free heap | 114544 bytes |
| PSRAM total / free | 8388608 / 8384788 bytes |
| Capture / loop stack remaining | 5116 / 5308 bytes at final memory report |
| Arena guards / heap integrity | PASS at every memory report |
| Serial mode controls | Both c and v worked; inference cadence stayed intact |
| Final live build size | 493938 flash bytes, 40828 static RAM bytes (dynamic arena/buffers extra) |

Top classes in this unlabeled run: unknown=183, down=11, on=5, left=3, yes=3,
off=2, no=2, up=1, right=1, go=1. These counts are not accuracy statistics or
labeled false-positive rates. They show why raw scores need inspection before
acceptance logic is added. No meaningful spoken up/down/stop evaluation has yet
been performed by this automated test.

All three preserved environments also build successfully. The strict MFCC result
was preserved, not rerun with altered limits. The live board was not overwritten
by those build-only regression checks. Source, logs and results remain available
for review; a longer soak and deliberate overload/fault-recovery testing remain
separate from this finite normal-load hardware check.
