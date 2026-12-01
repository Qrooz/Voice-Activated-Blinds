#include <Arduino.h>
#include <cmath>
#include <cstring>
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "kws_assets.h"
#include "mfcc_frontend.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"
#ifdef KWS_COMMAND_EVENTS
#include "command_ui.h"
#endif
#ifdef KWS_VOICE_MOTOR
#include "voice_motor.h"
#define KWS_PRINTF voiceMotorPrintf
#else
#define KWS_PRINTF Serial.printf
#endif

namespace {
constexpr size_t kSamples = 16000;
constexpr size_t kHop = 3200; // 200 ms, 80% overlap. Count audio samples, not loop delays.
constexpr size_t kBlock = 256;
constexpr size_t kArenaBytes = 96 * 1024;
constexpr uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t kExternal = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
const char *const kLabels[] = {"down", "go", "left", "no", "off", "on", "right",
                             "stop", "up", "yes", "silence", "unknown"};

// Queue ownership: free -> capture -> pending -> inference -> free. Only capture
// accesses ring; inference holds an immutable snapshot until returning it.
struct Window {
  int16_t pcm[kSamples];
  uint64_t endSample;
  int64_t capturedUs;
  uint32_t epoch;
};
struct Diagnostics {
  uint64_t samples = 0;
  uint32_t overruns = 0;
  uint32_t readErrors = 0;
  uint32_t malformed = 0;
  uint32_t discardedReads = 0;
  uint32_t droppedWindows = 0;
  uint32_t published = 0;
  uint32_t epoch = 0;
  esp_err_t lastError = ESP_OK;
};
DRAM_ATTR portMUX_TYPE diagMux = portMUX_INITIALIZER_UNLOCKED;
DRAM_ATTR Diagnostics diagnostics;
i2s_chan_handle_t rx = nullptr;
TaskHandle_t captureHandle = nullptr;
QueueHandle_t freeWindows = nullptr, pendingWindow = nullptr;
Window *pool = nullptr;
int16_t *ring = nullptr;
int32_t raw[kBlock * 2];
MfccFrontend frontend;
float features[490];
int8_t quantized[490];
tflite::MicroMutableOpResolver<6> resolver;
tflite::MicroInterpreter *interpreter = nullptr;
TfLiteTensor *input = nullptr, *output = nullptr;
uint8_t *arena = nullptr;
bool ready = false;
#ifdef KWS_COMMAND_EVENTS
bool verbose = false; // Compact confirmed events by default in this environment.
#else
bool verbose = true;
#endif
uint32_t predictions = 0;
int64_t lastDiagnosticsUs = 0;
uint64_t lastDiagnosticsSamples = 0;

Diagnostics snapshotDiagnostics() {
  portENTER_CRITICAL(&diagMux);
  const Diagnostics result = diagnostics;
  portEXIT_CRITICAL(&diagMux);
  return result;
}

bool IRAM_ATTR onOverflow(i2s_chan_handle_t, i2s_event_data_t *, void *) {
  portENTER_CRITICAL_ISR(&diagMux);
  ++diagnostics.overruns;
  portEXIT_CRITICAL_ISR(&diagMux);
#ifdef KWS_VOICE_MOTOR
  voiceMotorCaptureFaultISR();
#endif
  return false;
}

void droppedWindow() {
  portENTER_CRITICAL(&diagMux);
  ++diagnostics.droppedWindows;
  portEXIT_CRITICAL(&diagMux);
}

bool check(esp_err_t error, const char *operation) {
  if (error == ESP_OK) return true;
  KWS_PRINTF("ERROR %s: %s (0x%x)\n", operation, esp_err_to_name(error), unsigned(error));
  return false;
}

bool arenaGuardsOK() {
  for (size_t i = 0; i < 32; ++i)
    if (arena[i] != 0xA5 || arena[32 + kArenaBytes + i] != 0xA5) return false;
  return true;
}

bool initializeModel() {
  const auto *model = tflite::GetModel(kKwsModel);
  if (model->version() != TFLITE_SCHEMA_VERSION || !frontend.begin()) return false;
  if (resolver.AddConv2D() != kTfLiteOk || resolver.AddDepthwiseConv2D() != kTfLiteOk ||
      resolver.AddAveragePool2D() != kTfLiteOk || resolver.AddReshape() != kTfLiteOk ||
      resolver.AddFullyConnected() != kTfLiteOk || resolver.AddSoftmax() != kTfLiteOk) return false;
  arena = static_cast<uint8_t *>(heap_caps_aligned_alloc(16, kArenaBytes + 64, kInternal));
  if (!arena) { Serial.println("ERROR: internal tensor arena allocation failed."); return false; }
  memset(arena, 0xA5, kArenaBytes + 64);
  static tflite::MicroInterpreter instance(model, resolver, arena + 32, kArenaBytes);
  interpreter = &instance;
  if (interpreter->AllocateTensors() != kTfLiteOk || interpreter->inputs_size() != 1 || interpreter->outputs_size() != 1) return false;
  input = interpreter->input(0); output = interpreter->output(0);
  if (!input || !output || !input->dims || !output->dims ||
      input->type != kTfLiteInt8 || output->type != kTfLiteInt8 ||
      input->dims->size != 4 || input->dims->data[0] != 1 || input->dims->data[1] != 49 ||
      input->dims->data[2] != 10 || input->dims->data[3] != 1 || input->bytes != 490 ||
      output->dims->size != 2 || output->dims->data[0] != 1 || output->dims->data[1] != 12 || output->bytes != 12 ||
      fabsf(input->params.scale - 0.584702909f) > 1e-6f || input->params.zero_point != 83 ||
      output->params.scale != 1.0f / 256 || output->params.zero_point != -128) return false;
  KWS_PRINTF("MODEL PASS input=int8[1,49,10,1] scale=%.10f zp=%d; arena=%u used=%u bytes\n",
    input->params.scale, int(input->params.zero_point), unsigned(kArenaBytes), unsigned(interpreter->arena_used_bytes()));
  return true;
}

bool initializeMicrophone() {
  // Preserve the proven microphone settings, rather than reading native 16-bit
  // slots: INMP441 is 24-bit two's complement in 32-bit Philips I2S slots.
  i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  channel.dma_desc_num = 8;
  channel.dma_frame_num = kBlock;
  if (!check(i2s_new_channel(&channel, nullptr, &rx), "allocate I2S RX")) return false;
  i2s_std_config_t config = {};
  config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kSamples);
  config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
  config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  config.gpio_cfg.bclk = GPIO_NUM_18;
  config.gpio_cfg.ws = GPIO_NUM_17;
  config.gpio_cfg.dout = I2S_GPIO_UNUSED;
  config.gpio_cfg.din = GPIO_NUM_16;
  if (!check(i2s_channel_init_std_mode(rx, &config), "configure I2S")) return false;
  i2s_event_callbacks_t callbacks = {};
  callbacks.on_recv_q_ovf = onOverflow;
  if (!check(i2s_channel_register_event_callback(rx, &callbacks, nullptr), "register I2S overflow callback")) return false;
  // Enable in the capture task, immediately before its first read.
  return true;
}

