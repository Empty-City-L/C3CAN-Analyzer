// ============================================================
//  sim.cpp —— 特斯拉车辆报文模拟（喂 T2CAN / P4CAN 进入"有车"状态）
//  帧定义严格取自 TeslaCAN信号库-talas9 2026.26.6.5 (Model3/ModelY)
// ============================================================
#include "sim.h"
#include "bus.h"
#include <esp_timer.h>

SimState gSim;

// Tesla 私有校验: (id>>8)+(id&0xFF)+sum(data[0..6]) & 0xFF
uint8_t teslaChecksum(uint16_t canId, const uint8_t *d) {
  uint16_t s = (uint16_t)(canId >> 8) + (uint16_t)(canId & 0xFFu);
  for (uint8_t i = 0; i < 7; i++) s += d[i];
  return (uint8_t)s;
}

static inline void setBitsLE(uint8_t *d, uint16_t start, uint8_t len, uint32_t v) {
  // Intel / little-endian 位布局: bit0 = d[0] bit0，按 LSB-first 连续
  for (uint8_t i = 0; i < len; i++) {
    uint16_t bit = start + i;
    uint8_t mask = (uint8_t)(1u << (bit & 7));
    if ((v >> i) & 1u) d[bit >> 3] |= mask;
    else d[bit >> 3] &= (uint8_t)~mask;
  }
}

static inline uint32_t getBitsLE(const uint8_t *d, uint16_t start, uint8_t len) {
  uint32_t v = 0;
  for (uint8_t i = 0; i < len; i++) {
    uint16_t bit = start + i;
    if ((d[bit >> 3] >> (bit & 7)) & 1u) v |= (1u << i);
  }
  return v;
}

const char *simProfileName(uint8_t p) {
  switch (p) {
    case SIM_T2CAN: return "t2can";
    case SIM_P4CAN: return "p4can";
    case SIM_3CAN:  return "3can";
    default:        return "off";
  }
}

void simReset() {
  gSim = SimState();
  gSim.profile = SIM_OFF;
  gSim.ap = 5;
  gSim.hands = 0;
  gSim.torqueRaw = 2050;      // 0 Nm，每 LSB = 0.01 Nm
  gSim.speedRaw = 0;
  gSim.gear = 4;              // D
  gSim.accelPedal = 0;
  gSim.brake = 0;
  gSim.steerDeg = 0;
  gSim.counter399 = 0;
  gSim.counter39B = 0;
  gSim.counter370 = 0;
  gSim.counter257 = 0;
  gSim.counter2B9 = 0;
  gSim.counter145 = 0;
  gSim.counter118 = 0;
}

// ---------------- 帧构造 ----------------
// 0x399 DAS_status (CHASSIS)
//   DAS_autopilotState        @0 |4
//   DAS_autopilotHandsOnState @42|4
//   DAS_statusCounter         @52|4
//   DAS_statusChecksum        @56|8
void simBuild399(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 0, 4, gSim.ap & 0x0F);
  setBitsLE(d, 42, 4, gSim.hands & 0x0F);
  setBitsLE(d, 52, 4, gSim.counter399 & 0x0F);
  d[7] = teslaChecksum(0x399, d);
}

// 0x39B DAS_status2 (BODY legacy 路由，T2CAN TSL9 注入源)
//   结构与 0x399 对齐：AP @0|4，handsOn @42|4，counter @52|4，checksum @56|8
void simBuild39B(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 0, 4, gSim.ap & 0x0F);
  setBitsLE(d, 42, 4, gSim.hands & 0x0F);
  setBitsLE(d, 52, 4, gSim.counter39B & 0x0F);
  d[7] = teslaChecksum(0x39B, d);
}

// 0x389 DAS_status2 (CHASSIS 真身): accSpeedLimit @0|9 scale 0.4 mph
void simBuild389(uint8_t *d) {
  memset(d, 0, 8);
  uint32_t lim = (uint32_t)(gSim.speedLimitMph / 0.4f + 0.5f);
  setBitsLE(d, 0, 9, lim & 0x1FF);
  setBitsLE(d, 52, 4, gSim.counter399 & 0x0F);
  d[7] = teslaChecksum(0x389, d);
}

