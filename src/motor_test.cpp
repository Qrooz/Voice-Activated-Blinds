#include <Arduino.h>
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"

namespace {
constexpr gpio_num_t kIn1 = GPIO_NUM_12;
constexpr gpio_num_t kIn2 = GPIO_NUM_13;
constexpr uint64_t kRunTicks = 1000000; // 1 MHz timer: one second, never extended.
enum class State { Stopped, Forward, Reverse };
DRAM_ATTR portMUX_TYPE motorMux = portMUX_INITIALIZER_UNLOCKED;
DRAM_ATTR State state = State::Stopped;
DRAM_ATTR bool armed = false, timeoutPending = false;
gptimer_handle_t timer = nullptr;
bool ready = false;
int64_t softwareDeadlineUs = 0;
char pending = 0;
bool invalidLine = false;

// Only register writes here: IRAM-safe even if the foreground is printing.
bool IRAM_ATTR timeoutISR(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *) {
  portENTER_CRITICAL_ISR(&motorMux);
  gpio_ll_set_level(&GPIO, kIn1, 0);
  gpio_ll_set_level(&GPIO, kIn2, 0);
  if (armed) timeoutPending = true;
  armed = false;
  state = State::Stopped;
  portEXIT_CRITICAL_ISR(&motorMux);
  return false;
}

State currentState() {
  portENTER_CRITICAL(&motorMux);
  const State result = state;
  portEXIT_CRITICAL(&motorMux);
  return result;
}

const char *name(State value) {
  return value == State::Forward ? "FORWARD" : value == State::Reverse ? "REVERSE" : "STOPPED";
}

bool check(esp_err_t result, const char *operation) {
  if (result == ESP_OK) return true;
  ready = false;
  Serial.printf("ERROR %s: %s; movement disabled, no retry.\n", operation, esp_err_to_name(result));
  return false;
}

void stopMotor(const char *reason) {
  // Set both LOW before logging or making any timer-driver calls.
  portENTER_CRITICAL(&motorMux);
  gpio_ll_set_level(&GPIO, kIn1, 0);
  gpio_ll_set_level(&GPIO, kIn2, 0);
  state = State::Stopped;
  armed = false;
  timeoutPending = false;
  portEXIT_CRITICAL(&motorMux);
  if (timer) check(gptimer_set_alarm_action(timer, nullptr), "disarm motor timer");
  Serial.printf("STOP reason=%s IN1=LOW IN2=LOW (coast)\n", reason);
}

bool initializeTimer() {
  gptimer_config_t config = {};
  config.clk_src = GPTIMER_CLK_SRC_DEFAULT;
  config.direction = GPTIMER_COUNT_UP;
  config.resolution_hz = 1000000;
  gptimer_event_callbacks_t callbacks = {};
  callbacks.on_alarm = timeoutISR;
  if (!check(gptimer_new_timer(&config, &timer), "create timer") ||
      !check(gptimer_register_event_callbacks(timer, &callbacks, nullptr), "register cutoff ISR") ||
      !check(gptimer_enable(timer), "enable timer") ||
      !check(gptimer_start(timer), "start timer clock")) return false;
  // The clock may run forever; no alarm or motor output is activated at startup.
  return true;
}

void startMotor(State direction) {
  if (!ready) { stopMotor("initialization_error"); return; }
  if (currentState() != State::Stopped) {
    stopMotor("new_run_rejected_while_running");
    Serial.println("Wait for the motor to coast to rest, then send a fresh command. No automatic reversal/restart.");
    return;
  }
  uint64_t ticks = 0;
  if (!check(gptimer_get_raw_count(timer, &ticks), "read timer")) { stopMotor("timer_error"); return; }
  gptimer_alarm_config_t alarm = {};
  alarm.alarm_count = ticks + kRunTicks;
  alarm.flags.auto_reload_on_alarm = false;
  portENTER_CRITICAL(&motorMux);
  armed = true; timeoutPending = false;
  portEXIT_CRITICAL(&motorMux);
  // Arm the cutoff BEFORE raising either input. Delay here shortens a pulse,
  // rather than allowing more than its one-second budget.
  if (!check(gptimer_set_alarm_action(timer, &alarm), "arm cutoff")) { stopMotor("timer_error"); return; }
  uint64_t checkedTicks = 0;
  portENTER_CRITICAL(&motorMux);
  const esp_err_t countResult = gptimer_get_raw_count(timer, &checkedTicks);
  const bool canStart = armed && countResult == ESP_OK && checkedTicks < alarm.alarm_count;
  if (canStart) {
    gpio_ll_set_level(&GPIO, kIn1, 0);
    gpio_ll_set_level(&GPIO, kIn2, 0);
    gpio_ll_set_level(&GPIO, direction == State::Forward ? kIn1 : kIn2, 1);
    state = direction;
  }
  portEXIT_CRITICAL(&motorMux);
  if (!canStart) {
    check(countResult, "verify cutoff counter");
    stopMotor("cutoff_already_elapsed_or_timer_error");
    return;
  }
  softwareDeadlineUs = esp_timer_get_time() + 1000000; // Secondary foreground check.
  Serial.printf("START direction=%s limit_ms=1000 IN1=%s IN2=%s\n", name(direction),
    direction == State::Forward ? "HIGH" : "LOW", direction == State::Reverse ? "HIGH" : "LOW");
  // Do not execute a batch of queued movement commands after this pulse.
  while (Serial.available()) Serial.read();
}

void help() {
  Serial.println("Commands: f + Enter = forward 1s; r + Enter = reverse 1s; s = stop now; h + Enter = help/state.");
  Serial.printf("STATE %s ready=%s GPIO12=%d GPIO13=%d\n", name(currentState()), ready ? "yes" : "no",
    gpio_get_level(kIn1), gpio_get_level(kIn2));
  Serial.println("No auto-start/retry. SLEEP/FAULT and motor rotation are not sensed. Verify SLEEP before powering the motor.");
}
}

