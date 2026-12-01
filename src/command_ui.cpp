#include <Arduino.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "esp_timer.h"
#include "command_events.h"
#include "command_ui.h"
#ifdef KWS_VOICE_MOTOR
#include "voice_motor.h"
#define KWS_PRINTF voiceMotorPrintf
#else
#define KWS_PRINTF Serial.printf
#endif

unsigned runCommandEventTests();
namespace {
CommandDetector detector;
uint32_t events[3] = {}, eventId = 0, processed = 0, trialId = 0;
double totalProcessing = 0, maxProcessing = 0;
struct Trial {
  bool active = false, negative = false;
  char label[12] = {};
  Command expected = Command::None;
  uint64_t start = 0, firstCorrect = 0;
  uint32_t duration = 0, correct = 0, wrong = 0, id = 0;
} trial;
char line[96];
size_t lineLength = 0;
bool overflow = false;

uint64_t nowMs() { return uint64_t(esp_timer_get_time()/1000); }

void printConfig() {
  const auto &c = detector.config;
  KWS_PRINTF("CONFIG up=%.3f down=%.3f stop=%.3f confirm=%u stop_confirm=1 background=%.3f rearm=%u cooldown=%lu hop_ms=200\n",
    c.upThreshold,c.downThreshold,c.stopThreshold,c.movementMatches,c.backgroundThreshold,
    c.backgroundMatches,(unsigned long)c.fallbackMs);
}

void finishTrial(bool cancelled = false) {
  if(!trial.active) return;
  const char *outcome = cancelled ? "cancelled" : trial.negative ?
    (trial.wrong ? "false_activation" : "clear") : trial.correct ?
    ((trial.correct>1 || trial.wrong) ? "correct_with_extras" : "correct") :
    (trial.wrong ? "wrong_command" : "miss");
  KWS_PRINTF("TRIAL_RESULT id=%lu expected=%s outcome=%s duration_ms=%lu correct_events=%lu wrong_events=%lu duplicate_events=%lu cue_to_correct_ms=",
    (unsigned long)trial.id,trial.label,outcome,(unsigned long)trial.duration,
    (unsigned long)trial.correct,(unsigned long)trial.wrong,(unsigned long)(trial.correct>1 ? trial.correct-1 : 0));
  if(trial.firstCorrect) KWS_PRINTF("%llu",(unsigned long long)(trial.firstCorrect-trial.start));
  else Serial.print("NA");
  Serial.println(" speech_onset_latency_ms=NA");
  trial.active=false;
}

void finishDue(uint64_t now) {
  if(trial.active && now-trial.start>=trial.duration) finishTrial();
}

void help() {
  Serial.println("Commands (send newline): c=compact events, v=verbose all scores, config, stats, help");
  Serial.println("set up|down|stop|background <0..1>; set confirm|rearm <1..10>; set cooldown <0 or 200..30000 ms>");
  Serial.println("trial up|down|stop [6000 ms]; trial silence|speech [10000 ms]; cancel");
#ifdef KWS_VOICE_MOTOR
  Serial.println("Motor: arm + Enter; stop/s/disarm + Enter; ! = stop/disarm without Enter; stats = motor state.");
  Serial.println("cal bottom|top|<0..100>; travel up|down <milliseconds>; motor test|voice; motor up|down|stop (test mode).");
  Serial.println("Declare physical position before arm. Voice needs 1.2s fresh audio. Emergency/fault requires rearm; fault also recalibration.");
#else
  Serial.println("Cooldown is per-command INACTIVITY rearm, not a global command lockout. No motor control.");
#endif
}

void execute(char *text,bool &verbose) {
#ifdef KWS_VOICE_MOTOR
  if(!strcmp(text,"stop") || !strcmp(text,"s") || !strcmp(text,"disarm")) {
    voiceMotorStop("manual_serial",true); detector.clearConfirmation(); return;
  }
  if(!strncmp(text,"cal ",4)) {
    char *end=nullptr;
    const float percent=!strcmp(text+4,"bottom") ? 0.0f : !strcmp(text+4,"top") ? 100.0f : strtof(text+4,&end);
    if(end && (end==text+4 || *end)) { voiceMotorStop("invalid_calibration",true); Serial.println("ERROR cal bottom|top|<0..100>"); return; }
    voiceMotorCalibrate(percent); detector.clearConfirmation(); return;
  }
  if(!strncmp(text,"travel ",7)) {
    char direction[8],value[24],extra; char *end=nullptr;
    if(sscanf(text,"travel %7s %23s %c",direction,value,&extra)!=2 ||
       (strcmp(direction,"up") && strcmp(direction,"down"))) {
      voiceMotorStop("invalid_travel_configuration",true); Serial.println("ERROR travel up|down <milliseconds>"); return;
    }
    const unsigned long ms=strtoul(value,&end,10);
    if(end==value || *end || value[0]=='-' || ms>UINT32_MAX) {
      voiceMotorStop("invalid_travel_configuration",true); Serial.println("ERROR invalid milliseconds"); return;
    }
    voiceMotorTravel(!strcmp(direction,"up"),uint32_t(ms)); detector.clearConfirmation(); return;
  }
  if(!strcmp(text,"motor test") || !strcmp(text,"motor voice")) {
    voiceMotorTestMode(!strcmp(text,"motor test")); detector.clearConfirmation(); return;
  }
  if(!strcmp(text,"motor up") || !strcmp(text,"motor down") || !strcmp(text,"motor stop")) {
    if(trial.active && strcmp(text,"motor stop")) { Serial.println("ERROR finish/cancel trial before motor commands"); return; }
    voiceMotorManual(!strcmp(text,"motor up") ? Command::Up : !strcmp(text,"motor down") ? Command::Down : Command::Stop); return;
  }
  if(!strcmp(text,"arm")) {
    if(trial.active) { Serial.println("ERROR finish/cancel trial before arming motor"); return; }
    const auto config=detector.config;
    detector=CommandDetector{}; detector.config=config;
    voiceMotorArm(); return;
  }
  if(!strncmp(text,"set ",4) || !strncmp(text,"trial ",6)) {
    voiceMotorStop("configuration_or_trial",true); // Experiments cannot run an armed motor.
  }
#endif
  if(!strcmp(text,"c") || !strcmp(text,"v")) {
    verbose = text[0]=='v';
    KWS_PRINTF("MODE %s\n",verbose ? "verbose_all_scores" : "compact_confirmed_events");
    return;
  }
  if(!strcmp(text,"help") || !strcmp(text,"?") || !strcmp(text,"h")) { help(); return; }
  if(!strcmp(text,"config")) { printConfig(); return; }
  if(!strcmp(text,"stats")) { commandUiSummary(); return; }
  if(!strcmp(text,"cancel")) { finishTrial(true); return; }
  if(!strncmp(text,"set ",4)) {
    if(trial.active) { Serial.println("ERROR finish/cancel trial before changing settings"); return; }
    char name[20], value[24], extra;
    if(sscanf(text,"set %19s %23s %c",name,value,&extra)!=2) { Serial.println("ERROR invalid set syntax"); return; }
    char *end=nullptr;
    const float number=strtof(value,&end);
    bool valid=end && *end=='\0' && std::isfinite(number);
    auto &c=detector.config;
    if(!strcmp(name,"up") || !strcmp(name,"down") || !strcmp(name,"stop") || !strcmp(name,"background")) {
      valid &= number>0 && number<=1;
      if(valid) {
        if(!strcmp(name,"up")) c.upThreshold=number;
        else if(!strcmp(name,"down")) c.downThreshold=number;
        else if(!strcmp(name,"stop")) c.stopThreshold=number;
        else c.backgroundThreshold=number;
      }
    } else if(!strcmp(name,"confirm") || !strcmp(name,"rearm")) {
      valid &= number>=1 && number<=10 && floorf(number)==number;
      if(valid) { if(!strcmp(name,"confirm")) c.movementMatches=unsigned(number); else c.backgroundMatches=unsigned(number); }
    } else if(!strcmp(name,"cooldown")) {
      valid &= (number==0 || (number>=200 && number<=30000)) && floorf(number)==number;
      if(valid) c.fallbackMs=uint32_t(number);
    } else valid=false;
    if(!valid) { Serial.println("ERROR unknown setting or value outside range"); return; }
    detector.clearConfirmation(); printConfig();
    Serial.println("STATE configuration_changed confirmation_reset latches_preserved settings_are_RAM_only");
    return;
  }
  if(!strncmp(text,"trial ",6)) {
    if(trial.active) { Serial.println("ERROR trial already active; wait or cancel"); return; }
    char name[12], durationText[24], extra;
    const int fields=sscanf(text,"trial %11s %23s %c",name,durationText,&extra);
    if(fields<1 || fields>2) { Serial.println("ERROR trial syntax"); return; }
    const bool negative=!strcmp(name,"silence") || !strcmp(name,"speech");
    Command expected= !strcmp(name,"up") ? Command::Up : !strcmp(name,"down") ? Command::Down :
                      !strcmp(name,"stop") ? Command::Stop : Command::None;
    if(!negative && expected==Command::None) { Serial.println("ERROR unknown trial label"); return; }
    uint32_t duration=negative ? 10000 : 6000;
    if(fields==2) {
      char *end=nullptr; const unsigned long parsed=strtoul(durationText,&end,10);
      if(!end || *end || parsed<2000 || parsed>60000) { Serial.println("ERROR duration must be 2000..60000 ms"); return; }
      duration=uint32_t(parsed);
    }
    trial={}; trial.active=true; trial.negative=negative; trial.expected=expected;
    strncpy(trial.label,name,sizeof(trial.label)-1);
    trial.start=nowMs(); trial.duration=duration; trial.id=++trialId;
    // Do not clear latches: trial mode must evaluate the real rearming policy.
    printConfig();
    KWS_PRINTF("TRIAL_BEGIN id=%lu expected=%s duration_ms=%lu timestamp_ms=%llu SPEAK_AFTER_THIS_CUE\n",
      (unsigned long)trial.id,trial.label,(unsigned long)duration,(unsigned long long)trial.start);
    return;
  }
  Serial.println("ERROR unknown command; send help");
}
}

