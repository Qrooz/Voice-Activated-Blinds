#include <Arduino.h>
#include <cstdarg>
#include <cstdio>
#include "voice_motor.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_timer.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"

namespace {
constexpr gpio_num_t kIn1=GPIO_NUM_12, kIn2=GPIO_NUM_13;
constexpr uint64_t kRuntimeUs=2000000;
constexpr int64_t kReversePauseUs=200000;
// A snapshot represents the preceding second. Also allow for one DMA block
// and queued DMA audio: old speech must not trigger immediately after arming.
constexpr int64_t kFreshAfterArmUs=1200000;
enum class State { Stopped, Up, Down };
enum class Cutoff { None, Timeout, Capture };
DRAM_ATTR portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
DRAM_ATTR State state=State::Stopped, pending=State::Stopped;
DRAM_ATTR bool armed=false, episode=false;
DRAM_ATTR Cutoff cutoff=Cutoff::None;
DRAM_ATTR int64_t lastStopUs=0;
gptimer_handle_t timer=nullptr;
bool initialized=false, pipelineOK=false;
int64_t armUs=0, deadlineUs=0, reverseAtUs=0;
uint64_t deadlineTicks=0;
uint32_t starts=0, stops=0, timeouts=0, faults=0;

void IRAM_ATTR low() {
  gpio_ll_set_level(&GPIO,kIn1,0); gpio_ll_set_level(&GPIO,kIn2,0);
}
void IRAM_ATTR cut(Cutoff reason) {
  low(); state=State::Stopped; pending=State::Stopped;
  episode=false; armed=false;
  if(cutoff==Cutoff::None) cutoff=reason;
  lastStopUs=esp_timer_get_time();
}
bool IRAM_ATTR alarmISR(gptimer_handle_t,const gptimer_alarm_event_data_t*,void*) {
  portENTER_CRITICAL_ISR(&mux);
  if(episode) cut(Cutoff::Timeout);
  portEXIT_CRITICAL_ISR(&mux);
  return false;
}
const char *name(State s) {
  return s==State::Up ? "MOVING_UP" : s==State::Down ? "MOVING_DOWN" : "STOPPED";
}
bool checked(esp_err_t error,const char *operation) {
  if(error==ESP_OK) return true;
  initialized=false; ++faults;
  portENTER_CRITICAL(&mux); cut(Cutoff::None); portEXIT_CRITICAL(&mux);
  voiceMotorPrintf("MOTOR ERROR operation=%s error=%s reset_required=1\n",operation,esp_err_to_name(error));
  return false;
}
void drive(State target) {
  uint64_t ticks=0;
  const esp_err_t result=gptimer_get_raw_count(timer,&ticks);
  if(!checked(result,"verify_deadline")) return;
  bool started=false;
  int64_t at=0;
  portENTER_CRITICAL(&mux);
  if(armed && episode && cutoff==Cutoff::None && ticks<deadlineTicks && esp_timer_get_time()<deadlineUs) {
    low(); gpio_ll_set_level(&GPIO,target==State::Up ? kIn1 : kIn2,1);
    state=target; pending=State::Stopped; started=true; at=esp_timer_get_time();
  }
  portEXIT_CRITICAL(&mux);
  if(started) {
    ++starts;
    voiceMotorPrintf("MOTOR START timestamp_ms=%lld state=%s deadline_ms=%lld GPIO12=%d GPIO13=%d\n",
      at/1000,name(target),deadlineUs/1000,target==State::Up,target==State::Down);
  }
}
}

