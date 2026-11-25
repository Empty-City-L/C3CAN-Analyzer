#include "app.h"
#include <esp_timer.h>

// ============================================================
//  统一发送入口
// ============================================================
bool appSend(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data, bool ext, bool rtr) {
  if (bus > 2) return false;
  CanBus *b = gBus[bus];
  if (!b) return false;
  if (!b->enabled) return false;      // 拓扑上未启用：静默跳过，不计失败
  if (dlc > 8) dlc = 8;
  bool ok = b->send(id, dlc, data, ext, rtr);
  // 无论成功与否都记账：追踪表里必须能看到"本机尝试发送了什么"。
  // 空台架（无人 ACK）时 ok=false 但帧仍要出现在 TX 流里，否则无法对照排查。
  gApp.framesTx++;
  recordFrame(bus, id, dlc, data, (uint8_t)(FLAG_TX | (ext ? FLAG_EXT : 0) | (rtr ? FLAG_RTR : 0)),
              (uint64_t)esp_timer_get_time());
  return ok;
}

// ============================================================
//  周期发送
// ============================================================
int cyclicAdd(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data,
              uint32_t periodMs, bool ext, bool rtr) {
  if (bus > 2 || periodMs < 1 || periodMs > 60000) return -1;
  if (!ext && id > 0x7FF) return -1;
  for (int i = 0; i < MAX_CYCLIC; i++) {
    if (gCyclic[i].used) continue;
    CyclicEntry &e = gCyclic[i];
    e.used = true;
    e.enabled = true;
    e.bus = bus;
    e.id = id;
    e.ext = ext;
    e.rtr = rtr;
    e.dlc = dlc > 8 ? 8 : dlc;
    if (data && !rtr) memcpy(e.data, data, 8);
    else memset(e.data, 0, 8);
    e.periodMs = periodMs;
    e.lastMs = 0;
    e.sent = 0;
    e.fail = 0;
    return i;
  }
  return -1;
}

bool cyclicDel(int idx) {
  if (idx < 0 || idx >= MAX_CYCLIC || !gCyclic[idx].used) return false;
  gCyclic[idx] = CyclicEntry();
  return true;
}

void cyclicClear() {
  for (int i = 0; i < MAX_CYCLIC; i++) gCyclic[i] = CyclicEntry();
}

void cyclicTick(uint32_t nowMs) {
  for (int i = 0; i < MAX_CYCLIC; i++) {
    CyclicEntry &e = gCyclic[i];
    if (!e.used || !e.enabled) continue;
    if (e.lastMs && (nowMs - e.lastMs) < e.periodMs) continue;
    e.lastMs = nowMs;
    if (appSend(e.bus, e.id, e.dlc, e.data, e.ext, e.rtr)) e.sent++;
    else e.fail++;
  }
}

// ============================================================
//  网关
// ============================================================
int gwAdd(uint8_t from, uint8_t to, bool all, const uint32_t *ids, uint8_t n) {
  if (from > 2 || to > 2 || from == to) return -1;
  for (int i = 0; i < MAX_GATES; i++) {
    if (gGw[i].used) continue;
    GwRule &g = gGw[i];
    g.used = true;
    g.from = from;
    g.to = to;
    g.all = all;
    g.idCount = 0;
    g.forwarded = 0;
    if (!all) {
      for (uint8_t k = 0; k < n && k < MAX_CYCLIC; k++) g.ids[k] = ids[k];
      g.idCount = n > MAX_CYCLIC ? MAX_CYCLIC : n;
      if (g.idCount == 0) { g.used = false; return -1; }
    }
    return i;
  }
  return -1;
}

bool gwDel(int idx) {
  if (idx < 0 || idx >= MAX_GATES || !gGw[idx].used) return false;
  gGw[idx] = GwRule();
  return true;
}

void gwClear() {
  for (int i = 0; i < MAX_GATES; i++) gGw[i] = GwRule();
}

void gwDispatch(const CanFrame &f) {
  if (f.flags & FLAG_TX) return;          // 不转发本机自己发的
  for (int i = 0; i < MAX_GATES; i++) {
    GwRule &g = gGw[i];
    if (!g.used || g.from != f.bus) continue;
    if (!g.all) {
      bool hit = false;
      for (uint8_t k = 0; k < g.idCount; k++)
        if (g.ids[k] == f.id) { hit = true; break; }
      if (!hit) continue;
    }
    if (appSend(g.to, f.id, f.dlc, f.data, (f.flags & FLAG_EXT) != 0, (f.flags & FLAG_RTR) != 0))
      g.forwarded++;
  }
}

// ============================================================
//  接收泵
// ============================================================
void appPumpRx() {
  for (int b = 0; b < 3; b++) {
    if (!gBus[b] || !gBus[b]->enabled) continue;
    CanFrame f;
    int guard = 0;
    while (guard++ < 32 && gBus[b]->poll(f)) {
      // 软件过滤（TWAI / MCP 硬件滤波之外的兜底）
      if (gBus[b]->softFilterId != 0xFFFFFFFF) {
        if ((f.id & gBus[b]->softFilterMask) != (gBus[b]->softFilterId & gBus[b]->softFilterMask))
          continue;
      }
      gApp.framesSeen++;
      recordFrame(f.bus, f.id, f.dlc, f.data, f.flags, f.t_us);
      if (gApp.snapshotOn) gApp.snapshotFrames++;
      gwDispatch(f);
    }
  }
}

// ============================================================
//  主循环
// ============================================================
void appInit() {
  gApp.bootMs = millis();
  gApp.streamOn = true;
  simReset();
  idStatReset();
  busInitAll();

  for (int i = 0; i < 3; i++) {
    if (!gBus[i]) continue;
    gBus[i]->rateMs = millis();
    gBus[i]->begin(DEF_BITRATE);
  }
  busApplyTopology();
}

void appLoop() {
  uint32_t t0 = (uint32_t)esp_timer_get_time();
  uint32_t now = millis();

  // 接收
  appPumpRx();

  // 周期发送
  cyclicTick(now);

  // 模拟
  simTick(now, [](uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d) {
    appSend(bus, id, dlc, d, false, false);
  });

  // 总线维护（含 bus-off 恢复）
  static uint32_t lastService = 0;
  if (now - lastService >= 50) {
    lastService = now;
    for (int i = 0; i < 3; i++) if (gBus[i]) gBus[i]->service();
  }

  // 速率
  busUpdateRates(now);

  // 帧输出：按 seq 游标推进（环形缓冲会覆盖最旧帧，不能用索引）
  static uint64_t lastSeqOut = 0;
  if (lastSeqOut > gSeqCounter) lastSeqOut = 0;   // !CLEAR 后重置游标
  if (gApp.streamOn) {
    uint32_t budget = SERIAL_TX_BUDGET;
    uint32_t emitted = 0;
    uint32_t total = gRing.count;
    for (uint32_t i = 0; i < total && emitted < SERIAL_FRAME_MAX && budget > 40; i++) {
      const CanFrame *f = gRing.at(i);
      if (!f) break;
      if (f->seq <= lastSeqOut) continue;
      outFrame(*f);
      lastSeqOut = f->seq;
      budget -= 40;
      emitted++;
    }
    // 缓冲被覆盖时会自然跳过已丢失的 seq，无需回绕
  } else {
    lastSeqOut = gSeqCounter;
  }

  uint32_t dt = (uint32_t)esp_timer_get_time() - t0;
  if (dt > gApp.loopMaxUs) gApp.loopMaxUs = dt;
  gApp.loopAvgUs = (gApp.loopAvgUs * 15 + dt) / 16;
}