// 0x370 EPAS3S_sysStatus (CHASSIS) / EPAS3P_sysStatus (PARTY)
//   EPAS3S_torsionBarTorque @19|12 Motorola(!) scale 0.01 offset -20.5
//   EPAS3S_handsOnLevel     @38|2
//   counter @48|4, checksum @56|8
// 这里用 LE 写法表达同一物理量：Torque raw = (Nm + 20.5)/0.01
// 注意 DBC 里 19|12@0 是 Motorola，起始位 19 表示 MSB 在 bit19；
// 为与 T2CAN 解码一致，采用与 T2CAN 相同的 LE 落位（byte2[低4位..]+byte3）。
void simBuild370(uint8_t *d, uint16_t counter) {
  memset(d, 0, 8);
  uint32_t raw = gSim.torqueRaw & 0x0FFF;
  // byte2 bit0..3 = raw 高 4 位，byte3 = raw 低 8 位（与 C3VehicleSim 一致）
  d[2] = (uint8_t)((d[2] & 0xF0) | ((raw >> 8) & 0x0F));
  d[3] = (uint8_t)(raw & 0xFF);
  setBitsLE(d, 38, 2, gSim.handsOnLevel & 0x03);
  setBitsLE(d, 48, 4, counter & 0x0F);
  d[7] = teslaChecksum(0x370, d);
}

// 0x257 DI_speed (PARTY)
//   DI_uiSpeed @24|9 (kph)
//   DI_vehicleSpeed @43|13 scale 0.08 offset -40
//   counter @8|4, checksum @0|8  <-- 注意: DI_speed 校验在 byte0！
void simBuild257(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 8, 4, gSim.counter257 & 0x0F);
  setBitsLE(d, 24, 9, gSim.speedRaw & 0x1FF);
  uint32_t vs = (uint32_t)((gSim.speedRaw + 40.0f) / 0.08f + 0.5f);
  setBitsLE(d, 43, 13, vs & 0x1FFF);
  d[0] = teslaChecksum(0x257, d);
}

// 0x2B9 DAS_control (PARTY): setSpeed @0|12 scale 0.1, accState @12|4
void simBuild2B9(uint8_t *d) {
  memset(d, 0, 8);
  uint32_t sp = (uint32_t)(gSim.speedRaw * 10.0f);
  setBitsLE(d, 0, 12, sp & 0xFFF);
  setBitsLE(d, 12, 4, gSim.accState & 0x0F);
  setBitsLE(d, 53, 3, gSim.counter2B9 & 0x07);
  d[7] = teslaChecksum(0x2B9, d);
}

// 0x118 DI_systemStatus (VEH): gear @21|3, systemState @16|3, accelPedalPos @32|8 scale0.4
void simBuild118(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 8, 4, gSim.counter118 & 0x0F);
  setBitsLE(d, 16, 3, gSim.systemState & 0x07);
  setBitsLE(d, 21, 3, gSim.gear & 0x07);
  setBitsLE(d, 32, 8, (uint32_t)(gSim.accelPedal / 0.4f + 0.5f) & 0xFF);
  d[0] = teslaChecksum(0x118, d);
}

// 0x145 ESP_status (PARTY): espModeActive @12|2, brakeApply @31|1
void simBuild145(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 8, 4, gSim.counter145 & 0x0F);
  setBitsLE(d, 12, 2, gSim.espMode & 0x03);
  setBitsLE(d, 20, 1, gSim.brake ? 1 : 0);   // espLampFlash 位借用作刹车提示
  d[0] = teslaChecksum(0x145, d);
}

// ---------------- 主循环 ----------------
void simStart(uint8_t profile) {
  gSim.profile = profile;
  gSim.running = (profile != SIM_OFF);
  gSim.tick = 0;
  gSim.lastMs = 0;
  gSim.sent = 0;
}

void simStop() {
  gSim.running = false;
  gSim.profile = SIM_OFF;
}

