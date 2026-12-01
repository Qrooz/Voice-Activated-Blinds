#include <Arduino.h>
#include <cmath>
#include <cstring>
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "kws_assets.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"

namespace {
constexpr size_t kArenaBytes = 96 * 1024;
constexpr size_t kGuardBytes = 32;
constexpr uint32_t kSoakRuns = 100;
constexpr uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t kExternal = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
const char *const kLabels[] = {"down", "go", "left", "no", "off", "on", "right",
                             "stop", "up", "yes", "silence", "unknown"};
tflite::MicroMutableOpResolver<6> resolver;
tflite::MicroInterpreter *interpreter = nullptr;
TfLiteTensor *input = nullptr;
TfLiteTensor *output = nullptr;
uint8_t *arenaBlock = nullptr;
int8_t baseline[12];
uint32_t runs = 0;
size_t baselineHeap = 0;
int64_t minUs = INT64_MAX, maxUs = 0, sumUs = 0;
bool ready = false;
bool resourcePass = false;

void memoryReport(const char *stage) {
  Serial.printf("MEM %s: internal_free=%u largest=%u minimum=%u; PSRAM_total=%u free=%u largest=%u bytes\n",
                stage, unsigned(heap_caps_get_free_size(kInternal)),
                unsigned(heap_caps_get_largest_free_block(kInternal)),
                unsigned(heap_caps_get_minimum_free_size(kInternal)),
                unsigned(ESP.getPsramSize()), unsigned(heap_caps_get_free_size(kExternal)),
                unsigned(heap_caps_get_largest_free_block(kExternal)));
}

bool psramTest() {
  const bool detected = psramFound();
  const size_t size = ESP.getPsramSize();
  Serial.printf("PSRAM detected=%s size=%u expected=8388608 bytes\n", detected ? "yes" : "no", unsigned(size));
  if (!detected || size == 0) {
    Serial.println("ERROR: PSRAM absent; model test may still run from internal RAM.");
    return false;
  }
  constexpr size_t bytes = 256 * 1024;
  volatile uint32_t *test = static_cast<uint32_t *>(heap_caps_malloc(bytes, kExternal));
  if (!test) {
    Serial.println("ERROR: explicit 256 KiB PSRAM allocation failed.");
    return false;
  }
  const bool external = esp_ptr_external_ram(const_cast<uint32_t *>(test));
  bool ok = external;
  // Larger than cache; two complementary address-dependent patterns exercise
  // actual PSRAM writes and reads, rather than just querying the size.
  for (uint32_t pass = 0; pass < 2 && ok; ++pass) {
    const uint32_t salt = pass ? 0x5A5AA5A5u : 0xA5A55A5Au;
    for (size_t i = 0; i < bytes / sizeof(uint32_t); ++i)
      test[i] = (uint32_t(i) * 2654435761u) ^ salt;
    for (size_t i = 0; i < bytes / sizeof(uint32_t); ++i) {
      const uint32_t expected = (uint32_t(i) * 2654435761u) ^ salt;
      if (test[i] != expected) {
        Serial.printf("ERROR: PSRAM mismatch pass=%u word=%u\n", unsigned(pass), unsigned(i));
        ok = false;
        break;
      }
    }
  }
  heap_caps_free(const_cast<uint32_t *>(test));
  Serial.printf("PSRAM test %s: 262144 bytes, two patterns, external_address=%s (not a full-memory test)\n",
                ok ? "PASS" : "FAIL", external ? "yes" : "no");
  if (size != 8 * 1024 * 1024) Serial.println("WARNING: detected PSRAM size differs from board N8R8 configuration.");
  return ok && size == 8 * 1024 * 1024;
}

void printTensor(const char *name, const TfLiteTensor *tensor) {
  Serial.printf("%s dims=[", name);
  for (int i = 0; i < tensor->dims->size; ++i) {
    if (i) Serial.print(',');
    Serial.print(tensor->dims->data[i]);
  }
  Serial.printf("] type=%s(%d) bytes=%u scale=%.10f zero_point=%ld\n",
                tensor->type == kTfLiteInt8 ? "int8" : "UNEXPECTED", int(tensor->type),
                unsigned(tensor->bytes), tensor->params.scale, long(tensor->params.zero_point));
}

bool guardsOK() {
  for (size_t i = 0; i < kGuardBytes; ++i)
    if (arenaBlock[i] != 0xA5 || arenaBlock[kGuardBytes + kArenaBytes + i] != 0xA5) return false;
  return true;
}

bool initializeModel() {
  const tflite::Model *model = tflite::GetModel(kKwsModel);
  Serial.printf("Model bytes=%u schema=%lu runtime_schema=%d; bundled Arduino TFLM/ESP-NN\n",
                unsigned(sizeof(kKwsModel)), (unsigned long)model->version(), TFLITE_SCHEMA_VERSION);
  if (model->version() != TFLITE_SCHEMA_VERSION) return false;
  if (resolver.AddConv2D() != kTfLiteOk || resolver.AddDepthwiseConv2D() != kTfLiteOk ||
      resolver.AddAveragePool2D() != kTfLiteOk || resolver.AddReshape() != kTfLiteOk ||
      resolver.AddFullyConnected() != kTfLiteOk || resolver.AddSoftmax() != kTfLiteOk) {
    Serial.println("ERROR: operator registration failed.");
    return false;
  }
  arenaBlock = static_cast<uint8_t *>(heap_caps_aligned_alloc(16, kArenaBytes + 2 * kGuardBytes, kInternal));
  if (!arenaBlock) {
    Serial.println("ERROR: 96 KiB internal tensor arena allocation failed; inspect largest internal block.");
    return false;
  }
  memset(arenaBlock, 0xA5, kArenaBytes + 2 * kGuardBytes);
  static tflite::MicroInterpreter instance(model, resolver, arenaBlock + kGuardBytes, kArenaBytes);
  interpreter = &instance;
  if (interpreter->AllocateTensors() != kTfLiteOk) {
    Serial.println("ERROR: AllocateTensors failed; see TFLM diagnostic above.");
    return false;
  }
  Serial.printf("Arena allocated=%u used=%u bytes; internal=%s aligned16=%s\n", unsigned(kArenaBytes),
                unsigned(interpreter->arena_used_bytes()), esp_ptr_internal(arenaBlock) ? "yes" : "no",
                uintptr_t(arenaBlock + kGuardBytes) % 16 == 0 ? "yes" : "no");
  if (interpreter->inputs_size() != 1 || interpreter->outputs_size() != 1) return false;
  input = interpreter->input(0);
  output = interpreter->output(0);
  if (!input || !output || !input->dims || !output->dims) return false;
  printTensor("INPUT", input);
  printTensor("OUTPUT", output);
  const bool contract = input->type == kTfLiteInt8 && output->type == kTfLiteInt8 &&
      input->dims->size == 4 && input->dims->data[0] == 1 && input->dims->data[1] == 49 &&
      input->dims->data[2] == 10 && input->dims->data[3] == 1 && input->bytes == sizeof(kKwsFixture) &&
      output->dims->size == 2 && output->dims->data[0] == 1 && output->dims->data[1] == 12 &&
      output->bytes == sizeof(baseline) && input->params.zero_point == 83 &&
      output->params.zero_point == -128 && fabsf(input->params.scale - 0.584702909f) < 1e-6f &&
      fabsf(output->params.scale - 1.0f / 256) < 1e-7f;
  if (!contract) Serial.println("ERROR: tensor contract differs from verified MLCommons model.");
  return contract;
}

bool invoke(bool verbose) {
  memcpy(input->data.int8, kKwsFixture, sizeof(kKwsFixture));
  const int64_t start = esp_timer_get_time();
  const TfLiteStatus status = interpreter->Invoke();
  const int64_t elapsed = esp_timer_get_time() - start;
  if (status != kTfLiteOk) {
    Serial.printf("ERROR: Invoke failed status=%d run=%lu\n", int(status), (unsigned long)(runs + 1));
    return false;
  }
  if (!guardsOK()) {
    Serial.println("ERROR: tensor arena guard overwritten.");
    return false;
  }
  if (runs == 0) memcpy(baseline, output->data.int8, sizeof(baseline));
  else if (memcmp(baseline, output->data.int8, sizeof(baseline)) != 0) {
    Serial.println("ERROR: repeated fixed-input output changed.");
    return false;
  }
  ++runs;
  if (elapsed < minUs) minUs = elapsed;
  if (elapsed > maxUs) maxUs = elapsed;
  sumUs += elapsed;
  if (verbose) {
    int winner = 0;
    float sum = 0;
    Serial.printf("\nINFERENCE %lu: invoke=%.3f ms\n", (unsigned long)runs, elapsed / 1000.0);
    for (int i = 0; i < 12; ++i) {
      const int value = output->data.int8[i];
      const float score = (value - output->params.zero_point) * output->params.scale;
      sum += score;
      if (value > output->data.int8[winner]) winner = i;
      Serial.printf("  %2d %-8s raw=%4d score=%.6f\n", i, kLabels[i], value, score);
    }
    Serial.printf("Predicted=%s score=%.6f score_sum=%.6f (quantized softmax)\n", kLabels[winner],
                  (output->data.int8[winner] - output->params.zero_point) * output->params.scale, sum);
    Serial.printf("Timing over %lu runs: min=%.3f mean=%.3f max=%.3f ms\n", (unsigned long)runs,
                  minUs / 1000.0, sumUs / (1000.0 * runs), maxUs / 1000.0);
    memoryReport("after inference");
  }
  return true;
}
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\nMilestone 1: standalone MLCommons DS-CNN; microphone test preserved in examples/microphone_test.");
  Serial.println("No microphone preprocessing, live recognition, networking or motor control.");
  memoryReport("startup");
  resourcePass = psramTest();
  memoryReport("after PSRAM test/free");
  if (!initializeModel()) {
    Serial.println("MODEL INIT FAIL");
    return;
  }
  Serial.println("MODEL INIT PASS; official MLCommons prequantized 490-byte feature fixture.");
  Serial.println("Upstream fixture has no supplied golden scores/semantic label. First result is a repeatability baseline, not an accuracy assertion.");
  if (!invoke(true)) return;
  baselineHeap = heap_caps_get_free_size(kInternal);
  ready = true;
}

void loop() {
  if (!ready) {
    Serial.println("HALTED: resolve initialization/inference error, then reset.");
    delay(3000);
    return;
  }
  delay(runs < kSoakRuns ? 100 : 1000);
  const bool verbose = runs >= kSoakRuns || (runs + 1) % 10 == 0;
  if (!invoke(verbose)) { ready = false; return; }
  if (verbose) {
    const bool integrity = heap_caps_check_integrity_all(true);
    const size_t freeHeap = heap_caps_get_free_size(kInternal);
    Serial.printf("CHECK heap_integrity=%s arena_guards=%s repeat_outputs=PASS internal_heap_delta=%ld bytes\n",
                  integrity ? "PASS" : "FAIL", guardsOK() ? "PASS" : "FAIL",
                  long(freeHeap) - long(baselineHeap));
    if (!integrity) { ready = false; return; }
    if (runs == kSoakRuns) {
      Serial.printf("SOAK PASS: %lu successful identical inferences, guards and heap integrity intact.\n", (unsigned long)runs);
      Serial.printf("RESOURCE CHECK: %s. Continuing fixed-fixture inference once per second.\n", resourcePass ? "PASS" : "FAIL (see PSRAM diagnostics)");
    }
  }
}
