// ============================================================
//  cfg.h  ——  C3CAN Analyzer 编译期配置
//  硬件: ESP32-C3 + MCP2515 x2 (SPI) + 原生 TWAI
// ============================================================
#pragma once

#define FW_NAME "C3CAN-Analyzer"
#define FW_VER  "1.0.7"

// ---- 共享 SPI 总线 (MCP2515 x2) ----
#define PIN_SCK   6
#define PIN_MISO  2
#define PIN_MOSI  7

// ---- BUS A: MCP2515 #1 (特斯拉 CHASSIS / CH) ----
#define PIN_CS_A   10
#define PIN_INT_A  3

// ---- BUS B: MCP2515 #2（可选，装第二片才用）----
// INT 脚禁用（0xFF）：MCP2515 纯轮询不需要中断；且 GPIO4 现在是 TWAI 的 RX，
// 不能再被 INT 的 pinMode(INPUT_PULLUP) 反复改写。
#define PIN_CS_B   5
#define PIN_INT_B  0xFF

// ============================================================
//  TOPOLOGY —— 板载 MCP2515 片数
//    2 = 双 MCP（BUS A + BUS B 各一片，TWAI 常开 -> 三路 3CAN）
//    1 = 单 MCP（BUS A 一片；BUS B 自动停用，只剩 A + C 两路）
//  运行期可用 !BUS,B,on|off 覆盖；也会写入 NVS 下次沿用。
//  2026-11 起台架为 3CAN：自带 MCP 一片 + 新购 MCP 模块一片
//                        + 新购原生 TWAI 收发器模块 -> A / B / C 全开
// ============================================================
#define MCP_COUNT 2

// 只有一片 MCP 时，BUS B 默认关掉（仍可用 !BUS,B,on 强行打开）
#if MCP_COUNT == 1
  #define BUS_B_DEFAULT_ENABLED 0
#else
  #define BUS_B_DEFAULT_ENABLED 1
#endif

// ---- BUS C: 原生 TWAI 控制器 (特斯拉 PARTY) ----
// 实测定版：TX=GPIO0、RX=GPIO4（GPIO1 悬空未用）。
// 第一颗收发器 RXD 恒低（SN65HVD230 之前的杂牌，疑似开漏无上拉/故障态），
// 导致 TWAI 认为总线持续忙、帧永远发不出去（msgs_to_tx 卡住、TEC=0）。
// 换 SN65HVD230 后一切正常。运行期仍可用 !PINSET,tx,rx 现场改。
#define PIN_TWAI_TX 0
#define PIN_TWAI_RX 4

// ---- 板载状态灯 ----
// 本板 GPIO8 是一颗普通单色蓝色 LED（不是 WS2812）。
// 判断依据：v1.0.0 用 digitalWrite 驱动时是干净的 500ms 方波闪烁；
// 若是 WS2812，digitalWrite 只会喂乱码脉冲，不可能产生稳定 1Hz 闪。
//
// 驱动方式（写错会出问题）：
//   LED_KIND_MONO  -> digitalWrite 高低电平（本板）
//   LED_KIND_RGB   -> rgbLedWrite()（WS2812 板子，如 lolin_c3_mini）
#define PIN_LED 8
#define LED_KIND_MONO 1
//#define LED_KIND_RGB 1

// 极性：0 = 低电平点亮（大多数开发板，含本板）
//       1 = 高电平点亮
#define LED_ACTIVE_LOW 1

// LED 行为：
//   0 = 关闭（灯全灭，夜里不刺眼）
//   1 = 状态模式（用闪烁节奏区分状态，见 led.cpp）
//   2 = 心跳（1Hz 均匀闪，只表示"活着"）
#define LED_MODE 2

// MCP2515 晶振: 同批 CAN 工程统一 8MHz, 写错会跑成半速。
// 两片芯片各自独立配置 —— 新买的模块很可能是 16MHz（常见型号都有），
// 混用会把那一路跑成半速/双速，且 SPI 时序看着完全正常，极难发现。
// 运行期可用 !XTAL,<bus>,<hz> 现场改正（会立即重建 CNF），
// 状态里 buses[].xtal 会回报当前认定的晶振值。
#define MCP_FOSC_A 8000000UL     // BUS A：板载原片
#define MCP_FOSC_B 8000000UL     // BUS B：新购模块（16MHz 模块改成 16000000UL）
#define MCP_FOSC   MCP_FOSC_A    // 兼容旧代码/旧断言

#define DEF_BITRATE 500000UL

// 帧环形缓冲: 2048 帧 x 24B = 48KB
#define RING_FRAMES 2048

// 周期发送槽位、网关规则上限
#define MAX_CYCLIC 24
#define MAX_GATES  12

// MCP2515 发送默认用 One-Shot（不自动重传）。
// 分析仪是"注入/监听"角色，不是控制节点：无人 ACK 时无限重传会把 TXB0..2 占死，
// 表现为 txFail 暴涨、后续发送全部堵住。One-Shot 失败一次即释放缓冲，行为可预测。
// 需要传统重传语义时用 !MODE,A,normal（这里是 0=关闭 oneshot）。
#define MCP_ONESHOT_DEFAULT 1

// 串口流控
#define SERIAL_BAUD 921600
#define SERIAL_TX_BUDGET 2048      // 每次 loop 最多发出的字节数（避免阻塞 USB CDC）
#define SERIAL_FRAME_MAX 60         // 单次 loop 最多发出的帧数

// Web
#define AP_SSID_DEF "C3Analyzer"
#define AP_PASS_DEF "12345678"
#define AP_IP      192,168,4,1

// 看门狗: 主循环卡死则重启
#define LOOP_WDT_MS 15000

// 调试: 串口打印启动信息
#define BOOT_LOG 1
// RGB 灯亮度 0..255（仅 LED_KIND_RGB 生效）
#define LED_BRIGHT 24