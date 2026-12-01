// ============================================================
//  sim.cpp —— 特斯拉车辆报文模拟（喂 T2CAN / P4CAN 进入"有车"状态）
//  帧定义严格取自 TeslaCAN信号库-talas9 2026.26.6.5 (Model3/ModelY)
//
//  四个档案见 sim.h。SIM_P4CAN 是新增的全流程档案：一次把 P4 固件
//  全部观测点喂满（AP 门控 / NAG / R79 / TLSSC / Auto Blinker / 灯光四项），
//  让 C3 不用真车就能跑完 P4 的功能验证。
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

// 0x249 SCCM 帧的私有校验：CRC8(poly 0x2F) 覆盖 (d1&0xF0, d2, d3, 0x00)，
// 再异或一个按计数器索引的表。与 P4 固件 leftStalkChecksumPure 同源，
// 任何一位不对 P4 都会把整帧丢掉 —— 爆闪/AP 远光全靠这条帧。
static const uint8_t SCCM249_CTR[16] = {
  0x9B, 0xE8, 0x2A, 0xD3, 0xD3, 0x83, 0x4C, 0x5E,
  0x3F, 0x5E, 0xE2, 0x28, 0x3A, 0x13, 0xAF, 0xCE
};

static uint8_t sccm249Crc8(const uint8_t *d, uint8_t n) {
  uint8_t crc = 0x00;
  for (uint8_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (uint8_t b = 0; b < 8; b++)
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x2F) : (uint8_t)(crc << 1);
  }
  return crc;
}

uint8_t sccm249Checksum(const uint8_t frame[4], uint8_t counter) {
  const uint8_t in[4] = {(uint8_t)(frame[1] & 0xF0), frame[2], frame[3], 0x00};
  return (uint8_t)(sccm249Crc8(in, 4) ^ SCCM249_CTR[counter & 0x0F]);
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

const char *simLightName(uint8_t s) {
  switch (s) {
    case SIM_LIGHT_STROBE:      return "strobe";
    case SIM_LIGHT_STROBE_STOP: return "strobe-stop";
    case SIM_LIGHT_FOG:         return "fog";
    case SIM_LIGHT_APBEAM:      return "apbeam";
    default:                    return "off";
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
  gSim.alcState = 8;
  gSim.behavior24A = 0;
  gSim.stalkDir = 0;
  gSim.eapByte0 = 0x04;
  gSim.mux3FD = 1;
  gSim.counter399 = 0;
  gSim.counter39B = 0;
  gSim.counter370 = 0;
  gSim.counter257 = 0;
  gSim.counter2B9 = 0;
  gSim.counter145 = 0;
  gSim.counter118 = 0;
  gSim.counter3E9 = 0;
  gSim.counter249 = 0;
  gSim.counter3C2 = 0;
  gSim.counter273 = 0;
}

// ---------------- 帧构造 ----------------
// 0x399 DAS_status (CHASSIS)
//   DAS_autopilotState         @0 |4
//   DAS_autopilotHandsOnState  @42|4
//   DAS_statusCounter          @52|4
//   DAS_autoLaneChangeState    @54|5  (d5 bit6..7 + d6 bit0..2)
//   DAS_statusChecksum         @56|8
void simBuild399(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 0, 4, gSim.ap & 0x0F);
  setBitsLE(d, 42, 4, gSim.hands & 0x0F);
  setBitsLE(d, 52, 4, gSim.counter399 & 0x0F);
  setBitsLE(d, 54, 5, gSim.alcState & 0x1F);
  d[7] = teslaChecksum(0x399, d);
}

// 0x39B DAS_status2 (BODY legacy 路由，T2CAN TSL9 注入源)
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
//   DI_vehicleSpeed @12|12 Intel: d1 bits4..7 + d2 (factor 0.08, offset -40)
//   DI_uiSpeed      @24|9  → d3
//   counter @8|4, checksum @0|8   <-- 校验在 byte0！
// 注意：旧版把 vehicleSpeed 放在 @24|9，与 P4/T2CAN 的解码器不一致，
// 会让对端把车速读成 615 km/h。这里按 Intel bit12 的正确定义重写。
void simBuild257(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 8, 4, gSim.counter257 & 0x0F);
  setBitsLE(d, 24, 9, gSim.speedRaw & 0x1FF);
  uint32_t vs = (uint32_t)((gSim.speedRaw + 40.0f) / 0.08f + 0.5f);
  if (vs > 0x0FFFu) vs = 0x0FFFu;
  setBitsLE(d, 12, 12, vs & 0x0FFF);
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

// 0x118 DI_systemStatus: gear @21|3, systemState @16|3, accelPedalPos @32|8 scale0.4
void simBuild118(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 8, 4, gSim.counter118 & 0x0F);
  setBitsLE(d, 16, 3, gSim.systemState & 0x07);
  setBitsLE(d, 21, 3, gSim.gear & 0x07);
  setBitsLE(d, 32, 8, (uint32_t)(gSim.accelPedal / 0.4f + 0.5f) & 0xFF);
  d[0] = teslaChecksum(0x118, d);
}

