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
#if MCP_COUNT == 1
  if (gBus[1]) {
    // 先探测是否真的装了第二片：装了就不强行关
    extern bool busProbeSecondChip();
    if (!busProbeSecondChip()) {
      gBus[1]->enabled = false;
      gBus[1]->present = false;
      gBus[1]->ok = false;
    }
  }
#endif
}