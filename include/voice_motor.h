#pragma once
#include <stdint.h>
#include "esp_attr.h"
#include "command_events.h"

bool voiceMotorEarlyInit();
bool voiceMotorBegin();
void voiceMotorPoll(bool pipelineReady);
void voiceMotorArm();
void voiceMotorStop(const char *reason, bool disarm = true);
void voiceMotorFault(const char *reason);
void IRAM_ATTR voiceMotorCaptureFaultISR();
bool voiceMotorBusy();
bool voiceMotorArmed();
bool voiceMotorFresh(int64_t capturedUs);
void voiceMotorCommand(Command command, float confidence, int64_t capturedUs);
void voiceMotorSummary();
bool voiceMotorCalibrate(float percent);
bool voiceMotorTravel(bool up, uint32_t milliseconds);
void voiceMotorTestMode(bool enabled);
void voiceMotorManual(Command command);

void voiceMotorPrintf(const char *format,...) __attribute__((format(printf,1,2)));
