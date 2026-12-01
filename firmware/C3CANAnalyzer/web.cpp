#include "app.h"
#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoJson.h>

#include "index_html.h"

static WebServer server(80);
static bool webUp = false;

static void sendJson(int code, const String &j) {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", j);
}

static void sendText(int code, const String &t, const char *ct = "text/plain") {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, ct, t);
}

// 读取请求体 JSON
static bool bodyJson(JsonDocument &doc) {
  if (!server.hasArg("plain")) return false;
  DeserializationError e = deserializeJson(doc, server.arg("plain"));
  return !e;
}

static uint8_t busArg(JsonDocument &d, const char *k = "bus") {
  if (!d[k].is<const char *>()) {
    if (d[k].is<int>()) return (uint8_t)d[k].as<int>();
    return 0xFF;
  }
  return busIndexFromChar(d[k].as<const char *>()[0]);
}

// ---------------- handlers ----------------
static void hIndex() {
  server.sendHeader("Cache-Control", "max-age=3600");
  server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
}

static void hStatus() { sendJson(200, statusJson()); }
static void hIds() { sendJson(200, idsJson()); }
static void hConfig() { sendJson(200, configJson()); }
static void hHealth() { sendJson(200, "{\"ok\":true}"); }

static void hStats() {
  if (server.hasArg("reset")) {
    gRing.clear();
    idStatReset();
    for (int i = 0; i < 3; i++) if (gBus[i]) { gBus[i]->st = BusStats(); }
  }
  sendJson(200, statusJson());
}

static void hFrames() {
  uint32_t since = server.hasArg("since") ? strtoul(server.arg("since").c_str(), nullptr, 10) : 0;
  uint32_t limit = server.hasArg("limit") ? strtoul(server.arg("limit").c_str(), nullptr, 10) : 256;
  if (limit > 1024) limit = 1024;
  int busF = -1;
  if (server.hasArg("bus")) {
    uint8_t b = busIndexFromChar(server.arg("bus")[0]);
    if (b != 0xFF) busF = b;
  }
  int idF = -1;
  if (server.hasArg("id")) idF = (int)strtoul(server.arg("id").c_str(), nullptr, 16);
  sendJson(200, framesJson(since, busF, idF, limit));
}

static void hStream() {
  uint32_t since = server.hasArg("since") ? strtoul(server.arg("since").c_str(), nullptr, 10) : 0;
  uint32_t limit = server.hasArg("limit") ? strtoul(server.arg("limit").c_str(), nullptr, 10) : 256;
  if (limit > 1024) limit = 1024;
  // 返回 @CAN 文本
  String out;
  out.reserve(limit * 32);
  uint32_t total = gRing.count;
  uint32_t emitted = 0;
  for (uint32_t i = 0; i < total && emitted < limit; i++) {
    const CanFrame *f = gRing.at(i);
    if (!f || f->seq <= since) continue;
    char dat[17];
    uint8_t n = 0;
    static const char HEXD[] = "0123456789ABCDEF";
    if (!(f->flags & FLAG_RTR))
      for (uint8_t k = 0; k < f->dlc; k++) { dat[n++] = HEXD[f->data[k] >> 4]; dat[n++] = HEXD[f->data[k] & 15]; }
    dat[n] = 0;
    char buf[120];
    snprintf(buf, sizeof(buf), "@CAN,%lu,%lu,%llu,%c,%u,%lX,%u,%s\n",
             (unsigned long)gSession, (unsigned long)f->seq,
             (unsigned long long)f->t_us, busName(f->bus)[0],
             (unsigned)f->flags, (unsigned long)f->id, (unsigned)f->dlc, dat);
    out += buf;
    emitted++;
  }
  sendText(200, out);
}

static void hTx() {
  JsonDocument d;
  if (!bodyJson(d)) { sendJson(400, "{\"ok\":false,\"err\":\"bad json\"}"); return; }
  uint8_t bus = busArg(d);
  if (bus > 2) { sendJson(400, "{\"ok\":false,\"err\":\"bad bus\"}"); return; }
  uint32_t id = d["id"] | 0;
  bool ext = d["ext"] | false;
  bool rtr = d["rtr"] | false;
  uint8_t dlc = d["dlc"] | 8;
  uint8_t data[8] = {0};
  JsonArray arr = d["data"].as<JsonArray>();
  uint8_t k = 0;
  for (JsonVariant v : arr) { if (k < 8) data[k++] = (uint8_t)v.as<int>(); }
  if (dlc > k) dlc = k;
  bool ok = appSend(bus, id, dlc, data, ext, rtr);
  sendJson(200, String("{\"ok\":") + (ok ? "true" : "false") + "}");
}

