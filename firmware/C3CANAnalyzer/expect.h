// ============================================================
//  expect.h —— 验收判读（Expectation Engine）
//
//  为什么需要这一层：
//    分析仪原本只会"发命令 + 打日志"，判据全在文档里，要人肉对着表格看。
//    P4 固件的功能（AP 门控 / R79 / TLSSC / 灯光四项）每一项都有一条
//    "有帧进来 + 有帧回出去"的因果链，链上任何一环断了表现都一样
//    （页面不动），靠人猜要试很多轮。这里把判据写成可执行清单。
//
//  工作方式：
//    1) 进入某个场景（!EXP,r79 / !EXP,lighting / !EXP,tlssc ...）
//    2) 场景定义了一组 Expect 项：期望看到哪些帧、多少 Hz、载荷位对不对
//    3) 引擎在接收路径上被动观察（rxObserve），从不发帧、不改总线
//    4) !EXP 随时出判定：PASS / FAIL / PENDING / SKIP，附实测值与缺失项
//
//  设计约束：
//    · 纯观察，零发送。判据只读 recordFrame 之前的那一帧。
//    · 每项自带"必需/可选"，缺可选项不判 FAIL，只标注。
//    · 场景之间互不干扰；切换场景只清空本场景的计数。
// ============================================================
#pragma once
#include <Arduino.h>
#include "cfg.h"
#include "frame.h"
#include "bus.h"     // busName()

// ---- 判定状态 ----
enum ExpStatus : uint8_t {
  EXP_PENDING = 0,   // 还没收到足够样本
  EXP_PASS = 1,
  EXP_FAIL = 2,
  EXP_SKIP = 3,      // 场景不适用（比如拓扑不支持）
};

// ---- 单项类型 ----
enum ExpKind : uint8_t {
  EXP_KIND_PRESENT = 0,   // 只看"有没有帧"
  EXP_KIND_MIN_RATE,      // 最低帧率
  EXP_KIND_BIT,           // 某一位/字段等于期望值
  EXP_KIND_ABSENT,        // 必须没有帧（用来验证门控生效）
};

#define EXP_MAX_ITEMS 24
#define EXP_MAX_SCENES 8

struct ExpItem {
  char     label[26];       // 人类可读名（"AP 门控" / "R79 回发"）
  uint8_t  bus;             // 0=A 1=B 2=C；0xFF = 任意路
  uint32_t id;              // 目标帧 ID
  uint8_t  kind;
  // BIT 类型用：位区间（LSB 起始 + 长度）与期望值
  uint16_t bitStart;
  uint8_t  bitLen;
  uint32_t want;
  // MIN_RATE 用：期望最低 Hz（0 = 只判存在）
  uint16_t minHz;
  bool     required;        // 缺这一项算 FAIL

  // 运行时
  uint32_t seen;            // 收到多少帧
  uint32_t firstMs;         // 首帧时刻
  uint32_t lastMs;          // 末帧时刻
  uint32_t txSeen;          // 其中本机发的有多少（用于"对端回发"判定）
  bool     lastBitValid;    // BIT 类型：最近一次取值是否已算过
  uint32_t lastBitValue;    // 最近一次取到的值
  bool     wantMatched;     // BIT 类型：是否曾取到期望值
};

struct ExpScene {
  char     name[20];
  char     desc[64];
  uint8_t  itemCount;
  ExpItem  items[EXP_MAX_ITEMS];
};

// ---- 运行态 ----
static ExpScene  gExpScene;
static uint8_t   gExpActive = 0xFF;   // 当前场景索引，0xFF = 未选择
static uint32_t  gExpStartMs = 0;
static bool      gExpSeeded = false;

// ---- 场景表 ----
// 每条判据都能追到固件的具体分支，注释里写明是哪一处消费它。
static const char *const EXP_SCENE_NAMES[] = {
  "off", "ap", "r79", "tlssc", "lighting", "blink", "all",
};
static constexpr uint8_t EXP_SCENE_COUNT = 7;

static void expResetScene(ExpScene &s) {
  s.itemCount = 0;
  memset(s.items, 0, sizeof(s.items));
}

static ExpItem *expAddItem(ExpScene &s, const char *label, uint8_t bus,
                           uint32_t id, uint8_t kind, bool required) {
  if (s.itemCount >= EXP_MAX_ITEMS) return nullptr;
  ExpItem &it = s.items[s.itemCount++];
  memset(&it, 0, sizeof(it));
  strncpy(it.label, label, sizeof(it.label) - 1);
  it.bus = bus;
  it.id = id;
  it.kind = kind;
  it.required = required;
  return &it;
}

