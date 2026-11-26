// ============================================================
//  bus_mcp.cpp —— MCP2515 最小驱动（8MHz 晶振）
//  由 C3VehicleSim 的驱动扩展而来：双片、模式、滤波、错误统计
// ============================================================
#include "bus.h"
#include <SPI.h>
#include <esp_timer.h>

// ---- 寄存器 ----
#define R_RXF0SIDH 0x00
#define R_RXM0SIDH 0x20
#define R_RXM1SIDH 0x24
#define R_CANSTAT  0x0E
#define R_CANCTRL  0x0F
#define R_TEC      0x1C
#define R_REC      0x1D
#define R_CNF3     0x28
#define R_CNF2     0x29
#define R_CNF1     0x2A
#define R_CANINTE  0x2B
#define R_CANINTF  0x2C
#define R_EFLG     0x2D
#define R_TXB0CTRL 0x30
#define R_RXB0CTRL 0x60
#define R_RXB1CTRL 0x70

class McpBus : public CanBus {
public:
  uint8_t csPin, intPin, busIdx;
  uint8_t cnf1 = 0, cnf2 = 0, cnf3 = 0;
  uint8_t tq = 0, sp = 0;
  bool cnfVerified = false;
  uint32_t lastRecover = 0;
  bool oneShot = false;

  McpBus(uint8_t cs, uint8_t intp, uint8_t idx)
      : csPin(cs), intPin(intp), busIdx(idx) {}

  const char *driverName() override { return "MCP2515"; }

  // 直接读 TEC/REC 寄存器，绕过 service() 的缓冲回收逻辑，
  // 这样错误计数器能真实累加，判读才有意义。
  void ackProbe(uint8_t &tecBefore, uint8_t &tecAfter,
                uint8_t &recAfter, bool &sent) override {
    bool prevOs = oneShot;
    uint8_t prevMode = mode;
    // 关掉 one-shot 才能靠 TEC 判断有没有人 ACK
    oneShot = false;
    setModeRaw(prevMode == BUSMODE_LISTEN ? 3 : (prevMode == BUSMODE_LOOPBACK ? 2 : 0));
    wr(R_TEC, 0);
    wr(R_REC, 0);
    wr(R_EFLG, 0x00);
    tecBefore = rd(R_TEC);

    uint8_t probe[8] = {0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5};
    int s = txFree();
    sent = false;
    if (s >= 0) {
      loadTx((uint8_t)s, 0x7FF, 8, probe, false, false);
      wr((uint8_t)(R_TXB0CTRL + s * 0x10), 0x03);
      rts((uint8_t)s);
      sent = true;
    }
    // 观察 240ms，不在这里回收缓冲（要让它真的重传）
    for (int k = 0; k < 24; k++) {
      tecAfter = rd(R_TEC);
      if (tecAfter >= 128) break;
      delay(10);
    }
    tecAfter = rd(R_TEC);
    recAfter = rd(R_REC);
    // 收尾：强制释放缓冲并恢复 one-shot
    for (uint8_t i = 0; i < 3; i++) wr((uint8_t)(R_TXB0CTRL + i * 0x10), 0x03);
    oneShot = prevOs;
    setModeRaw(prevMode == BUSMODE_LISTEN ? 3 : (prevMode == BUSMODE_LOOPBACK ? 2 : 0));
  }

  bool setOneShot(bool on) override {
    oneShot = on;
    uint8_t was = mode;
    uint8_t raw = (was == BUSMODE_LISTEN) ? 3 : (was == BUSMODE_LOOPBACK ? 2 : 0);
    if (!setModeRaw(raw)) return false;
    return true;
  }
  bool oneShotEnabled() override { return oneShot; }

