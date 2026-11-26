#include "app.h"
#include <ESP.h>
#include <esp_timer.h>
#include <ArduinoJson.h>
#include <esp_task_wdt.h>
#include "led.h"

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
  } else if (!sent) {
    verdict = "发送缓冲提交失败 -> 通道被隔离 / listen-only / 发送队列满。";
  } else if (tec1 == 0 && got > 0) {
    verdict = "发送成功、TEC 稳定在 0，且静听收到过帧 -> 对端存在并给了 ACK，链路正常。";
    level = "ok";
  } else if (tec1 == 0) {
    verdict = "TEC 未变化，但静听期间也没收到任何帧 —— 无法判定。"
              "常见原因：收发器未接/未供电（TWAI 侧）、或本机处于回环模式。";
    level = "warn";
  } else {
    verdict = "无明确特征，请检查接线与终端电阻（整段应为 60Ω）。";
    level = "warn";
  }
  o += verdict;
  o += "\n";

  if (info) {
    info->frames = got;
    info->noise = noise;
    info->tecBefore = tecBefore;
    info->tecAfter = tec1;
    info->rec = rec1;
    info->sent = sent;
    info->verdict = verdict;
    info->level = level;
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
//  台架自检：模拟 + 抓对端回注
// ============================================================
String benchRun(uint32_t seconds, uint8_t profile, BenchInfo *info) {
  if (seconds < 3) seconds = 3;
  if (seconds > 120) seconds = 120;
  String o;
  char line[192];

  uint32_t rxStart[3];
  for (int i = 0; i < 3; i++) {
    rxStart[i] = gBus[i] ? gBus[i]->st.rx : 0;
  }

  simStart(profile);
  snprintf(line, sizeof(line), "开始台架自检: profile=%s 时长=%lus\n",
           simProfileName(profile), (unsigned long)seconds);
  o += line;

  // 关键帧计数
  uint32_t hit39B = 0, hit293 = 0, hit334 = 0, hit249 = 0, hit3FD = 0, hitOther = 0;
  uint32_t totalRx = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < seconds * 1000UL) {
    appPumpRx();
    cyclicTick(millis());

    // 抓本机之外节点发的帧
    uint32_t total = gRing.count;
    for (uint32_t i = total > 64 ? total - 64 : 0; i < total; i++) {
      const CanFrame *f = gRing.at(i);
      if (!f || (f->flags & FLAG_TX)) continue;
      if (f->t_us / 1000ULL + 0 < (uint64_t)t0) continue;
      totalRx++;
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
  simStop();

  uint32_t rxEnd[3];
  for (int i = 0; i < 3; i++) rxEnd[i] = gBus[i] ? gBus[i]->st.rx : 0;

  o += "\n--- 各总线收帧增量 ---\n";
  for (int i = 0; i < 3; i++) {
    snprintf(line, sizeof(line), "  BUS %s : +%lu 帧\n", busName((uint8_t)i),
             (unsigned long)(rxEnd[i] - rxStart[i]));
    o += line;
  }

  o += "\n--- 对端回注帧计数（本机未发送的） ---\n";
  snprintf(line, sizeof(line),
           "  0x39B=%lu  0x293=%lu  0x334=%lu  0x249=%lu  0x3FD=%lu  其它=%lu\n",
           (unsigned long)hit39B, (unsigned long)hit293, (unsigned long)hit334,
           (unsigned long)hit249, (unsigned long)hit3FD, (unsigned long)hitOther);
  o += line;

  o += "\n--- 判定 ---\n";
  uint32_t inj = hit39B + hit293 + hit334 + hit249 + hit3FD;
  if (hit39B > 0) o += "  [PASS] 抓到 0x39B -> T2CAN 的 TSL9 注入链路在工作\n";
  if (hit293 > 0) o += "  [PASS] 抓到 0x293 -> 变道使能注入在工作\n";
  if (hit334 > 0) o += "  [PASS] 抓到 0x334 -> 动力/踏板注入在工作\n";
  if (hit249 > 0) o += "  [PASS] 抓到 0x249 -> 拨杆注入在工作\n";
  if (info) {
    info->rxA = rxEnd[0] - rxStart[0];
    info->rxB = rxEnd[1] - rxStart[1];
    info->rxC = rxEnd[2] - rxStart[2];
    info->hit39B = hit39B; info->hit293 = hit293; info->hit334 = hit334;
    info->hit249 = hit249; info->hit3FD = hit3FD; info->hitOther = hitOther;
    info->pass39B = hit39B > 0; info->pass293 = hit293 > 0;
    info->pass334 = hit334 > 0; info->pass249 = hit249 > 0;
    info->pass3FD = hit3FD > 0;
    info->level = inj ? "ok" : "fail";
    info->verdict = inj ? "对端注入链路在工作" : "没有任何对端注入帧，链路未生效";
  }
  if (inj == 0) {
    o += "  [FAIL] 没有任何对端注入帧。排查顺序:\n";
    o += "         1) T2CAN 网页里 NAG enabled 是否打开、method=TSL9、window=AP_SESSION\n";
    o += "         2) T2CAN 的 CAN A 是否接在本机 BUS A（MCP2515 对 MCP2515）\n";
    o += "         3) 两边终端电阻：整条总线合计 60Ω\n";
    o += "         4) 本机 BUS A 是否真的发出 0x399（看 TX 计数）\n";
    o += "         5) T2CAN 是否因为 bus-off 卡死（断电重启）\n";
  }
  return o;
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
    if (n < 2) { r.ok = false; r.json = "usage !SIM,off|t2can|p4can"; return r; }
    String p = parts[1];
    p.toLowerCase();
    if (p == "off" || p == "0" || p == "stop") simStop();
    else if (p == "t2can" || p == "1") simStart(SIM_T2CAN);
    else if (p == "p4can" || p == "2") simStart(SIM_P4CAN);
    else { r.ok = false; r.json = "unknown profile"; return r; }
    r.json = String("{\"ok\":true,\"profile\":\"") + simProfileName(gSim.profile) + "\"}";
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
    }
    r.json = String("{\"ok\":true,\"changed\":") + changed + "}";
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
      else if (parts[2].equalsIgnoreCase("off")) prof = SIM_OFF;
    }
    BenchInfo bi;
    String txt = benchRun(sec, prof, &bi);
    JsonDocument doc;
    doc["text"] = txt;
    doc["verdict"] = bi.verdict;
    doc["level"] = bi.level;
    JsonObject rx = doc["rx"].to<JsonObject>();
    rx["A"] = bi.rxA; rx["B"] = bi.rxB; rx["C"] = bi.rxC;
    JsonObject hits = doc["hits"].to<JsonObject>();
    hits["39B"] = bi.hit39B; hits["293"] = bi.hit293; hits["334"] = bi.hit334;
    hits["249"] = bi.hit249; hits["3FD"] = bi.hit3FD; hits["other"] = bi.hitOther;
    JsonArray pass = doc["pass"].to<JsonArray>();
    JsonArray fail = doc["fail"].to<JsonArray>();
    if (bi.pass39B) pass.add("0x39B"); else fail.add("0x39B");
    if (bi.pass293) pass.add("0x293"); else fail.add("0x293");
    if (bi.pass334) pass.add("0x334"); else fail.add("0x334");
    if (bi.pass249) pass.add("0x249"); else fail.add("0x249");
    if (bi.pass3FD) pass.add("0x3FD"); else fail.add("0x3FD");
    String out; serializeJson(doc, out);
    r.json = out;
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