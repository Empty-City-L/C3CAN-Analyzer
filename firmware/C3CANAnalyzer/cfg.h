// ============================================================
//  cfg.h  ——  C3CAN Analyzer 编译期配置
//  硬件: ESP32-C3 + MCP2515 x2 (SPI) + 原生 TWAI
// ============================================================
#pragma once

#define FW_NAME "C3CAN-Analyzer"
#define FW_VER  "1.0.1"

// ---- 共享 SPI 总线 (MCP2515 x2) ----
#define PIN_SCK   6
#define PIN_MISO  2
#define PIN_MOSI  7

// ---- BUS A: MCP2515 #1 (特斯拉 CHASSIS / CH) ----
#define PIN_CS_A   10
#define PIN_INT_A  3

// ---- BUS B: MCP2515 #2（可选，装第二片才用）----
#define PIN_CS_B   5
#define PIN_INT_B  4

// ============================================================
//  TOPOLOGY —— 板载 MCP2515 片数
//    2 = 双 MCP（BUS A + BUS B 各一片，TWAI 常开 -> 三路）
//    1 = 单 MCP（BUS A 一片；BUS B 自动停用，只剩 A + C 两路）
//  运行期可用 !BUS,B,on|off 覆盖；也会写入 NVS 下次沿用。
// ============================================================
#define MCP_COUNT 1

// 只有一片 MCP 时，BUS B 默认关掉（仍可用 !BUS,B,on 强行打开）
#if MCP_COUNT == 1
  #define BUS_B_DEFAULT_ENABLED 0
#else
  #define BUS_B_DEFAULT_ENABLED 1
#endif

// ---- BUS C: 原生 TWAI 控制器 (特斯拉 PARTY) ----
#define PIN_TWAI_TX 0
#define PIN_TWAI_RX 1

// ---- 板载 RGB 状态灯 ----
// 注意：ESP32-C3 DevKitM-1 的 GPIO8 上是 WS2812 可寻址 RGB 灯，
// 不是普通单色 LED。必须用 rgbLedWrite() 驱动，digitalWrite 只会发出
// 无效的脉冲串，结果是随机颜色（通常看起来是乱闪的蓝色）。
#define PIN_LED 8

// LED 行为：
//   0 = 关闭（灯全灭，夜里不刺眼）
//   1 = 状态灯（颜色表示健康度，见 led.cpp）
//   2 = 心跳灯（固定颜色慢闪，只表示"活着"）
#define LED_MODE 1

// MCP2515 晶振: 同批 CAN 工程统一 8MHz, 写错会跑成半速
#define MCP_FOSC 8000000UL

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
// LED 亮度 0..255（WS2812 很亮，默认压低）
#define LED_BRIGHT 24