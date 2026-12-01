#include <Arduino.h>
#include <cmath>
#include <cstring>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "kws_assets.h"
#include "mfcc_frontend.h"
#include "mfcc_fixtures.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"

namespace {
constexpr size_t kArenaBytes = 96*1024;
constexpr uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t kExternal = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
// Predeclared acceptance criteria; never replace a numerical failure with a
// matching argmax. 0.005 float units is <0.009 input quantization steps.
constexpr float kMaxAbsLimit = 0.005f;
constexpr float kRmseLimit = 0.001f;
constexpr int kQuantMaxLimit = 1;
constexpr int kQuantCountLimit = 10; // At most 10/490 changed elements.
constexpr float kScoreLimit = 2.0f/256;
MfccFrontend frontend;
float features[490];
int8_t quantized[490];
uint8_t *arena;
tflite::MicroMutableOpResolver<6> resolver;
tflite::MicroInterpreter *interpreter;
TfLiteTensor *input;
TfLiteTensor *output;
const char *const labels[] = {"down","go","left","no","off","on","right","stop","up","yes","silence","unknown"};

void memory(const char *stage) {
  Serial.printf("MEM %s internal=%u largest=%u min=%u psram_size=%u psram_free=%u stack_free=%u bytes\n",
    stage,unsigned(heap_caps_get_free_size(kInternal)),unsigned(heap_caps_get_largest_free_block(kInternal)),
    unsigned(heap_caps_get_minimum_free_size(kInternal)),unsigned(ESP.getPsramSize()),
    unsigned(heap_caps_get_free_size(kExternal)),unsigned(uxTaskGetStackHighWaterMark(nullptr)));
}

bool initializeValidation() {
  const auto *model = tflite::GetModel(kKwsModel);
  if (model->version() != TFLITE_SCHEMA_VERSION || !frontend.begin()) return false;
  if (resolver.AddConv2D() != kTfLiteOk || resolver.AddDepthwiseConv2D() != kTfLiteOk ||
      resolver.AddAveragePool2D() != kTfLiteOk || resolver.AddReshape() != kTfLiteOk ||
      resolver.AddFullyConnected() != kTfLiteOk || resolver.AddSoftmax() != kTfLiteOk) return false;
  arena = static_cast<uint8_t *>(heap_caps_aligned_alloc(16,kArenaBytes+64,kInternal));
  if (!arena) return false;
  memset(arena,0xA5,kArenaBytes+64);
  static tflite::MicroInterpreter instance(model,resolver,arena+32,kArenaBytes);
  interpreter = &instance;
  if (interpreter->AllocateTensors() != kTfLiteOk || interpreter->inputs_size()!=1 || interpreter->outputs_size()!=1) return false;
  input=interpreter->input(0); output=interpreter->output(0);
  if (!input || !output || input->type!=kTfLiteInt8 || output->type!=kTfLiteInt8 ||
      input->dims->size!=4 || input->dims->data[0]!=1 || input->dims->data[1]!=49 ||
      input->dims->data[2]!=10 || input->dims->data[3]!=1 || input->bytes!=490 ||
      output->dims->size!=2 || output->dims->data[0]!=1 || output->dims->data[1]!=12 || output->bytes!=12 ||
      fabsf(input->params.scale-0.584702909f)>1e-6f || input->params.zero_point!=83 ||
      output->params.scale!=1.0f/256 || output->params.zero_point!=-128) return false;
  Serial.printf("MODEL input=int8[1,49,10,1] NHWC scale=%.10f zp=%d; output=int8[1,12] scale=%.10f zp=%d\n",
    input->params.scale,int(input->params.zero_point),output->params.scale,int(output->params.zero_point));
  Serial.printf("ARENA allocated=%u used=%u frontend_workspace=%u features=%u quantized=%u bytes\n",
    unsigned(kArenaBytes),unsigned(interpreter->arena_used_bytes()),unsigned(sizeof(frontend)),
    unsigned(sizeof(features)),unsigned(sizeof(quantized)));
  return true;
}

bool invoke(const int8_t *values,int8_t (&result)[12],int64_t &time) {
  memcpy(input->data.int8,values,490);
  const int64_t start=esp_timer_get_time();
  const auto status=interpreter->Invoke();
  time=esp_timer_get_time()-start;
  if (status!=kTfLiteOk) return false;
  memcpy(result,output->data.int8,12);
  return true;
}

int argmax(const int8_t *values) {
  int best=0;
  for(int i=1;i<12;++i) if(values[i]>values[best]) best=i;
  return best;
}

bool run(const MfccFixture &fixture,int pass) {
  MfccStats stats;
  const int64_t start=esp_timer_get_time();
  const bool ok=frontend.process(fixture.pcm,fixture.samples,input->params.scale,
                                input->params.zero_point,features,quantized,stats);
  const int64_t prep=esp_timer_get_time()-start;
  if (!ok) { Serial.printf("ERROR preprocess fixture=%s\n",fixture.name); return false; }
  double squares=0,absolute=0;
  float maximum=0,minimumFeature=INFINITY,maximumFeature=-INFINITY;
  int maxIndex=0,quantCount=0,quantMax=0;
  bool finite=true;
  for(int i=0;i<490;++i) {
    finite &= std::isfinite(features[i]);
    const float error=fabsf(features[i]-fixture.reference[i]);
    squares+=double(error)*error; absolute+=error;
    if(error>maximum) { maximum=error; maxIndex=i; }
    if(features[i]<minimumFeature) minimumFeature=features[i];
    if(features[i]>maximumFeature) maximumFeature=features[i];
    const int q=abs(int(quantized[i])-int(fixture.quantized[i]));
    if(q) ++quantCount;
    if(q>quantMax) quantMax=q;
  }
  const double rmse=sqrt(squares/490);
  int8_t referenceScores[12],espScores[12];
  int64_t referenceUs=0,espUs=0;
  if (!invoke(fixture.quantized,referenceScores,referenceUs) || !invoke(quantized,espScores,espUs)) {
    Serial.printf("ERROR inference fixture=%s\n",fixture.name); return false;
  }
  int scoreDifference=0;
  for(int i=0;i<12;++i) {
    int difference=abs(int(referenceScores[i])-int(espScores[i]));
    if(difference>scoreDifference) scoreDifference=difference;
  }
  const int refClass=argmax(referenceScores),espClass=argmax(espScores);
  bool guards=true;
  for(int i=0;i<32;++i) guards &= arena[i]==0xA5 && arena[32+kArenaBytes+i]==0xA5;
  const bool integrity=heap_caps_check_integrity_all(true);
  const bool passed=finite && maximum<=kMaxAbsLimit && rmse<=kRmseLimit &&
    quantMax<=kQuantMaxLimit && quantCount<=kQuantCountLimit && scoreDifference/256.0f<=kScoreLimit &&
    refClass==espClass && stats.guarded==fixture.guarded && stats.wrapped==fixture.wraps &&
    stats.outOfRange==fixture.outOfRange && guards && integrity;
  // JSON is retained in the UART log for machine-checkable reporting.
  Serial.printf("RESULT {\"fixture\":\"%s\",\"pass\":%d,\"ok\":%s,\"finite\":%s,\"max_abs\":%.9g,\"mae\":%.9g,\"rmse\":%.9g,\"worst_index\":%d,\"quant_diff_count\":%d,\"quant_max_diff\":%d,",
    fixture.name,pass,passed?"true":"false",finite?"true":"false",maximum,absolute/490,rmse,maxIndex,quantCount,quantMax);
  Serial.printf("\"wraps\":%u,\"ref_wraps\":%u,\"out_of_range\":%u,\"ref_out_of_range\":%u,\"guarded\":%s,\"pcm_max\":%d,\"pcm_rms\":%.6f,\"feature_min\":%.9g,\"feature_max\":%.9g,",
    unsigned(stats.wrapped),unsigned(fixture.wraps),unsigned(stats.outOfRange),unsigned(fixture.outOfRange),
    stats.guarded?"true":"false",stats.maximum,stats.pcmRms,minimumFeature,maximumFeature);
  Serial.printf("\"reference_class\":\"%s\",\"esp_class\":\"%s\",\"score_max_abs\":%.9g,\"preprocess_us\":%lld,\"reference_invoke_us\":%lld,\"esp_invoke_us\":%lld,\"total_us\":%lld,\"guards\":%s,\"heap_integrity\":%s,\"reference_scores\":[",
    labels[refClass],labels[espClass],scoreDifference/256.0,prep,referenceUs,espUs,prep+espUs,
    guards?"true":"false",integrity?"true":"false");
  for(int i=0;i<12;++i) Serial.printf("%s%.8f",i?",":"",(referenceScores[i]+128)/256.0);
  Serial.print("],\"esp_scores\":[");
  for(int i=0;i<12;++i) Serial.printf("%s%.8f",i?",":"",(espScores[i]+128)/256.0);
  Serial.println("]}");
  return passed;
}
}