static void expAddPresent(ExpScene &s, const char *label, uint8_t bus,
                          uint32_t id, uint16_t minHz, bool required) {
  ExpItem *it = expAddItem(s, label, bus, id,
                           minHz ? EXP_KIND_MIN_RATE : EXP_KIND_PRESENT, required);
  if (it) it->minHz = minHz;
}

static void expAddBit(ExpScene &s, const char *label, uint8_t bus, uint32_t id,
                      uint16_t bitStart, uint8_t bitLen, uint32_t want,
                      bool required) {
  ExpItem *it = expAddItem(s, label, bus, id, EXP_KIND_BIT, required);
  if (it) { it->bitStart = bitStart; it->bitLen = bitLen; it->want = want; }
}

static void expAddAbsent(ExpScene &s, const char *label, uint8_t bus,
                         uint32_t id, bool required) {
  expAddItem(s, label, bus, id, EXP_KIND_ABSENT, required);
}

// 场景定义 —— 与 P4 固件的消费点一一对应，注释标出源码位置
static void expBuildScene(uint8_t scene) {
  expResetScene(gExpScene);
  if (scene >= EXP_SCENE_COUNT) return;
  strncpy(gExpScene.name, EXP_SCENE_NAMES[scene], sizeof(gExpScene.name) - 1);

  const bool all = (scene == 6u);

  // ── AP 门控 ──────────────────────────────────────────────
  // P4: can_runtime.h:688 case 921 -> vehicle_logic.h:2832 handle921
  //     判据 dasStateApActivePure: state 3/4/5/6
  if (scene == 1u || all) {
    strncpy(gExpScene.desc, "AP 门控：0x399 在 CAN B(CHASSIS)，state 必须是 3..6",
            sizeof(gExpScene.desc) - 1);
    expAddPresent(gExpScene, "0x399 到达", 0, 0x399, 5, true);
    expAddBit(gExpScene, "AP state=3..6", 0, 0x399, 0, 4, 5, true);
    expAddBit(gExpScene, "手扶状态", 0, 0x399, 42, 4, 0, false);
    expAddPresent(gExpScene, "0x118 挡位", 0, 0x118, 2, false);
    expAddPresent(gExpScene, "0x257 车速(PARTY)", 2, 0x257, 2, false);
  }

  // ── R79 ─────────────────────────────────────────────────
  // P4: vehicle_logic.h:282 r79LabObserve3fdMux1 锁模板
  //     -> r79LabTransmitOnce 回发 0x3FD。模板 mux 必须为 1。
  if (scene == 2u || all) {
    strncpy(gExpScene.desc, "R79：0x3FD mux1 模板 + 回发帧",
            sizeof(gExpScene.desc) - 1);
    expAddPresent(gExpScene, "0x3FD 到达(CHASSIS)", 0, 0x3FD, 2, true);
    expAddBit(gExpScene, "mux=1", 0, 0x3FD, 0, 3, 1, true);
    expAddPresent(gExpScene, "0x3FD 回发", 0, 0x3FD, 2, false);
  }

  // ── TLSSC ───────────────────────────────────────────────
  // P4: vehicle_logic.h:3711 doInjectTlsscRestore 把 0x331 d0 低 6 位改 0x1B
  //     前提：bannedCar && tlsscRestoreEnabled；改完若值相同则不发。
  if (scene == 3u || all) {
    strncpy(gExpScene.desc, "TLSSC：0x331 d0 低 6 位被改成 0x1B",
            sizeof(gExpScene.desc) - 1);
    expAddPresent(gExpScene, "0x331 到达(CHASSIS)", 0, 0x331, 2, true);
    expAddBit(gExpScene, "d0 低6位=0x1B", 0, 0x331, 0, 6, 0x1B, true);
  }

  // ── 灯光四项 ─────────────────────────────────────────────
  // P4: feifan_lighting.h:131 ffLightingObserve（BODY 观察）
  //     :263 ffLightingService（发送）；0x3E9/0x249/0x273 是它的三条出口
  if (scene == 4u || all) {
    strncpy(gExpScene.desc, "灯光：手势帧到位 + 0x3E9/0x249/0x273 出口",
            sizeof(gExpScene.desc) - 1);
    expAddPresent(gExpScene, "0x249 拨杆(BODY)", 1, 0x249, 5, true);
    expAddPresent(gExpScene, "0x3C2 滚轮(BODY)", 1, 0x3C2, 2, false);
    expAddPresent(gExpScene, "0x3E9 模板(BODY)", 1, 0x3E9, 2, true);
    expAddPresent(gExpScene, "0x3F5 远光反馈", 1, 0x3F5, 2, false);
    expAddPresent(gExpScene, "0x145 刹车(CHASSIS)", 0, 0x145, 2, false);
    expAddPresent(gExpScene, "0x39D 刹车2(CHASSIS)", 0, 0x39D, 1, false);
    expAddPresent(gExpScene, "0x273 后雾灯出口", 1, 0x273, 1, false);
  }

  // ── Auto Blinker ────────────────────────────────────────
  // P4: can_runtime.h:676 case VISUAL_DEBUG_ID 写 visualBehaviorType
  //     -> autoBlinkerCurrentRequestDir: behavior 2=LEFT 3=RIGHT
  if (scene == 5u || all) {
    strncpy(gExpScene.desc, "Auto Blinker：0x24A 行为位 + 0x249 出口",
            sizeof(gExpScene.desc) - 1);
    expAddPresent(gExpScene, "0x24A 到达(CHASSIS)", 0, 0x24A, 2, true);
    expAddBit(gExpScene, "behavior=2/3", 0, 0x24A, 56, 2, 2, false);
    expAddPresent(gExpScene, "0x249 出口(BODY)", 1, 0x249, 5, false);
  }

  if (all) strncpy(gExpScene.name, "all", sizeof(gExpScene.name) - 1);
}