static void hBus() {
  JsonDocument d;
  if (!bodyJson(d)) { sendJson(400, "{\"ok\":false}"); return; }
  uint8_t bus = busArg(d);
  if (bus > 2) { sendJson(400, "{\"ok\":false,\"err\":\"bad bus\"}"); return; }
  bool ok = true;
  if (d["bitrate"].is<long>() || d["bitrate"].is<int>()) {
    uint32_t br = (uint32_t)d["bitrate"].as<unsigned long>();
    ok = gBus[bus] && gBus[bus]->setBitrate(br);
  }
  if (d["mode"].is<const char *>()) {
    uint8_t m = BUSMODE_NORMAL;
    String s = d["mode"].as<const char *>();
    s.toLowerCase();
    if (s == "listen") m = BUSMODE_LISTEN;
    else if (s == "loopback") m = BUSMODE_LOOPBACK;
    else if (s == "oneshot") m = BUSMODE_ONESHOT;
    ok = gBus[bus] && gBus[bus]->setMode(m) && ok;
  }
  if (d["enabled"].is<bool>()) {
    bool on = d["enabled"].as<bool>();
    bool hw = true;
    if (on && (!gBus[bus]->present || !gBus[bus]->ok)) {
      hw = gBus[bus]->begin(gBus[bus]->bitrate ? gBus[bus]->bitrate : DEF_BITRATE);
    }
    if (on) { gBus[bus]->garbage = false; gBus[bus]->st.rxNoise = 0; }
    gBus[bus]->enabled = on;
    ok = hw && ok;
  }
  sendJson(200, String("{\"ok\":") + (ok ? "true" : "false") + ",\"bus\":\"" + busName(bus) +
                   "\",\"enabled\":" + (gBus[bus] && gBus[bus]->enabled ? "true" : "false") +
                   ",\"hw\":" + (gBus[bus] && gBus[bus]->present ? "true" : "false") + "}");
}

static void hFilter() {
  JsonDocument d;
  if (!bodyJson(d)) { sendJson(400, "{\"ok\":false}"); return; }
  uint8_t bus = busArg(d);
  uint32_t id = strtoul(String(d["id"] | "0").c_str(), nullptr, 16);
  uint32_t mask = strtoul(String(d["mask"] | "0").c_str(), nullptr, 16);
  bool ok = bus <= 2 && gBus[bus] && gBus[bus]->setFilter(id, mask);
  sendJson(200, String("{\"ok\":") + (ok ? "true" : "false") + "}");
}

static void hCyclic() {
  JsonDocument d;
  if (!bodyJson(d)) { sendJson(400, "{\"ok\":false}"); return; }
  String act = d["act"] | "list";
  act.toLowerCase();
  if (act == "add") {
    uint8_t bus = busArg(d);
    uint32_t id = d["id"] | 0;
    uint8_t dlc = d["dlc"] | 8;
    uint32_t period = d["period"] | 100;
    bool ext = d["ext"] | false;
    bool rtr = d["rtr"] | false;
    uint8_t data[8] = {0};
    uint8_t k = 0;
    for (JsonVariant v : d["data"].as<JsonArray>()) if (k < 8) data[k++] = (uint8_t)v.as<int>();
    if (dlc > k) dlc = k;
    int idx = cyclicAdd(bus, id, dlc, data, period, ext, rtr);
    sendJson(200, String("{\"ok\":") + (idx >= 0 ? "true" : "false") + ",\"idx\":" + idx + "}");
    return;
  }
  if (act == "del") { sendJson(200, String("{\"ok\":") + (cyclicDel(d["idx"] | -1) ? "true" : "false") + "}"); return; }
  if (act == "clr") { cyclicClear(); sendJson(200, "{\"ok\":true}"); return; }
  if (act == "on" || act == "off") {
    bool en = (act == "on");
    if (d["idx"].is<int>()) {
      int idx = d["idx"].as<int>();
      if (idx >= 0 && idx < MAX_CYCLIC && gCyclic[idx].used) gCyclic[idx].enabled = en;
    } else {
      for (int i = 0; i < MAX_CYCLIC; i++) if (gCyclic[i].used) gCyclic[i].enabled = en;
    }
    sendJson(200, "{\"ok\":true}");
    return;
  }
  sendJson(200, statusJson());
}