void setup() {
  // First actions: preload LOW latches, then enable outputs with weak pulldowns.
  gpio_set_level(kIn1, 0);
  gpio_set_level(kIn2, 0);
  gpio_config_t pins = {};
  pins.pin_bit_mask = (1ULL << kIn1) | (1ULL << kIn2);
  pins.mode = GPIO_MODE_INPUT_OUTPUT; // Input enabled only for h/status readback.
  pins.pull_down_en = GPIO_PULLDOWN_ENABLE;
  pins.intr_type = GPIO_INTR_DISABLE;
  const esp_err_t pinResult = gpio_config(&pins);
  Serial.begin(115200);
  if (!check(pinResult, "configure motor GPIOs")) { help(); return; }
  ready = initializeTimer();
  stopMotor("startup");
  // Nothing is read as a command until startup is complete.
  while (Serial.available()) Serial.read();
  Serial.println("\nStandalone motor_test. Keep external motor power OFF until READY and SLEEP verification.");
  Serial.printf("%s: motor stopped; only a fresh manual f/r line can request movement.\n", ready ? "READY" : "NOT_READY");
  help();
}

void loop() {
  portENTER_CRITICAL(&motorMux);
  const bool timedOut = timeoutPending;
  timeoutPending = false;
  portEXIT_CRITICAL(&motorMux);
  if (timedOut) stopMotor("one_second_hardware_timeout");
  if (currentState() != State::Stopped && esp_timer_get_time() >= softwareDeadlineUs)
    stopMotor("one_second_foreground_timeout");
  // Bounded nonblocking input parsing. Only a complete single-letter f/r line
  // can move. Invalid/overlong input stops immediately; 's' stops before Enter.
  for (unsigned i = 0; i < 32 && Serial.available(); ++i) {
    const char c = char(Serial.read());
    if (c == 's') {
      stopMotor("manual_s");
      if (pending && pending != 's') invalidLine = true;
      pending = 's';
    } else if (c == '\r' || c == '\n') {
      const char command = pending;
      const bool invalid = invalidLine;
      pending = 0; invalidLine = false;
      if (invalid) stopMotor("invalid_command");
      else if (command == 'f') startMotor(State::Forward);
      else if (command == 'r') startMotor(State::Reverse);
      else if (command == 'h') help();
    } else if (!pending && !invalidLine && (c == 'f' || c == 'r' || c == 'h')) pending = c;
    else {
      if (!invalidLine) stopMotor("invalid_serial_input");
      invalidLine = true;
    }
  }
  delay(1); // Yield; no delay(1000). Hardware cutoff remains independent of this loop.
}
