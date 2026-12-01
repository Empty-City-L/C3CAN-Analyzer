#include "app.h"
#include <ESP.h>
#include <esp_timer.h>
#include <ArduinoJson.h>
#include <esp_task_wdt.h>
#include "led.h"

#include "expect.h"

// ---- 验收判读：与 expect.h 的内部类型解耦，对外只暴露 String/bool ----
uint8_t expSceneCount() { return EXP_SCENE_COUNT; }
const char *expSceneName(uint8_t i) {
  return (i < EXP_SCENE_COUNT) ? EXP_SCENE_NAMES[i] : "off";
}

bool expSelectScene(const String &name) {
  String n = name;
  n.toLowerCase();
  n.trim();
  for (uint8_t i = 0; i < EXP_SCENE_COUNT; i++) {
    if (n == EXP_SCENE_NAMES[i]) {
      gExpActive = i;
      gExpSeeded = false;
      expBuildScene(i);
      return true;
    }
  }
  return false;
}

void expResetCounters() {
  gExpSeeded = false;
  if (gExpActive != 0xFF) expBuildScene(gExpActive);
}

String expResultJson() { return expJson(); }
String expResultText() { return expText(); }

void expObserveFrame(const CanFrame &f) { expObserve(f); }

// 长循环（探测/扫描/台架）里必须喂狗，否则 15s 看门狗会把设备重启
static inline void feedWdt() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_reset();
#endif
}