  // ---- SPI 原语 ----
  inline void wr(uint8_t a, uint8_t v) {
    SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW); SPI.transfer(0x02); SPI.transfer(a); SPI.transfer(v);
    digitalWrite(csPin, HIGH); SPI.endTransaction();
  }
  inline uint8_t rd(uint8_t a) {
    SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW); SPI.transfer(0x03); SPI.transfer(a);
    uint8_t v = SPI.transfer(0x00);
    digitalWrite(csPin, HIGH); SPI.endTransaction();
    return v;
  }
  // 位修改一律用 读-改-写，不用 BFP(0x05) 指令。
  // 部分批次/克隆的 MCP2515 对 BFP 支持不完整，表现为"写了但读回仍是旧值"，
  // 而 SPI 时序看起来完全正常 —— 极难排查。RMW 在所有批次上都可靠。
  inline void bits(uint8_t a, uint8_t m, uint8_t v) {
    uint8_t cur = rd(a);
    uint8_t nv = (uint8_t)((cur & (uint8_t)~m) | (v & m));
    if (nv != cur) wr(a, nv);
  }
  inline void reset() {
    SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW); SPI.transfer(0xC0);
    digitalWrite(csPin, HIGH); SPI.endTransaction();
    delay(10);
  }

  bool timingFor(uint32_t br, uint8_t &c1, uint8_t &c2, uint8_t &c3, uint8_t &q, uint8_t &s) {
    // 8MHz 精确值（与 autowp-mcp2515 一致，与 T2CAN 对端完全对齐）
    switch (br) {
      case 1000000: c1=0x00; c2=0x80; c3=0x80; q=8;  s=75; return true;
      case 500000:  c1=0x00; c2=0x90; c3=0x82; q=16; s=87; return true;
      case 250000:  c1=0x00; c2=0xB1; c3=0x85; q=16; s=87; return true;
      case 125000:  c1=0x01; c2=0xB1; c3=0x85; q=16; s=87; return true;
      case 100000:  c1=0x01; c2=0xB4; c3=0x86; q=20; s=85; return true;
      case 50000:   c1=0x03; c2=0xB4; c3=0x86; q=20; s=85; return true;
      default: break;
    }
    // 通用搜索
    for (int b = 0; b < 64; b++) {
      double n = (double)MCP_FOSC / (2.0 * (b + 1) * (double)br);
      int N = (int)(n + 0.5);
      if (N < 8 || N > 25) continue;
      if (fabs(n - N) > 0.02) continue;
      int ps2 = (int)(N * 0.15 + 0.5);
      if (ps2 < 2) ps2 = 2;
      if (ps2 > 8) ps2 = 8;
      int tseg1 = N - 1 - ps2;
      if (tseg1 < 2 || tseg1 > 16) continue;
      int prop = tseg1 - 1; if (prop > 8) prop = 8;
      int ps1 = tseg1 - prop;
      if (ps1 < 1 || ps1 > 8) continue;
      c1 = (uint8_t)(b & 0x3F);
      c2 = (uint8_t)(0x80 | ((ps1 - 1) << 3) | (prop - 1));
      c3 = (uint8_t)(ps2 - 1);
      q = (uint8_t)N;
      s = (uint8_t)(((1 + prop + ps1) * 100) / N);
      return true;
    }
    return false;
  }

  bool setModeReg(uint8_t m) {
    // m: 0 normal, 1 sleep, 2 loopback, 3 listen-only, 4 config
    bits(R_CANCTRL, 0xE0, (uint8_t)(m << 5));
    for (int i = 0; i < 40; i++) {
      if (((rd(R_CANSTAT) & 0xE0) >> 5) == m) return true;
      delay(1);
    }
    return false;
  }

  // 有些批次/克隆的 MCP2515 在离开 CONFIG 后会丢失 CNF 内容（读回 0），
  // 表现为"看上去初始化成功，但总线上一帧都通不了"。
  // 每次回到工作模式前都重写一次 CNF 并校验，成本只有 3 次 SPI 写。
  void reassertCnf() {
    if (!present) return;
    uint8_t want1 = cnf1, want2 = cnf2, want3 = cnf3;
    uint8_t live = (rd(R_CANSTAT) & 0xE0) >> 5;
    if (live == 4) {
      // 已在 config（例如刚复位），直接写
      wr(R_CNF3, want3); wr(R_CNF2, want2); wr(R_CNF1, want1);
      return;
    }
    if (!setModeRaw(4)) return;
    wr(R_CNF3, want3); wr(R_CNF2, want2); wr(R_CNF1, want1);
    delay(1);
    cnfVerified = (rd(R_CNF3) == want3) && (rd(R_CNF2) == want2) && (rd(R_CNF1) == want1);
  }

  bool begin(uint32_t br) override {
    pinMode(csPin, OUTPUT);
    digitalWrite(csPin, HIGH);
    if (intPin != 0xFF) pinMode(intPin, INPUT_PULLUP);

    reset();
    uint8_t stat = rd(R_CANSTAT);
    if ((stat & 0xE0) != 0x80) {
      // 再试一次：有些模块上电慢
      delay(20);
      reset();
      stat = rd(R_CANSTAT);
      if ((stat & 0xE0) != 0x80) { present = false; ok = false; return false; }
    }
    present = true;

    // 回环自检：写 0x5A 到 CANSTAT 无关寄存器不可靠，改用 CANCTRL 只读位
    wr(R_CNF3, 0x00);
    wr(R_CANINTE, 0x00);
    wr(R_CANINTF, 0x00);

    if (!setModeRaw(4)) { ok = false; return false; }   // config

    if (!timingFor(br, cnf1, cnf2, cnf3, tq, sp)) { ok = false; return false; }

    // 写 CNF 并回读校验：配置寄存器只有在 CONFIG 模式下才写得到，
    // 模式切换失败时必须能立刻发现，否则会以"看似正常但时序全错"的状态跑下去。
    bool cnfOk = false;
    for (uint8_t attempt = 0; attempt < 3 && !cnfOk; attempt++) {
      setModeRaw(4);
      wr(R_CNF3, cnf3);
      wr(R_CNF2, cnf2);
      wr(R_CNF1, cnf1);
      delay(2);
      cnfOk = (rd(R_CNF3) == cnf3) && (rd(R_CNF2) == cnf2) && (rd(R_CNF1) == cnf1);
      if (!cnfOk) delay(20);
    }
    cnfVerified = cnfOk;
    if (!cnfOk) {
      // 读不到配置 = 芯片不在位 / 晶振不工作 / 供电不足
      present = false;
      ok = false;
      return false;
    }

    for (uint8_t i = 0; i < 6; i++) { wr(0x20 + i, 0); wr(0x24 + i, 0); }

    // 清 TXB / RXB
    for (uint8_t i = 0; i < 3; i++) wr(0x30 + i * 0x10, 0);
    wr(R_RXB0CTRL, 0x64);   // RXM=11 全收 + BUKT 溢出滚到 RXB1
    wr(R_RXB1CTRL, 0x60);
    wr(R_CANINTF, 0x00);
    wr(R_EFLG, 0x00);

    bitrate = br;
    mode = BUSMODE_NORMAL;
#if MCP_ONESHOT_DEFAULT
    oneShot = true;
#else
    oneShot = false;
#endif
    // TXBnCTRL 全清（ABTF/MLOA/TXERR/TXREQ/TXP），OSM 由 CANCTRL 管
    for (uint8_t i = 0; i < 3; i++) wr(R_TXB0CTRL + i * 0x10, 0x00);
    wr(R_CANINTE, 0x00);   // 纯轮询，不开中断（避免 5V INT 回灌）
    ok = setMode(0);
    return ok;
  }

  bool setBitrate(uint32_t br) override {
    uint8_t c1, c2, c3, q, s;
    if (!timingFor(br, c1, c2, c3, q, s)) return false;
    if (!present) { bitrate = br; return false; }
    uint8_t prev = mode;
    if (!setModeRaw(4)) return false;
    wr(R_CNF3, c3); wr(R_CNF2, c2); wr(R_CNF1, c1);
    wr(R_CANINTF, 0x00); wr(R_EFLG, 0x00);
    cnf1 = c1; cnf2 = c2; cnf3 = c3; tq = q; sp = s;
    bitrate = br;
    uint8_t raw = (prev == BUSMODE_LISTEN) ? 3 : (prev == BUSMODE_LOOPBACK ? 2 : 0);
    return setModeRaw(raw);
  }

  bool setMode(uint8_t m) override {
    if (m > BUSMODE_ONESHOT) return false;
    mode = m;
#if MCP_ONESHOT_DEFAULT
    oneShot = true;      // 默认始终 one-shot，见 cfg.h 说明
#else
    oneShot = (m == BUSMODE_ONESHOT);
#endif
    if (!present) return false;

    // 1) 先回到 CONFIG，把 CNF 重写一遍（防丢配置）
    if (setModeRaw(4)) {
      wr(R_CNF3, cnf3); wr(R_CNF2, cnf2); wr(R_CNF1, cnf1);
      // 2) CONFIG 下配置接收缓冲与滤波器
      if (m == BUSMODE_LOOPBACK) {
        wr(R_RXB0CTRL, 0x40);   // RXM=10 只收自己发的（自环测试）
        wr(R_RXB1CTRL, 0x40);
      } else {
        wr(R_RXB0CTRL, 0x64);   // RXM=11 全收 + BUKT 溢出滚动
        wr(R_RXB1CTRL, 0x60);
      }
      wr(R_CANINTF, 0x00);
      wr(R_EFLG, 0x00);
    }
#if MCP_ONESHOT_DEFAULT
    oneShot = true;      // 默认始终 one-shot，见 cfg.h 说明
#else
    oneShot = (m == BUSMODE_ONESHOT);
#endif
    bool r;
    switch (m) {
      case BUSMODE_LISTEN:   r = setModeRaw(3); break;
      case BUSMODE_LOOPBACK: r = setModeRaw(2); break;
      default:               r = setModeRaw(0); break;
    }
    ok = r;
    return r;
  }

  bool setModeRaw(uint8_t m) {
    bits(R_CANCTRL, 0xE0, (uint8_t)(m << 5));
    for (int i = 0; i < 40; i++) {
      if (((rd(R_CANSTAT) & 0xE0) >> 5) == m) {
        // CANCTRL.bit3 = OSM(One-Shot Mode)。空台架无人 ACK 时必须开，
        // 否则缓冲永久重传 -> 三个 TXB 全占死 -> 后续发送全部失败。
        bits(R_CANCTRL, 0x08, oneShot ? 0x08 : 0x00);
        return true;
      }
      delay(1);
    }
    return false;
  }

  bool setFilter(uint32_t id, uint32_t mask) override {
    if (mask == 0x7FF || mask == 0xFFFFFFFF) {   // 全通过
      wr(R_RXB0CTRL, 0x64);
      wr(R_RXB1CTRL, 0x60);
      return true;
    }
    uint8_t was = mode;
    setModeRaw(4);
    uint8_t sidh = (uint8_t)(id >> 3);
    uint8_t sidl = (uint8_t)((id & 0x07) << 5);
    uint8_t mh = (uint8_t)(mask >> 3);
    uint8_t ml = (uint8_t)((mask & 0x07) << 5);
    // RXF0 / RXF1 两条，都指向同一 ID
    wr(R_RXF0SIDH, sidh); wr(R_RXF0SIDH + 1, sidl);
    wr(R_RXF0SIDH + 2, 0); wr(R_RXF0SIDH + 3, 0);
    wr(R_RXF0SIDH + 4, sidh); wr(R_RXF0SIDH + 5, sidl);
    wr(R_RXF0SIDH + 6, 0); wr(R_RXF0SIDH + 7, 0);
    wr(R_RXM0SIDH, mh); wr(R_RXM0SIDH + 1, ml);
    wr(R_RXM0SIDH + 2, 0); wr(R_RXM0SIDH + 3, 0);
    wr(R_RXM1SIDH, mh); wr(R_RXM1SIDH + 1, ml);
    wr(R_RXM1SIDH + 2, 0); wr(R_RXM1SIDH + 3, 0);
    wr(R_RXB0CTRL, 0x04);   // RXM=00 使用滤波器 + BUKT=1
    wr(R_RXB1CTRL, 0x00);
    setModeRaw(was == BUSMODE_LISTEN ? 3 : (was == BUSMODE_LOOPBACK ? 2 : 0));
    softFilterId = id;
    softFilterMask = mask;
    return true;
  }

  int txFree() {
    for (int i = 0; i < 3; i++) if (!(rd(R_TXB0CTRL + i * 0x10) & 0x08)) return i;
    return -1;
  }

  void loadTx(uint8_t n, uint32_t id, uint8_t dlc, const uint8_t *d, bool ext, bool rtr) {
    uint8_t base = 0x31 + n * 0x10;
    SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW);
    SPI.transfer(0x02); SPI.transfer(base);
    if (ext) {
      SPI.transfer((uint8_t)(id >> 21));
      SPI.transfer((uint8_t)(((id >> 13) & 0xE0) | 0x08 | ((id >> 16) & 0x03)));
      SPI.transfer((uint8_t)(id >> 8));
      SPI.transfer((uint8_t)(id & 0xFF));
    } else {
      SPI.transfer((uint8_t)(id >> 3));
      SPI.transfer((uint8_t)((id & 0x07) << 5));
      SPI.transfer(0); SPI.transfer(0);
    }
    SPI.transfer((uint8_t)((dlc & 0x0F) | (rtr ? 0x40 : 0x00)));
    for (int i = 0; i < 8; i++) SPI.transfer((!rtr && i < dlc) ? d[i] : 0);
    digitalWrite(csPin, HIGH); SPI.endTransaction();
  }

  void rts(uint8_t n) {
    SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW); SPI.transfer((uint8_t)(0x80 | (1 << n)));
    digitalWrite(csPin, HIGH); SPI.endTransaction();
  }

  bool send(uint32_t id, uint8_t dlc, const uint8_t *data, bool ext, bool rtr) override {
    if (!present || !enabled) { st.txFail++; return false; }
    if (mode == BUSMODE_LISTEN) { st.txFail++; return false; }
    if (dlc > 8) dlc = 8;
    if (!ext && id > 0x7FF) { st.txFail++; return false; }
    int s = txFree();
    if (s < 0) {
      // 回收：任何仍挂着 TXREQ 或带错误标志的缓冲都强制释放
      for (uint8_t i = 0; i < 3; i++) {
        uint8_t ctrl = rd(R_TXB0CTRL + i * 0x10);
        if (ctrl & 0x78) wr(R_TXB0CTRL + i * 0x10, 0x03);
      }
      s = txFree();
      if (s < 0) { st.txFail++; return false; }
    }
    loadTx((uint8_t)s, id, dlc, data, ext, rtr);
    // TXBnCTRL 位: 6=ABTF 5=MLOA 4=TXERR 3=TXREQ 1:0=TXP
    // 单次发送不是每缓冲位，而是 CANCTRL.OSM(bit3)，已在 setModeRaw 里设好。
    // 这里只清错误标志 + 设最高优先级，然后用 RTS 置 TXREQ。
    uint8_t ctrlAddr = (uint8_t)(R_TXB0CTRL + s * 0x10);
    wr(ctrlAddr, 0x03);          // ABTF/MLOA/TXERR/TXREQ 清零，TXP=11 最高优先级
    rts((uint8_t)s);
    st.tx++;
    return true;
  }

  bool readRx(uint32_t &id, uint8_t &dlc, uint8_t *d, bool &ext, bool &rtr) {
    uint8_t f = rd(R_CANINTF);
    uint8_t base;
    if (f & 0x01) base = 0x61;          // RXB0
    else if (f & 0x02) base = 0x71;     // RXB1
    else return false;

    uint8_t b[13];
    SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW); SPI.transfer(0x03); SPI.transfer(base);
    for (int i = 0; i < 13; i++) b[i] = SPI.transfer(0x00);
    digitalWrite(csPin, HIGH); SPI.endTransaction();

    ext = (b[1] & 0x08) != 0;
    rtr = (b[1] & 0x10) != 0;
    if (ext) {
      id = ((uint32_t)b[0] << 21) | ((uint32_t)(b[1] & 0xE0) << 13) |
           ((uint32_t)(b[1] & 0x03) << 16) | ((uint32_t)b[2] << 8) | b[3];
    } else {
      id = ((uint32_t)b[0] << 3) | ((uint32_t)b[1] >> 5);
    }
    dlc = b[4] & 0x0F;
    if (dlc > 8) dlc = 8;
    for (int i = 0; i < 8; i++) d[i] = b[5 + i];
    bits(R_CANINTF, (base == 0x61) ? 0x01 : 0x02, 0);
    return true;
  }

  bool poll(CanFrame &out) override {
    if (!enabled) return false;
    uint32_t id; uint8_t dlc, d[8]; bool ext = false, rtr = false;
    if (!readRx(id, dlc, d, ext, rtr)) return false;

    // 有效性检查：芯片不在位时 MISO 悬空，会读出 ID=0x1FFFFFFF / DLC 异常 的伪帧
    bool bogus = false;
    if (ext) {
      if (id == 0x1FFFFFFFUL || id > 0x1FFFFFFFUL) bogus = true;
    } else if (id > 0x7FF) {
      bogus = true;
    }
    if (dlc > 8) bogus = true;
    if (bogus) {
      st.rxNoise++;
      noiseInWin++;
      // 1 秒窗口内超过 200 个伪帧 -> 该路不可信，自动隔离
      if (!noiseWinMs) { noiseWinMs = millis(); noiseInWin = 1; }
      if (millis() - noiseWinMs >= 1000) {
        if (noiseInWin > 200) {
          garbage = true;
          enabled = false;
          ok = false;
          st.lastErrMs = millis();
        }
        noiseWinMs = millis();
        noiseInWin = 0;
      }
      return false;
    }
    noiseInWin = 0;
    noiseWinMs = millis();
    st.rx++;

    out.seq = 0;
    out.t_us = (uint64_t)esp_timer_get_time();
    out.id = id;
    out.dlc = dlc;
    out.bus = busIdx;
    out.flags = (uint8_t)((ext ? FLAG_EXT : 0) | (rtr ? FLAG_RTR : 0));
    memcpy(out.data, d, 8);
    return true;
  }

  bool presentProbe() {
    pinMode(csPin, OUTPUT);
    digitalWrite(csPin, HIGH);
    reset();
    uint8_t stat = rd(R_CANSTAT);
    return (stat & 0xE0) == 0x80;
  }

  // 逐步 SPI / 模式切换自检：把每一步的寄存器变化原样打出来
  void spiSelfTest(String &out) {
    char b[160];
    out += "MCP2515 @CS=";
    out += String((int)csPin);
    out += "\n";

    // 0) 复位
    reset();
    snprintf(b, sizeof(b), "  [复位后] CANSTAT=0x%02X CANCTRL=0x%02X\n", rd(R_CANSTAT), rd(R_CANCTRL));
    out += b;

    // 1) 逐位试 CONFIG 模式，记录 CANSTAT 变化
    wr(R_CANCTRL, 0x80);
    for (int i = 0; i < 10; i++) {
      uint8_t st = rd(R_CANSTAT);
      snprintf(b, sizeof(b), "  [写0x80后 %dms] CANSTAT=0x%02X mode=%u\n", i * 2, st, (st & 0xE0) >> 5);
      out += b;
      if ((st & 0xE0) == 0x80) break;
      delay(2);
    }

    // 2) 在 CONFIG 下写 CNF 并立刻回读
    wr(R_CNF1, 0x00);
    wr(R_CNF2, 0x90);
    wr(R_CNF3, 0x82);
    delay(5);
    snprintf(b, sizeof(b), "  [写CNF后] CNF1=0x%02X CNF2=0x%02X CNF3=0x%02X (期望 00/90/82)\n",
             rd(R_CNF1), rd(R_CNF2), rd(R_CNF3));
    out += b;

    // 3) 换一组明显不同的值，确认不是"读固定 0"
    wr(R_CNF1, 0x3C);
    wr(R_CNF2, 0x5A);
    wr(R_CNF3, 0xA5);
    delay(5);
    snprintf(b, sizeof(b), "  [写反码后] CNF1=0x%02X CNF2=0x%02X CNF3=0x%02X (期望 3C/5A/A5)\n",
             rd(R_CNF1), rd(R_CNF2), rd(R_CNF3));
    out += b;

    // 4) 换用 Slower SPI 再试一次（克隆片可能吃不住 8MHz）
    SPI.endTransaction();
    SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW); SPI.transfer(0x02); SPI.transfer(R_CNF2); SPI.transfer(0x77);
    digitalWrite(csPin, HIGH);
    uint8_t slowRead;
    digitalWrite(csPin, LOW); SPI.transfer(0x03); SPI.transfer(R_CNF2); slowRead = SPI.transfer(0x00);
    digitalWrite(csPin, HIGH);
    SPI.endTransaction();
    snprintf(b, sizeof(b), "  [1MHz 写0x77] CNF2=0x%02X (期望 0x77)\n", slowRead);
    out += b;

    // 5) 最低速 125kHz
    SPI.beginTransaction(SPISettings(125000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW); SPI.transfer(0x02); SPI.transfer(R_CNF2); SPI.transfer(0x33);
    digitalWrite(csPin, HIGH);
    digitalWrite(csPin, LOW); SPI.transfer(0x03); SPI.transfer(R_CNF2); slowRead = SPI.transfer(0x00);
    digitalWrite(csPin, HIGH);
    SPI.endTransaction();
    snprintf(b, sizeof(b), "  [125kHz 写0x33] CNF2=0x%02X (期望 0x33)\n", slowRead);
    out += b;

    // 6) 读一个已知非零的只读寄存器（CANSTAT 的 ICNF 位、错误标志）
    snprintf(b, sizeof(b), "  [只读] CANSTAT=0x%02X EFLG=0x%02X TEC=%u REC=%u\n",
             rd(R_CANSTAT), rd(R_EFLG), rd(R_TEC), rd(R_REC));
    out += b;

    // 7) 试 SPI_MODE3（部分模块/长线需要）
    SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE3));
    digitalWrite(csPin, LOW); SPI.transfer(0x02); SPI.transfer(R_CNF2); SPI.transfer(0x99);
    digitalWrite(csPin, HIGH);
    digitalWrite(csPin, LOW); SPI.transfer(0x03); SPI.transfer(R_CNF2); slowRead = SPI.transfer(0x00);
    digitalWrite(csPin, HIGH);
    SPI.endTransaction();
    snprintf(b, sizeof(b), "  [MODE3 写0x99] CNF2=0x%02X (期望 0x99)\n", slowRead);
    out += b;
  }

  // 把全部关键寄存器原样读出来，供诊断用
  void dumpRegs(String &out) {
    char b[160];
    out += "MCP2515 @CS=";
    out += String((int)csPin);
    out += "  present=";
    out += present ? "1" : "0";
    out += "\n";
    snprintf(b, sizeof(b), "  CANSTAT=0x%02X CANCTRL=0x%02X EFLG=0x%02X TEC=%u REC=%u\n",
             rd(R_CANSTAT), rd(R_CANCTRL), rd(R_EFLG), rd(R_TEC), rd(R_REC));
    out += b;
    // 部分批次/克隆的 MCP2515 在非 CONFIG 模式下读 CNF 会返回 0。
    // 为了拿到权威值，临时切 CONFIG 读一次，再切回去。
    uint8_t liveCnf1 = rd(R_CNF1), liveCnf2 = rd(R_CNF2), liveCnf3 = rd(R_CNF3);
    uint8_t keepMode = (rd(R_CANSTAT) & 0xE0) >> 5;
    bool entered = setModeRaw(4);
    uint8_t cfgStat = rd(R_CANSTAT);
    uint8_t cfgCnf1 = rd(R_CNF1), cfgCnf2 = rd(R_CNF2), cfgCnf3 = rd(R_CNF3);
    setModeRaw(keepMode);

    snprintf(b, sizeof(b), "  CNF1=0x%02X CNF2=0x%02X CNF3=0x%02X (校验%s) CANINTF=0x%02X\n",
             liveCnf1, liveCnf2, liveCnf3, cnfVerified ? "通过" : "失败", rd(R_CANINTF));
    out += b;
    snprintf(b, sizeof(b), "  CNF(切CONFIG读)=0x%02X/0x%02X/0x%02X %s (进入CONFIG=%d CANSTAT=0x%02X)\n",
             cfgCnf1, cfgCnf2, cfgCnf3,
             (cfgCnf1 == cnf1 && cfgCnf2 == cnf2 && cfgCnf3 == cnf3) ? "与期望一致" : "与期望不一致!",
             (int)entered, cfgStat);
    out += b;
    snprintf(b, sizeof(b), "  期望值=0x%02X/0x%02X/0x%02X  当前模式=%s\n",
             cnf1, cnf2, cnf3, modeName(mode));
    out += b;
    for (uint8_t i = 0; i < 3; i++) {
      snprintf(b, sizeof(b), "  TXB%uCTRL=0x%02X SIDH=0x%02X DLC=0x%02X\n", i,
               rd((uint8_t)(R_TXB0CTRL + i * 0x10)), rd((uint8_t)(0x31 + i * 0x10)),
               rd((uint8_t)(0x35 + i * 0x10)));
      out += b;
    }
    snprintf(b, sizeof(b), "  RXB0CTRL=0x%02X RXB1CTRL=0x%02X\n", rd(R_RXB0CTRL), rd(R_RXB1CTRL));
    out += b;
  }

  void service() override {
    if (!present) return;
    if (garbage) {           // 隔离后不再轮询寄存器，避免 SPI 争用
      st.tec = 0; st.rec = 0; st.eflg = 0;
      return;
    }
    // 回收卡死的发送缓冲：空台架/无人 ACK 时 MCP2515 会无限重传，
    // TXB0..2 的 ABTF(bit6) 置位后缓冲永不复用 -> 之后所有发送都失败。
    // 分析仪必须照常工作，所以读到 ABTF 就清掉并计入 txFail。
    if (enabled) {
      for (uint8_t i = 0; i < 3; i++) {
        uint8_t ctrl = rd(R_TXB0CTRL + i * 0x10);
        // 有错误标志就清掉（写 0 清 ABTF/MLOA/TXERR，同时保证 TXREQ=0 释放缓冲）
        if (ctrl & 0x70) {
          wr(R_TXB0CTRL + i * 0x10, 0x03);
          if (ctrl & 0x10) st.txFail++;
        }
      }
    }
    uint8_t eflg = rd(R_EFLG);
    uint8_t tec = rd(R_TEC), rec = rd(R_REC);
    st.eflg = eflg; st.tec = tec; st.rec = rec;
    if (eflg & 0x20) {                       // TXBO
      st.busOff++;
      st.lastErrMs = millis();
      setModeRaw(4);
      wr(R_EFLG, 0x00);
      wr(R_CANINTF, 0x00);
      wr(R_CANINTE, 0x00);
      setModeRaw(mode == BUSMODE_LISTEN ? 3 : 0);
    }
    if (eflg & 0xC0) st.rxOverrun++;         // RX1OVR / RX0OVR
    if (eflg & 0x40) bits(R_EFLG, 0x40, 0);
    if (eflg & 0x80) bits(R_EFLG, 0x80, 0);
    if ((eflg & 0x10) || (eflg & 0x08)) st.errWarn++;
  }
};

// ---------------- 注册 ----------------
static McpBus sBusA(PIN_CS_A, PIN_INT_A, 0);
static McpBus sBusB(PIN_CS_B, PIN_INT_B, 1);

void busRegisterMcp() {
  gBus[0] = &sBusA;
  gBus[1] = &sBusB;
}

bool busProbeSecondChip() { return sBusB.presentProbe(); }