void setup() {
  Serial.begin(115200); delay(1500);
  Serial.println("\nMilestone 2: fixed PCM -> model-specific MFCC validation; NO live audio or motor control.");
  memory("startup");
  Serial.printf("LIMITS max_abs=%.6f rmse=%.6f quant_max=%d quant_changed<=%d score_max=%.8f; matching classes required\n",
    kMaxAbsLimit,kRmseLimit,kQuantMaxLimit,kQuantCountLimit,kScoreLimit);
  if(!initializeValidation()) { Serial.println("VALIDATION INIT FAIL"); return; }
  MfccStats invalidStats;
  const bool rejectsBadLength=!frontend.process(nullptr,0,input->params.scale,83,features,quantized,invalidStats) &&
    !frontend.process(kMfccFixtures[0].pcm,16001,input->params.scale,83,features,quantized,invalidStats);
  Serial.printf("INVALID INPUT CHECK %s\n",rejectsBadLength?"PASS":"FAIL");
  memory("after initialization");
  const size_t heapBefore=heap_caps_get_free_size(kInternal),externalBefore=heap_caps_get_free_size(kExternal);
  size_t failures=rejectsBadLength?0:1;
  for(int pass=1;pass<=3;++pass) {
    for(size_t i=0;i<kMfccFixtureCount;++i) {
      if(!run(kMfccFixtures[i],pass)) ++failures;
      delay(10); // Yield between fixed fixtures, outside measured timing.
    }
  }
  memory("after validation");
  const long heapDelta=long(heap_caps_get_free_size(kInternal))-long(heapBefore);
  const long externalDelta=long(heap_caps_get_free_size(kExternal))-long(externalBefore);
  if(heapDelta<0 || externalDelta<0) ++failures;
  Serial.printf("SUITE %s: fixtures=%u repeats=3 failures=%u internal_heap_delta=%ld psram_heap_delta=%ld bytes\n",
    failures?"FAIL":"PASS",unsigned(kMfccFixtureCount),unsigned(failures),heapDelta,externalDelta);
}

void loop() { delay(1000); }
