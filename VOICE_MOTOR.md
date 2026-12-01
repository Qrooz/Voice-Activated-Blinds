# Time-based blind positioning (`voice_motor`)

Updated in the existing project. This version replaces the former two-second test pulse with calibrated, position-dependent travel. **It has been built and tested with simulated GPIO/timers, not uploaded or physically exercised on the attached blind.** All physical movement commands below are for the operator to issue manually.

## What is preserved

GPIO12 = UP input, GPIO13 = DOWN input; GPIO16/17/18 remain the INMP441 data/WS/clock pins. Both motor inputs LOW means coast. The existing working EEP/SLEEP wiring is unchanged. Confirm UP actually raises this mechanical assembly before full travel tests.

Microphone capture, signed PCM conversion, rolling buffer/snapshot ownership, 16 kHz sample rate, exact MFCC frontend/tables, TFLite Micro DS-CNN model, inference cadence, confidence thresholds, temporal confirmation and rearming are unchanged. `src/live_kws.cpp` and `src/command_events.cpp` are byte-identical to the pre-change versions. Existing microphone, standalone inference, MFCC validation, raw/command KWS and `motor_test` PlatformIO environments remain available; no environment or dependency was added. `platformio.ini` and `app_reference` were not changed.

Modified files: `src/voice_motor.cpp`, `include/voice_motor.h`, `src/command_ui.cpp`. New configuration: `include/blind_config.h`. The former fixed-time controller source/header are backed up under `examples/voice_motor_fixed_timeout/` for reference; that backup is not a separate build environment.

## Configuration

Edit `include/blind_config.h` for defaults:

| Parameter | Default | Meaning |
| --- | ---: | --- |
| `kBlindUpTravelMs` | 4000 ms | Energized time for 0% -> 100% |
| `kBlindDownTravelMs` | 4000 ms | Energized time for 100% -> 0% |
| `kBlindMaxContinuousMs` | 6000 ms | Independent maximum uninterrupted drive interval |
| `kBlindReversePauseMs` | 200 ms | Minimum stopped reversal interval |

Full travel times must be positive and shorter than the independent maximum; compile-time assertions enforce this. Runtime commands `travel up 4100` / `travel down 3900` allow independent tuning without rebuilding. They first stop/disarm, then accept integer times from 100 ms to less than the maximum. These settings are RAM-only; reboot restores the header defaults. If a real full travel needs more than the maximum, change and rebuild the safety constant deliberately as well.

## Startup, calibration and state

Boot/reset always starts with both GPIOs LOW, STOPPED, DISARMED and **UNCALIBRATED**. No position is restored from flash. The numeric position placeholder is zero while `calibrated=0`; this does not mean the fabric is physically lowered. Voice/Serial movements are rejected until a valid position declaration and explicit arming.

Declare the current **actual physical position** using `cal bottom`, `cal top`, or `cal 37.5`. This only sets an estimate; it never drives/homes the motor. Calibration stops movement, cancels a pending reversal and disarms. Percentages must be finite and within 0..100. Do not declare an endpoint unless the fabric is actually there. Manually reposition with power safely off if needed; declare position again after any untracked mechanical movement.

`arm` requires calibration, successful model/audio initialization and healthy capture. It never moves the motor. Voice motion requires a full fresh post-arm audio window, with 1.2 seconds allowed for the one-second window plus DMA margin; wait 1.3 seconds before speaking. Repeating `arm` while armed cannot refresh an active motor deadline.

Normal endpoint stops retain calibration and arming so the opposite direction can be requested. Voice STOP and `motor stop` retain position and arming. Emergency `s` / `stop` / `disarm` / `!` retains position but disarms. Detected firmware/audio faults or an independent maximum-runtime cutoff stop, disarm and invalidate calibration; inspect the mechanism, establish position again, then rearm. Timer API errors also require reset.

## Timing and position calculation

A floating-point position is maintained within 0..100%. While a GPIO is energized:

```
position = segment_start_position +/- 100 * energized_elapsed_us / full_direction_travel_us
remaining_travel_us = distance_to_requested_endpoint_percent * full_direction_travel_us / 100
```

Each segment uses its original position/time anchor rather than accumulating rounded increments. Normal task polling updates the displayed estimate; ISR cutoff timestamps freeze the integration at the actual LOW transition even if inference delays foreground reporting. STOP, calibration and reversals settle the old segment before changing state or parameters. Stopped time and reversal pauses never count as travel. A normal endpoint cutoff snaps the estimate to 0 or 100; installing its alarm before HIGH makes the energized pulse conservatively a few setup microseconds shorter than the ideal budget.

