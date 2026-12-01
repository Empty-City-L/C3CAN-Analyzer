#include "frame.h"

FrameRing gRing;
uint32_t gSession = 0;
uint64_t gSeqCounter = 0;
IdStat gIdStat[IDSTAT_SLOTS];

void idStatReset() {
  memset(gIdStat, 0, sizeof(gIdStat));
}

static uint32_t hashId(uint8_t bus, uint32_t id) {
  uint32_t h = (id * 2654435761u) ^ ((uint32_t)bus * 40503u);
  return h % IDSTAT_SLOTS;
}

int idStatFind(uint8_t bus, uint32_t id) {
  uint32_t h = hashId(bus, id);
  for (uint32_t i = 0; i < IDSTAT_SLOTS; i++) {
    uint32_t s = (h + i) % IDSTAT_SLOTS;
    if (!gIdStat[s].used) return -1;
    if (gIdStat[s].bus == bus && gIdStat[s].id == id) return (int)s;
  }
  return -1;
}

void idStatFeed(const CanFrame &f, uint32_t nowMs) {
  int s = idStatFind(f.bus, f.id);
  if (s < 0) {
    uint32_t h = hashId(f.bus, f.id);
    for (uint32_t i = 0; i < IDSTAT_SLOTS; i++) {
      uint32_t k = (h + i) % IDSTAT_SLOTS;
      if (!gIdStat[k].used) { s = (int)k; break; }
    }
    if (s < 0) {                       // 全满: 替换计数最小者
      uint32_t best = 0;
      for (uint32_t i = 1; i < IDSTAT_SLOTS; i++)
        if (gIdStat[i].count < gIdStat[best].count) best = i;
      s = (int)best;
    }
    memset(&gIdStat[s], 0, sizeof(IdStat));
    gIdStat[s].used = true;
    gIdStat[s].bus = f.bus;
    gIdStat[s].id = f.id;
    gIdStat[s].lastMs = nowMs;
  }
  IdStat &e = gIdStat[s];
  if (e.count && nowMs > e.lastMs) {
    uint32_t d = nowMs - e.lastMs;
    if (d < 60000) {
      if (!e.periodMs) e.periodMs = d;
      else e.periodMs = (e.periodMs * 7 + d) / 8;
      int32_t dev = (int32_t)d - (int32_t)e.periodMs;
      if (dev < 0) dev = -dev;
      e.jitterMs = (e.jitterMs * 7 + (uint32_t)dev) / 8;
    }
  }
  e.lastMs = nowMs;
  e.count++;
  e.dlc = f.dlc;
  memcpy(e.last, f.data, 8);
  if (f.flags & FLAG_TX) e.txCount++;
}

// 验收判读的观察入口（定义在 cmd.cpp）。放这里而不是接收泵里：
// 模拟器发出的帧走 appSend -> recordFrame，绕开接收泵；只在接收路径挂点
// 会让"帧到位"类判据永远 seen=0。
extern void expObserveFrame(const CanFrame &f);

void recordFrame(uint32_t bus, uint32_t id, uint8_t dlc, const uint8_t *data,
                 uint8_t flags, uint64_t t_us) {
  if (dlc > 8) dlc = 8;
  CanFrame f;
  f.seq = ++gSeqCounter;
  f.t_us = t_us;
  f.id = id;
  f.dlc = dlc;
  f.bus = (uint8_t)bus;
  f.flags = flags;
  if (data && !(flags & FLAG_RTR)) memcpy(f.data, data, dlc);
  else memset(f.data, 0, 8);
  expObserveFrame(f);          // 被动观察，零发送
  gRing.push(f);
  idStatFeed(f, (uint32_t)(t_us / 1000ULL));
}