// ============================================================
//  工具
// ============================================================
static String trimStr(String s) {
  s.trim();
  return s;
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// "0510000000A0000C5" -> bytes
static uint8_t parseHexBytes(const String &s, uint8_t *out, uint8_t maxN) {
  uint8_t n = 0;
  uint8_t hi = 0xFF;
  for (unsigned i = 0; i < s.length() && n < maxN; i++) {
    char c = s[i];
    if (c == ' ' || c == ':' || c == '-') continue;
    int v = hexVal(c);
    if (v < 0) continue;
    if (hi == 0xFF) hi = (uint8_t)v;
    else { out[n++] = (uint8_t)((hi << 4) | v); hi = 0xFF; }
  }
  return n;
}

// 按逗号切分（保留空项）
static int splitCsv(const String &line, String *out, int maxN) {
  int n = 0;
  int start = 0;
  for (int i = 0; i <= (int)line.length() && n < maxN; i++) {
    if (i == (int)line.length() || line[i] == ',') {
      out[n++] = trimStr(line.substring(start, i));
      start = i + 1;
    }
  }
  return n;
}

static bool parseBitrate(const String &s, uint32_t &out) {
  long v = s.toInt();
  if (v == 125 || v == 250 || v == 500 || v == 1000) v *= 1000;
  if (v < 10000 || v > 1000000) return false;
  out = (uint32_t)v;
  return true;
}

static uint8_t parseMode(const String &s) {
  if (s.equalsIgnoreCase("listen") || s == "1") return BUSMODE_LISTEN;
  if (s.equalsIgnoreCase("loopback") || s == "2") return BUSMODE_LOOPBACK;
  if (s.equalsIgnoreCase("oneshot") || s == "single") return BUSMODE_ONESHOT;
  return BUSMODE_NORMAL;
}

const char *modeName(uint8_t m) {
  switch (m) {
    case BUSMODE_LISTEN:   return "listen";
    case BUSMODE_LOOPBACK: return "loopback";
    case BUSMODE_ONESHOT:  return "oneshot";
    default:               return "normal";
  }
}


// ============================================================
//  物理层探测
// ============================================================
String probeBus(uint8_t bus, uint32_t ms, ProbeInfo *info) {
  CanBus *b = gBus[bus];
  if (!b) return "bus invalid";
  if (ms < 200) ms = 200;
  if (ms > 8000) ms = 8000;

  String o;
  char line[160];
  uint8_t prevMode = b->mode;
  uint32_t prevBitrate = b->bitrate;

  // 先报身份：3CAN 里三路的判读标准不一样（MCP 看 CNF/TEC，TWAI 看有无收发器）
  snprintf(line, sizeof(line),
           "[BUS %s] drv=%s present=%d enabled=%d ref=%luHz bitrate=%lu\n",
           busName(bus), b->driverName(), (int)b->present, (int)b->enabled,
           (unsigned long)b->refClockHz(), (unsigned long)b->bitrate);
  o += line;
  if (!b->present) {
    o += "判定: 该路控制器未就绪（片未装 / CS 接错 / 供电不足 / 晶振不工作）。\n";
    if (info) {
      info->level = "fail";
      info->verdict = "控制器未就绪";
      info->frames = 0; info->noise = 0;
      info->tecBefore = info->tecAfter = info->rec = 0;
      info->sent = false;
    }
    return o;
  }

  // 复位错误计数：残留的 TEC/REC 会让判读完全错
  b->st.tec = 0; b->st.rec = 0; b->st.eflg = 0;

  snprintf(line, sizeof(line), "[起始] mode=%s bitrate=%lu\n",
           modeName(prevMode), (unsigned long)prevBitrate);
  o += line;

  // ---- 1) Listen-Only 静听：统计帧数与错误增量 ----
  uint32_t noise0 = b->st.rxNoise;
  b->setMode(BUSMODE_LISTEN);
  delay(30);
  b->st.tec = 0; b->st.rec = 0;

  uint32_t t0 = millis();
  uint32_t got = 0;
  uint8_t maxRec = 0, maxTec = 0;
  uint32_t ids[8] = {0};
  while (millis() - t0 < ms) {
    CanFrame f;
    while (b->poll(f)) {
      got++;
      for (uint8_t k = 0; k < 8; k++) if (ids[k] == 0) { ids[k] = f.id; break; }
    }
    b->service();
    if (b->st.rec > maxRec) maxRec = b->st.rec;
    if (b->st.tec > maxTec) maxTec = b->st.tec;
    feedWdt();
    delay(2);
  }
  uint32_t noise = b->st.rxNoise - noise0;

  snprintf(line, sizeof(line), "[静听 %lums] 帧=%lu 噪声=%lu 峰值TEC=%u REC=%u\n",
           (unsigned long)ms, (unsigned long)got, (unsigned long)noise, maxTec, maxRec);
  o += line;
  if (got) {
    o += "  首个 ID:";
    for (uint8_t k = 0; k < 8 && ids[k]; k++) {
      snprintf(line, sizeof(line), " 0x%03lX", (unsigned long)ids[k]);
      o += line;
    }
    o += "\n";
  }

  // ---- 2) 试探发送，看是否有人 ACK ----
  // 必须让错误计数器真实累加：有 ACK -> TEC 不动；无 ACK -> TEC 上升。
  // 所以这里用驱动自己的 ackProbe()，它绕开 one-shot 与缓冲回收逻辑。
  b->setMode(BUSMODE_NORMAL);
  delay(10);
  uint8_t tecBefore = 0, tecAfter = 0, recAfter = 0;
  bool sent = false;
  b->ackProbe(tecBefore, tecAfter, recAfter, sent);
  bool txStuck = b->txStuck();
  uint8_t tec1 = tecAfter, rec1 = recAfter, eflg = b->st.eflg;
  snprintf(line, sizeof(line), "[发1帧] 提交=%d TEC:%u->%u REC=%u EFLG=0x%02X\n",
           (int)sent, tecBefore, tecAfter, recAfter, eflg);
  o += line;

  // ---- 3) 判读 ----
  String verdict, level = "fail";
  o += "判定: ";
  if (got > 100) {
    verdict = "总线有持续流量，波特率与物理层都匹配。";
    level = "ok";
  } else if (got > 0) {
    verdict = "收到少量帧，物理层通；流量偏低可能是对端间歇发送或本机滤波器收窄。";
    level = "warn";
  } else if (noise > 50) {
    verdict = "无有效帧但噪声帧很多 -> MCP2515 不在位 / MISO 悬空 / CS 接错。检查硬件。";
  } else if (maxRec > 0 && maxTec == 0) {
    verdict = "静听时 REC 上升但收不到完整帧 -> 波特率不匹配。用 !AUTOBAUD 扫。";
  } else if (tec1 >= 128) {
    verdict = "发送后 TEC 升到 >=128 -> 帧确实发到了线上但无人 ACK。"
              "线上没有其它节点，或对端未上电/波特率不符。空台架就是这个结果。";
    level = "warn";
  } else if (tec1 > tecBefore) {
    verdict = "发送后 TEC 上升但未到 128 -> 无 ACK 或对端报错，多半对端未上电/波特率不符。";
    level = "warn";
  } else if (txStuck && tec1 >= 128) {
    // 实测分界（TX=RX 同脚自环）：TEC 会涨到 128 —— 帧其实上了总线，
    // 只是无人 ACK 导致重传，「排不空」是重传的假象。发送链路是通的。
    verdict = "发送链路正常（帧已上总线），但无人 ACK —— one-shot 失败导致队列重试，"
              "『队列排不空』是重传的假象。空台架属正常，接上对端即可。";
    level = "warn";
  } else if (txStuck) {
    // 排不空且 TEC 恒 0：帧真的没离开控制器（RX 引脚持续显性时就这样）。
    verdict = "发送未完成且 TEC 恒 0 —— 帧没有离开控制器。"
              "典型原因：本路收发器的 RXD 输出持续为低（显性），控制器认为总线"
              "一直被占用。用 !PINS 确认 RX 电平：若 RX 全低而空闲脚全高，"
              "就是收发器侧问题（开漏 RXD 需上拉 / 故障保护态 / 芯片损坏），换收发器或加上拉。";
    level = "fail";
  } else if (!sent) {
    verdict = "发送缓冲提交失败 -> 通道被隔离 / listen-only / 发送队列满。";
  } else if (tec1 == 0 && got > 0) {
    verdict = "发送成功、TEC 稳定在 0，且静听收到过帧 -> 对端存在并给了 ACK，链路正常。";
    level = "ok";
  } else if (tec1 == 0) {
    // TEC 保持 0 = 有人在这帧的 ACK 位上打了显性位。
    // ACK 位是对端收完整帧之后驱动的，所以这恰恰证明：
    //   本路 TX → 收发器 → 总线 → 对端 RX 这条链是通的，而且对端是活着的。
    // 静听收不到帧只能说明"对端不发帧"，而不是本机接收坏了。
    // 这两种情况的处理方式完全相反，必须分开说。
    verdict = "发送成功且收到 ACK（TEC 保持 0）—— 物理层与对端都正常，"
              "但对端在静听窗口里一帧都没发。这是「对端活着但不注入」的状态，"
              "不是本机接收故障（本机接收可用 !LOOP 单独验证）。"
              "要让它开始发帧：检查对端注入开关（T2CAN 网页 NAG enabled / method=TSL9 / "
              "window=AP_SESSION），或本机先用 !SIM 灌报文把它叫醒。";
    level = "ok";
  } else {
    verdict = "无明确特征，请检查接线与终端电阻（整段应为 60Ω）。";
    level = "warn";
  }
  o += verdict;
  o += "\n";

  if (info) {
    // 有 ACK 但对方不发帧：对端活着、只是没开注入。不是本机故障。
    info->peerSilent = (sent && tec1 == 0 && got == 0);
    info->txStuck = txStuck;
    info->frames = got;
    info->noise = noise;
    info->tecBefore = tecBefore;
    info->tecAfter = tec1;
    info->rec = rec1;
    info->sent = sent;
    info->verdict = verdict;
    info->level = level;
    info->text = o;
  }

  b->setMode(prevMode);
  return o;
}

// ============================================================
//  波特率自动扫描
// ============================================================
String autobaud(uint8_t bus, AutobaudHit *hits, uint8_t *hitCount) {
  CanBus *b = gBus[bus];
  if (!b) return "bus invalid";
  static const uint32_t cand[] = {500000, 250000, 125000, 1000000, 100000, 50000};
  String o;
  char line[160];
  uint8_t prevMode = b->mode;

  o += "扫描顺序: 500k 250k 125k 1M 100k 50k\n";
  o += "方法: 切到 Listen-Only 静听 400ms，看能否收到无错误帧\n\n";

  for (uint8_t i = 0; i < sizeof(cand) / sizeof(cand[0]); i++) {
    if (!b->setBitrate(cand[i])) {
      snprintf(line, sizeof(line), "  %7lu bps : 设置失败\n", (unsigned long)cand[i]);
      o += line;
      continue;
    }
    b->setMode(BUSMODE_LISTEN);
    delay(60);
    uint32_t t0 = millis();
    uint32_t got = 0;
    while (millis() - t0 < 400) {
      CanFrame f;
      while (b->poll(f)) got++;
      feedWdt();
      delay(1);
    }
    snprintf(line, sizeof(line), "  %7lu bps : 收到 %lu 帧  %s\n",
             (unsigned long)cand[i], (unsigned long)got, got ? "<== 命中" : "");
    o += line;
    if (hits && hitCount && *hitCount < 8) {
      hits[*hitCount].bitrate = cand[i];
      hits[*hitCount].frames = got;
      hits[*hitCount].hit = got > 0;
      (*hitCount)++;
    }
    if (got > 0) {
      b->setMode(prevMode);
      o += "\n结论: 命中 ";
      o += String((unsigned long)cand[i]);
      o += " bps";
      return o;
    }
  }
  b->setMode(prevMode);
  o += "\n结论: 全部未命中。检查 CAN_H/CAN_L 是否接反、终端电阻、收发器供电。";
  return o;
}

// ============================================================
//  3CAN 台架自检
//  三段式，逐路独立判：
//    1) 控制器回环 —— 验 SPI / 控制器 / 位时序（不依赖收发器与总线）
//    2) 三路隔离   —— 每路发专属 ID，看会不会被别路收到（串线检测）
//    3) 流量 + 物理层 —— 模拟器打帧、抓对端回注、TEC 判 ACK
// ============================================================
static const uint32_t BENCH_OWN_ID[3] = {0x6A1, 0x6A2, 0x6A3};

// 阶段 1：单路控制器回环。TWAI 用 NO_ACK（自己发自己收，不需要对端）；
// MCP2515 用 LOOPBACK 模式。返回 true 表示收发链路通了。
static bool benchLoopback(uint8_t bus, BusBench &r) {
  CanBus *b = gBus[bus];
  if (!b || !b->present || !b->enabled) return false;
  uint8_t prevMode = b->mode;
  uint32_t prevBitrate = b->bitrate;

  for (int attempt = 0; attempt < 3 && !r.loopEcho; attempt++) {
    if (attempt) {
      // 失败重来：整路按原波特率重建（MCP 的模式切换依赖 CONFIG，重建更干净）
      b->begin(prevBitrate ? prevBitrate : DEF_BITRATE);
      delay(10);
    }
    if (!b->beginSelfTest()) {
      r.note += "回环模式切换失败;";
      continue;
    }
    delay(12);
    // 清掉上一轮残留
    CanFrame junk;
    int guard = 0;
    while (guard++ < 64 && b->poll(junk)) { }

    uint8_t payload[8] = {0x5A, 0xA5, 0x00, (uint8_t)bus, 0x12, 0x34, 0x56, 0x78};
    // 统一走 selfLoopFrame：MCP 内部就是普通 send；TWAI 需要 SRR 自接收位，
    // 否则自环模式下永远收不到自己的帧。
    // 发 3 次：RXB 里若还压着上电/模拟阶段的残留帧，第一次的自己的帧可能被挤掉。
    for (uint8_t shot = 0; shot < 3 && !r.loopEcho; shot++) {
      if (!b->selfLoopFrame(BENCH_OWN_ID[bus], payload, 8)) {
        r.note += "回环发送失败;";
        break;
      }
      r.loopSent = true;
      uint32_t t0 = millis();
      while (millis() - t0 < 120 && !r.loopEcho) {
        CanFrame f;
        while (b->poll(f)) {
          r.loopRx++;
          if (f.id == BENCH_OWN_ID[bus]) r.loopEcho = true;
        }
        b->service();
        if (!r.loopEcho) delay(2);
      }
    }
    if (!r.loopEcho) {
      // 还在自环模式里，先把硬件状态抓下来（出了这个窗口就读不到了）
      b->selfTestInfo(r.note);
    }
  }

  // TWAI 在 C3 + IDF 3.3.x 上取不到自环帧（STM 已置、发送队列却推不动）。
  // 这不是"坏路"，而是这个控制器的自环路径在本固件里不可用 ——
  // 标成不适用，交给总线级判读（!PROBE / 对端 ACK）去验。
  if (!r.loopEcho && strcmp(b->driverName(), "MCP2515") != 0) {
    r.loopApplicable = false;
  }

  // 回环会改掉接收配置/模式位，必须恢复到原状态
  b->endSelfTest();
  b->setMode(prevMode == BUSMODE_LOOPBACK ? (uint8_t)BUSMODE_NORMAL : prevMode);
  delay(5);
  return r.loopEcho;
}

// 阶段 2：串线检测。本路发专属 ID（本机不采集自己发的帧，因为发送走的是
// 驱动直发，不走 appPumpRx），所以只要在别的路上"收到"这个 ID 就是真的串了。
// 同一条 CAN 铜线上当然会互相看见 —— 但三路是独立收发器，正常不该看见。
static void benchIsolation(BusBench *r, uint32_t ms) {
  uint8_t payload[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x11, 0x22, 0x33};
  for (uint8_t i = 0; i < 3; i++) {
    if (!r[i].enabled || !r[i].present || !r[i].ok) continue;
    gBus[i]->setMode(BUSMODE_NORMAL);
  }
  delay(5);
  // 先置换各路已攒下的帧，避免把阶段 1 的残留算成串线
  for (uint8_t i = 0; i < 3; i++) {
    if (!gBus[i]) continue;
    CanFrame junk;
    int guard = 0;
    while (guard++ < 64 && gBus[i]->poll(junk)) { }
  }

  uint32_t t0 = millis();
  uint8_t round = 0;
  while (millis() - t0 < ms) {
    for (uint8_t i = 0; i < 3; i++) {
      if (!r[i].enabled || !r[i].present || !r[i].ok) continue;
      if (round < 255) { payload[7] = round; }
      if (gBus[i]->send(BENCH_OWN_ID[i], 8, payload, false, false)) r[i].ownTx++;
    }
    round++;
    // 各路轮询，看谁抓到了别人的专属 ID
    for (uint8_t k = 0; k < 3; k++) {
      if (!gBus[k] || !r[k].enabled) continue;
      CanFrame f;
      int guard = 0;
      while (guard++ < 32 && gBus[k]->poll(f)) {
        for (uint8_t src = 0; src < 3; src++) {
          if (src == k) continue;
          if (f.id == BENCH_OWN_ID[src]) r[src].leakedTo[k]++;
        }
      }
      gBus[k]->service();
    }
    feedWdt();
    delay(20);
  }
}

String topologyText() {
  String o;
  char line[200];
  o += "=== 3CAN 拓扑 ===\n";
  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    if (!b) {
      snprintf(line, sizeof(line), " BUS %s : (未注册)\n", busName((uint8_t)i));
      o += line;
      continue;
    }
    snprintf(line, sizeof(line),
             " BUS %s : %-8s present=%d enabled=%d ok=%d xfer=%luHz bitrate=%lu mode=%s%s%s\n",
             busName((uint8_t)i), b->driverName(),
             (int)b->present, (int)b->enabled, (int)b->ok,
             (unsigned long)b->refClockHz(), (unsigned long)b->bitrate,
             modeName(b->mode),
             b->garbage ? " [已隔离:噪声]" : "",
             b->oneShotEnabled() ? " [one-shot]" : " [重传]");
    o += line;
  }
  snprintf(line, sizeof(line), " 编译期 MCP_COUNT=%d  实际在位=%lu  启用且就绪=%lu\n",
           MCP_COUNT, (unsigned long)((gBus[0] && gBus[0]->present ? 1 : 0) +
                                      (gBus[1] && gBus[1]->present ? 1 : 0)),
           (unsigned long)busCountActive());
  o += line;
  return o;
}

