# Confirmed commands and a small recognition evaluation

The command_kws environment adds an event policy after the existing DS-CNN
scores. It uses the same capture task, ring/snapshot buffers, signed PCM16,
validated frontend, model and 200 ms inference hop as live_kws. There is no motor
control, host inference or network processing. app_reference is untouched.

The original live_kws environment remains the unfiltered diagnostic firmware.
Command behavior is enabled only by KWS_COMMAND_EVENTS in the new environment;
the microphone, standalone and strict MFCC validation environments are retained.
The strict MFCC limits and known result were not changed.

## Build and run

```powershell
pio run -e command_kws
pio run -e command_kws --target upload --upload-port COM5
pio device monitor -e command_kws --port COM5 --baud 115200
```

Use the USB-to-UART connector, change COM5 if necessary, and close Monitor before
upload. Press RESET after opening Monitor to see startup. The default PlatformIO
environment remains kws_standalone, so specify -e command_kws. The board is left
running command_kws in compact mode after hardware verification.

Send commands with a newline (type the command and press Enter):

```text
c
v
config
stats
help
```

Compact (`c`, default) prints confirmed EVENT records, actual rearm/config/gap
STATE changes, trial results, errors, and performance/memory summaries every ten
seconds. It does not print five raw predictions per second. Verbose (`v`) adds
all twelve raw model scores, top prediction, audio diagnostics and per-window
timing. Output mode does not change event detection. `stats` prints cumulative
event counters, timing and per-command armed status without waiting ten seconds.

## Initial settings and tuning

| Setting | Default | Runtime example | Meaning |
| --- | --- | --- | --- |
| up | 0.70 | set up 0.75 | Minimum global-winning up score |
| down | 0.70 | set down 0.75 | Minimum global-winning down score |
| stop | 0.85 | set stop 0.90 | Single-window stop threshold |
| confirm | 2 | set confirm 3 | Consecutive qualifying windows for up/down |
| background | 0.60 | set background 0.65 | Minimum silence/unknown winner score for rearm |
| rearm | 2 | set rearm 3 | Consecutive qualifying background-category windows |
| cooldown | 2000 ms | set cooldown 2500 | Per-command inactive interval for fallback rearm |

Thresholds accept values >0 and <=1; confirm/rearm accept integers 1..10.
Cooldown accepts 0 (disable fallback), or integer milliseconds 200..30000.
Settings are checked, echoed as CONFIG, and held in RAM; reset restores defaults.
Compile-time defaults are in include/command_events.h. Changes clear partial
confirmation but preserve existing repeat-suppression latches. Changing settings
during an active trial is rejected so each recorded trial has fixed parameters.

These defaults are initial tuning choices, not calibrated accuracy guarantees.
Scores are quantized softmax outputs. Raising a threshold generally reduces weak
activations but can increase missed commands. More confirmation windows add
delay and can reject short words. Change one setting at a time and repeat the
same labeled evaluation, including negative trials; do not tune on hits alone.

## Confirmation, priority and rearming

Only the highest-scoring class among all twelve can qualify as a command. Other
words, silence and unknown remain real competing classes; target scores are not
renormalized to force a command. Every movement window must individually pass
its threshold. Up/down initially require two adjacent windows with the same word
and exactly 3,200 new samples between them. A wrong/weak prediction, skipped
window, or capture-epoch change clears partial confirmation.

STOP has a separate 0.85 threshold and needs only one qualifying window. It
interrupts a pending up/down confirmation and bypasses other commands' latches
and inactivity timers. A confirmed new movement also rearms STOP immediately;
stop -> up -> stop can therefore produce the second stop without a quiet gap.
An uninterrupted high-score stop by itself remains latched and is not emitted
every 200 ms. Single-window stop reduces confirmation delay, but its false-event
rate must be measured with unrelated speech/noise before choosing a final value.