void publishWindow(size_t writeIndex, uint64_t endSample, uint32_t epoch) {
  Window *window = nullptr;
  if (xQueueReceive(freeWindows, &window, 0) != pdTRUE) {
    // Recover an unconsumed snapshot, never the buffer owned by inference.
    if (xQueueReceive(pendingWindow, &window, 0) != pdTRUE) { droppedWindow(); return; }
    droppedWindow();
  }
  // writeIndex points at the oldest sample once the ring is full.
  const size_t tail = kSamples - writeIndex;
  memcpy(window->pcm, ring + writeIndex, tail * sizeof(int16_t));
  memcpy(window->pcm + tail, ring, writeIndex * sizeof(int16_t));
  window->endSample = endSample;
  window->capturedUs = esp_timer_get_time();
  window->epoch = epoch;
  if (xQueueSend(pendingWindow, &window, 0) != pdTRUE) {
    Window *stale = nullptr;
    if (xQueueReceive(pendingWindow, &stale, 0) == pdTRUE) {
      droppedWindow();
      xQueueSend(freeWindows, &stale, 0);
    }
    if (xQueueSend(pendingWindow, &window, 0) != pdTRUE) {
      droppedWindow();
      xQueueSend(freeWindows, &window, 0);
      return;
    }
  }
  portENTER_CRITICAL(&diagMux);
  ++diagnostics.published;
  portEXIT_CRITICAL(&diagMux);
}