Two separate 1 MHz GPTimers are used. One IRQ switches both outputs LOW at the position-dependent endpoint deadline. The other independently limits continuous drive to six seconds if endpoint service fails. Both alarms are installed before HIGH. Neither endpoint checking nor maximum cutoff waits for the 200 ms inference hop or an MFCC call to finish. Floating-point math and logging occur only in task context; IRQ code uses integer timestamps and direct GPIO writes in IRAM. Foreground checks provide additional fallback.

UP at 100% and DOWN at 0% do nothing. Same-direction commands, including repeats during a pending reversal, do not change either alarm or the segment anchor. An opposite command clears both outputs, accounts the previous segment, waits at least 200 ms nonblockingly, then computes a NEW remaining-distance budget from the retained position. A new continuous-run safety interval begins only when drive actually restarts. STOP cancels pending direction immediately when processed. No blocking movement delays or per-movement application allocations are used.

Capture and inference continue as before on their existing tasks/cores. Manual Serial is polled before windows, after MFCC and after inference. Thus a Serial emergency request still has USB/parser/foreground latency; it is not a physical emergency switch. Hardware cutoff IRQs are independent of foreground processing, subject to ordinary MCU interrupt latency.

## Serial commands

Use newline or CRLF, except `!`, which needs no newline.

| Command | Effect |
| --- | --- |
| `cal bottom` / `cal 0` | Declare current physical position fully lowered |
| `cal top` / `cal 100` | Declare current physical position fully raised |
| `cal 37.5` | Declare a known intermediate percentage |
| `arm` | Permit movement after calibration/health checks; no automatic movement |
| `motor test` | Stop/disarm; select Serial-controlled position testing; ignore voice UP/DOWN |
| `motor up` / `motor down` | In test mode, move to the requested estimated endpoint; requires arming |
| `motor stop` | Stop and retain estimate/arming, convenient for pause/resume tests |
| `motor voice` | Stop/disarm; enable voice UP/DOWN again; requires rearming |
| `s`, `stop`, `disarm` | Emergency stop/disarm after Enter |
| `!` | Emergency stop/disarm without waiting for Enter |
| `travel up 4000` / `travel down 4000` | Stop/disarm and set RAM-only direction travel time |
| `stats` | Position/calibration, state, remaining energized travel, pending direction, GPIO readback and counters |
| `config` | Existing recognition policy settings |
| `c` / `v` | Compact events/state / verbose all-class scores |

Test mode isolates movement decisions from voice UP/DOWN while leaving the microphone/model running; qualifying **voice STOP remains active in either mode**. It is not an audio-free standalone controller; the original `motor_test` remains available for that purpose.

Existing KWS settings and trials remain available. UP/DOWN require two consecutive global-winning scores >=0.70; STOP requires one global-winning score >=0.85 and bypasses its latch during active movement or reversal. Threshold/trial changes stop and disarm. Arming and manual movement are blocked during labeled recognition trials (STOP is always permitted). Settings are not persisted.

Compact logging includes confirmed command/confidence (`EVENT`), motion starts/stops/ignored reasons, calibration status, estimate, remaining energized travel and endpoint/safety events. Progress is limited to once per second while moving/waiting to reverse. `DIAG`/`MEM` and command summaries retain the existing ten-second cadence. Hardware cutoff timestamp and later log timestamp are distinguished. Position is an estimate, not a measured encoder position. `armed_up/down/stop` in EVENT_SUMMARY are detector rearming flags; only MOTOR_STATE `armed=1` enables drive.

## Build and upload

Open **Voice Activated Blinds** in VS Code. Close existing serial tools, keep motor power off during upload, and use the PlatformIO terminal:

```powershell
pio run -e voice_motor
pio run -e voice_motor -t upload --upload-port COM5
pio device monitor -e voice_motor --port COM5 --baud 115200
```

Substitute the actual port if it changed. If `pio` is unavailable, replace it with `& C:\Users\Cruz\.platformio\penv\Scripts\platformio.exe`. Default environment remains `kws_standalone`, so explicitly select `voice_motor`. Project Tasks > voice_motor > Build / Upload / Monitor is equivalent. No framework/library changes are required.

After opening the monitor, verify `state=STOPPED calibrated=0 armed=0`, both GPIOs zero, then establish physical position. Powering the driver must not start motion. Calibration/arming/actual motor commands below are intentionally NOT sent by automated tests.

## Manual verification of all nine scenarios

