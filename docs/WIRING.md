# 接线与电气注意事项

## 1. ESP32-C3 引脚分配

| 功能 | GPIO | 备注 |
|---|---|---|
| SPI SCK | 6 | 两片 MCP2515 共用 |
| SPI MISO | 2 | 建议串 1kΩ（5V 模块回灌保护） |
| SPI MOSI | 7 | |
| MCP #1 CS | 10 | BUS A |
| MCP #1 INT | 3 | 可选，本固件纯轮询不依赖 |
| MCP #2 CS | 5 | BUS B |
| MCP #2 INT | 4 | 可选 |
| TWAI TX | 0 | 接收发器 TXD |
| TWAI RX | 1 | 接收发器 RXD |
| LED | 8 | 板载，低有效 |

> C3 的 strapping 脚：GPIO2/8/9。GPIO8 接 LED 无影响，GPIO9 是 BOOT。
> 上电时 GPIO2 应保持高（内部默认高），本工程把 MISO 放在 GPIO2 是安全的（SPI 从机 MISO 高阻）。

## 2. MCP2515 模块

- **晶振 8MHz**，固件 `MCP_FOSC 8000000`。市面上有 16MHz 版本，接错会全速错半。
- **无 RST 引脚**的模块：复位只能靠 SPI `0xC0` 指令，驱动已在 `begin()` 里做。
- **5V 供电**：模块 VCC=5V，但 SPI 侧只有 3.3V。VIH 门限 3.5V，3.3V 输出处于临界，
  实测多数模块能工作，但不保证。稳妥做法：MISO 串 1kΩ，或加 TXS0108 电平转换。
- **INT 引脚不要接**：5V 推挽输出直连 3.3V GPIO 会回灌。本固件用轮询，不需要中断。

## 3. TWAI 收发器

C3 的 TWAI 只是控制器，**必须外接收发器**才能上总线：

```
C3 GPIO0 (TX) ──► TJA1050 TXD
C3 GPIO1 (RX) ◄── TJA1050 RXD
                  TJA1050 CANH ── 总线 CAN_H
                  TJA1050 CANL ── 总线 CAN_L
                  TJA1050 VCC  ── 5V（TJA1050 是 5V 器件）
                  TJA1050 GND  ── 共地
```

3.3V 供电的替代：TJA1051T/3、SN65HVD230（3.3V 版）。**注意 SN65HVD230 与 TJA1050 引脚兼容但电平不同**。

## 4. 总线拓扑

- 每个 CAN 段两端各一个 **120Ω** 终端电阻，整段合计 **60Ω**。
- 星形/长支线会引起反射，支线长度 < 0.3m。
- 分析仪接在总线中段时，**不要**再并 120Ω（会变成 40Ω，负载过重）。

## 5. 与 T2CAN 对接

| 分析仪 | T2CAN | 线 |
|---|---|---|
| BUS A CAN_H | CAN A CAN_H | 双绞 |
| BUS A CAN_L | CAN A CAN_L | 双绞 |
| BUS C CAN_H | CAN B CAN_H | 双绞 |
| BUS C CAN_L | CAN B CAN_L | 双绞 |
| GND | GND | **必须共地** |

T2CAN 侧 CAN A 是 MCP2515、CAN B 是 TWAI，与分析仪的 A/C 一一对应。
BUS B（第二片 MCP2515）留给真车 CHASSIS 监听或第二台被测设备。

## 6. 常见故障速查

| 现象 | 原因 | 处理 |
|---|---|---|
| `MCP2515 present=0` | SPI 没通 / 模块没供电 | 查 CS 片选、SCK/MOSI、模块 5V |
| 静听 0 帧，TEC 飙到 128+ | 线上无其它节点，或波特率不匹配 | 跑 `!AUTOBAUD,A` |
| 静听 0 帧，REC 有值 | 波特率不匹配 | 同上 |
| 收到帧但全是错误帧 | 终端电阻缺失/过多 | 量总线电阻应为 60Ω |
| TWAI 一直 BUS_OFF | 收发器没供电 / CAN_H/L 接反 | 量收发器 VCC，对调 H/L |
| 台架自检抓不到 0x39B | T2CAN 的 NAG 没开 / 路由错 | 见 `docs/BENCH-TEST.md` |
