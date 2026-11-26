// ============================================================
//  led_inputs.h —— 给 LED 用的状态摘要
// ============================================================
#pragma once
#include <stdint.h>

struct LedInputs {
  uint32_t framesPerSec = 0;
  bool simRunning = false;
  bool anyGarbage = false;
  bool noHardware = false;
  bool busOff = false;
  bool gotCommand = false;
};