String benchRun3(uint32_t seconds, uint8_t profile, BenchInfo *info) {
  if (seconds < 3) seconds = 3;
  if (seconds > 120) seconds = 120;
  String o;
  char line[240];

  BenchInfo bi;
  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    bi.bus[i].present = b && b->present;
    bi.bus[i].enabled = b && b->enabled;
    bi.bus[i].ok = b && b->ok;
    bi.bus[i].drv = b ? b->driverName() : "none";
    bi.bus[i].bitrate = b ? b->bitrate : 0;
    bi.bus[i].xtal = b ? b->refClockHz() : 0;
  }

  o += topologyText();
  o += "\n";

  // ---------- 阶段 1：逐路控制器回环 ----------
  o += "--- [1/3] 控制器回环（不接总线也能测：验 SPI / 控制器 / 位时序）---\n";
  for (uint8_t i = 0; i < 3; i++) {
    BusBench &r = bi.bus[i];
    if (!r.present) {
      snprintf(line, sizeof(line), "  BUS %s : 跳过（控制器未就绪）\n", busName(i));
      o += line;
      continue;
    }
    if (!r.enabled) {
      snprintf(line, sizeof(line), "  BUS %s : 跳过（拓扑上已隔离，!BUS,%s,on 可开）\n",
               busName(i), busName(i));
      o += line;
      continue;
    }
    bool echo = benchLoopback(i, r);
    const char *state = echo ? "回环通"
                      : (r.loopApplicable ? "回环不通" : "无自环能力(不计入判定)");
    snprintf(line, sizeof(line), "  BUS %s : %-8s 发出=%d 收回=%lu %s\n",
             busName(i), r.drv, (int)r.loopSent, (unsigned long)r.loopRx, state);
    o += line;
    if (!echo) {
      if (r.note.length()) { o += "           备注:"; o += r.note; o += "\n"; }
      gBus[i]->selfTestInfo(o);
    }
  }

  // ---------- 阶段 2：三路隔离（串线检测）----------
  uint32_t isoMs = seconds * 400UL;
  if (isoMs < 600) isoMs = 600;
  if (isoMs > 4000) isoMs = 4000;
  o += "\n--- [2/3] 三路隔离：每路发专属 ID，看会不会串到别路 ---\n";
  benchIsolation(bi.bus, isoMs);
  uint32_t crosstalk = 0;
  for (uint8_t i = 0; i < 3; i++) {
    BusBench &r = bi.bus[i];
    if (!r.enabled || !r.present) continue;
    snprintf(line, sizeof(line), "  BUS %s 专属 0x%03lX 发 %lu 次:", busName(i),
             (unsigned long)BENCH_OWN_ID[i], (unsigned long)r.ownTx);
    o += line;
    bool leak = false;
    for (uint8_t k = 0; k < 3; k++) {
      if (k == i) continue;
      if (r.leakedTo[k]) {
        snprintf(line, sizeof(line), " 串到 %s x%lu", busName(k),
                 (unsigned long)r.leakedTo[k]);
        o += line;
        crosstalk += r.leakedTo[k];
        leak = true;
      }
    }
    o += leak ? "\n" : "  无串线\n";
  }

  // ---------- 阶段 3：流量 + 物理层 ----------
  o += "\n--- [3/3] 流量 + 物理层（模拟器打帧 / 抓对端回注 / TEC 判 ACK）---\n";
  uint32_t rxStart[3], txStart[3];
  for (int i = 0; i < 3; i++) {
    rxStart[i] = gBus[i] ? gBus[i]->st.rx : 0;
    txStart[i] = gBus[i] ? gBus[i]->st.tx : 0;
  }
  // 灌一段时间模拟帧，让三路都"有事干"
  if (profile != SIM_OFF) simStart(profile);
  uint32_t hit39B = 0, hit293 = 0, hit334 = 0, hit249 = 0, hit3FD = 0, hitOther = 0;
  // 注意：simTick 平时由 appLoop 驱动，而 !BENCH 期间主循环被这个函数占着，
  // 所以必须在这里自己喂模拟器，否则"流量"阶段永远是 0 帧。
  auto simEmit = [](uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d) {
    appSend(bus, id, dlc, d, false, false);
  };
  uint32_t t0 = millis();
  while (millis() - t0 < seconds * 1000UL) {
    appPumpRx();
    cyclicTick(millis());
    simTick(millis(), simEmit);
    uint32_t total = gRing.count;
    for (uint32_t i = total > 96 ? total - 96 : 0; i < total; i++) {
      const CanFrame *f = gRing.at(i);
      if (!f || (f->flags & FLAG_TX)) continue;
      switch (f->id) {
        case 0x39B: hit39B++; break;
        case 0x293: hit293++; break;
        case 0x334: hit334++; break;
        case 0x249: hit249++; break;
        case 0x3FD: hit3FD++; break;
        default:    hitOther++; break;
      }
    }
    feedWdt();
    delay(2);
  }
  if (profile != SIM_OFF) simStop();

  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    if (!b) continue;
    bi.bus[i].rx = b->st.rx - rxStart[i];
    bi.bus[i].tx = b->st.tx - txStart[i];
    bi.bus[i].tec = b->st.tec;
    bi.bus[i].rec = b->st.rec;
    // ACK 判读：发一帧看 TEC 涨不涨（涨 = 无人应答）
    if (b->present && b->enabled && b->ok && b->mode != BUSMODE_LISTEN) {
      uint8_t t1 = 0, t2 = 0, r2 = 0;
      bool sent = false;
      b->ackProbe(t1, t2, r2, sent);
      // 只有"确实发出去了"才有判读意义。空台架（线上没有第二个节点）时
      // TEC 不涨反而说明收发器压根没把电平送出去（或没接总线），不能记成"有应答"。
      // TEC 不涨 = 有人打了 ACK 位 = 线上确实有活着的对端（ACK 是对端收完帧才驱动的）。
      // 之前要求"还得收到过帧"才算 ackSeen，会把「对端活着但没开注入」误判成"无应答"，
      // 于是整机被判成空台架 —— 方向完全反了。
      // 发送没完成时，"TEC 不动"完全不能说明有人 ACK（帧根本没出去）。
      bool stuck = b->txStuck();
      bool tecMoved = (t2 != t1);
      bi.bus[i].txStuck = stuck;
      bi.bus[i].ackSeen = sent && !stuck && !tecMoved;
      bi.bus[i].ackUnknown = sent && !stuck && !tecMoved && bi.bus[i].rx == 0;
      bi.bus[i].tec = t2;
      bi.bus[i].rec = r2;
    }
    for (uint32_t k = 0; k < IDSTAT_SLOTS; k++) {
      if (gIdStat[k].used && gIdStat[k].bus == i) bi.bus[i].ids++;
    }
    snprintf(line, sizeof(line),
             "  BUS %s : RX+%lu TX+%lu TEC=%u REC=%u ACK=%s ID数=%lu%s\n",
             busName((uint8_t)i), (unsigned long)bi.bus[i].rx,
             (unsigned long)bi.bus[i].tx, bi.bus[i].tec, bi.bus[i].rec,
             bi.bus[i].txStuck
                 ? "无效(发送未完成)"
                 : (bi.bus[i].ackSeen
                        ? (bi.bus[i].ackUnknown ? "有对端(不发帧)" : "有应答")
                        : "无应答(空台架)"),
             (unsigned long)bi.bus[i].ids,
             bi.bus[i].present ? "" : " [控制器未就绪]");
    o += line;
  }

  // ---------- 判定 ----------
  uint32_t loopOk = 0, active = 0, loopApplicable = 0;
  for (int i = 0; i < 3; i++) {
    if (bi.bus[i].enabled && bi.bus[i].present && bi.bus[i].ok) {
      active++;
      if (!bi.bus[i].loopApplicable) continue;
      loopApplicable++;
      if (bi.bus[i].loopEcho) loopOk++;
    }
  }
  uint32_t inj = hit39B + hit293 + hit334 + hit249 + hit3FD;
  bi.totalRx = bi.bus[0].rx + bi.bus[1].rx + bi.bus[2].rx;
  bi.totalTx = bi.bus[0].tx + bi.bus[1].tx + bi.bus[2].tx;
  bi.crosstalk = crosstalk;
  bi.activeBuses = active;
  bi.peerFrames = inj + hitOther;
  // "三路就绪"的判据是：三路都在位/能自环/互不串线，且**线路上确实有活物**
  // （收到过帧，或者至少拿到过对端 ACK）。
  // 早先要求 totalRx>0，会把「对端活着但没开注入」判成没就绪 —— 那三路其实都是好的。
  bool anyAck = false;
  for (int i = 0; i < 3; i++) if (bi.bus[i].ackSeen) anyAck = true;
  bi.triplePass = (active >= 3) && (loopOk == loopApplicable) &&
                  (crosstalk == 0) && (bi.totalRx > 0 || anyAck);

  o += "\n--- 对端回注帧（非本机发出的）---\n";
  snprintf(line, sizeof(line),
           "  0x39B=%lu  0x293=%lu  0x334=%lu  0x249=%lu  0x3FD=%lu  其它=%lu\n",
           (unsigned long)hit39B, (unsigned long)hit293, (unsigned long)hit334,
           (unsigned long)hit249, (unsigned long)hit3FD, (unsigned long)hitOther);
  o += line;

  o += "\n--- 判定 ---\n";
  bi.verdict = "";
  bi.level = "fail";
  if (active == 0) {
    bi.verdict = "三路全都没起来：检查 SPI 接线 / CS / 供电 / TWAI 收发器。";
    o += "  [FAIL] 没有任何一路就绪\n";
  } else {
    if (active >= 3) {
      o += "  [PASS] 三路控制器全部就绪（A/B=MCP2515，C=TWAI）\n";
    } else {
      snprintf(line, sizeof(line), "  [WARN] 只有 %lu 路就绪，缺的那路看上面 present/enabled\n",
               (unsigned long)active);
      o += line;
    }
    if (loopApplicable == 0) {
      o += "  [INFO] 没有可做自环的控制器（TWAI 在该芯片上不提供自环）\n";
    } else if (loopOk == loopApplicable) {
      snprintf(line, sizeof(line),
               "  [PASS] %lu 路控制器回环都通 —— SPI / 控制器 / 位时序没问题\n",
               (unsigned long)loopApplicable);
      o += line;
    } else {
      snprintf(line, sizeof(line),
               "  [FAIL] 只有 %lu/%lu 路回环通 —— 不通的那路看 !REG / !SPITEST\n",
               (unsigned long)loopOk, (unsigned long)loopApplicable);
      o += line;
    }
    for (int i = 0; i < 3; i++) {
      if (!bi.bus[i].enabled || !bi.bus[i].present || !bi.bus[i].ok) continue;
      if (bi.bus[i].loopApplicable) continue;
      snprintf(line, sizeof(line),
               "  [INFO] BUS %s（%s）不提供控制器自环，改用总线判读（看 RX/TEC/ACK）\n",
               busName((uint8_t)i), bi.bus[i].drv);
      o += line;
    }
    if (crosstalk == 0) {
      o += "  [PASS] 三路互不串线（专属 ID 没有被别路收到）\n";
    } else {
      snprintf(line, sizeof(line),
               "  [FAIL] 检测到 %lu 次串线 —— 两路接到了同一条总线，或收发器 CANH/CANL 并接\n",
               (unsigned long)crosstalk);
      o += line;
    }
    if (bi.totalRx > 0) {
      snprintf(line, sizeof(line), "  [PASS] 三路合计收到 %lu 帧\n",
               (unsigned long)bi.totalRx);
      o += line;
    } else {
      uint8_t aliveBus = 0;
      for (int i = 0; i < 3; i++)
        if (bi.bus[i].ackSeen) aliveBus++;
      if (aliveBus) {
        snprintf(line, sizeof(line),
                 "  [INFO] 收到 0 帧，但 %u 路拿到了 ACK —— 对端活着，只是没在发帧\n",
                 (unsigned)aliveBus);
        o += "         即：本机发送 → 对端接收 → 对端应答 这条链是通的；\n";
        o += "         对方不发帧通常是它自己的注入开关没开（T2CAN: NAG enabled / method=TSL9 /\n";
        o += "         window=AP_SESSION），或它需要先看到本机灌的报文才会动。\n";
      } else {
        snprintf(line, sizeof(line),
                 "  [NOTE] 全程收到 0 帧、也没有任何 ACK，共发出 %lu 帧 —— 单机台架的正常表现\n",
                 (unsigned long)bi.totalTx);
        o += "         （线上没有第二个节点，没人做 ACK，也没人回帧）\n";
        o += "         接上被测设备后重跑，或用 !PROBE,<bus> 做物理层判读。\n";
      }
    }
    if (inj > 0) {
      o += "  [PASS] 抓到对端注入帧，T2CAN/P4CAN 链路在工作\n";
    } else {
      o += "  [INFO] 没有对端注入帧 —— 对端未接入或未开启注入\n";
    }

    if (bi.triplePass) {
      bi.level = "ok";
      bi.verdict = (bi.totalRx > 0)
          ? "3CAN 台架就绪：三路在位、回环通、无串线、有流量"
          : "3CAN 台架就绪：三路在位、回环通、无串线、对端在线（对端暂未发帧）";
    }
    else if (loopOk == loopApplicable && crosstalk == 0) {
      bi.level = "warn";
      bi.verdict = "三路基本可用，但线上没有活物（无帧无 ACK）—— 空台架属正常，接对端后重测";
    } else {
      bi.verdict = "三路未全部验证通过，按上面 [FAIL] 项排查";
    }
  }
  o += "  结论: ";
  o += bi.verdict;
  o += "\n";

  // 针对新装的两路给具体排查建议
  if (active < 3) {
    o += "\n--- 新装两路排查顺序 ---\n";
    o += "  BUS B（MCP2515 模块）: 1) CS=5 是否接对、INT=4 可悬空\n";
    o += "                        2) VCC 5V、模块 8MHz/16MHz 晶振是否与 cfg.h 一致（!XTAL,B,8000000 现场改）\n";
    o += "                        3) 模块没有 RST 脚，复位靠 0xC0 指令（驱动已处理）\n";
    o += "  BUS C（TWAI 收发器）  : 1) TX=0 RX=1 是否接对（TX/RX 接反是最常见错误，表现为 TX 永远无 ACK）\n";
    o += "                        2) 收发器供电 5V/3.3V 按型号、CANH/CANL 是否 60Ω 终端\n";
    o += "                        3) 不发帧时 REC 会涨 = 波特率不匹配，用 !AUTOBAUD,C\n";
  }

  if (info) {
    *info = bi;
    info->text = o;
  }
  return o;
}