bool commandUiBegin() {
  const unsigned failures=runCommandEventTests();
  KWS_PRINTF("POLICY_SELFTEST cases=10 failures=%u %s (synthetic scores, not speech accuracy)\n",failures,failures ? "FAIL" : "PASS");
  printConfig(); help();
  return failures==0;
}

void commandUiPoll(bool &verbose) {
  finishDue(nowMs());
  for(unsigned bytes=0; bytes<64 && Serial.available(); ++bytes) {
    const char c=char(Serial.read());
#ifdef KWS_VOICE_MOTOR
    if(c=='!') { voiceMotorStop("manual_bang",true); detector.clearConfirmation(); lineLength=0; overflow=false; continue; }
#endif
    if(c=='\r' || c=='\n') {
      if(overflow) Serial.println("ERROR serial command too long");
      else if(lineLength) { line[lineLength]='\0'; execute(line,verbose); }
      lineLength=0; overflow=false;
    } else if(c=='\b' || c==127) { if(lineLength) --lineLength; }
    else if(lineLength<sizeof(line)-1) line[lineLength++]=c;
    else overflow=true;
  }
}

void commandUiPrediction(const int8_t scores[12],float scale,int zeroPoint,
                         uint64_t endSample,uint32_t epoch,int64_t capturedUs,
                         double preprocessingMs,double inferenceMs) {
  const uint64_t now=nowMs();
  finishDue(now);
  float values[12];
  for(int i=0;i<12;++i) values[i]=(scores[i]-zeroPoint)*scale;
#ifdef KWS_VOICE_MOTOR
  const bool waiting=voiceMotorArmed() && !voiceMotorFresh(capturedUs);
  if(waiting) detector.clearConfirmation();
  const auto result=detector.update(values,now,endSample,epoch,voiceMotorBusy());
  if(waiting) detector.clearConfirmation();
  if(result.event!=Command::None) voiceMotorCommand(result.event,result.score,capturedUs);
#else
  const auto result=detector.update(values,now,endSample,epoch);
#endif
  ++processed; totalProcessing+=preprocessingMs+inferenceMs;
  if(preprocessingMs+inferenceMs>maxProcessing) maxProcessing=preprocessingMs+inferenceMs;
  if(result.gap) Serial.println("STATE audio_window_gap confirmation_reset latches_preserved");
  if(result.stopRearmedByMovement) Serial.println("STATE command=stop rearmed=new_movement");
  for(int i=0;i<3;++i) {
    if(result.backgroundRearmed & (1u<<i)) KWS_PRINTF("STATE command=%s rearmed=background\n",commandName(Command(i)));
    if(result.fallbackRearmed & (1u<<i)) KWS_PRINTF("STATE command=%s rearmed=inactivity_cooldown\n",commandName(Command(i)));
  }
  if(result.event==Command::None) return;
  ++events[int(result.event)]; ++eventId;
  if(trial.active) {
    if(!trial.negative && result.event==trial.expected) {
      ++trial.correct;
      if(!trial.firstCorrect) trial.firstCorrect=now;
    } else ++trial.wrong;
  }
  KWS_PRINTF("EVENT id=%lu command=%s timestamp_ms=%llu confidence=%.6f confirm_min=%.6f matches=%u confirmation_wait_ms=%llu window_evidence_span_ms=%llu snapshot_age_ms=%.3f prep_ms=%.3f invoke_ms=%.3f speech_onset_latency_ms=NA\n",
    (unsigned long)eventId,commandName(result.event),(unsigned long long)now,result.score,result.minimumScore,result.matches,
    (unsigned long long)(now-result.firstEvidenceMs),(unsigned long long)((endSample-result.firstEvidenceSample)/16),
    (esp_timer_get_time()-capturedUs)/1000.0,preprocessingMs,inferenceMs);
}

void commandUiSummary() {
#ifdef KWS_VOICE_MOTOR
  voiceMotorSummary();
#endif
  KWS_PRINTF("EVENT_SUMMARY total=%lu up=%lu down=%lu stop=%lu predictions=%lu processing_mean_ms=%.3f processing_max_ms=%.3f trial_active=%d armed_up=%d armed_down=%d armed_stop=%d\n",
    (unsigned long)eventId,(unsigned long)events[0],(unsigned long)events[1],(unsigned long)events[2],
    (unsigned long)processed,processed ? totalProcessing/processed : 0,maxProcessing,int(trial.active),
    int(detector.armed(Command::Up)),int(detector.armed(Command::Down)),int(detector.armed(Command::Stop)));
}