// 0x145 ESP_status (CHASSIS): 刹车位按 P4/T2CAN 的 DBC 定义
//   ESP_brakeApply @51|1 → d3 (0x48) bit6 —— 旧版写在 bit20，对端读不到
//   ESP_brakeRodTravel @40|8 → d5，>= 38 判「深踩」
void simBuild145(uint8_t *d) {
  memset(d, 0, 8);
  setBitsLE(d, 8, 4, gSim.counter145 & 0x0F);
  setBitsLE(d, 12, 2, gSim.espMode & 0x03);
  if (gSim.brake) d[3] |= 0x40;
  d[5] = gSim.brake ? (gSim.brakeHard ? 90u : 40u) : 0u;
  d[0] = teslaChecksum(0x145, d);
}

// ============================================================
//  SIM_P4CAN 全流程档案专用帧
// ============================================================

// 0x331 DAS_autopilotConfig (CHASSIS) —— TLSSC 恢复的读-改-重发目标。
// P4 把 d0 低 6 位改成 0x1B；这里故意给一个不同值，补丁才有可观测差异。
void simBuild331(uint8_t *d) {
  memset(d, 0, 8);
  d[0] = gSim.eapByte0;
}

// 0x3FD DAS_control (CHASSIS) —— R79 的模板来源 + TLSSC 的 mux0 载体。
//   d0 bit0..2 = MUX（0 / 1 / 2 轮转，1 才是 R79 的 mux1 模板）
//   mux0 的 bit38/39 是 TLSSC 红绿灯控制位
void simBuild3FD(uint8_t *d, uint8_t mux) {
  memset(d, 0, 8);
  setBitsLE(d, 0, 3, mux & 0x07u);
  if (mux == 1u) {
    // mux1：所有位保持 0，P4 只做 bit18/19/47 改写，其余原样透传。
    d[5] = 0x00;
  }
}

// 0x24A DAS_visualDebug (CHASSIS) —— Auto Blinker 的规划器请求源。
//   d7 bit0..1 = DAS_behaviorType（0 IDLE / 2 LEFT / 3 RIGHT）
void simBuild24A(uint8_t *d) {
  memset(d, 0, 8);
  d[7] = (uint8_t)(gSim.behavior24A & 0x03u);
}

// 0x39D IBST_status (CHASSIS) —— 刹车第二路（dlc 必须是 5，P4 只认 5）
//   d2 bit1 = brake, d3 >= 81 = 深踩
void simBuild39D(uint8_t *d) {
  memset(d, 0, 5);
  if (gSim.brake) d[2] |= 0x02;
  d[3] = gSim.brake ? (gSim.brakeHard ? 120u : 60u) : 0u;
}

// 0x3E9 DAS_bodyControls (BODY) —— 动态刹车灯 / AP 强制远光的模板
//   d1 bit3..4 = DAS_highLowBeamDecision
//   d2 bit6    = DAS_dynamicBrakeLightRequest
//   d3 bit0    = DAS_ahlbOverride
//   d6 bit4..7 = 滚动计数器, d7 = 特斯拉加法校验
// d0 的低半字节是双闪请求，绝不能乱写 —— 这里恒为 0。
void simBuild3E9(uint8_t *d) {
  memset(d, 0, 8);
  d[6] = (uint8_t)((gSim.counter3E9 & 0x0F) << 4);
  d[7] = teslaChecksum(0x3E9, d);
}

// 0x249 SCCM_leftStalk (BODY, dlc 4) —— 爆闪 / AP 强制远光的手势源
//   d1 bit4..5 = SCCM_highBeamStalkStatus（0 IDLE / 1 PULL / 2 PUSH）
//   d1 bit0..3 = 滚动计数器, d0 = 私有 CRC
void simBuild249(uint8_t *d) {
  memset(d, 0, 4);
  const uint8_t ctr = gSim.counter249 & 0x0F;
  d[1] = (uint8_t)(((gSim.stalkDir & 0x03u) << 4) | ctr);
  d[0] = sccm249Checksum(d, ctr);
}

