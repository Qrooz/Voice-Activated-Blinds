#include <Arduino.h>
#include <cstdarg>
#include <cstdio>
#include <cmath>
#include "voice_motor.h"
#include "blind_config.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_timer.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"

namespace {
constexpr gpio_num_t kIn1=GPIO_NUM_12, kIn2=GPIO_NUM_13;
constexpr int64_t kFreshAfterArmUs=1200000;
enum class State { Stopped, Up, Down };
enum class Cutoff { None, Endpoint, Safety, Capture };
DRAM_ATTR portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
DRAM_ATTR State state=State::Stopped, pending=State::Stopped, segmentDirection=State::Stopped;
DRAM_ATTR bool armed=false, calibrated=false, segment=false;
DRAM_ATTR Cutoff cutoff=Cutoff::None;
DRAM_ATTR int64_t segmentStartUs=0, segmentEndUs=0, lastStopUs=0, cutoffAtUs=0;
DRAM_ATTR uint64_t endpointTicks=0, safetyTicks=0;
// Floating point is exclusively evaluated in task context, NEVER in either ISR.
float position=0, segmentAnchor=0;
uint32_t upTravelMs=kBlindUpTravelMs, downTravelMs=kBlindDownTravelMs;
int64_t endpointUs=0, safetyUs=0, armUs=0, reverseAtUs=0, lastProgressUs=0;
gptimer_handle_t endpointTimer=nullptr, safetyTimer=nullptr;
bool initialized=false, pipelineOK=false, testMode=false;
uint32_t starts=0, stops=0, endpoints=0, timeouts=0, faults=0;

void IRAM_ATTR low() {
  gpio_ll_set_level(&GPIO,kIn1,0); gpio_ll_set_level(&GPIO,kIn2,0);
}
// Caller owns mux. Freeze elapsed energized time before changing direction.
void IRAM_ATTR stopPins() {
  low();
  const int64_t now=esp_timer_get_time();
  if(segment && !segmentEndUs) segmentEndUs=now;
  lastStopUs=now; state=State::Stopped;
}
void IRAM_ATTR cut(Cutoff reason) {
  stopPins(); pending=State::Stopped;
  if(reason!=Cutoff::Endpoint) { armed=false; calibrated=false; }
  if(cutoff==Cutoff::None) { cutoff=reason; cutoffAtUs=lastStopUs; }
}
bool IRAM_ATTR endpointISR(gptimer_handle_t,const gptimer_alarm_event_data_t *event,void*) {
  portENTER_CRITICAL_ISR(&mux);
  if(state!=State::Stopped && event->alarm_value==endpointTicks) cut(Cutoff::Endpoint);
  portEXIT_CRITICAL_ISR(&mux); return false;
}
bool IRAM_ATTR safetyISR(gptimer_handle_t,const gptimer_alarm_event_data_t *event,void*) {
  portENTER_CRITICAL_ISR(&mux);
  if(state!=State::Stopped && event->alarm_value==safetyTicks) cut(Cutoff::Safety);
  portEXIT_CRITICAL_ISR(&mux); return false;
}
const char *name(State s) {
  return s==State::Up ? "MOVING_UP" : s==State::Down ? "MOVING_DOWN" : "STOPPED";
}
uint32_t fullTravel(State direction) { return direction==State::Up ? upTravelMs : downTravelMs; }
// Derive from the segment anchor, not successive rounded increments. A stopped
// segment is accounted only through its actual GPIO cutoff timestamp.
void accountLocked() {
  if(!segment) return;
  const int64_t end=segmentEndUs ? segmentEndUs : esp_timer_get_time();
  const float change=100.0f*float(end-segmentStartUs)/(float(fullTravel(segmentDirection))*1000.0f);
  position=segmentAnchor+(segmentDirection==State::Up ? change : -change);
  if(position<0) position=0;
  if(position>100) position=100;
  if(segmentEndUs) segment=false;
}
bool checked(esp_err_t error,const char *operation) {
  if(error==ESP_OK) return true;
  initialized=false; ++faults;
  portENTER_CRITICAL(&mux); cut(Cutoff::None); accountLocked(); portEXIT_CRITICAL(&mux);
  voiceMotorPrintf("MOTOR ERROR operation=%s error=%s reset_required=1\n",operation,esp_err_to_name(error));
  return false;
}
void disableAlarms() {
  if(endpointTimer) checked(gptimer_set_alarm_action(endpointTimer,nullptr),"disable_endpoint");
  if(safetyTimer) checked(gptimer_set_alarm_action(safetyTimer,nullptr),"disable_safety");
}
bool makeTimer(gptimer_handle_t &timer,gptimer_alarm_cb_t callback) {
  gptimer_config_t config={}; config.clk_src=GPTIMER_CLK_SRC_DEFAULT;
  config.direction=GPTIMER_COUNT_UP; config.resolution_hz=1000000;
  gptimer_event_callbacks_t callbacks={}; callbacks.on_alarm=callback;
  return checked(gptimer_new_timer(&config,&timer),"create_timer") &&
    checked(gptimer_register_event_callbacks(timer,&callbacks,nullptr),"register_IRAM_cutoff") &&
    checked(gptimer_enable(timer),"enable_timer") && checked(gptimer_start(timer),"start_timer");
}
void startSegment(State target) {
  portENTER_CRITICAL(&mux);
  accountLocked();
  const bool allowed=armed && calibrated && cutoff==Cutoff::None;
  const float distance=target==State::Up ? 100.0f-position : position;
  portEXIT_CRITICAL(&mux);
  if(!allowed || distance<=0) return;
  const uint64_t duration=uint64_t(ceil(double(distance)*fullTravel(target)*10.0)); // percent -> us
  uint64_t endNow=0,safeNow=0;
  if(!checked(gptimer_get_raw_count(endpointTimer,&endNow),"read_endpoint") ||
     !checked(gptimer_get_raw_count(safetyTimer,&safeNow),"read_safety")) return;
  gptimer_alarm_config_t endAlarm={},safeAlarm={};
  endAlarm.alarm_count=endNow+duration;
  safeAlarm.alarm_count=safeNow+uint64_t(kBlindMaxContinuousMs)*1000;
  portENTER_CRITICAL(&mux);
  endpointTicks=endAlarm.alarm_count; safetyTicks=safeAlarm.alarm_count;
  endpointUs=esp_timer_get_time()+int64_t(duration);
  safetyUs=esp_timer_get_time()+int64_t(kBlindMaxContinuousMs)*1000;
  portEXIT_CRITICAL(&mux);
  // Both one-shot alarms are installed before either GPIO can go HIGH.
  if(!checked(gptimer_set_alarm_action(safetyTimer,&safeAlarm),"arm_safety") ||
     !checked(gptimer_set_alarm_action(endpointTimer,&endAlarm),"arm_endpoint")) {
    disableAlarms(); return;
  }
  uint64_t verified=0;
  if(!checked(gptimer_get_raw_count(endpointTimer,&verified),"verify_endpoint")) return;
  bool started=false;
  portENTER_CRITICAL(&mux);
  if(armed && calibrated && cutoff==Cutoff::None && verified<endpointTicks && esp_timer_get_time()<endpointUs) {
    accountLocked(); low();
    gpio_ll_set_level(&GPIO,target==State::Up ? kIn1 : kIn2,1);
    segmentStartUs=esp_timer_get_time(); segmentEndUs=0;
    segmentAnchor=position; segmentDirection=target; segment=true;
    state=target; pending=State::Stopped; started=true;
  }
  portEXIT_CRITICAL(&mux);
  if(started) {
    ++starts;
    voiceMotorPrintf("MOTOR START timestamp_ms=%lld state=%s position=%.3f calibrated=1 remaining_ms=%llu safety_ms=%lu\n",
      segmentStartUs/1000,name(target),double(position),(unsigned long long)((duration+999)/1000),(unsigned long)kBlindMaxContinuousMs);
  } else voiceMotorFault("start_deadline_expired");
}
void move(Command command,float confidence,const char *source) {
  voiceMotorPoll(pipelineOK);
  const State target=command==Command::Up ? State::Up : State::Down;
  portENTER_CRITICAL(&mux);
  accountLocked();
  const bool allowed=initialized && pipelineOK && armed && calibrated && cutoff==Cutoff::None;
  const bool duplicate=state==target || pending==target;
  const bool atEnd=target==State::Up ? position>=100 : position<=0;
  const bool active=state!=State::Stopped || pending!=State::Stopped;
  const bool pauseNeeded=active || (segmentDirection!=State::Stopped && segmentDirection!=target && lastStopUs>0 && esp_timer_get_time()-lastStopUs<int64_t(kBlindReversePauseMs)*1000);
  if(allowed && !duplicate && !atEnd && pauseNeeded) {
    stopPins(); accountLocked(); pending=target;
    reverseAtUs=esp_timer_get_time()+int64_t(kBlindReversePauseMs)*1000;
  }
  portEXIT_CRITICAL(&mux);
  if(!allowed || duplicate || atEnd) {
    voiceMotorPrintf("MOTOR IGNORED source=%s command=%s confidence=%.6f reason=%s position=%.3f calibrated=%d\n",
      source,commandName(command),confidence,!allowed ? "uncalibrated_disarmed_or_unhealthy" : duplicate ? "same_direction" : "endpoint",double(position),calibrated);
    return;
  }
  if(pauseNeeded) {
    disableAlarms();
    voiceMotorPrintf("MOTOR REVERSAL_PAUSE timestamp_ms=%lld state=STOPPED target=%s position=%.3f pause_ms=%lu\n",
      lastStopUs/1000,name(target),double(position),(unsigned long)kBlindReversePauseMs);
  } else startSegment(target);
}
}