bool voiceMotorEarlyInit() {
  gpio_set_level(kIn1,0); gpio_set_level(kIn2,0);
  gpio_config_t config={};
  config.pin_bit_mask=(1ULL<<kIn1)|(1ULL<<kIn2);
  config.mode=GPIO_MODE_INPUT_OUTPUT;
  config.pull_down_en=GPIO_PULLDOWN_ENABLE;
  config.intr_type=GPIO_INTR_DISABLE;
  return gpio_config(&config)==ESP_OK;
}
bool voiceMotorBegin() {
  gptimer_config_t config={};
  config.clk_src=GPTIMER_CLK_SRC_DEFAULT; config.direction=GPTIMER_COUNT_UP;
  config.resolution_hz=1000000;
  gptimer_event_callbacks_t callbacks={}; callbacks.on_alarm=alarmISR;
  initialized=checked(gptimer_new_timer(&config,&timer),"create_timer") &&
    checked(gptimer_register_event_callbacks(timer,&callbacks,nullptr),"register_IRAM_cutoff") &&
    checked(gptimer_enable(timer),"enable_timer") && checked(gptimer_start(timer),"start_timer");
  voiceMotorStop("startup");
  Serial.println("VOICE MOTOR: DISARMED; arm + Enter enables voice movement; stop/s + Enter or ! stops and disarms.");
  Serial.println("UP=GPIO12 HIGH; DOWN=GPIO13 HIGH; max=2000ms including reversal pause=200ms. No Serial movement commands.");
  return initialized;
}
void voiceMotorCaptureFaultISR() {
  portENTER_CRITICAL_ISR(&mux); cut(Cutoff::Capture); portEXIT_CRITICAL_ISR(&mux);
}
bool voiceMotorArmed() {
  portENTER_CRITICAL(&mux); bool result=armed; portEXIT_CRITICAL(&mux); return result;
}
bool voiceMotorBusy() {
  portENTER_CRITICAL(&mux); bool result=episode; portEXIT_CRITICAL(&mux); return result;
}
bool voiceMotorFresh(int64_t capturedUs) {
  portENTER_CRITICAL(&mux);
  bool result=armed && cutoff==Cutoff::None && capturedUs>=armUs+kFreshAfterArmUs;
  portEXIT_CRITICAL(&mux); return result;
}
void voiceMotorStop(const char *reason,bool disarm) {
  portENTER_CRITICAL(&mux);
  low(); state=pending=State::Stopped; episode=false;
  // Never erase an interrupt's pending disarm/timeout evidence here.
  if(disarm) armed=false;
  lastStopUs=esp_timer_get_time();
  const bool enabled=armed;
  const int64_t at=lastStopUs;
  portEXIT_CRITICAL(&mux);
  if(timer) checked(gptimer_set_alarm_action(timer,nullptr),"disable_alarm");
  ++stops;
  voiceMotorPrintf("MOTOR STOP timestamp_ms=%lld reason=%s state=STOPPED armed=%d GPIO12=0 GPIO13=0 coast=1\n",at/1000,reason,enabled);
}
void voiceMotorFault(const char *reason) {
  ++faults; voiceMotorStop(reason,true);
}
void voiceMotorArm() {
  voiceMotorPoll(pipelineOK);
  if(!initialized || !pipelineOK) { Serial.println("MOTOR ARM_REJECTED pipeline_or_timer_not_ready"); return; }
  portENTER_CRITICAL(&mux);
  const bool already=armed;
  if(!already && cutoff==Cutoff::None) { armed=true; armUs=esp_timer_get_time(); }
  const bool enabled=armed;
  portEXIT_CRITICAL(&mux);
  voiceMotorPrintf("MOTOR ARM timestamp_ms=%lld armed=%d already_armed=%d fresh_audio_wait_ms=1200 (no movement requested)\n",esp_timer_get_time()/1000,enabled,already);
}
void voiceMotorPoll(bool pipelineReady) {
  pipelineOK=pipelineReady;
  portENTER_CRITICAL(&mux);
  if(episode && esp_timer_get_time()>=deadlineUs) cut(Cutoff::Timeout);
  const Cutoff event=cutoff; cutoff=Cutoff::None;
  const int64_t stoppedAt=lastStopUs;
  const bool invalid=!pipelineReady && armed;
  State target=pending;
  const bool reverse=armed && episode && target!=State::Stopped && esp_timer_get_time()>=reverseAtUs;
  portEXIT_CRITICAL(&mux);
  if(event!=Cutoff::None) {
    if(event==Cutoff::Timeout) ++timeouts; else ++faults;
    // Preserve the hardware cutoff timestamp, distinct from foreground log time.
    voiceMotorPrintf("MOTOR CUTOFF timestamp_ms=%lld logged_ms=%lld reason=%s armed=0 state=STOPPED GPIO12=0 GPIO13=0\n",
      stoppedAt/1000,esp_timer_get_time()/1000,event==Cutoff::Timeout ? "safety_timeout_2000ms" : "capture_overrun");
    if(timer) checked(gptimer_set_alarm_action(timer,nullptr),"disable_expired_alarm");
  }
  if(invalid) voiceMotorFault("pipeline_not_ready");
  else if(reverse && event==Cutoff::None) drive(target);
}
void voiceMotorCommand(Command command,float confidence,int64_t capturedUs) {
  // STOP is acted upon before printing the event and never waits for freshness.
  if(command==Command::Stop) { voiceMotorStop("voice_stop",false); return; }
  if(command!=Command::Up && command!=Command::Down) return;
  if(!voiceMotorFresh(capturedUs)) {
    voiceMotorPrintf("MOTOR IGNORED command=%s confidence=%.6f reason=disarmed_or_prearm_audio\n",commandName(command),confidence); return;
  }
  const State target=command==Command::Up ? State::Up : State::Down;
  portENTER_CRITICAL(&mux);
  const bool active=episode;
  const bool duplicate=state==target || pending==target;
  const State before=state;
  if(active && !duplicate && armed) {
    low(); state=State::Stopped; pending=target;
    lastStopUs=esp_timer_get_time(); reverseAtUs=lastStopUs+kReversePauseUs;
  }
  portEXIT_CRITICAL(&mux);
  if(active) {
    voiceMotorPrintf("MOTOR %s timestamp_ms=%lld command=%s deadline_ms=%lld unchanged=1 state=%s\n",
      duplicate ? "DUPLICATE_IGNORED" : "REVERSAL_PAUSE",esp_timer_get_time()/1000,commandName(command),deadlineUs/1000,name(duplicate ? before : State::Stopped));
    return;
  }
  uint64_t ticks=0;
  if(!checked(gptimer_get_raw_count(timer,&ticks),"read_timer")) return;
  gptimer_alarm_config_t alarm={}; alarm.alarm_count=ticks+kRuntimeUs;
  portENTER_CRITICAL(&mux);
  deadlineTicks=alarm.alarm_count; deadlineUs=esp_timer_get_time()+kRuntimeUs;
  if(armed && cutoff==Cutoff::None) episode=true;
  portEXIT_CRITICAL(&mux);
  if(!checked(gptimer_set_alarm_action(timer,&alarm),"arm_cutoff")) return;
  // Both interrupt-side armed/episode checks and timer verification precede HIGH.
  drive(target);
}
void voiceMotorSummary() {
  portENTER_CRITICAL(&mux);
  const State s=state,p=pending; const bool enabled=armed,active=episode;
  portEXIT_CRITICAL(&mux);
  voiceMotorPrintf("MOTOR_STATE timestamp_ms=%lld state=%s armed=%d episode=%d pending=%s starts=%lu stops=%lu safety_timeouts=%lu faults=%lu GPIO12=%d GPIO13=%d\n",
    esp_timer_get_time()/1000,name(s),enabled,active,name(p),(unsigned long)starts,(unsigned long)stops,
    (unsigned long)timeouts,(unsigned long)faults,gpio_get_level(kIn1),gpio_get_level(kIn2));
}

// Arduino Print::printf allocates for long messages; use bounded stack storage
// in this environment instead. No application allocation on each prediction.
void voiceMotorPrintf(const char *format,...) {
  char buffer[1024];
  va_list args; va_start(args,format);
  const int length=vsnprintf(buffer,sizeof(buffer),format,args);
  va_end(args);
  if(length>0) Serial.write(reinterpret_cast<const uint8_t*>(buffer),
    size_t(length)<sizeof(buffer) ? size_t(length) : sizeof(buffer)-1);
}
