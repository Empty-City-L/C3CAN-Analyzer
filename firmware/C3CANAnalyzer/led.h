// ============================================================
//  led.h —— 板载 WS2812 状态灯
//
//  ESP32-C3 DevKitM-1 的 GPIO8 是 WS2812 可寻址 RGB 灯。
//  必须用 rgbLedWrite()（RMT 精确时序），不能 digitalWrite。
//  用 digitalWrite 只会喂一段无效脉冲，WS2812 会保留上次
//  自检的残留颜色 —— 看起来就是"一直闪的蓝灯"。
//
//  颜色约定（不开电脑就能看出状态）：
//    绿 呼吸   = 正常，有总线流量
//    青 常亮   = 正常但总线全静默（没接对端）
//    紫 慢闪   = 正在跑报文模拟
//    黄 慢闪   = 有通道被隔离 / 硬件不在位
//    红 快闪   = 至少一路 bus-off
//    白 闪一下 = 刚收到 PC 命令
//    灭        = !LED,off 关掉了
// ============================================================
#pragma once
#include <Arduino.h>
#include "cfg.h"
#include "led_inputs.h"

void ledInit();
void ledSetMode(uint8_t mode);   // 0=off 1=status 2=heartbeat
uint8_t ledMode();
void ledFlashConnect();          // 收到命令时白闪一下
void ledTick(uint32_t nowMs, const LedInputs &in);