Each emitted command is latched. Silence or unknown winning at >=background for
the required rearm count releases all latched commands. Those two background
classes can alternate while satisfying the background category. Actual latch
changes print STATE command=... rearmed=background.

If background labeling is inconsistent, fallback rearm requires BOTH the configured
time since the command was emitted and the same time without that command being
the qualifying winner. A sustained word updates its activity timestamp and cannot
repeat periodically merely because cooldown expired. An alternative command can
still qualify immediately under its own rules; there is no global lockout.
The special new-movement rule for STOP is described above. Other already-latched
movement words still need their own background/inactivity rearm before repetition.

Missing windows do not prove quiet: gaps preserve latches and restart fallback
evidence while clearing confirmation. This avoids rearming just because inference
was paused. `set cooldown 0` disables timer-based fallback. If a repeated word is
missed, check armed_up/down/stop in `stats` and the rearm STATE lines before
changing thresholds. A two-second inactive timer can extend beyond the last
audible word because that word remains in overlapping one-second windows.

## Event timestamps and latency

EVENT includes cumulative ID, command, MCU uptime timestamp_ms, the final window's
confidence, confirm_min (minimum across the confirming sequence), match count,
confirmation_wait_ms, window_evidence_span_ms, snapshot_age_ms and processing times.

- timestamp_ms: measured monotonic uptime when the completed prediction is
  presented to the event policy; this is not a wall-clock date.
- confirmation_wait_ms: measured elapsed time from the first qualifying model
  result to confirmation. Normally about 200 ms for two-window movement events,
  and zero for a one-window stop. Zero does NOT mean zero acoustic latency.
- window_evidence_span_ms: exact separation of the confirming audio-window ends,
  derived from sample counts at 16 kHz (normally 200 ms for two windows).
- snapshot_age_ms: measured time from publication of the latest one-second
  snapshot to event logging; includes queuing/processing, not the preceding
  second of audio acquisition or unknown speech onset.
- prep_ms/invoke_ms: measured execution time on the ESP32, separately reported.
- speech_onset_latency_ms=NA: no reliable acoustic onset timestamp is available.

The nominal extra confirmation delay for N movement windows is (N-1)*200 ms.
An utterance must also become recognizable in an analysis window; hop alignment,
speech duration and model behavior add variable delay. Do not present the nominal
confirmation delay plus processing time as a measured word-to-event latency.
The overlapping windows share most samples and are not independent experiments.

## Manual trials

Allow startup and speak only after TRIAL_BEGIN. Leave quiet between trials and
preferably wait for the command's rearm STATE, or verify armed status with stats.
Trial mode never clears latches or changes the recognition policy to help a trial.

```text
trial up
trial down
trial stop
trial silence 10000
trial speech 10000
cancel
```

Command trials default to 6000 ms; negative trials default to 10000 ms. Optional
durations are integer milliseconds 2000..60000. Complete a trial before starting
another. At a command cue, say the requested word once naturally at a fixed
distance, such as 20-30 cm. During speech negative trials use unrelated sentences
that avoid up/down/stop; remain quiet for silence trials. Record a minimum of ten
trials for each word, plus several negative trials. Then repeat at another distance
or noise condition if relevant.

TRIAL_RESULT outcomes:

- correct: one expected command event and no wrong events in the trial.
- correct_with_extras: expected command occurred, plus duplicates or wrong events.
- miss: no confirmed event occurred during a positive trial.
- wrong_command: only other command events occurred during a positive trial.
- clear: negative trial had no confirmed commands.
- false_activation: one or more command events occurred in a negative trial.
- cancelled: invalid/incomplete trial, exclude from recognition statistics.

correct_events includes repeated correct events; duplicate_events counts those
beyond the first. wrong_events counts all other confirmed events, including all
events in a negative trial. Cue-to-correct time includes your reaction time and
is labeled cue_to_correct_ms; acoustic onset latency remains NA. The fixed trial
duration can include a late event from a preceding utterance if you skip the
quiet interval, which is why separation and honest trial labels matter.

