#pragma once
#include <Arduino.h>
#include "cfg.h"

// SIM_3CAN: 三路同时打帧的台架模式 —— A=CHASSIS(0x399/0x39B/0x389)
//           B=BODY/VEH(0x118/0x3E9/0x3F5/0x2E1)  C=PARTY(0x370/0x257/0x2B9/0x145)
// 用来验证"三路同时有流量、互不串线"，是 3CAN 台架的主档案。
enum SimProfile : uint8_t { SIM_OFF = 0, SIM_T2CAN = 1, SIM_P4CAN = 2, SIM_3CAN = 3 };

struct SimState {
  uint8_t  profile = SIM_OFF;
  bool     running = false;
  uint32_t tick = 0;
  uint32_t lastMs = 0;
  uint32_t sent = 0;

  uint8_t  ap = 5;              // DAS_autopilotState
  uint8_t  hands = 0;           // DAS_autopilotHandsOnState
  uint8_t  handsOnLevel = 1;    // EPAS handsOnLevel
  uint16_t torqueRaw = 2050;    // 0.01 Nm/LSB, 2050 = 0 Nm
  uint16_t speedRaw = 0;        // kph
  uint8_t  gear = 4;            // 4 = D
  uint8_t  systemState = 4;     // DI_systemState
  uint8_t  accState = 0;
  uint8_t  espMode = 1;
  float    accelPedal = 0;
  bool     brake = false;
  float    steerDeg = 0;
  float    speedLimitMph = 45;

  uint8_t counter399 = 0, counter39B = 0, counter370 = 0;
  uint8_t counter257 = 0, counter2B9 = 0, counter145 = 0, counter118 = 0;
};

extern SimState gSim;

uint8_t teslaChecksum(uint16_t canId, const uint8_t *d);
const char *simProfileName(uint8_t p);
void simReset();
void simStart(uint8_t profile);
void simStop();
void simTick(uint32_t nowMs, void (*emit)(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d));

void simBuild399(uint8_t *d);
void simBuild39B(uint8_t *d);
void simBuild389(uint8_t *d);
void simBuild370(uint8_t *d, uint16_t counter);
void simBuild257(uint8_t *d);
void simBuild2B9(uint8_t *d);
void simBuild118(uint8_t *d);
void simBuild145(uint8_t *d);