// 0x3C2 VCLEFT_SWITCH (BODY, mux1) —— 后雾灯手势（按住右滚轮 + 左滚轮下滚）
//   d0 bit0..1 = MUX（1）, d1 bit4..5 = 右滚轮按键（2 = 按下）
//   d2 低 6 位 = 左滚轮六位有符号刻度（负 = 下滚）
void simBuild3C2(uint8_t *d) {
  memset(d, 0, 8);
  d[0] = 1u;  // MUX1
  d[1] = (uint8_t)(((gSim.fogRightHeld & 0x03u) << 4));
  d[2] = (uint8_t)((uint8_t)gSim.fogWheel & 0x3Fu);
}

// 0x273 UI_vehicleControl (BODY) —— 后雾灯执行帧
//   d2 bit7 = 后雾灯请求；d0 原样透传（写它会误触发附件上电）
void simBuild273(uint8_t *d) {
  memset(d, 0, 8);
  if (gSim.highBeamLit) d[2] |= 0x80;
}

// 0x3F5 VCFRONT_lighting (BODY) —— 远光灯状态反馈（只读）
//   d3 bit4..5 = VCFRONT_highBeamControlState（0 IDLE /1 INTERMITTENT /2 LATCHED /3 DAS_AUTO）
//   d4 bit4..5 = 两个功能位（远光实际是否点亮）
// 载荷形状取自实车抓包：灭 00 19 19 08 84 04 00 00 / 亮 00 19 19 18 94 04 00 00
void simBuild3F5(uint8_t *d) {
  static const uint8_t off[8] = {0x00, 0x19, 0x19, 0x08, 0x84, 0x04, 0x00, 0x00};
  static const uint8_t on[8]  = {0x00, 0x19, 0x19, 0x18, 0x94, 0x04, 0x00, 0x00};
  memcpy(d, gSim.highBeamLit ? on : off, 8);
}

// 0x3F6 VCFRONT_lightStatus (BODY) —— 第二路远光灯反馈（只读）
//   d0 bit5..4 = 左灯, bit7..6 = 右灯（0 OFF / 1 ON / 2 FAULT / 3 SNA）
// 实车抓包：灭 05 00 00 14 B6 14 00 00 / 亮 55 00 00 14 B6 14 00 00
void simBuild3F6(uint8_t *d) {
  static const uint8_t off[8] = {0x05, 0x00, 0x00, 0x14, 0xB6, 0x14, 0x00, 0x00};
  static const uint8_t on[8]  = {0x55, 0x00, 0x00, 0x14, 0xB6, 0x14, 0x00, 0x00};
  memcpy(d, gSim.highBeamLit ? on : off, 8);
}

// ============================================================
//  灯光手势序列 —— 把「人做的动作」变成总线上的电平变化
// ============================================================
// P4 的爆闪靠 0x249 的 PULL 上升沿计数（40 ms 去抖、3 秒窗口、三次起爆），
// AP 强制远光靠 PUSH 上升沿，后雾灯是 0x3C2 的瞬时电平。这里按时序推进。
static void simLightingTick(uint32_t nowMs) {
  if (gSim.lighting == SIM_LIGHT_OFF) return;
  if (gSim.lightMs == 0) { gSim.lightMs = nowMs ? nowMs : 1u; gSim.lightPhase = 0; return; }
  const uint32_t el = nowMs - gSim.lightMs;

  switch (gSim.lighting) {
    case SIM_LIGHT_STROBE:
    case SIM_LIGHT_STROBE_STOP: {
      // P4 侧：40 ms 边沿去抖、3 秒窗口、三次 PULL 起爆。
      // 这里用 400 ms 一格（PULL 400 / IDLE 400），三次 PULL 在 2.4 s 内完成，
      // 既远大于 40 ms 去抖，也留出余量给 100 ms 的帧周期采样到每个电平。
      const uint8_t pulls = (gSim.lighting == SIM_LIGHT_STROBE) ? 3u : 1u;
      const uint32_t step = 400u;
      const uint8_t phase = (uint8_t)(el / step);
      if (phase >= (uint8_t)(pulls * 2u)) {
        gSim.stalkDir = 0; gSim.lighting = SIM_LIGHT_OFF;
        gSim.lightPhase = 0; gSim.lightMs = 0;
        return;
      }
      gSim.stalkDir = (phase & 1u) ? 1u : 0u;           // 奇格 PULL，偶格 IDLE
      gSim.lightPhase = phase;
      return;
    }
    case SIM_LIGHT_APBEAM: {
      // 一次 PUSH（保持 200 ms 再松手），P4 认上升沿。
      gSim.stalkDir = (el < 200u) ? 2u : 0u;
      if (el >= 600u) { gSim.stalkDir = 0; gSim.lighting = SIM_LIGHT_OFF;
                        gSim.lightMs = 0; }
      return;
    }
    case SIM_LIGHT_FOG: {
      // 后雾灯手势是瞬时电平：按住右滚轮的同时左滚轮向下，保持 300 ms。
      if (el < 300u) { gSim.fogRightHeld = 2u; gSim.fogWheel = -1; }
      else { gSim.fogRightHeld = 0u; gSim.fogWheel = 0;
             gSim.lighting = SIM_LIGHT_OFF; gSim.lightMs = 0; }
      return;
    }
    default:
      gSim.lighting = SIM_LIGHT_OFF;
      return;
  }
}

