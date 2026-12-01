#include "app.h"
#include <esp_timer.h>
#include <ArduinoJson.h>

AppState gApp;
CyclicEntry gCyclic[MAX_CYCLIC];
GwRule gGw[MAX_GATES];

// ============================================================
//  输出（串口）
// ============================================================
void outLine(const String &s) {
  Serial.print(s);
  Serial.print('\n');
}

static const char HEXD[] = "0123456789ABCDEF";

void outFrame(const CanFrame &f) {
  if (!gApp.streamOn) return;
  char buf[SERIAL_FRAME_MAX];
  char dat[17];
  uint8_t n = 0;
  if (!(f.flags & FLAG_RTR)) {
    for (uint8_t i = 0; i < f.dlc; i++) {
      dat[n++] = HEXD[f.data[i] >> 4];
      dat[n++] = HEXD[f.data[i] & 15];
    }
  }
  dat[n] = 0;
  // @CAN,session,seq,t_us,bus,flags,ID,dlc,data
  int len = snprintf(buf, sizeof(buf), "@CAN,%lu,%lu,%llu,%c,%u,%lX,%u,%s",
                     (unsigned long)gSession,
                     (unsigned long)f.seq,
                     (unsigned long long)f.t_us,
                     busName(f.bus)[0],
                     (unsigned)f.flags,
                     (unsigned long)f.id,
                     (unsigned)f.dlc,
                     dat);
  if (len <= 0 || len >= (int)sizeof(buf)) return;
  Serial.write((const uint8_t *)buf, (size_t)len);
  Serial.write('\n');
}

void outAck(const char *cmd, const String &json) {
  outLine(String("@ACK,") + cmd + "," + (json.length() ? json : String("{}")));
}

void outErr(const char *cmd, const String &msg) {
  outLine(String("@ERR,") + cmd + "," + msg);
}

void outStat() {
  outLine(String("@STAT,") + statusJson());
}

// ============================================================
//  JSON 构造
// ============================================================
String statusJson() {
  JsonDocument doc;
  doc["fw"] = FW_NAME;
  doc["ver"] = FW_VER;
  doc["uptime_ms"] = (uint32_t)(millis() - gApp.bootMs);
  doc["session"] = gSession;
  doc["seq"] = (uint32_t)gSeqCounter;
  doc["free_heap"] = (uint32_t)ESP.getFreeHeap();
  doc["min_heap"] = (uint32_t)ESP.getMinFreeHeap();
  doc["loop_max_us"] = gApp.loopMaxUs;
  doc["ring_dropped"] = gRing.dropped;
  doc["stream"] = gApp.streamOn;
  doc["snapshot"] = gApp.snapshotOn;
  doc["mcp_count"] = MCP_COUNT;
  {
    uint8_t active = 0, present = 0;
    for (int i = 0; i < 3; i++) {
      if (gBus[i] && gBus[i]->ok && gBus[i]->enabled) active++;
      if (gBus[i] && gBus[i]->present) present++;
    }
    doc["active_buses"] = active;
    doc["present_buses"] = present;
    // 3CAN 就绪 = 三路都启用且就绪。上位机顶栏直接读这个字段点灯。
    doc["triple_ready"] = (active >= 3);
    doc["can_mode"] = (active >= 3) ? "3can" : (active == 2 ? "2can" : "1can");
  }

  JsonArray buses = doc["buses"].to<JsonArray>();
  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    JsonObject o = buses.add<JsonObject>();
    o["bus"] = busName((uint8_t)i);
    o["drv"] = b ? b->driverName() : "none";
    o["ok"] = b ? b->ok : false;
    o["present"] = b ? b->present : false;
    o["enabled"] = b ? b->enabled : false;
    o["garbage"] = b ? b->garbage : false;
    o["bitrate"] = b ? b->bitrate : 0;
    switch (b ? b->mode : 0) {
      case BUSMODE_LISTEN:   o["mode"] = "listen"; break;
      case BUSMODE_LOOPBACK: o["mode"] = "loopback"; break;
      case BUSMODE_ONESHOT:  o["mode"] = "oneshot"; break;
      default:               o["mode"] = "normal"; break;
    }
    o["rx"] = b ? b->st.rx : 0;
    o["tx"] = b ? b->st.tx : 0;
    o["txFail"] = b ? b->st.txFail : 0;
    o["rxRate"] = b ? b->rxRate : 0;
    o["txRate"] = b ? b->txRate : 0;
    o["tec"] = b ? b->st.tec : 0;
    o["rec"] = b ? b->st.rec : 0;
    o["eflg"] = b ? b->st.eflg : 0;
    o["busOff"] = b ? b->st.busOff : 0;
    o["rxOverrun"] = b ? b->st.rxOverrun : 0;
    o["rxNoise"] = b ? b->st.rxNoise : 0;
    o["queueFlush"] = b ? b->st.queueFlush : 0;
    o["load"] = b ? b->loadPermille : 0;
    // 3CAN 专属字段：控制器类型、参考时钟（MCP 外部晶振 / TWAI 量化时钟）、
    // 单次发送语义、是否被噪声隔离 —— 新装两路的排查全靠这几个
    o["ref_hz"] = b ? b->refClockHz() : 0;
    o["one_shot"] = b ? b->oneShotEnabled() : false;
    o["ctrl"] = b ? b->driverName() : "none";
  }

  JsonObject s = doc["sim"].to<JsonObject>();
  s["profile"] = simProfileName(gSim.profile);
  s["running"] = gSim.running;
  s["sent"] = gSim.sent;
  s["ap"] = gSim.ap;
  s["hands"] = gSim.hands;
  s["torque"] = gSim.torqueRaw;
  s["speed"] = gSim.speedRaw;
  s["gear"] = gSim.gear;
  s["handsOnLevel"] = gSim.handsOnLevel;
  // ---- P4CAN 全流程档案的额外维度（其余档案恒为默认值）----
  s["brake"] = gSim.brake;
  s["brakeHard"] = gSim.brakeHard;
  s["alc"] = gSim.alcState;
  s["behavior24A"] = gSim.behavior24A;
  s["stalk"] = gSim.stalkDir;
  s["eap0"] = gSim.eapByte0;
  s["beamLit"] = gSim.highBeamLit;
  s["mux3FD"] = gSim.mux3FD;
  s["light"] = simLightName(gSim.lighting);
  s["lightPhase"] = gSim.lightPhase;

  JsonArray gw = doc["gw"].to<JsonArray>();
  for (int i = 0; i < MAX_GATES; i++) {
    if (!gGw[i].used) continue;
    JsonObject o = gw.add<JsonObject>();
    o["idx"] = i;
    o["from"] = busName(gGw[i].from);
    o["to"] = busName(gGw[i].to);
    o["all"] = gGw[i].all;
    o["count"] = gGw[i].idCount;
    o["forwarded"] = gGw[i].forwarded;
  }

  JsonArray cy = doc["cyclic"].to<JsonArray>();
  for (int i = 0; i < MAX_CYCLIC; i++) {
    if (!gCyclic[i].used) continue;
    JsonObject o = cy.add<JsonObject>();
    o["idx"] = i;
    o["bus"] = busName(gCyclic[i].bus);
    o["id"] = gCyclic[i].id;
    o["period"] = gCyclic[i].periodMs;
    o["enabled"] = gCyclic[i].enabled;
    o["dlc"] = gCyclic[i].dlc;
    o["sent"] = gCyclic[i].sent;
    o["fail"] = gCyclic[i].fail;
  }

  String out;
  serializeJson(doc, out);
  return out;
}