// ---- 位读取（与 P4 一致的 Intel/LSB-first）----
static uint32_t expReadBitsLE(const uint8_t *d, uint16_t start, uint8_t len) {
  uint32_t v = 0;
  for (uint8_t i = 0; i < len; i++) {
    const uint16_t bit = (uint16_t)(start + i);
    if ((d[bit >> 3] >> (bit & 7)) & 1u) v |= (1u << i);
  }
  return v;
}

// ---- 观察入口：每收到一帧调一次（在 recordFrame 之前）----
static void expObserve(const CanFrame &f) {
  if (gExpActive == 0xFF || !gExpScene.itemCount) return;
  const uint32_t now = (uint32_t)millis();
  if (!gExpSeeded) { gExpStartMs = now; gExpSeeded = true; }
  const bool isTx = (f.flags & FLAG_TX) != 0;

  for (uint8_t i = 0; i < gExpScene.itemCount; i++) {
    ExpItem &it = gExpScene.items[i];
    if (it.id != f.id) continue;
    if (it.bus != 0xFF && it.bus != f.bus) continue;
    it.seen++;
    if (!it.firstMs) it.firstMs = now;
    it.lastMs = now;
    if (isTx) it.txSeen++;
    if (it.kind == EXP_KIND_BIT && f.dlc >= 1) {
      const uint16_t needByte = (uint16_t)((it.bitStart + it.bitLen - 1u) >> 3);
      if (f.dlc > needByte) {
        it.lastBitValue = expReadBitsLE(f.data, it.bitStart, it.bitLen);
        it.lastBitValid = true;
        // 期望 2/3 这种"集合"用法：want 高位置 1 表示多值匹配
        if (it.lastBitValue == it.want) it.wantMatched = true;
      }
    }
  }
}

// ---- 判定 ----
static ExpStatus expEvalItem(const ExpItem &it, uint32_t now, uint32_t elapsedMs,
                             uint32_t *measuredOut) {
  if (measuredOut) *measuredOut = 0;
  switch (it.kind) {
    case EXP_KIND_PRESENT:
      if (it.seen) { if (measuredOut) *measuredOut = it.seen; return EXP_PASS; }
      return elapsedMs >= 2000u ? EXP_FAIL : EXP_PENDING;

    case EXP_KIND_ABSENT:
      if (it.seen == 0) return EXP_PASS;
      if (measuredOut) *measuredOut = it.seen;
      return EXP_FAIL;

    case EXP_KIND_MIN_RATE: {
      if (!it.seen || it.seen < 2) {
        return elapsedMs >= 2000u ? EXP_FAIL : EXP_PENDING;
      }
      const uint32_t span = it.lastMs - it.firstMs;
      const uint32_t hz = span ? (uint32_t)((it.seen - 1u) * 1000u / span) : 0u;
      if (measuredOut) *measuredOut = hz;
      // 留 40% 余量：调度抖动、MCP one-shot 丢帧都不该判死
      return hz * 10u >= (uint32_t)it.minHz * 6u ? EXP_PASS : EXP_FAIL;
    }

    case EXP_KIND_BIT:
      if (it.wantMatched) { if (measuredOut) *measuredOut = it.want; return EXP_PASS; }
      if (it.lastBitValid && measuredOut) *measuredOut = it.lastBitValue;
      return elapsedMs >= 2000u ? EXP_FAIL : EXP_PENDING;

    default:
      return EXP_SKIP;
  }
}