// ---------------- 主循环 ----------------
void simStart(uint8_t profile) {
  gSim.profile = profile;
  gSim.running = (profile != SIM_OFF);
  gSim.tick = 0;
  gSim.lastMs = 0;
  gSim.sent = 0;
  gSim.lighting = SIM_LIGHT_OFF;
  gSim.lightPhase = 0;
  gSim.lightMs = 0;
  gSim.stalkDir = 0;
  gSim.fogRightHeld = 0;
  gSim.fogWheel = 0;
}

void simStop() {
  gSim.running = false;
  gSim.profile = SIM_OFF;
  gSim.lighting = SIM_LIGHT_OFF;
  gSim.stalkDir = 0;
  gSim.fogRightHeld = 0;
  gSim.fogWheel = 0;
}

#define EMIT_B(b, id, data) do { if (EMIT_OK(b)) { emit((b), (id), 8, (data)); gSim.sent++; } } while (0)
#define EMIT_N(b, id, dlc, data) do { if (EMIT_OK(b)) { emit((b), (id), (dlc), (data)); gSim.sent++; } } while (0)

void simTick(uint32_t nowMs, void (*emit)(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d)) {
  if (!gSim.running || !emit) return;
  // 只往真正启用的通道发；单 MCP 拓扑下 BUS B 会被跳过
  #define EMIT_OK(b) (gBus[(b)] && gBus[(b)]->enabled)
  // SIM_P4CAN 为主档：20 ms（50 Hz）；T2CAN/3CAN 保持原有节奏
  uint32_t period = (gSim.profile == SIM_T2CAN) ? 20
                  : (gSim.profile == SIM_3CAN ? 20 : 20);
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
  gSim.counter3E9 = (uint8_t)((gSim.counter3E9 + 1) & 0x0F);
  gSim.counter249 = (uint8_t)((gSim.counter249 + 1) & 0x0F);
  gSim.counter3C2 = (uint8_t)((gSim.counter3C2 + 1) & 0x0F);
  gSim.counter273 = (uint8_t)((gSim.counter273 + 1) & 0x0F);

  simLightingTick(nowMs);

  uint8_t d[8];

  // ════════════════════════════════════════════════════════
  //  SIM_P4CAN：三路全帧，一次喂满 P4 固件的全部观测点
  //    BUS A → P4 CAN2 CHASSIS
  //    BUS B → P4 CAN1 BODY
  //    BUS C → P4 CAN3 PARTY
  // ════════════════════════════════════════════════════════
  if (gSim.profile == SIM_P4CAN) {
    // 连发纪律（实测踩过的坑）：MCP2515 只有 3 个 TXB，同一 tick 里往同一路
    // 连塞 6 帧会触发驱动的强制回收（wr(TXBCTRL,0x03) 中止在发的帧），
    // 夹在中间那帧被静默丢掉 —— 表现为「某个 ID 永远上不了总线」。
    // 所以这里严格做到：每路每 tick 只发 1 帧。
    // tick = 10 ms、10 拍 = 100 ms，正好复刻实车 10 Hz 的帧节奏。
    const uint8_t t = (uint8_t)(gSim.tick % 10u);

    // ── CHASSIS（BUS A）—— 每拍 1 帧，均 100 ms 周期 ──────
    switch (t) {
      case 0: simBuild399(d); EMIT_B(0, 0x399, d); break;           // AP 门控 / ALC
      case 1: simBuild145(d); EMIT_B(0, 0x145, d); break;           // 刹车 A
      case 2: simBuild118(d); EMIT_B(0, 0x118, d); break;           // 挡位
      case 3: simBuild24A(d); EMIT_B(0, 0x24A, d); break;           // Auto Blinker
      case 4: {                                                      // R79 模板 / TLSSC
        simBuild3FD(d, gSim.mux3FD); EMIT_B(0, 0x3FD, d);
        gSim.mux3FD = (uint8_t)((gSim.mux3FD + 1u) % 3u);
        break;
      }
      case 5: simBuild399(d); EMIT_B(0, 0x399, d); break;           // 0x399 双倍密度
      case 6: simBuild39D(d); EMIT_N(0, 0x39D, 5, d); break;        // 刹车 B
      case 7: simBuild331(d); EMIT_B(0, 0x331, d); break;           // TLSSC 恢复源
      case 8: simBuild389(d); EMIT_B(0, 0x389, d); break;           // 限速
      case 9: memset(d, 0, 8); d[5] = 0x02; EMIT_B(0, 0x3F8, d); break; // SPR 空闲
      default: break;
    }

    // ── BODY（BUS B）—— 每拍 1 帧 ─────────────────────────
    switch (t) {
      case 0: simBuild249(d); EMIT_N(1, 0x249, 4, d); break;        // 爆闪 / AP 远光手势
      case 1: simBuild3C2(d); EMIT_B(1, 0x3C2, d); break;           // 后雾灯手势
      case 2: simBuild3E9(d); EMIT_B(1, 0x3E9, d); break;           // 动态刹车 / AP 远光模板
      case 3: simBuild3F5(d); EMIT_B(1, 0x3F5, d); break;           // 远光反馈
      case 4: simBuild273(d); EMIT_B(1, 0x273, d); break;           // 后雾灯执行帧
      case 5: simBuild249(d); EMIT_N(1, 0x249, 4, d); break;        // 0x249 双倍密度
      case 6: simBuild3F6(d); EMIT_B(1, 0x3F6, d); break;           // 远光反馈 2
      case 7: simBuild3C2(d); EMIT_B(1, 0x3C2, d); break;           // 0x3C2 双倍密度
      case 8: simBuild3E9(d); EMIT_B(1, 0x3E9, d); break;
      case 9: simBuild3F5(d); EMIT_B(1, 0x3F5, d); break;
      default: break;
    }

    // ── PARTY（BUS C）—— 每拍 1 帧 ────────────────────────
    switch (t) {
      case 0: simBuild370(d, gSim.counter370); EMIT_B(2, 0x370, d); break; // EPAS 扭矩
      case 1: simBuild257(d); EMIT_B(2, 0x257, d); break;           // 车速
      case 2: simBuild2B9(d); EMIT_B(2, 0x2B9, d); break;           // DAS_control
      case 3: simBuild145(d); EMIT_B(2, 0x145, d); break;           // ESP
      case 4: simBuild370(d, gSim.counter370); EMIT_B(2, 0x370, d); break;
      case 5: simBuild370(d, gSim.counter370); EMIT_B(2, 0x370, d); break;
      case 6: simBuild257(d); EMIT_B(2, 0x257, d); break;
      case 7: simBuild2B9(d); EMIT_B(2, 0x2B9, d); break;
      case 8: simBuild370(d, gSim.counter370); EMIT_B(2, 0x370, d); break;
      case 9: simBuild145(d); EMIT_B(2, 0x145, d); break;
      default: break;
    }
    return;
  }

  // ════════════════════════════════════════════════════════
  //  原有档案（T2CAN / 3CAN）—— 行为保持不变
  // ════════════════════════════════════════════════════════

  // BUS A: 0x399 (AP 门) + 0x39B (TSL9 源)，每周期都发
  if (EMIT_OK(0)) { simBuild399(d); emit(0, 0x399, 8, d); gSim.sent++; }
  if (EMIT_OK(0)) { simBuild39B(d); emit(0, 0x39B, 8, d); gSim.sent++; }
  if (gSim.tick % 5 == 0 && EMIT_OK(0)) { simBuild389(d); emit(0, 0x389, 8, d); gSim.sent++; }

  // BUS C: EPAS 扭矩 + 车速 + ACC + ESP（PARTY 总线）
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