static void hGateway() {
  JsonDocument d;
  if (!bodyJson(d)) { sendJson(400, "{\"ok\":false}"); return; }
  String act = d["act"] | "add";
  act.toLowerCase();
  if (act == "clr") { gwClear(); sendJson(200, "{\"ok\":true}"); return; }
  if (act == "del") { sendJson(200, String("{\"ok\":") + (gwDel(d["idx"] | -1) ? "true" : "false") + "}"); return; }
  uint8_t from = busArg(d, "from");
  uint8_t to = busArg(d, "to");
  bool all = true;
  uint32_t ids[MAX_CYCLIC];
  uint8_t cnt = 0;
  if (d["ids"].is<JsonArray>()) {
    all = false;
    for (JsonVariant v : d["ids"].as<JsonArray>()) {
      if (cnt < MAX_CYCLIC) ids[cnt++] = (uint32_t)v.as<unsigned long>();
    }
  }
  int idx = gwAdd(from, to, all, ids, cnt);
  sendJson(200, String("{\"ok\":") + (idx >= 0 ? "true" : "false") + ",\"idx\":" + idx + "}");
}

static void hSim() {
  JsonDocument d;
  if (!bodyJson(d)) { sendJson(400, "{\"ok\":false}"); return; }
  if (d["profile"].is<const char *>()) {
    String p = d["profile"].as<const char *>();
    p.toLowerCase();
    if (p == "off") simStop();
    else if (p == "t2can") simStart(SIM_T2CAN);
    else if (p == "p4can") simStart(SIM_P4CAN);
    else if (p == "3can") simStart(SIM_3CAN);
  }
  if (d["act"].is<int>()) {
    int a = d["act"].as<int>();
    if (a == 1) simStart(gSim.profile == SIM_OFF ? (uint8_t)SIM_T2CAN : gSim.profile);
    else simStop();
  }
  if (d["ap"].is<int>()) gSim.ap = (uint8_t)d["ap"].as<int>();
  if (d["hands"].is<int>()) gSim.hands = (uint8_t)d["hands"].as<int>();
  if (d["holt"].is<int>()) gSim.handsOnLevel = (uint8_t)d["holt"].as<int>();
  if (d["torque"].is<int>()) gSim.torqueRaw = (uint16_t)d["torque"].as<int>();
  if (d["speed"].is<int>()) gSim.speedRaw = (uint16_t)d["speed"].as<int>();
  if (d["gear"].is<int>()) gSim.gear = (uint8_t)d["gear"].as<int>();
  // ---- P4CAN 全流程档案的额外维度 ----
  if (d["brake"].is<int>()) gSim.brake = d["brake"].as<int>() != 0;
  if (d["hard"].is<int>()) gSim.brakeHard = d["hard"].as<int>() != 0;
  if (d["alc"].is<int>()) gSim.alcState = (uint8_t)d["alc"].as<int>();
  if (d["behav"].is<int>()) gSim.behavior24A = (uint8_t)d["behav"].as<int>();
  if (d["stalk"].is<int>()) gSim.stalkDir = (uint8_t)d["stalk"].as<int>();
  if (d["eap"].is<int>()) gSim.eapByte0 = (uint8_t)d["eap"].as<int>();
  if (d["beam"].is<int>()) gSim.highBeamLit = d["beam"].as<int>() != 0;
  if (d["mux"].is<int>()) gSim.mux3FD = (uint8_t)d["mux"].as<int>();
  if (d["light"].is<const char *>()) {
    String lv = d["light"].as<const char *>();
    lv.toLowerCase();
    if (lv == "strobe")           gSim.lighting = SIM_LIGHT_STROBE;
    else if (lv == "strobe-stop") gSim.lighting = SIM_LIGHT_STROBE_STOP;
    else if (lv == "fog")         gSim.lighting = SIM_LIGHT_FOG;
    else if (lv == "apbeam")      gSim.lighting = SIM_LIGHT_APBEAM;
    else                          gSim.lighting = SIM_LIGHT_OFF;
    gSim.lightMs = 0; gSim.lightPhase = 0;
  }
  sendJson(200, statusJson());
}

// 验收判读：GET /api/expect?scene=r79 切场景并出判定；不带 scene 只读
static void hExpect() {
  if (server.hasArg("scene")) {
    if (!expSelectScene(server.arg("scene"))) {
      sendJson(400, String("{\"ok\":false,\"error\":\"unknown scene\"}"));
      return;
    }
  }
  if (server.hasArg("reset")) expResetCounters();
  sendJson(200, expResultJson());
}