void simTick(uint32_t nowMs, void (*emit)(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d)) {
  if (!gSim.running || !emit) return;
  // 只往真正启用的通道发；单 MCP 拓扑下 BUS B 会被跳过
  #define EMIT_OK(b) (gBus[(b)] && gBus[(b)]->enabled)
  // T2CAN 50Hz / P4CAN 100Hz / 3CAN 50Hz（三路同时，总量约 3 倍）
  uint32_t period = (gSim.profile == SIM_T2CAN) ? 20
                  : (gSim.profile == SIM_3CAN ? 20 : 10);
  if (gSim.lastMs && (nowMs - gSim.lastMs) < period) return;
  gSim.lastMs = nowMs;
  gSim.tick++;

  gSim.counter399 = (uint8_t)((gSim.counter399 + 1) & 0x0F);
  gSim.counter39B = (uint8_t)((gSim.counter39B + 1) & 0x0F);
  gSim.counter257 = (uint8_t)((gSim.counter257 + 1) & 0x0F);
  gSim.counter2B9 = (uint8_t)((gSim.counter2B9 + 1) & 0x07);
  gSim.counter145 = (uint8_t)((gSim.counter145 + 1) & 0x0F);
  gSim.counter118 = (uint8_t)((gSim.counter118 + 1) & 0x0F);
  gSim.counter370 = (uint8_t)((gSim.counter370 + 1) & 0x0F);

  uint8_t d[8];

  // BUS A: 0x399 (AP 门) + 0x39B (TSL9 源)，每周期都发
  if (EMIT_OK(0)) { simBuild399(d); emit(0, 0x399, 8, d); gSim.sent++; }
  if (EMIT_OK(0)) { simBuild39B(d); emit(0, 0x39B, 8, d); gSim.sent++; }
  if (gSim.tick % 5 == 0 && EMIT_OK(0)) { simBuild389(d); emit(0, 0x389, 8, d); gSim.sent++; }

  // BUS C: EPAS 扭矩 + 车速 + ACC + ESP（PARTY 总线）
  // 3CAN 台架必须让 C 也有流量，否则"三路都在跑"根本验不出来
  if (gSim.profile == SIM_T2CAN || gSim.profile == SIM_3CAN) {
    if (EMIT_OK(2)) { simBuild370(d, gSim.counter370); emit(2, 0x370, 8, d); gSim.sent++; }
    if (gSim.tick % 5 == 0 && EMIT_OK(2)) { simBuild257(d); emit(2, 0x257, 8, d); gSim.sent++; }
    if (gSim.tick % 10 == 0) {
      if (EMIT_OK(2)) { simBuild2B9(d); emit(2, 0x2B9, 8, d); gSim.sent++; }
      if (EMIT_OK(2)) { simBuild145(d); emit(2, 0x145, 8, d); gSim.sent++; }
    }
  }

  // BUS B: 车身帧（VEH）
  if (gSim.tick % 10 == 0 && EMIT_OK(1)) {
    simBuild118(d); emit(1, 0x118, 8, d); gSim.sent++;
    simBuild145(d); emit(1, 0x145, 8, d); gSim.sent++;
    // 占位帧也要带正确校验，否则上位机按特斯拉校验规则一算就标红（BAD）
    memset(d, 0, 8); d[7] = teslaChecksum(0x3E9, d); emit(1, 0x3E9, 8, d); gSim.sent++;
    memset(d, 0, 8); d[7] = teslaChecksum(0x3F5, d); emit(1, 0x3F5, 8, d); gSim.sent++;
    memset(d, 0, 8); d[7] = teslaChecksum(0x2E1, d); emit(1, 0x2E1, 8, d); gSim.sent++;
  }

  // 3CAN 档案：三路都要有稳定流量，且各路线上的 ID 集合互不重叠，
  // 这样台架自检才能靠"某路出现了别路专属 ID"判定串线。
  if (gSim.profile == SIM_3CAN) {
    if (EMIT_OK(1)) { simBuild118(d); emit(1, 0x118, 8, d); gSim.sent++; }
    if (gSim.tick % 4 == 0 && EMIT_OK(1)) {
      simBuild145(d); emit(1, 0x145, 8, d); gSim.sent++;
    }
    if (gSim.tick % 5 == 0 && EMIT_OK(1)) {
      uint8_t z[8];
      memset(z, 0, 8);
      z[7] = teslaChecksum(0x3E9, z); emit(1, 0x3E9, 8, z); gSim.sent++;
      memset(z, 0, 8); z[7] = teslaChecksum(0x3F5, z); emit(1, 0x3F5, 8, z); gSim.sent++;
      memset(z, 0, 8); z[7] = teslaChecksum(0x2E1, z); emit(1, 0x2E1, 8, z); gSim.sent++;
    }
  }
}