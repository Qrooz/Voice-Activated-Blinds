# Standalone DRV8833 / TT motor test

Environment motor_test compiles only src/motor_test.cpp. All microphone, model,
MFCC, raw KWS and command-event environments remain available. No existing voice
source or app_reference was changed. The default environment is unchanged, so
always specify -e motor_test for this initial motor check. No libraries were added.

## Wiring and GPIO check

| Connection | Purpose |
| --- | --- |
| GPIO12 -> IN1 | Forward input |
| GPIO13 -> IN2 | Reverse input |
| ESP GND -> driver GND <- adapter negative | Required common ground |
| Regulated external +5V -> driver VCC/VM | Motor power, not ESP32 GPIO/3V3 power |
| Motor -> matching OUT1/OUT2 pair | One H-bridge, not one output from each bridge |
| ESP32 USB | Separate ESP32 power |

GPIO12 and GPIO13 support digital output on ESP32-S3. The selected Freenove N8R8
board settings do not reserve them for USB, flash or octal PSRAM. The existing
microphone uses GPIO16/17/18 and does not conflict. Freenove camera pinouts can
use GPIO12/13, so remove an attached camera/other peripheral from those lines
with all power off. No camera peripheral is initialized by motor_test.

Board reference:
https://docs.freenove.com/projects/fnk0085/en/latest/fnk0085/codes/Python/Preface.html
https://github.com/Freenove/Freenove_ESP32_S3_WROOM_Board

The first setup operations preload both output latches LOW, then configure them
as outputs with pulldowns. Input readback is also enabled for status reporting.
During reset/before firmware starts, firmware cannot actively drive pins. To
hold IN1/IN2 LOW during reset or an unpowered ESP32, fit external 10 kOhm pull-downs
from each input to common GND. This supplements the genuine DRV8833's internal
input pulldowns and avoids relying on reset pin behavior or an unknown module.

Do not connect the external +5V to ESP32 GPIOs or tie the adapter's positive
terminal to the USB/3V3 rail. The common GND connection is required even though
the positive supplies remain separate.

## SLEEP: verify the actual HW-627 board

An authoritative schematic for this exact HW-627 revision could not be verified.
The HW-627 label alone is insufficient to establish an onboard SLEEP pull-up.
It is NOT confirmed on your board, and firmware does not sense that pin.

The TI DRV8833 itself has an internal 500 kOhm nSLEEP pulldown, not a pull-up.
It requires at least 2.5 V for a guaranteed HIGH; <=0.5 V is LOW. The chip can take
up to 1 ms to wake. Board-level resistors/jumpers may override the chip default.
https://www.ti.com/lit/ds/symlink/drv8833.pdf (sections 6.5 and 7.3.4)

Verification procedure:

1. Keep both supplies disconnected. Disconnect the motor from OUT1/OUT2 for
   this inspection. Inspect SLEEP traces, resistors or solder jumpers.
2. With power OFF, measure resistance/continuity from SLEEP to VCC and GND.
   A near-zero connection can indicate a hard strap; a finite resistor can
   suggest a pull-up, but in-circuit semiconductor paths can affect readings.
   Never use resistance/continuity mode on a powered module.
3. With the motor still disconnected, power only the driver from regulated 5V
   and use DC-voltage mode between SLEEP and driver GND. Do not connect SLEEP
   to ESP32 3V3 for this measurement. A stable >=2.5 V verifies an enabled level
   under these conditions; about 5V suggests a VM pull-up/strap. Leave a working
   pull-up alone. A power LED does not prove the driver is awake.
4. If SLEEP is LOW or floating and no VM/GND hard strap is present, turn all
   power OFF and add a 10 kOhm pull-up from SLEEP to ESP32 3V3. Re-power USB and
   the driver with the motor disconnected and verify SLEEP is about 3.3V.
   An intermediate/unstable voltage needs investigation, not a motor command.
5. Never directly join a SLEEP pad already tied/pulled to 5V to the ESP32 3V3
   rail. Resolve its actual wiring first. If uncertain, keep the motor disconnected
   and obtain the seller's schematic or trace the board before changing SLEEP.
6. Power everything OFF again before reconnecting the motor.

FAULT is an open-drain output, not an enable input; leaving it unconnected does
not require a software GPIO. This test cannot detect faults or confirm rotation.
There is no software retry. The DRV8833 can recover from some faults internally
while a pulse is active; preventing that behavior requires fault/enable wiring,
which is outside this initial two-input test. Every requested pulse still has
the firmware cutoff. If a test fails, leave it stopped and troubleshoot manually.

## Firmware behavior