static void hProbe() {
  JsonDocument d;
  bodyJson(d);
  uint8_t bus = busArg(d);
  uint32_t ms = d["ms"] | 2500;
  if (bus > 2) { sendJson(400, "{\"ok\":false}"); return; }
  ProbeInfo pi;
  String txt = probeBus(bus, ms, &pi);
  JsonDocument o;
  o["text"] = txt;
  o["verdict"] = pi.verdict;
  o["level"] = pi.level;
  o["frames"] = pi.frames;
  o["noise"] = pi.noise;
  o["tecBefore"] = pi.tecBefore;
  o["tecAfter"] = pi.tecAfter;
  o["rec"] = pi.rec;
  o["sent"] = pi.sent;
  o["peer_alive"] = pi.sent && pi.tecAfter == 0;
  o["peer_silent"] = pi.peerSilent;
  o["bus"] = busName(bus);
  String s;
  serializeJson(o, s);
  sendJson(200, s);
}

static void hAutobaud() {
  JsonDocument d;
  bodyJson(d);
  uint8_t bus = busArg(d);
  if (bus > 2) { sendJson(400, "{\"ok\":false}"); return; }
  AutobaudHit hits[8];
  uint8_t nHits = 0;
  String txt = autobaud(bus, hits, &nHits);
  JsonDocument o;
  o["text"] = txt;
  o["bus"] = busName(bus);
  uint32_t best = 0;
  JsonArray arr = o["results"].to<JsonArray>();
  for (uint8_t i = 0; i < nHits; i++) {
    JsonObject e = arr.add<JsonObject>();
    e["bitrate"] = hits[i].bitrate;
    e["frames"] = hits[i].frames;
    e["hit"] = hits[i].hit;
    e["score"] = hits[i].frames;
    if (hits[i].hit && !best) best = hits[i].bitrate;
  }
  o["best"] = best;
  String s;
  serializeJson(o, s);
  sendJson(200, s);
}

// 3CAN 台架自检：整段（回环 + 隔离 + 流量），耗时可到 seconds*1000ms，
// 网页端要放宽超时（建议 >= sec+5s）
static void hBench() {
  JsonDocument d;
  bodyJson(d);
  uint32_t sec = d["sec"] | 20;
  uint8_t prof = SIM_T2CAN;
  String p = d["profile"] | "t2can";
  p.toLowerCase();
  if (p == "p4can") prof = SIM_P4CAN;
  else if (p == "3can") prof = SIM_3CAN;
  else if (p == "off") prof = SIM_OFF;
  BenchInfo bi;
  String txt = benchRun3(sec, prof, &bi);
  sendJson(200, benchJson(bi, txt));
}

static void hBusInfo() {
  JsonDocument o;
  o["text"] = topologyText();
  o["active"] = busCountActive();
  o["mcp_count"] = MCP_COUNT;
  JsonArray arr = o["buses"].to<JsonArray>();
  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    JsonObject e = arr.add<JsonObject>();
    e["bus"] = busName((uint8_t)i);
    e["drv"] = b ? b->driverName() : "none";
    e["present"] = b ? b->present : false;
    e["enabled"] = b ? b->enabled : false;
    e["ok"] = b ? b->ok : false;
    e["ref_hz"] = b ? b->refClockHz() : 0;
    e["bitrate"] = b ? b->bitrate : 0;
    e["mode"] = b ? modeName(b->mode) : "-";
  }
  String s;
  serializeJson(o, s);
  sendJson(200, s);
}

// 现场改正 MCP 晶振（第二片常是 16MHz）
static void hXtal() {
  JsonDocument d;
  if (!bodyJson(d)) { sendJson(400, "{\"ok\":false}"); return; }
  uint8_t bus = busArg(d);
  if (bus > 2) { sendJson(400, "{\"ok\":false,\"err\":\"bad bus\"}"); return; }
  uint32_t hz = d["hz"] | 8000000;
  bool ok = gBus[bus] && gBus[bus]->setRefClock(hz);
  sendJson(200, String("{\"ok\":") + (ok ? "true" : "false") + ",\"bus\":\"" +
                   busName(bus) + "\",\"ref_hz\":" +
                   (gBus[bus] ? gBus[bus]->refClockHz() : 0) + "}");
}

// 引脚电平实测
static void hPins() {
  String out;
  out += "=== 引脚实测（绕开 TEC 推断）===\n";
  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    if (!b) continue;
    out += "BUS "; out += busName((uint8_t)i);
    out += " ("; out += b->driverName(); out += ")\n";
    b->pinProbe(out);
    out += "\n";
  }
  JsonDocument o;
  o["text"] = out;
  String s;
  serializeJson(o, s);
  sendJson(200, s);
}

