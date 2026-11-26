// ============================================================
//  led.h —— 板载状态灯
//
//  本板 GPIO8 是普通单色蓝色 LED（低电平点亮）。
//  用闪烁「节奏」表达状态，因为单色灯没有颜色可用。
//
//  节奏约定（数闪几下 / 看快慢就能判断，不用开电脑）：
//    ▁▁▁▁▁▁  常亮      = 正常，有总线流量
//    ▁▁▁▁▁▁  熄灭      = 正常但总线全静默
//    ▁ ▁ ▁   慢闪 1Hz  = 正在跑报文模拟
//    ▁▁ ▁▁   双闪      = 有通道被隔离 / 硬件不在位
//    ▁▁▁▁▁▁  快闪 5Hz  = bus-off 故障
//    ▁▁▁▁▁▁  急速闪     = 刚收到 PC 命令（150ms）
//
//  也支持 WS2812 板子：cfg.h 里切到 LED_KIND_RGB 即可。
// ============================================================
#pragma once
#include <Arduino.h>
#include "cfg.h"
#include "led_inputs.h"

void ledInit();
void ledSetMode(uint8_t mode);   // 0=off 1=status 2=heartbeat
uint8_t ledMode();
void ledFlashConnect();
void ledSelfTest();              // 常亮 3 秒，人工确认极性/接线
void ledForce(bool on);          // 直接点亮/熄灭（跳过模式逻辑）
void ledTick(uint32_t nowMs, const LedInputs &in);