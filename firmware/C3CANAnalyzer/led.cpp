#include "led.h"
#include "bus.h"
#include "app.h"

static uint8_t sMode = LED_MODE;
static uint32_t sConnectUntil = 0;

void ledInit() {
#if PIN_LED >= 0
  // 上电先灭灯，避免残留自检颜色
  rgbLedWrite(PIN_LED, 0, 0, 0);
#endif
}

void ledSetMode(uint8_t mode) {
  sMode = mode;
#if PIN_LED >= 0
  if (mode == 0) rgbLedWrite(PIN_LED, 0, 0, 0);
#endif
}

uint8_t ledMode() { return sMode; }

void ledFlashConnect() { sConnectUntil = millis() + 140; }

static void show(uint8_t r, uint8_t g, uint8_t b) {
#if PIN_LED >= 0
  // WS2812 很亮，统一按 LED_BRIGHT 压低
  rgbLedWrite(PIN_LED,
              (uint8_t)((uint16_t)r * LED_BRIGHT / 255),
              (uint8_t)((uint16_t)g * LED_BRIGHT / 255),
              (uint8_t)((uint16_t)b * LED_BRIGHT / 255));
#else
  (void)r; (void)g; (void)b;
#endif
}

void ledTick(uint32_t nowMs, const LedInputs &in) {
  if (sMode == 0) { show(0, 0, 0); return; }

  if (sMode == 2) {                       // 心跳：绿 1Hz
    if ((nowMs / 500) & 1) show(0, 255, 0); else show(0, 0, 0);
    return;
  }

  if (nowMs < sConnectUntil) { show(200, 200, 200); return; }

  if (in.busOff) {                        // 红快闪 5Hz
    if ((nowMs / 100) & 1) show(255, 0, 0); else show(0, 0, 0);
    return;
  }
  if (in.anyGarbage || in.noHardware) {   // 黄慢闪 1Hz
    if ((nowMs / 500) & 1) show(255, 170, 0); else show(0, 0, 0);
    return;
  }
  if (in.simRunning) {                    // 紫慢闪 0.5Hz
    if ((nowMs / 1000) & 1) show(190, 0, 255); else show(0, 0, 0);
    return;
  }
  if (in.framesPerSec > 0) {              // 绿呼吸 2s
    uint32_t t = nowMs % 2000;
    uint32_t k = (t < 1000) ? t : (2000 - t);
    uint8_t v = (uint8_t)(70 + k * 185 / 1000);
    show(0, v, (uint8_t)(v / 8));
    return;
  }
  show(0, 255, 255);                      // 青常亮：全静默
}
