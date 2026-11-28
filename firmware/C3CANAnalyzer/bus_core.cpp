#include "bus.h"
#include <SPI.h>


CanBus *gBus[3] = {nullptr, nullptr, nullptr};

const char *busName(uint8_t b) {
  switch (b) { case 0: return "A"; case 1: return "B"; case 2: return "C"; }
  return "?";
}

uint8_t busIndexFromChar(char c) {
  switch (c) {
    case 'A': case 'a': return 0;
    case 'B': case 'b': return 1;
    case 'C': case 'c': return 2;
  }
  return 0xFF;
}

const char *busKindName(uint8_t b) {
  if (b > 2 || !gBus[b]) return "none";
  return gBus[b]->driverName();
}

void busUpdateRates(uint32_t nowMs) {
  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    if (!b) continue;
    if (nowMs - b->rateMs < 1000) continue;
    uint32_t dt = nowMs - b->rateMs;
    b->rxRate = (b->st.rx - b->rxPrev) * 1000UL / dt;
    b->txRate = (b->st.tx - b->txPrev) * 1000UL / dt;
    b->rxPrev = b->st.rx;
    b->txPrev = b->st.tx;
    b->rateMs = nowMs;
    // 占用率: 每帧平均约 (47 + 8*dlc) bit + 填充余量 ≈ 130 bit
    uint32_t bits = (b->rxRate + b->txRate) * 130UL;
    b->loadPermille = b->bitrate ? (bits * 1000UL / b->bitrate) : 0;
    if (b->loadPermille > 1000) b->loadPermille = 1000;
  }
}

void busInitAll() {
  extern void busRegisterMcp();
  extern void busRegisterTwai();
  // MCP2515 共享 SPI 总线；CS 由各自驱动控制
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);
  SPI.setFrequency(8000000);
  busRegisterMcp();
  busRegisterTwai();
}

// 按编译期拓扑配置把不该采的通道关掉（运行期可 !BUS,x,on 覆盖）
void busApplyTopology() {
  if (!gBus[1]) return;
#if MCP_COUNT == 1
  // 声明只有一片：先探测是否真的多装了，装了就不强行关（现场临时加片也能用）
  extern bool busProbeSecondChip();
  bool present = busProbeSecondChip();
  if (!present) {
    gBus[1]->enabled = false;
    gBus[1]->present = false;
    gBus[1]->ok = false;
  }
#else
  // 声明两片：如果第二片其实没装/没接线，不要报"ok"，让状态一眼看得出
  if (!gBus[1]->present) {
    gBus[1]->enabled = false;
    gBus[1]->ok = false;
  }
#endif
}

// 3CAN 全量上电：三路都按给定波特率重建。
// 与 appInit 的区别：这里会重新探测片数、按拓扑决定是否打开 B，
// 上位机"重建三路"按钮走的就是这个入口。
void busBringUpAll(uint32_t bitrate) {
  if (!bitrate) bitrate = DEF_BITRATE;
  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    if (!b) continue;
    b->garbage = false;
    b->st.rxNoise = 0;
    b->enabled = true;
    b->begin(bitrate);
    b->rateMs = millis();
  }

  // 冷启动重试：MCP2515 模块上电比 MCU 慢（尤其是 5V 供电的成品板），
  // 第一次 begin() 常常判"不在位"，直接导致 3CAN 缺一路、而且不会自己恢复。
  // 这里给两片 MCP 各补最多 4 次机会（总等待 < 200ms，不影响开机时间）。
  for (int round = 0; round < 4; round++) {
    bool anyMissing = false;
    for (int i = 0; i < 2; i++) {
      CanBus *b = gBus[i];
      if (!b) continue;
      if (b->present) continue;
      anyMissing = true;
      delay(45);
      b->garbage = false;
      b->st.rxNoise = 0;
      b->enabled = true;
      b->begin(bitrate);
      b->rateMs = millis();
    }
    if (!anyMissing) break;
  }

  busApplyTopology();
}

uint32_t busCountActive() {
  uint32_t n = 0;
  for (int i = 0; i < 3; i++)
    if (gBus[i] && gBus[i]->enabled && gBus[i]->ok) n++;
  return n;
}
