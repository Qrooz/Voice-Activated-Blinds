#pragma once
#include <stdint.h>
bool commandUiBegin();
void commandUiPoll(bool &verbose);
void commandUiPrediction(const int8_t scores[12], float scale, int zeroPoint,
                         uint64_t endSample, uint32_t epoch, int64_t capturedUs,
                         double preprocessingMs, double inferenceMs);
void commandUiSummary();