| Serial command | GPIO12 / IN1 | GPIO13 / IN2 | Result |
| --- | --- | --- | --- |
| f then Enter | HIGH | LOW | Forward, one-second deadline |
| r then Enter | LOW | HIGH | Reverse, one-second deadline |
| s | LOW | LOW | Stop outputs immediately on receipt, no Enter required |
| h then Enter | Unchanged | Unchanged | Help and state/readback |
| Invalid/multi-letter input | LOW | LOW | Stop, do not run |

Both LOW selects coast/high-impedance outputs for a DRV8833; it is not active
braking. The rotor may coast after drive is removed. Forward/reverse labels
depend on motor lead orientation; neither means blinds up/down yet.

Movement requires a complete single-letter line, so a partial/invalid string
starting with f or r does not momentarily start the motor. Do not paste batches.
Queued input is discarded after starting a run. A new f/r while already moving
stops and rejects the request rather than extending the timeout or reversing.
Wait for the shaft to rest, then issue a fresh manual line. Lowercase commands
only; CR, LF and CRLF line endings are supported. After s, send Enter before
entering another command so the next command starts on a fresh line.

A free-running 1 MHz GPTimer arms a one-shot alarm 1,000,000 ticks ahead BEFORE
either direction input is raised. Its IRAM ISR writes both inputs LOW without
waiting for Serial logging or the main loop. The loop also checks elapsed time
without blocking and prints the timeout reason. The timer never reloads itself,
and repeated commands cannot extend a running pulse. Timer initialization/control
errors disable requests and leave both inputs LOW. No delay(1000) is used.

The intended one-second deadline has ordinary interrupt latency; it is not a
certified hardware-independent cutoff if the MCU completely fails. Actual powered
pulse duration and rotation are intentionally left for your manual hardware test.
Serial STOP indicates removed drive, not measured zero shaft speed.

## Exact power-up and manual test procedure

1. With USB and motor adapter OFF, verify the common ground and output pair,
   remove any camera conflict, and complete SLEEP verification above. Keep the
   motor mechanically detached from the blinds and its shaft unobstructed.
2. Leave the motor adapter OFF. Connect USB to the ESP32, build/upload motor_test,
   and open Monitor using the commands below. Upload/reset must not start movement.
3. Press RESET if needed to see startup. Require READY, STOP reason=startup,
   and `STATE STOPPED ready=yes GPIO12=0 GPIO13=0`. Send h and confirm the same.
   If NOT_READY or an error appears, do not apply motor power or send a run command.
4. Without sending f/r, switch on the regulated external 5V supply. The motor
   should remain stopped. Common ground must already be connected. Never apply
   motor power during an outstanding manual pulse; this firmware cannot sense VM.
5. Send f followed by Enter. Expect START direction=FORWARD and approximately
   one second of drive, then STOP reason=one_second_hardware_timeout (or the
   foreground backup timeout). Verify it stops/coasts, and let the shaft settle.
6. Send r followed by Enter. Expect the opposite direction for the same duration,
   then automatic stop. If you want the labels swapped, power everything OFF
   before swapping the motor leads; no voice/blinds mapping is implemented.
7. On a later manual run, send s before the second expires to check interruption.
   Send x to confirm invalid input stops; h reports current state. Do not retry
   a stalled/nonmoving/hot driver automatically. Switch off motor power and
   inspect SLEEP, VM, wiring and the adapter/motor current ratings.
8. Shut down the motor adapter first, then USB. Leave motor power OFF while
   reflashing, rewiring, or switching to other project environments.

## Build, upload, monitor

```powershell
pio run -e motor_test
pio run -e motor_test --target upload --upload-port COM5
pio device monitor -e motor_test --port COM5 --baud 115200
```

Use the Voice Activated Blinds project directory. Change COM5 if necessary.
VS Code equivalent: PlatformIO > Project Tasks > motor_test > General > Build,
Upload, Monitor. Close Monitor before upload.

The optional tools/check_motor_stopped.py script only sends h, s, and x. It
never sends f/r, even with motor power off. Its log records software state and
GPIO readback only; it does not establish rotation, SLEEP voltage or timeout
performance with a powered motor. No automated movement tests are included.

Observed verification: motor_test built successfully (307283 flash bytes and
22164 static RAM bytes) and uploaded to the detected COM5 ESP32-S3. Reset/startup,
h, s and invalid x all left `STATE STOPPED ready=yes GPIO12=0 GPIO13=0`.
No f/r commands were transmitted. Results are saved in
model_analysis/motor_test/stopped_serial.log and stopped_results.json. This
verifies initialization, stopped readback and non-movement command handling,
not a powered motor run, physical SLEEP pull-up, or measured cutoff duration.