String idsJson() {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (int i = 0; i < IDSTAT_SLOTS; i++) {
    if (!gIdStat[i].used) continue;
    JsonObject o = arr.add<JsonObject>();
    o["bus"] = busName(gIdStat[i].bus);
    o["id"] = gIdStat[i].id;
    o["count"] = gIdStat[i].count;
    o["period"] = gIdStat[i].periodMs;
    o["jitter"] = gIdStat[i].jitterMs;
    o["dlc"] = gIdStat[i].dlc;
    o["tx"] = gIdStat[i].txCount;
    JsonArray d = o["data"].to<JsonArray>();
    for (uint8_t k = 0; k < gIdStat[i].dlc; k++) d.add(gIdStat[i].last[k]);
  }
  String out;
  serializeJson(doc, out);
  return out;
}

String configJson() {
  JsonDocument doc;
  doc["ap_ssid"] = AP_SSID_DEF;
  JsonArray buses = doc["buses"].to<JsonArray>();
  for (int i = 0; i < 3; i++) {
    JsonObject o = buses.add<JsonObject>();
    o["bus"] = busName((uint8_t)i);
    o["bitrate"] = gBus[i] ? gBus[i]->bitrate : 0;
    o["mode"] = gBus[i] ? gBus[i]->mode : 0;
    o["drv"] = gBus[i] ? gBus[i]->driverName() : "none";
    o["ref_hz"] = gBus[i] ? gBus[i]->refClockHz() : 0;
  }
  doc["mcp_count"] = MCP_COUNT;
  doc["stream"] = gApp.streamOn;
  String out;
  serializeJson(doc, out);
  return out;
}

String framesJson(uint32_t since, int busFilter, int idFilter, uint32_t limit) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  uint32_t n = 0;
  uint32_t total = gRing.count;
  for (uint32_t i = 0; i < total && n < limit; i++) {
    const CanFrame *f = gRing.at(i);
    if (!f) break;
    if (f->seq <= since) continue;
    if (busFilter >= 0 && f->bus != (uint8_t)busFilter) continue;
    if (idFilter >= 0 && f->id != (uint32_t)idFilter) continue;
    JsonObject o = arr.add<JsonObject>();
    o["seq"] = f->seq;
    o["t"] = (uint32_t)(f->t_us / 1000ULL);
    o["bus"] = busName(f->bus);
    o["id"] = f->id;
    o["dlc"] = f->dlc;
    o["ext"] = (f->flags & FLAG_EXT) != 0;
    o["rtr"] = (f->flags & FLAG_RTR) != 0;
    o["tx"] = (f->flags & FLAG_TX) != 0;
    JsonArray d = o["data"].to<JsonArray>();
    for (uint8_t k = 0; k < f->dlc; k++) d.add(f->data[k]);
    n++;
  }
  String out;
  serializeJson(doc, out);
  return out;
}