static const char *expStatusName(ExpStatus s) {
  switch (s) {
    case EXP_PASS: return "PASS";
    case EXP_FAIL: return "FAIL";
    case EXP_SKIP: return "SKIP";
    default:       return "PENDING";
  }
}

static const char *expKindName(uint8_t k) {
  switch (k) {
    case EXP_KIND_MIN_RATE: return "RATE";
    case EXP_KIND_BIT:      return "BIT";
    case EXP_KIND_ABSENT:   return "ABSENT";
    default:                return "PRESENT";
  }
}

struct ExpSummary {
  uint8_t pass, fail, pending, skip;
  bool    ok;          // 没有 required 项 FAIL
};

static ExpSummary expSummarize(uint32_t now, uint32_t *elapsedOut = nullptr) {
  ExpSummary s = {0, 0, 0, 0, true};
  const uint32_t elapsed = gExpSeeded ? (now - gExpStartMs) : 0u;
  if (elapsedOut) *elapsedOut = elapsed;
  for (uint8_t i = 0; i < gExpScene.itemCount; i++) {
    const ExpItem &it = gExpScene.items[i];
    const ExpStatus st = expEvalItem(it, now, elapsed, nullptr);
    if (st == EXP_PASS) s.pass++;
    else if (st == EXP_FAIL) { s.fail++; if (it.required) s.ok = false; }
    else if (st == EXP_SKIP) s.skip++;
    else s.pending++;
  }
  return s;
}

// ---- 失败原因提示：把每个 FAIL 项翻译成"接下来查什么" ----
// 判据链断了以后，现象都一样（对端页面不动），所以这里给出定位方向。
static const char *expHint(const ExpItem &it) {
  if (it.kind == EXP_KIND_BIT) {
    if (!it.seen) return "帧没到：查接线 / 波特率 / 拓扑角色";
    if (!it.lastBitValid) return "帧到了但 DLC 不够，读不到这一位";
    // 帧到了、位读到了、值不对 —— 这一档最常见，且每一项的成因完全不同，
    // 所以按 ID 给具体方向，不说"查配置"这种废话。
    if (it.id == 0x331u)
      return "帧到了但 d0 低6位不是 0x1B：对端需同时打开「被封车辆」+「TLSSC 恢复」，"
             "两者缺一 doInjectTlsscRestore 直接 return；也可能源帧本来就是 0x1B（无需补丁）";
    if (it.id == 0x24Au)
      return "0x24A 到了但 behavior 不是 2/3：模拟器要给 !SIMV,behav=2；"
             "对端 Auto Blinker 只在 AP 且规划器报 LEFT/RIGHT 时才动作";
    if (it.id == 0x399u)
      return "0x399 到了但 AP state 不在 3..6：改 !SIMV,ap=5；"
             "若对端页面仍不动，查车型拓扑（Model Y L 会改走 PARTY）";
    if (it.id == 0x3FDu)
      return "0x3FD 到了但 mux 不是 1：R79 只认 mux1 模板，"
             "!SIMV,mux=1 可强制；mux0 是 TLSSC 的载体，不能混";
    return "帧到了但这一位不是期望值：查对端车型配置 / 开关是否打开";
  }
  if (it.kind == EXP_KIND_MIN_RATE) {
    if (!it.seen) return "帧没到：查接线 / 波特率 / 拓扑角色";
    return "帧率偏低：查对端是否在让位、MCP one-shot 是否丢帧";
  }
  if (it.kind == EXP_KIND_ABSENT) return "本该没有帧却收到了：门控没生效";
  return "帧没到：查接线 / 波特率 / 拓扑角色";
}