Count trials, not raw overlapping windows. Report hits out of ten, misses, wrong
commands and duplicate/extra events separately. For negatives, report both the
number of trials with activations and the event count over observed seconds.
Short trials do not establish a dependable long-term false-activation rate.

Also test quick up -> stop sequences: confirm up, then say stop without waiting
for up to rearm. Try stop -> up -> stop as well. This confirms practical timing
with your voice beyond the synthetic policy regression tests.

## Guided evaluation with CSV recording

Close Monitor and run:

```powershell
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe tools/evaluate_commands.py --port COM5
```

Default schedule: ten trials each of up/down/stop, three ten-second silence
trials, and three ten-second unrelated-speech trials, shuffled with seed 3.
Press Enter when ready; the tool allows a two-second settling interval and then
prints SPEAK / BEGIN NOW on receipt of the board's cue. Perform the action once.
After the result, confirm whether you actually performed the requested action;
mark mistakes invalid with n. The tool records human_confirmed_action for review.

Files are saved under model_analysis/command_kws/<UTC timestamp>/:

- serial.log: all board output, CONFIG records, STATE changes, events and results.
- trials.csv: expected action, outcome, correct/wrong/duplicate counts, timing,
  human confirmation and the exact configuration echoed by the board.

The end summary excludes human-invalid/cancelled trials. It reports hit trials
and detailed outcomes, not just a single accuracy percentage that hides extras.
Use --repetitions or --negative-trials to change the schedule. The tool does not
reset the board, so settings tuned in Monitor survive when opening this recorder.
It performs no audio processing or inference. For raw diagnosis, use v in Monitor
before changing settings; the guided tool selects compact mode for readable trials.

## Implementation and verification

src/command_events.cpp is a pure state machine; src/command_ui.cpp provides mode,
settings, event/trial logging and counters. src/live_kws.cpp has conditional hooks
only for command_kws. The capture/MFCC/DS-CNN code path is shared with raw live_kws.
No extra runtime library or framework change is needed.

Ten startup policy cases use synthetic score sequences: sustained-word duplicate
suppression, up -> stop, stop interrupting a candidate, stop -> up -> stop,
background rearm, inactivity fallback, low-score/gap confirmation rejection,
epoch handling, disabled fallback, and rejection of non-winning targets. They
test policy logic, not speech accuracy. Firmware stops initialization if they fail.

For UART controls and a short hardware check:

```powershell
& C:\Users\Cruz\.platformio\penv\Scripts\python.exe tools/test_command_kws.py --port COM5
```

It resets the board, checks synthetic policy results, changes a setting, switches
verbose/compact, and requests a short negative trial to exercise the trial protocol.
That automatically requested trial has no human-verified acoustic label and must
not be counted as recognition-accuracy data. Logs/results are stored in
model_analysis/command_kws/hardware. User-performed labeled trials remain necessary
to evaluate these new confirmation settings, despite the earlier successful raw
spoken-command test.

Observed board verification: ten policy cases passed; compact/verbose and runtime
settings worked; the trial protocol completed; approximately 16 kHz capture had
zero RX overruns, read errors or dropped windows. Processing averaged 60.237 ms
at the last summary, maximum 60.908 ms. Heap and arena checks passed, with free
internal heap settling at 114416 bytes after startup and remaining stable at
subsequent reports. The test supplied no labeled speech. A short automatically
requested negative trial produced zero events, but it was not human-verified
and is not an accuracy measurement. The raw live_kws environment was also rebuilt
successfully with event behavior disabled. The other earlier source filters,
frontend, model, microphone source and strict validation source remain preserved.

The guided CSV recorder was also exercised end to end with five explicitly
human-invalid protocol-test rows and no supplied speech/actions. All five rows
were excluded from its recognition summary (0 valid trials), and a
HOST_TOOL_SMOKE_TEST.txt marker identifies that folder. Those rows are tool
verification only; they must not be interpreted as command misses or real
negative-trial accuracy data.