Before full travel, confirm the direction with a brief manual test from a known intermediate physical position and use `!` to stop. Since the assembly is now attached, observe it throughout and keep motor power accessible. The estimator cannot sense jams, slipping fabric, changing winding radius, load/voltage changes or coasting after LOW. A six-second backup cannot substitute for physical limit switches. Use conservative travel times and recalibrate when observed position disagrees.

Select `motor test`. Place/declare the ACTUAL starting position, e.g. `cal bottom`. Send `arm`. Serial movement in test mode does not require waiting for the post-arm voice window.

| Scenario | Manual actions and expected result |
| --- | --- |
| 1. Full UP | At actual bottom: `cal bottom`, `arm`, `motor up`. Expect estimated endpoint at 100% after ~4000 ms; GPIOs LOW; calibrated/armed remain true. |
| 2. Full DOWN | From that verified physical top: `motor down`. Expect 0% after ~4000 ms. Do not declare a fictitious top just to run this test. |
| 3. Partial UP + STOP | At actual bottom, `motor up`, then `motor stop` after about one second. Estimate should be ~25%; stopped idle time must not change it. |
| 4. Resume UP | After the partial stop, `motor up`. Remaining travel should be ~3000 ms, not a fresh full 4000 ms. |
| 5. Partial DOWN + STOP | From top, `motor down`, `motor stop` after about one second. Expect ~75%. Resume DOWN to check the retained estimate. |
| 6. Reversal | From bottom, UP for ~1 second, then `motor down`. Expect LOW/LOW during >=200 ms pause, then ~1000 ms DOWN to 0%. Repeat but issue `motor stop` during the pause; no delayed restart may occur. |
| 7. Repeats | While UP, send `motor up` again. It must log same_direction, and the original endpoint time must remain unchanged. Repeat for DOWN and a pending reversal. |
| 8. Endpoint commands | At estimated/observed top, UP must be ignored with no HIGH pulse. At bottom, DOWN must be ignored. |
| 9. Emergency/startup | During partial movement use `!` (or `s` + Enter). Both GPIOs LOW, position retained, armed=0. Movement must fail until rearmed. Reset: stopped, uncalibrated and disarmed again; neither `arm` alone nor voice motion may bypass missing calibration. |

Observe actual endpoints; adjust `travel up` and `travel down` independently while stopped, then rearm. Do not use the six-second backup as routine travel control. To test voice afterward: `motor voice`, confirm position/calibration with `stats`, `arm`, wait 1.3 seconds, then speak UP/DOWN/STOP. Watch motor-noise false activations and DIAG overruns/dropped windows. Finish with `disarm` and motor power off.

## Verification performed in development

`tools/test_voice_motor_host.py` compiles the actual controller AND Serial UI against fake GPIO/clock/timer APIs using g++. It passes the nine scenarios plus separate direction times, fractional travel, pending-reversal cancellation, repeated deadlines, endpoint cutoff without foreground polling, independent maximum cutoff with endpoint delivery disabled, foreground fallback with both callbacks disabled, exact fault stop-time accounting, stale IRQ rejection, calibration parsing (including NaN/out-of-range), mode isolation, emergency parser handling, and failed timer installation before HIGH. All ten original keyword-event policy tests and STOP-confidence/latch checks also pass. This executable has no serial/hardware access.

The `voice_motor` and `command_kws` builds passed. The final position-aware firmware uses **545,430 bytes flash** (16.3% of the application partition) and **41,396 bytes static RAM** (12.6%); runtime audio buffers and tensor arena are additional. No runtime memory/performance benchmark was taken for this version. All six cutoff/IRQ helper symbols were verified in `.iram0.text`.

Builds and symbol checks are recorded in `model_analysis/blind_position/`. The controller's endpoint/capture/safety IRQ helpers must be in `.iram0.text`. Host simulations validate logic, not GPIO electrical timing, physical endpoints, accuracy of the four-second assumption, coasting, motor noise or recognition while moving. No current hardware benchmark or powered movement validation is claimed. Earlier `model_analysis/voice_motor/` hardware logs are historical evidence for the old fixed-time firmware, not this position-aware version.

`tools/test_voice_motor_disarmed.py` has been updated for the new status format and can be run AFTER manually uploading this firmware. Its whitelist sends only config/stats/mode display and emergency STOP requests; it never sends arm, calibration or movement requests. Close other monitors first. This optional diagnostic resets the board and leaves it stopped, uncalibrated and disarmed; it cannot prove physical endpoint behavior.