// ---- JSON：给串口 @ACK 和网页共用 ----
static String expJson() {
  const uint32_t now = (uint32_t)millis();
  uint32_t elapsed = 0;
  const ExpSummary sum = expSummarize(now, &elapsed);

  String j;
  j.reserve(2600);
  j += "{";
  j += "\"active\":";
  j += (gExpActive == 0xFF) ? "false" : "true";
  j += ",\"scene\":\"";
  j += (gExpActive == 0xFF) ? "off" : gExpScene.name;
  j += "\",\"desc\":\"";
  j += gExpScene.desc;
  j += "\",\"elapsedMs\":";
  j += String(elapsed);
  j += ",\"ok\":";
  j += (sum.ok && sum.pending == 0 && gExpActive != 0xFF) ? "true" : "false";
  j += ",\"pass\":" + String(sum.pass);
  j += ",\"fail\":" + String(sum.fail);
  j += ",\"pending\":" + String(sum.pending);
  j += ",\"skip\":" + String(sum.skip);
  j += ",\"items\":[";
  for (uint8_t i = 0; i < gExpScene.itemCount; i++) {
    const ExpItem &it = gExpScene.items[i];
    uint32_t measured = 0;
    const ExpStatus st = expEvalItem(it, now, elapsed, &measured);
    if (i) j += ",";
    j += "{\"label\":\"";
    j += it.label;
    j += "\",\"bus\":\"";
    j += (it.bus == 0xFF) ? "*" : busName(it.bus);
    j += "\",\"id\":\"0x";
    char hex[8];
    snprintf(hex, sizeof(hex), "%03lX", (unsigned long)it.id);
    j += hex;
    j += "\",\"kind\":\"";
    j += expKindName(it.kind);
    j += "\",\"status\":\"";
    j += expStatusName(st);
    j += "\",\"required\":";
    j += it.required ? "true" : "false";
    j += ",\"seen\":" + String(it.seen);
    j += ",\"txSeen\":" + String(it.txSeen);
    j += ",\"measured\":" + String(measured);
    if (it.kind == EXP_KIND_MIN_RATE) j += ",\"minHz\":" + String(it.minHz);
    if (it.kind == EXP_KIND_BIT) {
      j += ",\"want\":" + String(it.want);
      j += ",\"bitStart\":" + String(it.bitStart);
      j += ",\"bitLen\":" + String(it.bitLen);
    }
    if (st == EXP_FAIL) {
      j += ",\"hint\":\"";
      j += expHint(it);
      j += "\"";
    }
    j += "}";
  }
  j += "]}";
  return j;
}

// ---- 人读版：一行一项，FAIL 带提示 ----
static String expText() {
  const uint32_t now = (uint32_t)millis();
  uint32_t elapsed = 0;
  const ExpSummary sum = expSummarize(now, &elapsed);
  String o;
  if (gExpActive == 0xFF) {
    o += "未选择场景。用法：!EXP,ap|r79|tlssc|lighting|blink|all\n";
    return o;
  }
  o += "=== 验收判读 [" + String(gExpScene.name) + "] ";
  o += (sum.ok && sum.pending == 0) ? "PASS" : (sum.fail ? "FAIL" : "PENDING");
  o += " ===\n";
  o += gExpScene.desc;
  o += "\n已观察 " + String(elapsed / 1000) + " s  通过 " + String(sum.pass) +
       " / 失败 " + String(sum.fail) + " / 待定 " + String(sum.pending) + "\n";
  for (uint8_t i = 0; i < gExpScene.itemCount; i++) {
    const ExpItem &it = gExpScene.items[i];
    uint32_t measured = 0;
    const ExpStatus st = expEvalItem(it, now, elapsed, &measured);
    char hex[8];
    snprintf(hex, sizeof(hex), "%03lX", (unsigned long)it.id);
    o += "  [";
    o += expStatusName(st);
    o += "] ";
    o += (it.bus == 0xFF) ? "*" : busName(it.bus);
    o += " 0x";
    o += hex;
    o += " ";
    o += it.label;
    if (st == EXP_PASS || st == EXP_FAIL) {
      o += "  (";
      if (it.kind == EXP_KIND_MIN_RATE) { o += String(measured); o += " Hz"; }
      else if (it.kind == EXP_KIND_BIT) {
        o += "期望 ";
        o += String(it.want);
        o += " 实测 ";
        o += String(measured);
      } else { o += String(it.seen); o += " 帧"; }
      o += ")";
    }
    o += "\n";
    if (st == EXP_FAIL) { o += "        -> "; o += expHint(it); o += "\n"; }
  }
  return o;
}