bool voiceMotorEarlyInit() {
  gpio_set_level(kIn1,0); gpio_set_level(kIn2,0);
  gpio_config_t config={}; config.pin_bit_mask=(1ULL<<kIn1)|(1ULL<<kIn2);
  config.mode=GPIO_MODE_INPUT_OUTPUT; config.pull_down_en=GPIO_PULLDOWN_ENABLE;
  config.intr_type=GPIO_INTR_DISABLE; return gpio_config(&config)==ESP_OK;
}
bool voiceMotorBegin() {
  initialized=makeTimer(endpointTimer,endpointISR) && makeTimer(safetyTimer,safetyISR);
  portENTER_CRITICAL(&mux); calibrated=false; position=0; portEXIT_CRITICAL(&mux);
  voiceMotorStop("startup");
  Serial.println("VOICE MOTOR: STOPPED, DISARMED, UNCALIBRATED. Declare actual position with cal bottom|top|<0..100>, then arm.");
  voiceMotorPrintf("TRAVEL up_ms=%lu down_ms=%lu independent_max_ms=%lu reverse_ms=%lu GPIO12=UP GPIO13=DOWN\n",
    (unsigned long)upTravelMs,(unsigned long)downTravelMs,(unsigned long)kBlindMaxContinuousMs,(unsigned long)kBlindReversePauseMs);
  return initialized;
}
void voiceMotorCaptureFaultISR() {
  portENTER_CRITICAL_ISR(&mux); cut(Cutoff::Capture); portEXIT_CRITICAL_ISR(&mux);
}
bool voiceMotorArmed() {
  portENTER_CRITICAL(&mux); bool result=armed; portEXIT_CRITICAL(&mux); return result;
}
bool voiceMotorBusy() {
  portENTER_CRITICAL(&mux); bool result=state!=State::Stopped || pending!=State::Stopped; portEXIT_CRITICAL(&mux); return result;
}
bool voiceMotorFresh(int64_t capturedUs) {
  portENTER_CRITICAL(&mux);
  bool result=armed && calibrated && cutoff==Cutoff::None && capturedUs>=armUs+kFreshAfterArmUs;
  portEXIT_CRITICAL(&mux); return result;
}
void voiceMotorStop(const char *reason,bool disarm) {
  portENTER_CRITICAL(&mux);
  stopPins(); accountLocked(); pending=State::Stopped;
  if(disarm) armed=false;
  const bool enabled=armed;
  portEXIT_CRITICAL(&mux);
  disableAlarms(); ++stops;
  voiceMotorPrintf("MOTOR STOP timestamp_ms=%lld reason=%s state=STOPPED position=%.3f calibrated=%d remaining_ms=0 armed=%d GPIO12=0 GPIO13=0 coast=1\n",
    lastStopUs/1000,reason,double(position),calibrated,enabled);
}
void voiceMotorFault(const char *reason) {
  ++faults; voiceMotorStop(reason,true);
  portENTER_CRITICAL(&mux); calibrated=false; portEXIT_CRITICAL(&mux);
  Serial.println("MOTOR POSITION_UNCALIBRATED reason=firmware_fault recalibrate_before_arming");
}
void voiceMotorArm() {
  voiceMotorPoll(pipelineOK);
  if(!initialized || !pipelineOK || !calibrated) {
    Serial.println("MOTOR ARM_REJECTED uncalibrated_or_pipeline_or_timer_not_ready"); return;
  }
  portENTER_CRITICAL(&mux);
  const bool already=armed;
  if(!already && cutoff==Cutoff::None) { armed=true; armUs=esp_timer_get_time(); }
  const bool enabled=armed;
  portEXIT_CRITICAL(&mux);
  voiceMotorPrintf("MOTOR ARM timestamp_ms=%lld armed=%d already_armed=%d position=%.3f calibrated=%d mode=%s fresh_voice_wait_ms=1200\n",
    esp_timer_get_time()/1000,enabled,already,double(position),calibrated,testMode ? "serial_test" : "voice");
}
void voiceMotorPoll(bool pipelineReady) {
  pipelineOK=pipelineReady;
  portENTER_CRITICAL(&mux);
  // Foreground backups; real endpoint and maximum-time cutoffs are independent
  // hardware interrupts, not delayed until the next MFCC/inference poll.
  if(state!=State::Stopped) {
    if(esp_timer_get_time()>=safetyUs) cut(Cutoff::Safety);
    else if(esp_timer_get_time()>=endpointUs) cut(Cutoff::Endpoint);
  }
  const Cutoff event=cutoff;
  const int64_t stoppedAt=cutoffAtUs;
  accountLocked();
  if(event==Cutoff::Endpoint) position=segmentDirection==State::Up ? 100.0f : 0.0f;
  cutoff=Cutoff::None;
  const bool invalid=!pipelineReady && armed;
  const State target=pending;
  const bool reverse=armed && calibrated && target!=State::Stopped && esp_timer_get_time()>=reverseAtUs;
  portEXIT_CRITICAL(&mux);
  if(event!=Cutoff::None) {
    ++stops;
    if(event==Cutoff::Endpoint) ++endpoints;
    else if(event==Cutoff::Safety) ++timeouts;
    else ++faults;
    disableAlarms();
    voiceMotorPrintf("MOTOR CUTOFF timestamp_ms=%lld logged_ms=%lld reason=%s state=STOPPED position=%.3f calibrated=%d armed=%d remaining_ms=0 GPIO12=0 GPIO13=0\n",
      stoppedAt/1000,esp_timer_get_time()/1000,event==Cutoff::Endpoint ? "estimated_endpoint" : event==Cutoff::Safety ? "independent_max_runtime" : "capture_overrun",
      double(position),calibrated,armed);
  }
  if(invalid) voiceMotorFault("pipeline_not_ready");
  else if(reverse && event==Cutoff::None) startSegment(target);
  if(voiceMotorBusy() && esp_timer_get_time()-lastProgressUs>=1000000) {
    lastProgressUs=esp_timer_get_time(); voiceMotorSummary();
  }
}
void voiceMotorCommand(Command command,float confidence,int64_t capturedUs) {
  if(command==Command::Stop) { voiceMotorStop("voice_stop",false); return; }
  if(command!=Command::Up && command!=Command::Down) return;
  if(testMode || !voiceMotorFresh(capturedUs)) {
    voiceMotorPrintf("MOTOR IGNORED source=voice command=%s confidence=%.6f reason=%s position=%.3f calibrated=%d\n",commandName(command),confidence,
      testMode ? "serial_test_mode" : "uncalibrated_disarmed_or_prearm_audio",double(position),calibrated); return;
  }
  move(command,confidence,"voice");
}
bool voiceMotorCalibrate(float percent) {
  voiceMotorStop("calibration",true);
  // Stop also for invalid calibration requests; NaN/inf/out-of-range never accepted.
  if(!std::isfinite(percent) || percent<0 || percent>100) {
    Serial.println("MOTOR CAL_REJECTED expected_finite_percent_0_to_100"); return false;
  }
  voiceMotorPoll(pipelineOK); // consume any earlier ISR fault before declaration
  portENTER_CRITICAL(&mux); position=percent; calibrated=true; segment=false; portEXIT_CRITICAL(&mux);
  voiceMotorPrintf("MOTOR CALIBRATED position=%.3f state=STOPPED armed=0 declaration_only_no_motion=1\n",double(position));
  return true;
}
bool voiceMotorTravel(bool up,uint32_t milliseconds) {
  voiceMotorStop("travel_configuration",true);
  if(milliseconds<100 || milliseconds>=kBlindMaxContinuousMs) {
    voiceMotorPrintf("MOTOR TRAVEL_REJECTED expected_ms=100..%lu\n",(unsigned long)(kBlindMaxContinuousMs-1)); return false;
  }
  if(up) upTravelMs=milliseconds; else downTravelMs=milliseconds;
  voiceMotorPrintf("TRAVEL up_ms=%lu down_ms=%lu independent_max_ms=%lu RAM_only=1\n",
    (unsigned long)upTravelMs,(unsigned long)downTravelMs,(unsigned long)kBlindMaxContinuousMs);
  return true;
}
void voiceMotorTestMode(bool enabled) {
  voiceMotorStop("mode_change",true); testMode=enabled;
  voiceMotorPrintf("MOTOR MODE %s voice_UP_DOWN_enabled=%d voice_STOP_always_enabled=1\n",testMode ? "serial_test" : "voice",!testMode);
}
void voiceMotorManual(Command command) {
  if(command!=Command::Up && command!=Command::Down && command!=Command::Stop) {
    Serial.println("MOTOR REJECTED invalid_manual_command"); return;
  }
  if(command==Command::Stop) { voiceMotorStop("serial_position_stop",false); return; }
  if(!testMode) { Serial.println("MOTOR REJECTED select_motor_test_before_serial_movement"); return; }
  move(command,1.0f,"serial");
}
void voiceMotorSummary() {
  portENTER_CRITICAL(&mux);
  accountLocked();
  const State s=state,p=pending; const bool enabled=armed,known=calibrated;
  uint64_t remaining=0;
  const State direction=s!=State::Stopped ? s : p;
  if(direction!=State::Stopped) remaining=uint64_t(ceil(double(direction==State::Up ? 100-position : position)*fullTravel(direction)/100.0));
  const float percent=position;
  portEXIT_CRITICAL(&mux);
  voiceMotorPrintf("MOTOR_STATE timestamp_ms=%lld state=%s position=%.3f calibrated=%d armed=%d episode=%d pending=%s remaining_ms=%llu mode=%s starts=%lu stops=%lu endpoint_stops=%lu safety_timeouts=%lu faults=%lu GPIO12=%d GPIO13=%d\n",
    esp_timer_get_time()/1000,name(s),double(percent),known,enabled,int(s!=State::Stopped || p!=State::Stopped),name(p),(unsigned long long)remaining,
    testMode ? "serial_test" : "voice",(unsigned long)starts,(unsigned long)stops,(unsigned long)endpoints,(unsigned long)timeouts,(unsigned long)faults,gpio_get_level(kIn1),gpio_get_level(kIn2));
}
void voiceMotorPrintf(const char *format,...) {
  char buffer[1024]; va_list args; va_start(args,format);
  const int length=vsnprintf(buffer,sizeof(buffer),format,args); va_end(args);
  if(length>0) Serial.write(reinterpret_cast<const uint8_t*>(buffer),size_t(length)<sizeof(buffer) ? size_t(length) : sizeof(buffer)-1);
}
