#pragma once
#include <Arduino.h>
#include "cfg.h"

// ============================================================
//  sim.h —— 特斯拉报文模拟（喂 T2CAN / P4CAN 进入"有车"状态）
//
//  四个档案：
//    SIM_T2CAN  双路台架（A=BODY, C=PARTY），喂 T2CAN
//    SIM_P4CAN  ★ P4CAN 全流程（三路全帧，含 R79 / TLSSC / 灯光四项）
//    SIM_3CAN   三路隔离自检（A=CHASSIS, B=BODY, C=PARTY，各路线 ID 互不重叠）
//    SIM_OFF    停
//
//  总线编号是分析仪的物理口，不是特斯拉的逻辑名。三个档案的角色：
//    档案        BUS A          BUS B          BUS C
//    P4CAN       CHASSIS(0x399/0x3FD/0x331/0x24A/0x145/0x39D/0x118)
//                BODY   (0x3E9/0x249/0x3C2/0x273/0x3F5/0x3F6/0x118)
//                PARTY  (0x370/0x257/0x2B9/0x145)
//    3CAN        CHASSIS        BODY/VEH       PARTY
//
//  SIM_P4CAN 是唯一同时喂满 P4 固件全部观测点的档案；其余档案保持原样，
//  避免改动已经验收过的 !BENCH 判定。
// ============================================================

enum SimProfile : uint8_t { SIM_OFF = 0, SIM_T2CAN = 1, SIM_P4CAN = 2, SIM_3CAN = 3 };

// ---- 灯光手势序列（!SIMV,light=... 触发，跑完自动回 off）----
enum SimLightSeq : uint8_t {
  SIM_LIGHT_OFF = 0,
  SIM_LIGHT_STROBE = 1,   // 三次快拉 -> 远光爆闪启动
  SIM_LIGHT_STROBE_STOP = 2, // 再拉一次 -> 停止
  SIM_LIGHT_FOG = 3,      // 按住右滚轮 + 左滚轮下滚 -> 后雾灯 20 闪
  SIM_LIGHT_APBEAM = 4,   // 向前推一次 -> AP 强制远光开/关
};

struct SimState {
  uint8_t  profile = SIM_OFF;
  bool     running = false;
  uint32_t tick = 0;
  uint32_t lastMs = 0;
  uint32_t sent = 0;

  uint8_t  ap = 5;              // DAS_autopilotState (5 = NOA)
  uint8_t  hands = 0;           // DAS_autopilotHandsOnState
  uint8_t  handsOnLevel = 1;    // EPAS handsOnLevel
  uint16_t torqueRaw = 2050;    // 0.01 Nm/LSB, 2050 = 0 Nm
  uint16_t speedRaw = 0;        // kph（0x257 原始 9 位值）
  uint8_t  gear = 4;            // 4 = D
  uint8_t  systemState = 4;     // DI_systemState
  uint8_t  accState = 0;
  uint8_t  espMode = 1;
  float    accelPedal = 0;
  bool     brake = false;       // 0x145 / 0x39D 刹车
  bool     brakeHard = false;   // 0x145 d5>=38 / 0x39D d3>=81
  float    steerDeg = 0;
  float    speedLimitMph = 45;

  // ---- P4CAN 档案专用 ----
  uint8_t  alcState = 8;        // 0x399 DAS_autoLaneChangeState（8=READY）
  uint8_t  behavior24A = 0;     // 0x24A DAS_behaviorType（0 idle / 2 LEFT / 3 RIGHT）
  uint8_t  stalkDir = 0;        // 0x249 SCCM_highBeamStalkStatus（0 IDLE/1 PULL/2 PUSH）
  uint8_t  eapByte0 = 0x04;     // 0x331 DAS_autopilotConfig byte0（低 6 位≠0x1B，补丁才看得见）
  bool     highBeamLit = false; // 0x3F5 / 0x3F6 远光灯反馈
  uint8_t  lighting = SIM_LIGHT_OFF;
  uint8_t  lightPhase = 0;
  uint32_t lightMs = 0;
  uint8_t  fogRightHeld = 0;    // 0x3C2 d1 bit5..4（2 = 按住）
  int8_t   fogWheel = 0;        // 0x3C2 d2 六位有符号（<0 = 下滚）

  uint8_t counter399 = 0, counter39B = 0, counter370 = 0;
  uint8_t counter257 = 0, counter2B9 = 0, counter145 = 0, counter118 = 0;
  uint8_t counter3E9 = 0, counter249 = 0, counter3C2 = 0, counter273 = 0;
  uint8_t mux3FD = 1;           // 0x3FD MUX 轮转（0/1/2）
};

extern SimState gSim;

uint8_t teslaChecksum(uint16_t canId, const uint8_t *d);
// 0x249 SCCM 私有 CRC8 + 计数器异或表（与 P4 固件 leftStalkChecksumPure 同源）
uint8_t sccm249Checksum(const uint8_t frame[4], uint8_t counter);

const char *simProfileName(uint8_t p);
const char *simLightName(uint8_t s);
void simReset();
void simStart(uint8_t profile);
void simStop();
void simTick(uint32_t nowMs, void (*emit)(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d));

// ---- 基础帧（原有，T2CAN/3CAN 档案继续使用）----
void simBuild399(uint8_t *d);
void simBuild39B(uint8_t *d);
void simBuild389(uint8_t *d);
void simBuild370(uint8_t *d, uint16_t counter);
void simBuild257(uint8_t *d);
void simBuild2B9(uint8_t *d);
void simBuild118(uint8_t *d);
void simBuild145(uint8_t *d);

// ---- P4CAN 全流程档案专用帧 ----
void simBuild3FD(uint8_t *d, uint8_t mux);   // DAS_control / R79 + TLSSC
void simBuild331(uint8_t *d);                // DAS_autopilotConfig（TLSSC 恢复目标）
void simBuild24A(uint8_t *d);                // DAS_visualDebug（Auto Blinker 源）
void simBuild39D(uint8_t *d);                // IBST_status（刹车第二路）
void simBuild3E9(uint8_t *d);                // DAS_bodyControls（动态刹车 / AP 远光模板）
void simBuild249(uint8_t *d);                // SCCM_leftStalk（爆闪手势 / AP 远光）
void simBuild3C2(uint8_t *d);                // VCLEFT_SWITCH（后雾灯手势）
void simBuild273(uint8_t *d);                // UI_vehicleControl（后雾灯执行帧）
void simBuild3F5(uint8_t *d);                // VCFRONT_lighting（远光灯反馈）
void simBuild3F6(uint8_t *d);                // VCFRONT_lightStatus（远光灯第二路反馈）