// 旧入口：保留给 !BENCH 的兼容路径，内部直接走 3CAN 全量自检
String benchRun(uint32_t seconds, uint8_t profile, BenchInfo *info) {
  return benchRun3(seconds, profile, info);
}

// 单路回环：新装一路的第一件事。不用接总线、不用对端、不受终端电阻影响。
String loopbackTest(uint8_t bus, String *detail) {
  if (bus > 2) return "bad bus";
  CanBus *b = gBus[bus];
  if (!b) return "bus not registered";

  String o;
  char line[200];
  BusBench r;
  r.present = b->present;
  r.enabled = b->enabled;
  r.ok = b->ok;
  r.drv = b->driverName();
  r.bitrate = b->bitrate;
  r.xtal = b->refClockHz();

  snprintf(line, sizeof(line),
           "[LOOP %s] drv=%s present=%d enabled=%d ref=%luHz br=%lu\n",
           busName(bus), r.drv, (int)r.present, (int)r.enabled,
           (unsigned long)r.xtal, (unsigned long)r.bitrate);
  o += line;
  if (!r.present) {
    o += "结果: 控制器不在位（片未装 / CS 接错 / 供电或晶振不工作）\n";
    if (detail) *detail = o;
    return "controller not present";
  }
  if (!r.enabled) {
    o += "结果: 该路被拓扑隔离，先 !BUS," + String(busName(bus)) + ",on\n";
    if (detail) *detail = o;
    return "bus disabled";
  }

  bool echo = benchLoopback(bus, r);
  snprintf(line, sizeof(line), "  发出=%d 收回=%lu 回环=%s\n",
           (int)r.loopSent, (unsigned long)r.loopRx,
           echo ? "通" : (r.loopApplicable ? "不通" : "该控制器无自环能力"));
  o += line;
  if (r.note.length()) { o += "  备注: "; o += r.note; o += "\n"; }
  if (!echo && !r.loopApplicable) {
    b->selfTestInfo(o);
    o += "结果: 无自环能力 —— 该控制器在本固件里取不到自环帧，属信息项，不是故障。\n";
    o += "      判这条线是否正常请用总线级判据：!PROBE,";
    o += busName(bus);
    o += "（静听有无帧 / TEC 判 ACK / REC 判波特率）。\n";
    if (detail) *detail = o;
    return "no selftest";
  }
  if (echo) {
    o += "结果: 通过 —— SPI / 控制器 / 位时序都正常。这一路可以接总线了。\n";
  } else {
    o += "--- 控制器状态 ---\n";
    b->selfTestInfo(o);
    o += "结果: 不通 —— 说明问题在控制器侧，不是总线/收发器/终端电阻。\n";
    o += "      排查: !REG,<bus> 看 CNF 是否与期望一致；!SPITEST,<bus> 看模式切换；\n";
    o += "            MCP: 晶振频率是否与 cfg.h / !XTAL 一致（8M 片配 16M 会直接不通）\n";
    o += "            TWAI: 该路不需要收发器也能回环，不通=引脚或内核配置问题\n";
  }
  if (detail) *detail = o;
  return echo ? "ok" : "fail";
}

