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
| TWAI RX | 4 | 接收发器 RXD（与 `cfg.h` 一致；GPIO1 未使用） |
| LED | 8 | 板载单色蓝灯，低电平点亮（不是 WS2812） |

**3CAN 接法**：GPIO10 = BUS A 的 CS，GPIO5 = BUS B 的 CS，两片共享 SCK/MISO/MOSI。
新购 MCP2515 模块的 CS 直接接 GPIO5，不要接错到 GPIO10（同一条 SPI 上两个 CS 不能并）。
TWAI 的 GPIO0/GPIO1 接新购收发器模块的 TXD/RXD。

> C3 的 strapping 脚：GPIO2/8/9。GPIO8 接 LED 无影响，GPIO9 是 BOOT。
> 上电时 GPIO2 应保持高（内部默认高），本工程把 MISO 放在 GPIO2 是安全的（SPI 从机 MISO 高阻）。

## 2. MCP2515 模块（3CAN 是两片，各自独立配置）

| 片 | 位置 | CS | 晶振宏 | 默认值 |
|---|---|---|---|---|
| #1 | 板载原片 | GPIO10 | `MCP_FOSC_A` | 8000000 |
| #2 | **新购模块** | GPIO5 | `MCP_FOSC_B` | 8000000（**16MHz 模块务必改成 16000000**） |

- **晶振必须与宏一致**。市售 MCP2515 模块 8MHz 与 16MHz 两种都有，且外观一样；
  配错的表现是「SPI 全通、回环通、就是收不到帧」，而且 `!REG` 的 CNF 读回值看着也正常 ——
  实际总线速率被跑成半速或双速。**新装模块第一件事就是 `!LOOP,B` + `!XTAL,B,<hz>` 复验。**
  不想重编译时，运行期直接 `!XTAL,B,16000000`（会立刻重建 CNF 并校验）。
- **无 RST 引脚**的模块：复位只能靠 SPI `0xC0` 指令，驱动已在 `begin()` 里做。
- **5V 供电**：模块 VCC=5V，但 SPI 侧只有 3.3V。VIH 门限 3.5V，3.3V 输出处于临界，
  实测多数模块能工作，但不保证。稳妥做法：MISO 串 1kΩ，或加 TXS0108 电平转换。
- **INT 引脚不要接**：5V 推挽输出直连 3.3V GPIO 会回灌。本固件用轮询，不需要中断。
  新购模块若已把 INT 焊到排针上，**空着别接**（GPIO4 预留给它但不用）。
- **两片共用 SPI（8MHz）**：SCK/MISO/MOSI 三线并联，只有 CS 分开。
  两个 CS 同时拉低会导致两片互相对打，表现为读回值随机 —— 接线时务必确认没短在一起。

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

新购收发器模块（常见为 TJA1050 / SN65HVD230 小板）接到 C3 时：

| 模块脚 | 接 C3 | 说明 |
|---|---|---|
| TXD | GPIO0 | TWAI TX |
| RXD | GPIO1 | TWAI RX |
| VCC | 5V 或 3.3V | 按模块型号；TJA1050 必须 5V |
| GND | GND | **必须与 C3 共地** |
| CANH / CANL | 总线 | 终端电阻 120Ω 视位置而定 |

**TX/RX 接反是最常见的错**：TWAI 控制器会正常初始化、`!LOOP,C` 也回环通，
但一上总线就永远无 ACK、TEC 一路涨到 128+。`!LOOP` 通而 `!PROBE` 全无反应时先对调这两根。

## 4. 总线拓扑

- 每个 CAN 段两端各一个 **120Ω** 终端电阻，整段合计 **60Ω**。
- 星形/长支线会引起反射，支线长度 < 0.3m。
- 分析仪接在总线中段时，**不要**再并 120Ω（会变成 40Ω，负载过重）。

## 5. 3CAN 现场接线（三条独立双绞线）

```
BUS A  CAN_H/CAN_L ─── 第 1 条双绞线（CHASSIS / 对端 CAN A）
BUS B  CAN_H/CAN_L ─── 第 2 条双绞线（BODY/VEH / 对端 CAN B 或真车）
BUS C  CAN_H/CAN_L ─── 第 3 条双绞线（PARTY / 对端 CAN C）
GND ────────────────── 三路共地（单点接地，避免地环流）
```

**三路不能并到同一条线**。并线后表面上「三路都能收帧」，实际上三路收发器在互相打架，
且 ACK 会被自己人应答 —— 这种假通过最坑。`!BENCH` 的隔离阶段专门测这个：
每路发专属 ID（A=0x6A1 / B=0x6A2 / C=0x6A3），只要在别路上收到就报串线。

## 6. 与 T2CAN 对接

| 分析仪 | T2CAN | 线 |
|---|---|---|
| BUS A CAN_H | CAN A CAN_H | 双绞 |
| BUS A CAN_L | CAN A CAN_L | 双绞 |
| BUS C CAN_H | CAN B CAN_H | 双绞 |
| BUS C CAN_L | CAN B CAN_L | 双绞 |
| GND | GND | **必须共地** |

T2CAN 侧 CAN A 是 MCP2515、CAN B 是 TWAI，与分析仪的 A/C 一一对应。
BUS B（第二片 MCP2515）留给真车 CHASSIS 监听或第二台被测设备。

## 7. 常见故障速查

| 现象 | 原因 | 处理 |
|---|---|---|
| `MCP2515 present=0` | SPI 没通 / 模块没供电 | 查 CS 片选、SCK/MOSI、模块 5V |
| 静听 0 帧，TEC 飙到 128+ | 线上无其它节点，或波特率不匹配 | 跑 `!AUTOBAUD,A` |
| 静听 0 帧，REC 有值 | 波特率不匹配 | 同上 |
| 收到帧但全是错误帧 | 终端电阻缺失/过多 | 量总线电阻应为 60Ω |
| TWAI 一直 BUS_OFF | 收发器没供电 / CAN_H/L 接反 | 量收发器 VCC，对调 H/L |
| 台架自检抓不到 0x39B | T2CAN 的 NAG 没开 / 路由错 | 见 `docs/BENCH-TEST.md` |
| `!BUSINFO` 里 B 路 `present=0` | 第二片 CS 接错 / 未供电 / SPI 没并联 | 查 GPIO5→CS，五根线是否都通 |
| `!LOOP,B` 不通但 A 通 | 第二片晶振认定值错 / 模块坏 | `!XTAL,B,16000000` 后再测；仍不通换片 |
| `!LOOP,C` 不通 | TWAI 引脚配置 / 内核没起来 | 与收发器无关，先看 GPIO0/1 有无被占用 |
| `!LOOP,C` 通但 `!PROBE,C` 无帧且 TEC 飙 | 收发器 TX/RX 接反或未供电 | 对调 GPIO0/1，量 VCC |
| `!BENCH` 报 crosstalk | 两路接到同一条总线，或收发器 CANH/CANL 并接 | 分开走三条线 |
| 某一路 RX 一直 0 但回环通 | 该路收发器没接 / 终端电阻缺失 | 量 CAN_H-CAN_L 应为 60Ω |