void captureTask(void *) {
  const esp_err_t enabled = i2s_channel_enable(rx);
  if (enabled != ESP_OK) {
    portENTER_CRITICAL(&diagMux);
    diagnostics.lastError = enabled; ++diagnostics.readErrors;
    portEXIT_CRITICAL(&diagMux);
    // Retain the task control block so diagnostic stack queries stay valid.
    // The loop task reports lastError; only reset retries initialization.
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
  }
  uint64_t received = 0, contiguous = 0, nextWindow = kSamples;
  size_t writeIndex = 0;
  uint32_t seenOverruns = 0, epoch = 0;
  for (;;) {
    size_t bytes = 0;
    const esp_err_t error = i2s_channel_read(rx, raw, sizeof(raw), &bytes, 1000);
    const uint32_t overrunCount = snapshotDiagnostics().overruns;
    const bool malformed = bytes % (2 * sizeof(int32_t)) != 0;
    if (error != ESP_OK || malformed || overrunCount != seenOverruns) {
      portENTER_CRITICAL(&diagMux);
      if (error != ESP_OK) { ++diagnostics.readErrors; diagnostics.lastError = error; }
      if (malformed) ++diagnostics.malformed;
      ++diagnostics.discardedReads;
      diagnostics.epoch = ++epoch;
      portEXIT_CRITICAL(&diagMux);
      // A gap invalidates the rolling window. Drain queued buffers, then wait
      // for one complete second of newly received contiguous audio.
      size_t discarded = 0;
      for (unsigned i = 0; i < 16; ++i) {
        size_t drained = 0;
        i2s_channel_read(rx, raw, sizeof(raw), &drained, 0);
        if (!drained) break;
        ++discarded;
      }
      portENTER_CRITICAL(&diagMux);
      diagnostics.discardedReads += discarded;
      portEXIT_CRITICAL(&diagMux);
      seenOverruns = snapshotDiagnostics().overruns;
      contiguous = 0; nextWindow = kSamples; writeIndex = 0;
      if (error != ESP_OK) vTaskDelay(pdMS_TO_TICKS(10)); // Avoid spinning on a persistent driver error.
      continue;
    }
    const size_t frames = bytes / (2 * sizeof(int32_t));
    for (size_t i = 0; i < frames; ++i) {
      // L/R grounded -> LEFT slot. Arithmetic >>16 removes 8 padding bits and
      // 8 low sample bits, yielding signed PCM16 with no added gain/DC removal.
      ring[writeIndex] = int16_t(raw[2 * i] >> 16);
      if (++writeIndex == kSamples) writeIndex = 0;
      ++received; ++contiguous;
      if (contiguous == nextWindow) {
        publishWindow(writeIndex, received, epoch);
        nextWindow += kHop;
      }
    }
    portENTER_CRITICAL(&diagMux);
    diagnostics.samples = received;
    portEXIT_CRITICAL(&diagMux);
  }
}

void commands() {
#ifdef KWS_VOICE_MOTOR
  static uint32_t lastErrors=0, lastMalformed=0, lastDropped=0;
  const auto d=snapshotDiagnostics();
  voiceMotorPoll(ready && d.samples>=kSamples && d.lastError==ESP_OK);
  if(d.readErrors!=lastErrors || d.malformed!=lastMalformed || d.droppedWindows!=lastDropped) {
    voiceMotorFault("audio_error_or_dropped_window");
    lastErrors=d.readErrors; lastMalformed=d.malformed; lastDropped=d.droppedWindows;
  }
#endif
#ifdef KWS_COMMAND_EVENTS
  commandUiPoll(verbose);
#else
  while (Serial.available()) {
    const char command = char(Serial.read());
    if (command == 'c' || command == 'v') {
      verbose = command == 'v';
      KWS_PRINTF("MODE %s; predictions remain unfiltered\n", verbose ? "verbose" : "compact");
    } else if (command == '?' || command == 'h') {
      Serial.println("Commands: v=all 12 scores + audio diagnostics, c=top class + timing, ?=help. No thresholds/cooldowns.");
    }
  }
#endif
}