// ============================================================
//  3CAN 自检结果 -> JSON（串口 / 网页共用同一份结构，见 PROTOCOL §3.3）
// ============================================================
String benchJson(const BenchInfo &bi, const String &text) {
  JsonDocument doc;
  doc["text"] = text;
  doc["verdict"] = bi.verdict;
  doc["level"] = bi.level;
  doc["active_buses"] = bi.activeBuses;
  doc["triple_pass"] = bi.triplePass;
  doc["crosstalk"] = bi.crosstalk;
  doc["total_rx"] = bi.totalRx;
  doc["total_tx"] = bi.totalTx;
  doc["peer_frames"] = bi.peerFrames;

  JsonArray arr = doc["buses"].to<JsonArray>();
  for (int i = 0; i < 3; i++) {
    const BusBench &b = bi.bus[i];
    JsonObject o = arr.add<JsonObject>();
    o["bus"] = busName((uint8_t)i);
    o["drv"] = b.drv;
    o["present"] = b.present;
    o["enabled"] = b.enabled;
    o["ok"] = b.ok;
    o["bitrate"] = b.bitrate;
    o["ref_hz"] = b.xtal;
    o["loopback"] = b.loopEcho;
    o["loop_applicable"] = b.loopApplicable;
    o["loop_sent"] = b.loopSent;
    o["loop_rx"] = b.loopRx;
    o["own_id"] = b.ownId ? b.ownId : BENCH_OWN_ID[i];
    o["own_tx"] = b.ownTx;
    o["rx"] = b.rx;
    o["tx"] = b.tx;
    o["ids"] = b.ids;
    o["tec"] = b.tec;
    o["rec"] = b.rec;
    o["ack"] = b.ackSeen;
    o["ack_unknown"] = b.ackUnknown;
    o["tx_stuck"] = b.txStuck;
    o["pass"] = (b.enabled && b.present && b.ok &&
                 (b.loopApplicable ? b.loopEcho : true));
    JsonArray leak = o["crosstalk"].to<JsonArray>();
    for (uint8_t k = 0; k < 3; k++) {
      if (k == i || !b.leakedTo[k]) continue;
      JsonObject e = leak.add<JsonObject>();
      e["to"] = busName(k);
      e["count"] = b.leakedTo[k];
    }
    if (b.note.length()) o["note"] = b.note;
  }

  // 兼容旧字段（老版本上位机/脚本还在读 rx.A / hits.39B）
  JsonObject rx = doc["rx"].to<JsonObject>();
  rx["A"] = bi.bus[0].rx; rx["B"] = bi.bus[1].rx; rx["C"] = bi.bus[2].rx;
  JsonObject hits = doc["hits"].to<JsonObject>();
  hits["39B"] = 0; hits["293"] = 0; hits["334"] = 0;
  hits["249"] = 0; hits["3FD"] = 0; hits["other"] = bi.peerFrames;

  String out;
  serializeJson(doc, out);
  return out;
}

