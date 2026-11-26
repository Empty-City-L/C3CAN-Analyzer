#include "led.h"
#include "bus.h"
#include "app.h"
#include <esp_task_wdt.h>

static uint8_t sMode = LED_MODE;
static uint32_t sConnectUntil = 0;

// ---------------- 底层：单色 LED ----------------
#if defined(LED_KIND_RGB)
static void pwm(uint8_t duty255) {
#if PIN_LED >= 0
  rgbLedWrite(PIN_LED, duty255, duty255, duty255);
#else
  (void)duty255;
#endif
}
#else
static inline void pwm(uint8_t duty255) {
#if PIN_LED >= 0
  bool on = duty255 >= 128;
#if LED_ACTIVE_LOW
  digitalWrite(PIN_LED, on ? LOW : HIGH);
#else
  digitalWrite(PIN_LED, on ? HIGH : LOW);
#endif
#else
  (void)duty255;
#endif
}
#endif

void ledInit() {
#if PIN_LED >= 0
#if !defined(LED_KIND_RGB)
  pinMode(PIN_LED, OUTPUT);
#endif
  pwm(0);       // 上电先灭
#endif
}

void ledSetMode(uint8_t mode) {
  sMode = mode;
  if (mode == 0) pwm(0);
}

uint8_t ledMode() { return sMode; }

void ledFlashConnect() { sConnectUntil = millis() + 150; }

// 强制点亮/熄灭，不管当前模式。用于 !LED,test 与自检。
void ledForce(bool on) {
#if PIN_LED >= 0
  pwm(on ? 255 : 0);
#else
  (void)on;
#endif
}

// 常亮 3 秒：如果灯不亮，说明极性和 LED_ACTIVE_LOW 相反
void ledSelfTest() {
#if PIN_LED >= 0
  uint32_t t0 = millis();
  while (millis() - t0 < 3000) {
    pwm(255);
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
    esp_task_wdt_reset();
#endif
    delay(20);
  }
  pwm(0);
#endif
}

void ledTick(uint32_t nowMs, const LedInputs &in) {
  if (sMode == 0) { pwm(0); return; }

  // 收到命令：短促亮一下（任何模式下都给反馈）
  if (nowMs < sConnectUntil) { pwm(255); return; }

  if (sMode == 2) {                    // 心跳：1Hz 均匀
    pwm(((nowMs / 500) & 1) ? 255 : 0);
    return;
  }

  // ---- 状态模式 ----
  if (in.busOff) {                     // 快闪 5Hz
    pwm(((nowMs / 100) & 1) ? 255 : 0);
    return;
  }
  if (in.anyGarbage || in.noHardware) { // 双闪：亮 120 灭 120 亮 120 灭 640
    uint32_t t = nowMs % 1000;
    pwm((t < 120 || (t >= 240 && t < 360)) ? 255 : 0);
    return;
  }
  if (in.simRunning) {                 // 慢闪 1Hz
    pwm(((nowMs / 500) & 1) ? 255 : 0);
    return;
  }
  if (in.framesPerSec > 0) {           // 有流量：常亮
    pwm(255);
    return;
  }
  pwm(0);                              // 全静默：灭
}