bool diagnosticReport(bool force = false) {
  const int64_t now = esp_timer_get_time();
#ifdef KWS_COMMAND_EVENTS
  if (!force && now - lastDiagnosticsUs < 10000000) return true;
#else
  if (!force && now - lastDiagnosticsUs < 5000000) return true;
#endif
  const auto d = snapshotDiagnostics();
  const double rate = lastDiagnosticsUs ? (d.samples - lastDiagnosticsSamples) * 1e6 / (now - lastDiagnosticsUs) : 0;
  const bool guards = arenaGuardsOK(), integrity = heap_caps_check_integrity_all(true);
  KWS_PRINTF("DIAG samples=%llu capture_rate=%.1f/s published=%lu predictions=%lu rx_overruns=%lu read_errors=%lu malformed=%lu discarded_reads=%lu dropped_windows=%lu epoch=%lu last_error=%s\n",
    (unsigned long long)d.samples, rate, (unsigned long)d.published, (unsigned long)predictions,
    (unsigned long)d.overruns, (unsigned long)d.readErrors, (unsigned long)d.malformed,
    (unsigned long)d.discardedReads, (unsigned long)d.droppedWindows, (unsigned long)d.epoch, esp_err_to_name(d.lastError));
  KWS_PRINTF("MEM internal_free=%u largest=%u minimum=%u psram_size=%u psram_free=%u capture_stack_free=%u loop_stack_free=%u arena_guards=%s heap_integrity=%s\n",
    unsigned(heap_caps_get_free_size(kInternal)), unsigned(heap_caps_get_largest_free_block(kInternal)),
    unsigned(heap_caps_get_minimum_free_size(kInternal)), unsigned(ESP.getPsramSize()),
    unsigned(heap_caps_get_free_size(kExternal)), captureHandle ? unsigned(uxTaskGetStackHighWaterMark(captureHandle)) : 0,
    unsigned(uxTaskGetStackHighWaterMark(nullptr)), guards ? "PASS" : "FAIL", integrity ? "PASS" : "FAIL");
  lastDiagnosticsUs = now; lastDiagnosticsSamples = d.samples;
#ifdef KWS_COMMAND_EVENTS
  commandUiSummary();
#endif
  return guards && integrity;
}
}

void setup() {
#ifdef KWS_VOICE_MOTOR
  const bool pinsOK=voiceMotorEarlyInit(); // FIRST: preload LOW before Serial/model/task startup.
#endif
  Serial.begin(115200); delay(1500);
#ifdef KWS_VOICE_MOTOR
  if(!pinsOK || !voiceMotorBegin()) { Serial.println("ERROR motor initialization; reset required"); return; }
#endif
#ifdef KWS_COMMAND_EVENTS
#ifdef KWS_VOICE_MOTOR
  Serial.println("\nVOICE MOTOR: confirmed KWS events; DISARMED at boot. No network.");
#else
  Serial.println("\nCOMMAND KWS: confirmed events, compact by default. No motor or network.");
#endif
  if (!commandUiBegin()) { Serial.println("ERROR: command policy self-test failed"); return; }
#else
  Serial.println("\nMilestone 3: LIVE KWS DIAGNOSTICS. No motor, network or prediction filtering.");
#endif
  Serial.println("16 kHz, LEFT microphone; BCLK=18 WS=17 DIN=16 L/R=GND; 24-bit I2S -> signed PCM16.");
#ifdef KWS_COMMAND_EVENTS
  Serial.println("1-second window, 200 ms hop. Send c/v/help with newline; compact prints confirmed events only.");
#else
  Serial.println("1-second window, 200 ms hop. v=verbose (default), c=compact, ?=help.");
#endif
  Serial.println("MFCC unchanged: positive-max normalization, guarded max<=0, legacy truncation/wrap quantization.");
  if (!initializeModel()) { Serial.println("ERROR: MODEL INITIALIZATION FAILED"); return; }
  ring = static_cast<int16_t *>(heap_caps_malloc(kSamples * sizeof(int16_t), kInternal));
  pool = static_cast<Window *>(heap_caps_malloc(2 * sizeof(Window), kInternal));
  freeWindows = xQueueCreate(2, sizeof(Window *));
  pendingWindow = xQueueCreate(1, sizeof(Window *));
  if (!ring || !pool || !freeWindows || !pendingWindow) { Serial.println("ERROR: audio buffer/queue allocation failed"); return; }
  for (int i = 0; i < 2; ++i) { Window *window = &pool[i]; xQueueSend(freeWindows, &window, 0); }
  if (!initializeMicrophone()) return;
  // Arduino loop/inference runs on core 1; priority-5 capture runs on core 0.
  if (xTaskCreatePinnedToCore(captureTask, "mic_capture", 6144, nullptr, 5, &captureHandle, 0) != pdPASS) {
    Serial.println("ERROR: capture task creation failed"); return;
  }
  ready = true;
  KWS_PRINTF("READY capture_core=0 inference_core=%d ring=%u snapshots=%u bytes. Waiting for 16000 samples.\n",
    xPortGetCoreID(), unsigned(kSamples * sizeof(int16_t)), unsigned(2 * sizeof(Window)));
#ifdef KWS_VOICE_MOTOR
  if (!diagnosticReport(true)) {
    ready = false;
    voiceMotorFault("startup_memory_integrity_error");
  }
#else
  diagnosticReport(true);
#endif
}

