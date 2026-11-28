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
  // 回环自检诊断：回环不通时必须能看出控制器停在哪（TWAI 尤其需要，
  // 它的模式是 install 时固定的，配置错了只能靠状态判读）
  virtual void selfTestInfo(String &out) { out += "  (no selftest info)\n"; }
  // 直接量物理引脚电平（TWAI 用：悬空 RX 会被读成显性，导致"永远有 ACK"的假象）
  virtual void pinProbe(String &out) { out += "  (no pin probe for this driver)\n"; }
  // 不切模式直接读硬件状态（TWAI 专用：队列深度/错误计数现场读数）
  virtual void liveStatus(String &out) { out += "  (no live status for this driver)\n"; }
  // 运行期换脚（TWAI 专用）：换完立刻重装驱动并恢复原波特率
  virtual bool setPins(uint8_t tx, uint8_t rx) { (void)tx; (void)rx; return false; }
  // 上一次 ACK 探测里发送队列是否卡住（TWAI 专用：卡住时 TEC 不动，不能据此判 ACK）
  virtual bool txStuck() { return false; }
  virtual uint8_t txPin() { return 0xFF; }
  virtual uint8_t rxPin() { return 0xFF; }
  // 量任意 GPIO 的空闲电平（上拉输入），做"这根脚是不是被外部拉低"的对照
  virtual void measurePin(uint8_t pin, uint32_t &high, uint32_t &low, int8_t &first) {
    pinMode(pin, INPUT_PULLUP);
    delay(2);
    high = low = 0;
    first = -1;
    for (int i = 0; i < 200; i++) {
      int v = digitalRead(pin);
      if (first < 0) first = (int8_t)v;
      if (v) high++; else low++;
      delayMicroseconds(400);
    }
    pinMode(pin, INPUT);
  }
  // 进/出"控制器内部自环"窗口。MCP 用 LOOPBACK 模式（setMode 已覆盖），
  // TWAI 必须直接改 MOD.STM 位（IDF 的 NO_ACK 在 C3 上不产生回环）。
  // 返回 false 表示该驱动不支持/切换失败。
  virtual bool beginSelfTest() { return true; }
  virtual void endSelfTest() { }
  // 控制器内部自发自收一帧。TWAI 必须用寄存器级 SRR（IDF 的 transmit 不置 SRR，
  // 所以普通 send() 在自环下永远收不到自己的帧）；MCP 用普通 send() 即可（硬件回环）。
  virtual bool selfLoopFrame(uint32_t id, const uint8_t *data, uint8_t dlc) {
    return send(id, dlc, data, false, false);
  }

  // 位时序相关：MCP2515 用外部晶振，TWAI 用内部时钟源，两者语义不同。
  // 把 "当前认定的参考时钟" 暴露成统一字段，状态里好判读"两片晶振是不是接错了"。
  virtual uint32_t refClockHz() { return 0; }
  virtual bool     setRefClock(uint32_t hz) { (void)hz; return false; }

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

// 3CAN 拓扑：把三路都拉起来（含新装第二片 MCP 与 TWAI 收发器）
void busBringUpAll(uint32_t bitrate);
uint32_t busCountActive();
const char *busKindName(uint8_t b);   // MP2515 / TWAI / none

// 统计速率（每秒调用一次）
void busUpdateRates(uint32_t nowMs);