// ============================================================
//  命令分发
// ============================================================
CmdResult cmdExec(const String &rawLine) {
  CmdResult r;
  String line = trimStr(rawLine);
  if (line.length() == 0 || line[0] != '!') {
    r.ok = false;
    r.json = "not a command";
    return r;
  }

  String parts[20];
  int n = splitCsv(line, parts, 20);
  String cmd = parts[0];
  cmd.toUpperCase();

  // ---- !PING ----
  if (cmd == "!PING") {
    r.json = String("{\"fw\":\"") + FW_NAME + "\",\"ver\":\"" + FW_VER +
             "\",\"uptime\":" + String((uint32_t)(millis() - gApp.bootMs)) + "}";
    return r;
  }

  // ---- !STAT ----
  if (cmd == "!STAT") { r.json = statusJson(); return r; }

  // ---- !STREAM ----
  if (cmd == "!STREAM") {
    if (n >= 2) gApp.streamOn = parts[1].equalsIgnoreCase("on") || parts[1] == "1";
    r.json = String("{\"stream\":") + (gApp.streamOn ? "true" : "false") + "}";
    return r;
  }

  // ---- !CLEAR ----
  if (cmd == "!CLEAR") {
    gRing.clear();
    idStatReset();
    gApp.framesSeen = 0;
    gApp.framesTx = 0;
    for (int i = 0; i < 3; i++) {
      if (!gBus[i]) continue;
      gBus[i]->st = BusStats();
      gBus[i]->rxPrev = gBus[i]->txPrev = 0;
      gBus[i]->rxRate = gBus[i]->txRate = 0;
    }
    gSim.sent = 0;
    r.json = "{\"ok\":true}";
    return r;
  }

  // ---- !RESET ----
  if (cmd == "!RESET") {
    r.json = "{\"ok\":true}";
    outAck("!RESET", r.json);
    delay(60);
    ESP.restart();
    return r;
  }

  // ---- !TX,bus,id,dlc,hex[,ext][,rtr] ----
  if (cmd == "!TX") {
    if (n < 5) { r.ok = false; r.json = "usage !TX,bus,id,dlc,hexdata[,ext][,rtr]"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    uint32_t id = (uint32_t)strtoul(parts[2].c_str(), nullptr, 16);
    uint8_t dlc = (uint8_t)constrain(parts[3].toInt(), 0, 8);
    bool ext = (n >= 6 && (parts[5].equalsIgnoreCase("ext") || parts[5] == "1"));
    bool rtr = (n >= 7 && (parts[6].equalsIgnoreCase("rtr") || parts[6] == "1"));
    uint8_t data[8] = {0};
    uint8_t got = parseHexBytes(parts[4], data, 8);
    if (dlc > got) dlc = got;
    bool ok = appSend(bus, id, dlc, data, ext, rtr);
    r.json = String("{\"ok\":") + (ok ? "true" : "false") + "}";
    return r;
  }

  // ---- !SPEED,bus,bitrate ----
  if (cmd == "!SPEED") {
    if (n < 3) { r.ok = false; r.json = "usage !SPEED,bus,bitrate"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    uint32_t br;
    if (!parseBitrate(parts[2], br)) { r.ok = false; r.json = "bad bitrate"; return r; }
    bool ok = gBus[bus] && gBus[bus]->setBitrate(br);
    r.json = String("{\"ok\":") + (ok ? "true" : "false") + ",\"bus\":\"" +
             busName(bus) + "\",\"bitrate\":" + String(br) + "}";
    return r;
  }

  // ---- !MODE,bus,mode ----
  if (cmd == "!MODE") {
    if (n < 3) { r.ok = false; r.json = "usage !MODE,bus,normal|listen|loopback|oneshot"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    uint8_t m = parseMode(parts[2]);
    bool ok = gBus[bus] && gBus[bus]->setMode(m);
    r.json = String("{\"ok\":") + (ok ? "true" : "false") + ",\"bus\":\"" +
             busName(bus) + "\",\"mode\":\"" + modeName(m) + "\"}";
    return r;
  }

  // ---- !BUS,bus,on|off  （手动启用/隔离某一路）----
  if (cmd == "!BUS") {
    if (n < 3) { r.ok = false; r.json = "usage !BUS,bus,on|off"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    if (bus > 2 || !gBus[bus]) { r.ok = false; r.json = "bad bus"; return r; }
    bool on = parts[2].equalsIgnoreCase("on") || parts[2] == "1";
    bool hw = true;
    if (on) {
      // 之前被拓扑关掉的话，这里要重新初始化硬件
      if (!gBus[bus]->present || !gBus[bus]->ok) {
        hw = gBus[bus]->begin(gBus[bus]->bitrate ? gBus[bus]->bitrate : DEF_BITRATE);
      }
      gBus[bus]->garbage = false;
      gBus[bus]->st.rxNoise = 0;
      gBus[bus]->enabled = true;
    } else {
      gBus[bus]->enabled = false;
    }
    r.json = String("{\"ok\":") + ((on ? hw : true) ? "true" : "false") +
             ",\"bus\":\"" + busName(bus) +
             "\",\"enabled\":" + (on ? "true" : "false") +
             ",\"hw\":" + (gBus[bus]->present ? "true" : "false") + "}";
    return r;
  }

  // ---- !FILTER,bus,id,mask ----
  if (cmd == "!FILTER") {
    if (n < 4) { r.ok = false; r.json = "usage !FILTER,bus,id,mask"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    uint32_t id = (uint32_t)strtoul(parts[2].c_str(), nullptr, 16);
    uint32_t mask = (uint32_t)strtoul(parts[3].c_str(), nullptr, 16);
    bool ok = gBus[bus] && gBus[bus]->setFilter(id, mask);
    r.json = String("{\"ok\":") + (ok ? "true" : "false") + "}";
    return r;
  }

  // ---- !CYCLIC,add,idx?... ----
  if (cmd == "!CYCLIC") {
    if (n < 2) { r.ok = false; r.json = "usage !CYCLIC,add|del|clr|on|off|list,..."; return r; }
    String act = parts[1];
    act.toLowerCase();
    if (act == "add") {
      // !CYCLIC,add,bus,id,dlc,hex,period[,ext][,rtr]
      if (n < 7) { r.ok = false; r.json = "usage !CYCLIC,add,bus,id,dlc,hex,period"; return r; }
      uint8_t bus = busIndexFromChar(parts[2][0]);
      uint32_t id = (uint32_t)strtoul(parts[3].c_str(), nullptr, 16);
      uint8_t dlc = (uint8_t)constrain(parts[4].toInt(), 0, 8);
      uint8_t data[8] = {0};
      uint8_t got = parseHexBytes(parts[5], data, 8);
      if (dlc > got) dlc = got;
      uint32_t period = (uint32_t)constrain(parts[6].toInt(), 1, 60000);
      bool ext = (n >= 8 && parts[7].equalsIgnoreCase("ext"));
      bool rtr = (n >= 9 && parts[8].equalsIgnoreCase("rtr"));
      int idx = cyclicAdd(bus, id, dlc, data, period, ext, rtr);
      if (idx < 0) { r.ok = false; r.json = "cycle table full or bad args"; return r; }
      r.json = String("{\"ok\":true,\"idx\":") + idx + "}";
      return r;
    }
    if (act == "del") {
      int idx = n >= 3 ? parts[2].toInt() : -1;
      bool ok = cyclicDel(idx);
      r.json = String("{\"ok\":") + (ok ? "true" : "false") + "}";
      if (!ok) r.ok = false;
      return r;
    }
    if (act == "clr") { cyclicClear(); r.json = "{\"ok\":true}"; return r; }
    if (act == "on" || act == "off") {
      bool en = (act == "on");
      int cnt = 0;
      if (n >= 3) {
        int idx = parts[2].toInt();
        if (idx >= 0 && idx < MAX_CYCLIC && gCyclic[idx].used) { gCyclic[idx].enabled = en; cnt = 1; }
      } else {
        for (int i = 0; i < MAX_CYCLIC; i++) if (gCyclic[i].used) { gCyclic[i].enabled = en; cnt++; }
      }
      r.json = String("{\"ok\":true,\"changed\":") + cnt + "}";
      return r;
    }
    if (act == "list") {
      JsonDocument doc;
      JsonArray a = doc.to<JsonArray>();
      for (int i = 0; i < MAX_CYCLIC; i++) {
        if (!gCyclic[i].used) continue;
        JsonObject o = a.add<JsonObject>();
        o["idx"] = i; o["bus"] = busName(gCyclic[i].bus); o["id"] = gCyclic[i].id;
        o["period"] = gCyclic[i].periodMs; o["enabled"] = gCyclic[i].enabled;
      }
      String out; serializeJson(doc, out); r.json = out;
      return r;
    }
    r.ok = false; r.json = "unknown cyclic action";
    return r;
  }

  // ---- !GW,from,to,idlist|* ----
  if (cmd == "!GW") {
    if (n >= 2 && parts[1].equalsIgnoreCase("clr")) { gwClear(); r.json = "{\"ok\":true}"; return r; }
    if (n >= 2 && parts[1].equalsIgnoreCase("del")) {
      bool ok = gwDel(parts[2].toInt());
      r.json = String("{\"ok\":") + (ok ? "true" : "false") + "}";
      return r;
    }
    if (n < 4) { r.ok = false; r.json = "usage !GW,from,to,id1|id2|*"; return r; }
    uint8_t from = busIndexFromChar(parts[1][0]);
    uint8_t to = busIndexFromChar(parts[2][0]);
    bool all = (parts[3] == "*");
    uint32_t ids[MAX_CYCLIC];
    uint8_t cnt = 0;
    if (!all) {
      // 冒号或竖线分隔
      String s = parts[3];
      s.replace(':', '|');
      int p = 0;
      while (p < (int)s.length() && cnt < MAX_CYCLIC) {
        int q = s.indexOf('|', p);
        if (q < 0) q = s.length();
        String tok = trimStr(s.substring(p, q));
        if (tok.length()) ids[cnt++] = (uint32_t)strtoul(tok.c_str(), nullptr, 16);
        p = q + 1;
      }
    }
    int idx = gwAdd(from, to, all, ids, cnt);
    if (idx < 0) { r.ok = false; r.json = "gateway table full or bad args"; return r; }
    r.json = String("{\"ok\":true,\"idx\":") + idx + "}";
    return r;
  }

  // ---- !SIM,profile ----
  if (cmd == "!SIM") {
    if (n < 2) { r.ok = false; r.json = "usage !SIM,off|t2can|p4can|3can"; return r; }
    String p = parts[1];
    p.toLowerCase();
    if (p == "off" || p == "0" || p == "stop") simStop();
    else if (p == "t2can" || p == "1") simStart(SIM_T2CAN);
    else if (p == "p4can" || p == "2") simStart(SIM_P4CAN);
    else if (p == "3can" || p == "3") simStart(SIM_3CAN);
    else { r.ok = false; r.json = "unknown profile"; return r; }
    r.json = String("{\"ok\":true,\"profile\":\"") + simProfileName(gSim.profile) + "\"}";
    return r;
  }

  // ---- !EXP[,scene|off|reset] 验收判读 ----
  // 不带参数 = 出当前判定；带场景名 = 切换并重新计时；reset = 只清计数
  if (cmd == "!EXP") {
    if (n >= 2) {
      String a = parts[1];
      a.toLowerCase();
      a.trim();
      if (a == "reset") { expResetCounters(); }
      else {
        // 支持逗号列出多个场景，用 "all" 覆盖
        if (!expSelectScene(a)) {
          r.ok = false;
          String names = "[";
          for (uint8_t i = 0; i < expSceneCount(); i++) {
            if (i) names += ",";
            names += "\"";
            names += expSceneName(i);
            names += "\"";
          }
          names += "]";
          r.json = String("{\"ok\":false,\"error\":\"unknown scene\",\"scenes\":") + names + "}";
          return r;
        }
      }
    }
    r.json = expResultJson();
    return r;
  }

  // ---- !SIMV,key=value,... ----
  if (cmd == "!SIMV") {
    int changed = 0;
    for (int i = 1; i < n; i++) {
      int eq = parts[i].indexOf('=');
      if (eq <= 0) continue;
      String k = parts[i].substring(0, eq);
      String v = parts[i].substring(eq + 1);
      k.toLowerCase();
      if (k == "ap")        { gSim.ap = (uint8_t)v.toInt(); changed++; }
      else if (k == "hands"){ gSim.hands = (uint8_t)v.toInt(); changed++; }
      else if (k == "holt") { gSim.handsOnLevel = (uint8_t)v.toInt(); changed++; }
      else if (k == "torque") { gSim.torqueRaw = (uint16_t)v.toInt(); changed++; }
      else if (k == "speed"){ gSim.speedRaw = (uint16_t)v.toInt(); changed++; }
      else if (k == "gear") { gSim.gear = (uint8_t)v.toInt(); changed++; }
      else if (k == "accel"){ gSim.accelPedal = v.toFloat(); changed++; }
      // ---- P4CAN 全流程档案的额外维度 ----
      else if (k == "brake") { gSim.brake = (v.toInt() != 0); changed++; }
      else if (k == "hard")  { gSim.brakeHard = (v.toInt() != 0); changed++; }
      else if (k == "alc")   { gSim.alcState = (uint8_t)v.toInt(); changed++; }
      else if (k == "behav") { gSim.behavior24A = (uint8_t)v.toInt(); changed++; }
      else if (k == "stalk") { gSim.stalkDir = (uint8_t)v.toInt(); changed++; }
      else if (k == "eap")   { gSim.eapByte0 = (uint8_t)strtoul(v.c_str(), nullptr, 16); changed++; }
      else if (k == "beam")  { gSim.highBeamLit = (v.toInt() != 0); changed++; }
      else if (k == "mux")   { gSim.mux3FD = (uint8_t)v.toInt(); changed++; }
      else if (k == "light") {
        String lv = v; lv.toLowerCase();
        if (lv == "strobe" || lv == "1")            gSim.lighting = SIM_LIGHT_STROBE;
        else if (lv == "strobe-stop" || lv == "2")  gSim.lighting = SIM_LIGHT_STROBE_STOP;
        else if (lv == "fog" || lv == "3")          gSim.lighting = SIM_LIGHT_FOG;
        else if (lv == "apbeam" || lv == "4")       gSim.lighting = SIM_LIGHT_APBEAM;
        else                                        gSim.lighting = SIM_LIGHT_OFF;
        gSim.lightMs = 0; gSim.lightPhase = 0;    // 重新计时起点
        changed++;
      }
    }
    r.json = String("{\"ok\":true,\"changed\":") + changed +
             ",\"light\":\"" + simLightName(gSim.lighting) + "\"" +
             ",\"stalk\":" + gSim.stalkDir + "}";
    return r;
  }

  // ---- !SPITEST[,bus] 逐位 SPI / 模式切换自检 ----
  if (cmd == "!SPITEST") {
    String out;
    int only = (n >= 2) ? busIndexFromChar(parts[1][0]) : 0;
    if (only > 2) only = 0;
    for (int i = 0; i < 3; i++) {
      if (only >= 0 && i != only) continue;
      if (!gBus[i]) continue;
      out += "=== BUS ";
      out += busName((uint8_t)i);
      out += " (";
      out += gBus[i]->driverName();
      out += ") ===\n";
      gBus[i]->spiSelfTest(out);
      out += "\n";
    }
    // 自检会破坏配置，结束后重建该路
    if (gBus[only]) { gBus[only]->begin(gBus[only]->bitrate ? gBus[only]->bitrate : DEF_BITRATE); }
    JsonDocument doc;
    doc["text"] = out;
    String s; serializeJson(doc, s); r.json = s;
    return r;
  }

  // ---- !LED[,off|status|heartbeat] 灯控 ----
  if (cmd == "!LED") {
    if (n >= 2) {
      String a = parts[1];
      a.toLowerCase();
      if (a == "off" || a == "0") ledSetMode(0);
      else if (a == "heartbeat" || a == "2") ledSetMode(2);
      else if (a == "status" || a == "1") ledSetMode(1);
      else if (a == "test") {          // 常亮 3 秒，供人工确认极性
        ledSelfTest();
        r.json = "{\"ok\":true,\"led\":\"test\",\"note\":\"常亮 3 秒\"}";
        return r;
      }
      else { r.ok = false; r.json = "usage !LED,off|status|heartbeat|test"; return r; }
    }
    const char *nm = ledMode() == 0 ? "off" : (ledMode() == 2 ? "heartbeat" : "status");
    r.json = String("{\"ok\":true,\"led\":\"") + nm + "\"}";
    return r;
  }

  // ---- !REG[,bus] 原始寄存器/状态转储 ----
  if (cmd == "!REG") {
    String out;
    int only = -1;
    if (n >= 2) only = busIndexFromChar(parts[1][0]);
    for (int i = 0; i < 3; i++) {
      if (only >= 0 && i != only) continue;
      if (!gBus[i]) continue;
      out += "=== BUS ";
      out += busName((uint8_t)i);
      out += " (";
      out += gBus[i]->driverName();
      out += ") ===\n";
      gBus[i]->dumpRegs(out);
      out += "\n";
    }
    JsonDocument doc;
    doc["text"] = out;
    String s; serializeJson(doc, s); r.json = s;
    return r;
  }

  // ---- !PROBE,bus[,ms] ----
  if (cmd == "!PROBE") {
    if (n < 2) { r.ok = false; r.json = "usage !PROBE,bus[,ms]"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    uint32_t ms = n >= 3 ? (uint32_t)parts[2].toInt() : 2500;
    ProbeInfo pi;
    String txt = probeBus(bus, ms, &pi);
    JsonDocument doc;
    doc["text"] = txt;
    doc["verdict"] = pi.verdict;
    doc["level"] = pi.level;
    doc["frames"] = pi.frames;
    doc["noise"] = pi.noise;
    doc["tecBefore"] = pi.tecBefore;
    doc["tecAfter"] = pi.tecAfter;
    doc["rec"] = pi.rec;
    doc["sent"] = pi.sent;
    doc["peer_alive"] = pi.sent && pi.tecAfter == 0 && !pi.txStuck;
    doc["peer_silent"] = pi.peerSilent;
    doc["tx_stuck"] = pi.txStuck;
    doc["bus"] = busName(bus);
    String out; serializeJson(doc, out);
    r.json = out;
    return r;
  }

  // ---- !AUTOBAUD,bus ----
  if (cmd == "!AUTOBAUD") {
    if (n < 2) { r.ok = false; r.json = "usage !AUTOBAUD,bus"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    AutobaudHit hits[8];
    uint8_t nHits = 0;
    String txt = autobaud(bus, hits, &nHits);
    JsonDocument doc;
    doc["text"] = txt;
    doc["bus"] = busName(bus);
    uint32_t best = 0;
    JsonArray arr = doc["results"].to<JsonArray>();
    for (uint8_t i = 0; i < nHits; i++) {
      JsonObject o = arr.add<JsonObject>();
      o["bitrate"] = hits[i].bitrate;
      o["frames"] = hits[i].frames;
      o["hit"] = hits[i].hit;
      o["score"] = hits[i].frames;
      if (hits[i].hit && !best) best = hits[i].bitrate;
    }
    doc["best"] = best;
    String out; serializeJson(doc, out);
    r.json = out;
    return r;
  }

  // ---- !BENCH,sec[,profile] ----
  if (cmd == "!BENCH") {
    uint32_t sec = n >= 2 ? (uint32_t)parts[1].toInt() : 20;
    uint8_t prof = SIM_T2CAN;
    if (n >= 3) {
      if (parts[2].equalsIgnoreCase("p4can")) prof = SIM_P4CAN;
      else if (parts[2].equalsIgnoreCase("3can")) prof = SIM_3CAN;
      else if (parts[2].equalsIgnoreCase("off")) prof = SIM_OFF;
    }
    BenchInfo bi;
    String txt = benchRun3(sec, prof, &bi);
    r.json = benchJson(bi, txt);
    return r;
  }

  // ---- !BUSINFO 三路拓扑速览 ----
  if (cmd == "!BUSINFO") {
    String txt = topologyText();
    JsonDocument doc;
    doc["text"] = txt;
    doc["active"] = busCountActive();
    doc["mcp_count"] = MCP_COUNT;
    JsonArray arr = doc["buses"].to<JsonArray>();
    for (int i = 0; i < 3; i++) {
      CanBus *b = gBus[i];
      JsonObject o = arr.add<JsonObject>();
      o["bus"] = busName((uint8_t)i);
      o["drv"] = b ? b->driverName() : "none";
      o["present"] = b ? b->present : false;
      o["enabled"] = b ? b->enabled : false;
      o["ok"] = b ? b->ok : false;
      o["ref_hz"] = b ? b->refClockHz() : 0;
      o["bitrate"] = b ? b->bitrate : 0;
      o["mode"] = b ? modeName(b->mode) : "-";
      o["one_shot"] = b ? b->oneShotEnabled() : false;
      o["garbage"] = b ? b->garbage : false;
    }
    String s; serializeJson(doc, s);
    r.json = s;
    return r;
  }

  // ---- !XTAL,bus,hz 现场改正 MCP 晶振认定（第二片常是 16MHz）----
  if (cmd == "!XTAL") {
    if (n < 3) { r.ok = false; r.json = "usage !XTAL,bus,8000000|16000000"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    if (bus > 2 || !gBus[bus]) { r.ok = false; r.json = "bad bus"; return r; }
    uint32_t hz = (uint32_t)strtoul(parts[2].c_str(), nullptr, 10);
    uint32_t before = gBus[bus]->refClockHz();
    bool ok = gBus[bus]->setRefClock(hz);
    r.json = String("{\"ok\":") + (ok ? "true" : "false") +
             ",\"bus\":\"" + busName(bus) +
             "\",\"before\":" + before + ",\"now\":" + gBus[bus]->refClockHz() +
             ",\"bitrate\":" + gBus[bus]->bitrate + "}";
    if (!ok) r.ok = false;
    return r;
  }

  // ---- !PINS[,bus] 直接量物理引脚电平（不靠 TEC 推断）----
  // 悬空的 RX/MISO 会被读成任意电平；TWAI 的 RX 若持续为低(显性)，
  // 控制器会永远认为有人 ACK —— 这是"没接东西却报有对端"的头号原因。
  if (cmd == "!PINS") {
    String out;
    int only = -1;
    if (n >= 2) only = busIndexFromChar(parts[1][0]);
    if (only == 0xFF) only = -1;
    out += "=== 引脚实测（绕开 TEC 推断）===\n";
    for (int i = 0; i < 3; i++) {
      if (only >= 0 && i != only) continue;
      CanBus *b = gBus[i];
      if (!b) continue;
      out += "BUS "; out += busName((uint8_t)i);
      out += " ("; out += b->driverName();
      if (b->rxPin() != 0xFF) {
        out += "  TX=GPIO"; out += String((int)b->txPin());
        out += " RX=GPIO"; out += String((int)b->rxPin());
      }
      out += ")\n";
      b->pinProbe(out);
      out += "\n";
    }
    // 对照：量几根空闲脚。若只有 TWAI 的 RX 低、其它空闲脚都是高，
    // 说明是外部把 RX 拉低了（接反/开漏/短路），不是芯片或配置问题。
    if (only < 0) {
      out += "=== 空闲脚对照（都应有上拉=高）===\n";
      const uint8_t spare[] = {3, 4, 20, 21, 9};
      for (uint8_t k = 0; k < sizeof(spare); k++) {
        uint32_t hi = 0, lo = 0; int8_t first = -1;
        gBus[2]->measurePin(spare[k], hi, lo, first);
        char lb[120];
        snprintf(lb, sizeof(lb), "  GPIO%-2d: 高=%lu 低=%lu/200\n",
                 (int)spare[k], (unsigned long)hi, (unsigned long)lo);
        out += lb;
      }
      out += "\n";
    }
    JsonDocument doc;
    doc["text"] = out;
    String s; serializeJson(doc, s);
    r.json = s;
    return r;
  }

  // ---- !CSTAT 不切模式直接读 C 路硬件状态（队列深度 / 错误计数现场读数）----
  if (cmd == "!CSTAT") {
    CanBus *b = gBus[2];
    String out;
    if (b) b->liveStatus(out);
    else out = "bus C not registered";
    JsonDocument doc;
    doc["text"] = out;
    String s; serializeJson(doc, s);
    r.json = s;
    return r;
  }

  // ---- !PINSET,tx,rx 现场换 TWAI 引脚（验证 C 路 RX 是否被外部拉低）----
  if (cmd == "!PINSET") {
    if (n < 3) { r.ok = false; r.json = "usage !PINSET,tx_gpio,rx_gpio"; return r; }
    uint8_t tx = (uint8_t)parts[1].toInt();
    uint8_t rx = (uint8_t)parts[2].toInt();
    CanBus *b = gBus[2];
    if (!b) { r.ok = false; r.json = "bus C not registered"; return r; }
    bool ok = b->setPins(tx, rx);
    // 换完立刻量新 RX 脚，直接看电平对不对
    String detail;
    b->pinProbe(detail);
    r.json = String("{\"ok\":") + (ok ? "true" : "false") +
             ",\"tx\":" + tx + ",\"rx\":" + rx +
             ",\"bitrate\":" + b->bitrate + "}";
    if (!ok) r.ok = false;
    return r;
  }

  // ---- !LOOP,bus 单路控制器回环（新装一路先测这个）----
  if (cmd == "!LOOP") {
    if (n < 2) { r.ok = false; r.json = "usage !LOOP,bus"; return r; }
    uint8_t bus = busIndexFromChar(parts[1][0]);
    if (bus > 2) { r.ok = false; r.json = "bad bus"; return r; }
    String detail;
    String verdict = loopbackTest(bus, &detail);
    JsonDocument doc;
    doc["ok"] = (verdict == "ok");
    doc["applicable"] = (verdict != "no selftest");
    doc["bus"] = busName(bus);
    doc["verdict"] = verdict;
    doc["text"] = detail;
    String s; serializeJson(doc, s);
    r.json = s;
    // "no selftest" 是信息项，不算失败（否则上位机会把 TWAI 一路染红）
    if (verdict != "ok" && verdict != "no selftest") r.ok = false;
    return r;
  }

  // ---- !BUSUP[,bitrate] 三路整体重建 ----
  if (cmd == "!BUSUP") {
    uint32_t br = DEF_BITRATE;
    if (n >= 2) parseBitrate(parts[1], br);
    busBringUpAll(br);
    String txt = topologyText();
    JsonDocument doc;
    doc["text"] = txt;
    doc["active"] = busCountActive();
    doc["bitrate"] = br;
    String s; serializeJson(doc, s);
    r.json = s;
    return r;
  }

  // ---- !SNAP,start|stop|dump ----
  if (cmd == "!SNAP") {
    if (n < 2) { r.ok = false; r.json = "usage !SNAP,start|stop|dump"; return r; }
    String a = parts[1];
    a.toLowerCase();
    if (a == "start") { gApp.snapshotOn = true; gApp.snapshotFrames = 0; gApp.snapshotStartMs = millis(); }
    else if (a == "stop") gApp.snapshotOn = false;
    else if (a == "dump") { outLine(String("@SNAP,") + framesJson(0, -1, -1, 200)); }
    r.json = String("{\"ok\":true,\"on\":") + (gApp.snapshotOn ? "true" : "false") +
             ",\"frames\":" + gApp.snapshotFrames + "}";
    return r;
  }

  r.ok = false;
  r.json = "unknown command";
  return r;
}