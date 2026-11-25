// ============================================================
//  frame.h —— 帧结构 / 环形缓冲 / ID 统计
// ============================================================
#pragma once
#include <Arduino.h>
#include "cfg.h"

#define FLAG_EXT 0x01
#define FLAG_RTR 0x02
#define FLAG_TX  0x04

struct CanFrame {
  uint32_t seq;
  uint64_t t_us;
  uint32_t id;
  uint8_t  dlc;
  uint8_t  bus;      // 0=A 1=B 2=C
  uint8_t  flags;
  uint8_t  data[8];
};

// ---------------- 环形缓冲 ----------------
struct FrameRing {
  CanFrame buf[RING_FRAMES];
  uint32_t head = 0;     // 下一个写入位置
  uint32_t count = 0;
  uint32_t pushed = 0;   // 累计写入
  uint32_t dropped = 0;  // 溢出丢弃

  void push(const CanFrame &f) {
    if (count >= RING_FRAMES) {
      head = (head + 1) % RING_FRAMES;   // 覆盖最旧
      count--;
      dropped++;
    }
    // 注：dropped 反映"串口输出跟不上"的程度；正常运行时它应该稳定不涨
    buf[head] = f;
    head = (head + 1) % RING_FRAMES;
    count++;
    pushed++;
  }
  // idx=0 为最旧
  const CanFrame *at(uint32_t idx) const {
    if (idx >= count) return nullptr;
    uint32_t start = (head + RING_FRAMES - count) % RING_FRAMES;
    return &buf[(start + idx) % RING_FRAMES];
  }
  void clear() { head = 0; count = 0; pushed = 0; dropped = 0; }
};

extern FrameRing gRing;
extern uint32_t gSession;
extern uint64_t gSeqCounter;

// ---------------- ID 统计表 ----------------
#define IDSTAT_SLOTS 192
struct IdStat {
  bool     used;
  uint8_t  bus;
  uint32_t id;
  uint32_t count;
  uint32_t lastMs;
  uint32_t periodMs;     // 指数平均周期
  uint32_t jitterMs;     // 周期抖动近似
  uint8_t  dlc;
  uint8_t  last[8];
  uint32_t txCount;
};

extern IdStat gIdStat[IDSTAT_SLOTS];

void idStatReset();
void idStatFeed(const CanFrame &f, uint32_t nowMs);
int  idStatFind(uint8_t bus, uint32_t id);

// 记录一帧: 入环 + 统计
void recordFrame(uint32_t bus, uint32_t id, uint8_t dlc, const uint8_t *data,
                 uint8_t flags, uint64_t t_us);