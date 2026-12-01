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
  // 发送成功且有 ACK，但静听一帧都没收到 —— 对端活着却不发帧（不是本机故障）
  bool     peerSilent = false;
  // 发送根本没完成（队列没排空）—— 此时"有没有 ACK"无从判断，不能说"有对端"
  bool     txStuck = false;
  String   verdict;         // 一句话结论
  String   level;           // ok / warn / fail
  String   text;            // 完整人类可读报告
};

struct AutobaudHit {
  uint32_t bitrate = 0;
  uint32_t frames = 0;
  bool     hit = false;
};

// ---------------- 3CAN 台架自检 ----------------
// 每一路独立记一套结果：回环是否通、有没有串线、收到多少帧、物理层判读。
struct BusBench {
  bool     present = false;     // 硬件在位
  bool     enabled = false;     // 拓扑上启用
  bool     ok = false;          // 驱动就绪
  const char *drv = "none";
  uint32_t bitrate = 0;
  uint32_t xtal = 0;            // MCP 外部晶振 / TWAI 量化时钟

  // 阶段 1：控制器回环（验证 SPI / 控制器 / 位时序，不依赖收发器与总线）
  // loopApplicable=false 表示"这个控制器在固件层面取不到自环帧"，
  // 属信息项，不计入 PASS/FAIL —— 否则会给出一堆假的 FAIL。
  bool     loopSent = false;
  bool     loopEcho = false;
  bool     loopApplicable = true;
  uint32_t loopRx = 0;

  // 阶段 2：三路隔离（本路专属 ID 是否被别路收到 = 串线）
  uint32_t ownId = 0;
  uint32_t ownTx = 0;
  uint32_t leakedTo[3] = {0, 0, 0};   // 被第 k 路当成接收帧抓到

  // 阶段 3：流量（模拟器 / 对端）
  uint32_t rx = 0, tx = 0, ids = 0;
  uint8_t  tec = 0, rec = 0;
  bool     ackSeen = false;     // 发一帧后 TEC 未涨且收到过帧 = 真的有人在应答
  bool     ackUnknown = false;  // 帧发出去了但线上既无应答也无帧 —— 空台架，无法判读
  bool     txStuck = false;     // 发送队列卡住：帧没出去，ACK 判读无效

  String   note;
};

struct BenchInfo {
  BusBench bus[3];
  uint32_t totalTx = 0, totalRx = 0;
  uint32_t crosstalk = 0;       // 串线事件总数
  uint32_t activeBuses = 0;
  uint32_t peerFrames = 0;      // 非本机发出的帧（对端/真车）
  bool     triplePass = false;  // 三路同时在跑且互不串
  String   verdict;
  String   level;
  String   text;
};

String probeBus(uint8_t bus, uint32_t ms, ProbeInfo *info = nullptr);
String autobaud(uint8_t bus, AutobaudHit *hits = nullptr, uint8_t *hitCount = nullptr);
// 旧签名保留（只做两路 A/C 的粗略判定），内部走 benchRun3
String benchRun(uint32_t seconds, uint8_t profile, BenchInfo *info = nullptr);
// 3CAN 全量自检：回环 -> 隔离 -> 流量 -> 物理层，逐路出结论
String benchRun3(uint32_t seconds, uint8_t profile, BenchInfo *info = nullptr);
// 三路拓扑摘要（present/enabled/ok/xtal/bitrate），!BUSINFO 用
String topologyText();
// 3CAN 自检结果序列化（!BENCH / POST /api/bench 共用）
String benchJson(const BenchInfo &bi, const String &text);
// 单路控制器回环自检（!LOOP：新装一路先单独验 SPU/控制器/位时序）
String loopbackTest(uint8_t bus, String *detail = nullptr);

// ============================================================
//  验收判读（!EXP）—— 把文档里的判据变成可执行清单
//  定义在 expect.h；这里只暴露不依赖其内部类型的入口。
// ============================================================
uint8_t expSceneCount();
const char *expSceneName(uint8_t i);
bool expSelectScene(const String &name);   // "ap" / "r79" / "off" …
void expResetCounters();
String expResultJson();                    // 给 !EXP 与 /api/expect
String expResultText();                    // 给!EXP 的人读版
void expObserveFrame(const CanFrame &f);   // 接收路径调用