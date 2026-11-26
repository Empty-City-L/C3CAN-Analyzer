// ============================================================
//  C3CANAnalyzer.ino —— ESP32-C3 三路 CAN 分析仪
//
//  BUS A: MCP2515 #1  (特斯拉 BODY / 台架对接 T2CAN CAN A)
//  BUS B: MCP2515 #2  (特斯拉 CHASSIS / 备用或真车监听)
//  BUS C: 原生 TWAI   (特斯拉 PARTY  / 台架对接 T2CAN CAN B)
//
//  接线（见 cfg.h）:
//    SPI: SCK=6 MISO=2 MOSI=7   CS_A=10 INT_A=3   CS_B=5 INT_B=4
//    TWAI: TX=0 RX=1（需外接收发器，如 TJA1050）
//    LED: 8
//
//  串口 921600 输出 @CAN 帧流，接受 ! 命令；同时开 SoftAP + HTTP。
// ============================================================
#include <Arduino.h>
#include <WiFi.h>
#include <esp_task_wdt.h>
#include "cfg.h"
#include "app.h"
#include "frame.h"
#include "led.h"
#include "led_inputs.h"

extern void webBegin();
extern void webLoop();
extern bool webReady();

static String gLine;
static uint32_t gStatMs = 0;
static bool gAutoStat = false;
static bool gGotCmd = false;

// 串口命令分发
static void handleSerialLine(const String &line) {
  if (line.length() == 0) return;
  if (line[0] != '!') return;
  gGotCmd = true;
  ledFlashConnect();
  CmdResult r = cmdExec(line);
  // 提取命令名用于应答
  int comma = line.indexOf(',');
  String name = comma > 0 ? line.substring(0, comma) : line;
  name.toUpperCase();
  if (r.ok) outAck(name.c_str(), r.json);
  else outErr(name.c_str(), r.json);
}

static void setupSerial() {
  Serial.begin(SERIAL_BAUD);
  // 不能用 0（非阻塞=缓冲满时静默丢字节，命令应答会被截断）
  Serial.setTxTimeoutMs(30);
  delay(120);
  gLine.reserve(256);
}

void setup() {
  setupSerial();

#if BOOT_LOG
  Serial.println();
  Serial.println(F("=========================================="));
  Serial.print(F("  "));
  Serial.print(F(FW_NAME));
  Serial.print(' ');
  Serial.println(F(FW_VER));
  Serial.println(F("  ESP32-C3 3xCAN Analyzer"));
  Serial.println(F("=========================================="));
#endif

  // 硬件初始化（busInitAll 内起 SPI，再注册三路驱动）
  appInit();

  // SPI 总线（MCP2515 x2 共享）
  // 注意: appInit 内部会调 begin()，这里必须先起 SPI
  // -> 已在 appInit 之前由 busInit 完成

#if BOOT_LOG
  for (int i = 0; i < 3; i++) {
    CanBus *b = gBus[i];
    Serial.printf("BUS %s : %s present=%d ok=%d br=%lu\n",
                  busName((uint8_t)i),
                  b ? b->driverName() : "none",
                  b ? (int)b->present : 0,
                  b ? (int)b->ok : 0,
                  b ? (unsigned long)b->bitrate : 0UL);
  }
  Serial.printf("Free heap: %lu\n", (unsigned long)ESP.getFreeHeap());
#endif

  // 板载 GPIO8 是 WS2812 RGB 灯，必须用 rgbLedWrite 驱动
  ledInit();

  // 看门狗
  esp_task_wdt_config_t wdt = {};
  wdt.timeout_ms = LOOP_WDT_MS;
  wdt.idle_core_mask = 0;
  wdt.trigger_panic = true;
  esp_task_wdt_reconfigure(&wdt);
  esp_task_wdt_add(NULL);

  webBegin();

#if BOOT_LOG
  Serial.print(F("AP: "));
  Serial.print(F(AP_SSID_DEF));
  Serial.print(F("  http://"));
  Serial.println(WiFi.softAPIP());
  Serial.println(F("Ready."));
#endif
}

void loop() {
  esp_task_wdt_reset();

  // ---- 串口输入 ----
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      String ln = gLine;
      gLine = "";
      handleSerialLine(ln);
    } else if (gLine.length() < 250) {
      gLine += c;
    } else {
      gLine = "";    // 超长丢弃
    }
  }

  // ---- 主循环 ----
  appLoop();

  // ---- HTTP ----
  webLoop();

  // ---- 周期状态（可选）----
  uint32_t now = millis();
  if (gAutoStat && (now - gStatMs >= 1000)) {
    gStatMs = now;
    outStat();
  }

  // ---- 状态灯 ----
  {
    LedInputs li;
    uint32_t fps = 0;
    bool garb = false, nohw = false, boff = false;
    for (int i = 0; i < 3; i++) {
      CanBus *b = gBus[i];
      if (!b) continue;
      fps += b->rxRate + b->txRate;
      if (b->garbage) garb = true;
      if (b->enabled && !b->ok) nohw = true;
      if (b->st.busOff) boff = true;
    }
    li.framesPerSec = fps;
    li.simRunning = gSim.running;
    li.anyGarbage = garb;
    li.noHardware = nohw;
    li.busOff = boff;
    li.gotCommand = gGotCmd;
    gGotCmd = false;
    ledTick(now, li);
  }
}