// 单路回环
static void hLoop() {
  JsonDocument d;
  bodyJson(d);
  uint8_t bus = busArg(d);
  if (bus > 2) { sendJson(400, "{\"ok\":false,\"err\":\"bad bus\"}"); return; }
  String detail;
  String verdict = loopbackTest(bus, &detail);
  JsonDocument o;
  o["ok"] = (verdict == "ok");
  o["bus"] = busName(bus);
  o["verdict"] = verdict;
  o["text"] = detail;
  String s;
  serializeJson(o, s);
  sendJson(200, s);
}

// 三路整体重建
static void hBusUp() {
  JsonDocument d;
  bodyJson(d);
  uint32_t br = d["bitrate"] | DEF_BITRATE;
  busBringUpAll(br);
  JsonDocument o;
  o["text"] = topologyText();
  o["active"] = busCountActive();
  o["bitrate"] = br;
  String s;
  serializeJson(o, s);
  sendJson(200, s);
}

static void hSnapshot() {
  JsonDocument d;
  bodyJson(d);
  String a = d["act"] | "start";
  a.toLowerCase();
  if (a == "start") { gApp.snapshotOn = true; gApp.snapshotFrames = 0; gApp.snapshotStartMs = millis(); }
  else if (a == "stop") gApp.snapshotOn = false;
  sendJson(200, String("{\"ok\":true,\"on\":") + (gApp.snapshotOn ? "true" : "false") +
                   ",\"frames\":" + gApp.snapshotFrames + "}");
}

static void hClear() {
  gRing.clear();
  idStatReset();
  for (int i = 0; i < 3; i++) {
    if (!gBus[i]) continue;
    gBus[i]->st = BusStats();
    gBus[i]->rxPrev = gBus[i]->txPrev = 0;
  }
  gSim.sent = 0;
  sendJson(200, "{\"ok\":true}");
}

static void hReset() {
  sendJson(200, "{\"ok\":true}");
  delay(80);
  ESP.restart();
}

static void hNotFound() { sendJson(404, "{\"ok\":false,\"err\":\"not found\"}"); }

void webBegin() {
  WiFi.mode(WIFI_AP);
  IPAddress ip(AP_IP);
  IPAddress gw(AP_IP);
  WiFi.softAPConfig(ip, gw, IPAddress(255, 255, 255, 0));
  WiFi.softAP(AP_SSID_DEF, AP_PASS_DEF);
  delay(120);

  server.on("/", HTTP_GET, hIndex);
  server.on("/api/status", HTTP_GET, hStatus);
  server.on("/api/stats", HTTP_GET, hStats);
  server.on("/api/frames", HTTP_GET, hFrames);
  server.on("/api/stream", HTTP_GET, hStream);
  server.on("/api/ids", HTTP_GET, hIds);
  server.on("/api/config", HTTP_GET, hConfig);
  server.on("/api/health", HTTP_GET, hHealth);
  server.on("/api/tx", HTTP_POST, hTx);
  server.on("/api/bus", HTTP_POST, hBus);
  server.on("/api/filter", HTTP_POST, hFilter);
  server.on("/api/cyclic", HTTP_POST, hCyclic);
  server.on("/api/gateway", HTTP_POST, hGateway);
  server.on("/api/sim", HTTP_POST, hSim);
  server.on("/api/expect", HTTP_GET, hExpect);
server.on("/api/expect", HTTP_POST, hExpect);
server.on("/api/probe", HTTP_POST, hProbe);
  server.on("/api/autobaud", HTTP_POST, hAutobaud);
  server.on("/api/bench", HTTP_POST, hBench);
  server.on("/api/bench3", HTTP_POST, hBench);
  server.on("/api/businfo", HTTP_GET, hBusInfo);
  server.on("/api/xtal", HTTP_POST, hXtal);
  server.on("/api/busup", HTTP_POST, hBusUp);
  server.on("/api/loop", HTTP_POST, hLoop);
  server.on("/api/pins", HTTP_GET, hPins);
  server.on("/api/snapshot", HTTP_POST, hSnapshot);
  server.on("/api/clear", HTTP_POST, hClear);
  server.on("/api/reset", HTTP_POST, hReset);
  server.onNotFound(hNotFound);
  server.begin();
  webUp = true;
}

void webLoop() {
  if (webUp) server.handleClient();
}

bool webReady() { return webUp; }