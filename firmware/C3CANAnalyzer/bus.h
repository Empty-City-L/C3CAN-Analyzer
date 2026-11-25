// ============================================================
//  bus.h —— 三路 CAN 统一驱动接口
//    BUS A / B : MCP2515（共享 SPI，独立 CS）
//    BUS C     : ESP32-C3 原生 TWAI
// ============================================================
#pragma once
#include <Arduino.h>
#include "cfg.h"
#include "frame.h"

enum BusMode : uint8_t {
  BUSMODE_NORMAL   = 0,
  BUSMODE_LISTEN   = 1,   // 只听（不影响总线）
  BUSMODE_LOOPBACK = 2,
  BUSMODE_ONESHOT  = 3,   // 单次发送，不自动重传
};

struct BusStats {
  uint32_t rx = 0, tx = 0, txFail = 0;
  uint32_t rxOverrun = 0, busOff = 0, errWarn = 0;
  uint32_t rxNoise = 0;      // 判定为无效/毛刺而丢弃的帧
  uint32_t queueFlush = 0;   // 发送队列满而强制清空的次数
  uint8_t  tec = 0, rec = 0, eflg = 0;
  uint32_t lastErrMs = 0;
};

class CanBus {
public:
  virtual ~CanBus() {}
  virtual bool begin(uint32_t bitrate) = 0;
  virtual bool setBitrate(uint32_t bitrate) = 0;
  virtual bool setMode(uint8_t mode) = 0;
  virtual bool setFilter(uint32_t id, uint32_t mask) = 0;
  virtual bool send(uint32_t id, uint8_t dlc, const uint8_t *data,
                    bool ext, bool rtr) = 0;
  virtual bool poll(CanFrame &out) = 0;    // 读到一帧返回 true
  virtual void service() = 0;              // 周期维护（错误恢复等）
  virtual const char *driverName() = 0;
  // 单次发送开关。分析仪默认 one-shot（无人 ACK 时不堵缓冲）；
  // 但物理层探测需要"重传语义"才能从 TEC 上升判断有没有 ACK，
  // 所以探测时临时关掉，测完再打开。
  virtual bool setOneShot(bool on) { (void)on; return false; }
  virtual bool oneShotEnabled() { return true; }
  // ACK 探测：发一帧并观察错误计数器是否上升。
  // 有 ACK -> TEC 不动；无 ACK -> TEC 增加。返回发送前/后的 TEC 与 REC。
  virtual void ackProbe(uint8_t &tecBefore, uint8_t &tecAfter,
                        uint8_t &recAfter, bool &sent) {
    tecBefore = tecAfter = recAfter = 0;
    sent = false;
  }
  virtual void dumpRegs(String &out) { out += "no register dump for this driver\n"; }
  virtual void spiSelfTest(String &out) { out += "no spi selftest for this driver\n"; }

  BusStats st;
  uint32_t bitrate = DEF_BITRATE;
  uint8_t  mode = BUSMODE_NORMAL;
  bool     ok = false;
  bool     present = false;
  uint32_t rxRate = 0, txRate = 0;
  uint32_t loadPermille = 0;
  uint32_t rxPrev = 0, txPrev = 0, rateMs = 0;
  uint32_t softFilterId = 0xFFFFFFFF;   // 软件过滤（0xFFFFFFFF = 不过滤）
  uint32_t softFilterMask = 0;

  // 噪声隔离：芯片不在位时 MISO 悬空会读出大量伪帧，占满环形缓冲
  bool     enabled = true;      // false = 暂停采集与发送
  bool     garbage = false;     // 检测到毛刺，已自动隔离
  uint32_t noiseWinMs = 0;      // 统计窗口起点
  uint32_t noiseInWin = 0;
};

extern CanBus *gBus[3];
const char *busName(uint8_t b);
uint8_t busIndexFromChar(char c);
const char *modeName(uint8_t m);

// 统计速率（每秒调用一次）
void busUpdateRates(uint32_t nowMs);