void loop() {
  commands();
  if (!ready) { Serial.println("HALTED: fix reported initialization/inference/memory error and reset."); delay(3000); return; }
  Window *window = nullptr;
  if (xQueueReceive(pendingWindow, &window, pdMS_TO_TICKS(20)) == pdTRUE) {
    const auto d = snapshotDiagnostics();
    if (window->epoch != d.epoch) {
      droppedWindow(); // Old snapshot from before a detected audio gap.
      xQueueSend(freeWindows, &window, 0);
    } else {
      MfccStats stats;
      const int64_t started = esp_timer_get_time();
      const bool processed = frontend.process(window->pcm, kSamples, input->params.scale, input->params.zero_point,
                                               features, quantized, stats);
      const int64_t preprocessed = esp_timer_get_time();
#ifdef KWS_VOICE_MOTOR
      commands(); // Bound manual STOP polling across frontend/inference; hardware cutoff is independent.
#endif
      TfLiteStatus status = kTfLiteError;
      int64_t invokeUs = 0;
      if (processed) {
        memcpy(input->data.int8, quantized, sizeof(quantized));
        const int64_t invokeStart = esp_timer_get_time();
        status = interpreter->Invoke();
        invokeUs = esp_timer_get_time() - invokeStart;
      }
#ifdef KWS_VOICE_MOTOR
      commands();
#endif
      if (!processed || status != kTfLiteOk) {
#ifdef KWS_VOICE_MOTOR
        voiceMotorFault("frontend_or_inference_error");
#endif
        KWS_PRINTF("ERROR: preprocessing=%s Invoke status=%d\n", processed ? "PASS" : "FAIL", int(status));
        ready = false;
      } else {
        ++predictions;
        int best = 0;
        for (int i = 1; i < 12; ++i) if (output->data.int8[i] > output->data.int8[best]) best = i;
        const double score = (output->data.int8[best] - output->params.zero_point) * output->params.scale;
#ifdef KWS_COMMAND_EVENTS
        commandUiPrediction(output->data.int8, output->params.scale, output->params.zero_point,
          window->endSample, window->epoch, window->capturedUs,
          (preprocessed-started)/1000.0, invokeUs/1000.0);
        if (verbose)
#endif
        KWS_PRINTF("KWS n=%lu end_sample=%llu epoch=%lu top=%s score=%.6f prep_ms=%.3f invoke_ms=%.3f total_ms=%.3f age_ms=%.3f rms=%.2f max=%d guarded=%d wraps=%u\n",
          (unsigned long)predictions, (unsigned long long)window->endSample, (unsigned long)window->epoch,
          kLabels[best], score, (preprocessed - started) / 1000.0, invokeUs / 1000.0,
          (preprocessed - started + invokeUs) / 1000.0, (esp_timer_get_time() - window->capturedUs) / 1000.0,
          stats.pcmRms, stats.maximum, int(stats.guarded), unsigned(stats.wrapped));
        if (verbose) {
          Serial.print("SCORES");
          for (int i = 0; i < 12; ++i) KWS_PRINTF(" %s=%.6f[%d]", kLabels[i],
            (output->data.int8[i] - output->params.zero_point) * output->params.scale, int(output->data.int8[i]));
          Serial.println();
          int minimum = 32767, peak = 0; size_t clipped = 0; int64_t sum = 0;
          for (int16_t pcm : window->pcm) {
            if (pcm < minimum) minimum = pcm;
            const int magnitude = pcm < 0 ? -int(pcm) : int(pcm);
            if (magnitude > peak) peak = magnitude;
            if (magnitude >= 32760) ++clipped;
            sum += pcm;
          }
          KWS_PRINTF("AUDIO min=%d max=%d peak=%d mean=%.3f rms=%.3f near_clip=%u affine_out_of_range=%u wraps=%u%s\n",
            minimum, stats.maximum, peak, sum / double(kSamples), stats.pcmRms, unsigned(clipped),
            unsigned(stats.outOfRange), unsigned(stats.wrapped), peak == 0 ? " ALL_ZERO_CHECK_WIRING" : "");
        }
      }
      xQueueSend(freeWindows, &window, 0);
    }
  }
  if (!diagnosticReport()) {
#ifdef KWS_VOICE_MOTOR
    voiceMotorFault("memory_integrity_error");
#endif
    Serial.println("ERROR: memory integrity/arena guard failure"); ready = false;
  }
}
