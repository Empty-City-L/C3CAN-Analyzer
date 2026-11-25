// ============================================================
//  app.h —— 全局状态 / 周期发送 / 网关 / 命令处理
// ============================================================
#pragma once
#include <Arduino.h>
#include "cfg.h"
#include "frame.h"
#include "bus.h"
#include "sim.h"

// ---------------- 周期发送 ----------------
struct CyclicEntry {
  bool     used = false;
  bool     enabled = false;
  uint8_t  bus = 0;
  uint32_t id = 0;
  bool     ext = false;
  bool     rtr = false;
  uint8_t  dlc = 8;
  uint8_t  data[8] = {0};
  uint32_t periodMs = 100;
  uint32_t lastMs = 0;
  uint32_t sent = 0;
  uint32_t fail = 0;
};
extern CyclicEntry gCyclic[MAX_CYCLIC];

// ---------------- 网关 ----------------
struct GwRule {
  bool     used = false;
  uint8_t  from = 0;
  uint8_t  to = 1;
  bool     all = true;
  uint32_t ids[MAX_CYCLIC] = {0};
  uint8_t  idCount = 0;
  uint32_t forwarded = 0;
};
extern GwRule gGw[MAX_GATES];

struct AppState {
  bool     streamOn = true;
  uint32_t bootMs = 0;
  uint32_t loopMaxUs = 0;
  uint32_t loopAvgUs = 0;
  uint32_t framesSeen = 0;
  uint32_t framesTx = 0;
  uint32_t ringDrops = 0;
  bool     snapshotOn = false;
  uint32_t snapshotStartMs = 0;
  uint32_t snapshotFrames = 0;
};
extern AppState gApp;

void busInitAll();
void busApplyTopology();
void appInit();
void appLoop();
void appPumpRx();

// 发送（统一入口：记录 TX 帧）
bool appSend(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data, bool ext, bool rtr);

// 周期发送
int  cyclicAdd(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data, uint32_t periodMs, bool ext, bool rtr);
bool cyclicDel(int idx);
void cyclicClear();
void cyclicTick(uint32_t nowMs);

// 网关
int  gwAdd(uint8_t from, uint8_t to, bool all, const uint32_t *ids, uint8_t n);
bool gwDel(int idx);
void gwClear();
void gwDispatch(const CanFrame &f);

// 命令（串口 / HTTP 共用）
struct CmdResult {
  bool ok = true;
  String json;
};
CmdResult cmdExec(const String &line);

// 文本输出
void outLine(const String &s);      // 串口 + 可选网缓冲
void outFrame(const CanFrame &f);
void outStat();
void outAck(const char *cmd, const String &json);
void outErr(const char *cmd, const String &msg);

// 状态 JSON
String statusJson();
String idsJson();
String configJson();
String framesJson(uint32_t since, int busFilter, int idFilter, uint32_t limit);

// 探测 / 自动波特率 / 台架
// 这三个都同时给出人类可读 text 与机器可读结构化字段，上位机/网页各取所需。
struct ProbeInfo {
  uint32_t frames = 0;      // 静听收到的有效帧
  uint32_t noise = 0;       // 静听期间的伪帧
  uint8_t  tecBefore = 0, tecAfter = 0, rec = 0;
  bool     sent = false;
  String   verdict;         // 一句话结论
  String   level;           // ok / warn / fail
};

struct AutobaudHit {
  uint32_t bitrate = 0;
  uint32_t frames = 0;
  bool     hit = false;
};

struct BenchInfo {
  uint32_t rxA = 0, rxB = 0, rxC = 0;
  uint32_t hit39B = 0, hit293 = 0, hit334 = 0, hit249 = 0, hit3FD = 0, hitOther = 0;
  bool     pass39B = false, pass293 = false, pass334 = false, pass249 = false, pass3FD = false;
  String   verdict;
  String   level;
};

String probeBus(uint8_t bus, uint32_t ms, ProbeInfo *info = nullptr);
String autobaud(uint8_t bus, AutobaudHit *hits = nullptr, uint8_t *hitCount = nullptr);
String benchRun(uint32_t seconds, uint8_t profile, BenchInfo *info = nullptr);