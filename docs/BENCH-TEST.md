# T2CAN / P4CAN 台架测试步骤

## 0. 前置

- 分析仪已烧录 `C3CANAnalyzer`，串口 921600 能收到 `@CAN` 帧。
- T2CAN 已 `erase-flash` 后烧录，网页能打开，NVS 干净。
- 两边共地，终端电阻合计 60Ω。

## 1. 物理层确认（先做这个，别急着测功能）

```
!PROBE,A
!PROBE,C
```

判读：

| 输出 | 含义 | 下一步 |
|---|---|---|
| 收到 N 帧 | 总线上有别的节点，波特率对 | 继续 |
| 收到 0 帧，最大REC>0 | 有电平但全是错误帧 | 波特率不对，跑 `!AUTOBAUD` |
| 收到 0 帧，TEC≥128 | 无人 ACK | T2CAN 没上电 / 没接 / 收发器坏 |
| 收到 0 帧，TEC=0 | 有节点 ACK | 正常 |

## 2. 打开模拟，让 T2CAN 进入「有车」状态

```
!SIMV,ap=5,hands=0,torque=2050,speed=60,gear=4
!SIM,t2can
```

此时 BUS A 上应以 50Hz 发出 `0x399`（AP 门）与 `0x39B`（TSL9 源），BUS C 上发 `0x370`/`0x257`。

T2CAN 网页上应看到：

- `dasValid = true`
- `dasState = 5`（NOA）
- `apActive = true`

> 若 `dasValid` 一直 false：检查 T2CAN 的车型配置（Model 3 Legacy）、总线角色（BODY+CHASSIS）、
> 以及 0x399 的校验是否被接受（分析仪的 `!SIMV` 会自动重算 chk）。

## 3. 打开 T2CAN 的 TSL9 注入

T2CAN 网页：

| 项 | 值 |
|---|---|
| NAG | enabled |
| Method | `TSL9_0x399` |
| Sequence | `EXTENDED_2_3_4_TO_1` |
| Window | `AP_SESSION` |
| Legacy route | `BODY_0x39B` |

## 4. 台架自检（一键）

```
!BENCH,30,t2can
```

输出解读：

```
--- 各总线收帧增量 ---
  BUS A : +1500 帧
  BUS B : +0 帧
  BUS C : +300 帧

--- 对端回注帧计数（本机未发送的） ---
  0x39B=750  0x293=0  0x334=0  0x249=0  0x3FD=0  其它=0

--- 判定 ---
  [PASS] 抓到 0x39B -> T2CAN 的 TSL9 注入链路在工作
```

| 现象 | 含义 |
|---|---|
| `0x39B > 0` | TSL9 注入链路通（核心判据） |
| `0x293 > 0` | 变道使能注入通 |
| `0x334 > 0` | 动力/踏板注入通 |
| `0x249 > 0` | 拨杆注入通 |
| 全部 0 | 注入未生效，按下面排查 |

## 5. 排障清单（注入全 0 时按顺序）

1. **T2CAN 网页 NAG 是否 enabled** — 最常见的坑，默认关。
2. **method 是否 TSL9** — 选 TORQUE 时不会产生 0x39B。
3. **window 是否 AP_SESSION** — FIRST_12_SECONDS 只有在 AP 刚激活的 12 秒内注入，之后停。
4. **T2CAN 的 CAN A 是否接在分析仪 BUS A** — 接反到 BUS C 就不会有 0x39B。
5. **T2CAN 是否 bus-off 卡死** — 看网页 canARx 是否还在涨；不涨就断电重启。
6. **分析仪的 BUS A 是否真的发出去** — `!STAT` 里 `buses[A].tx` 应持续增长。
7. **终端电阻** — 量 CAN_H–CAN_L 应为 60Ω。缺电阻时高波特率下误码率极高。
8. **共地** — 两块板不共地时 ACK 位会随机失配。

## 6. 第二条总线（BUS C / PARTY）

扭矩 nag 路径走 0x370。验证方法：

```
!SIMV,torque=2050,holt=1
!SIM,t2can
```

在 T2CAN 网页把 NAG method 切成 `TORQUE`，观察其 `nagTimer` 是否被重置
（说明它检测到了 handsOnLevel 变化）。

## 7. 记录模板

```
日期:
固件: C3CAN-Analyzer 1.0.0 / T2CAN vX.Y.Z
接线: A↔A, C↔B, 共地, 终端 60Ω
!PROBE,A: <粘贴>
!PROBE,C: <粘贴>
!BENCH,30,t2can:
  BUS A +____ 帧
  BUS C +____ 帧
  0x39B=____ 0x293=____ 0x334=____ 0x249=____ 0x3FD=____
结论:
```

---

## 8. 实测记录（2026-11-26，单 MCP2515 配置）

### 8.1 硬件

| 项 | 值 |
|---|---|
| MCU | ESP32-C3 QFN32 rev v0.4，4MB Flash，USB-Serial/JTAG |
| MAC | `1c:db:d4:3a:71:74` |
| 串口 | COM17 @ 921600 |
| BUS A | MCP2515（8MHz 晶振）+ TJA1015，CS=10 |
| BUS B | **未安装**（`MCP_COUNT 1`，自动隔离） |
| BUS C | TWAI（TX=0/RX=1），**未接收发器** |
| 对端 | **未接任何节点**（空台架） |

### 8.2 编译

```
Sketch uses 1130057 bytes (57%) of program storage space.
Global variables use 113936 bytes (34%) of dynamic memory, leaving 213744 bytes.
0 error / 0 warning (-Wall)
```

### 8.3 串口冒烟（`tests/serial_smoke.py --port COM17 --full`）

```
23/23 通过
```

覆盖：串口连通、自发帧可回读、`!PING` / `!STAT` / `!TX` / `!SIMV` / `!SIM` / `!PROBE` / `!BENCH` / `!CLEAR`、
未知命令返回 `@ERR`、0x399 校验与 AP 状态正确、三总线命名 A/B/C、单 MCP 拓扑下 B 自动离线。

### 8.4 关键验证项

| 验证 | 方法 | 结果 |
|---|---|---|
| MCP2515 内部回环 | `!MODE,A,loopback` + `!TX` | TX 帧与 RX 帧成对出现，收发链路通 |
| 时序寄存器生效 | `!REG` | CNF1/2/3 = 0x00/0x90/0x82（500k，16TQ，87.5%） |
| 物理层判读 | `!PROBE,A` | TEC 0→128，正确判定「帧已上线但无人 ACK」 |
| 周期发送 | `!CYCLIC,add` 20ms | 1.2s 收到 61 帧 ≈ 50Hz，符合设定 |
| 网关转发 | `!GW,A,C,*` | BUS C 收到 A 侧全部帧 |
| 总线热切换 | `!BUS,C,off/on` | 关闭后不再采集发送，重开自动重新初始化 |
| HTTP API | `/api/status` 等 20 个端点 | 全部返回预期结构 |
| Web UI | `/` | 29KB 页面正常加载，7 个标签页可用 |

### 8.5 台架自检结果（空台架，预期 FAIL）

```
!BENCH,5,t2can
  BUS A : +0 帧   BUS B : +0 帧   BUS C : +0 帧
  0x39B=0 0x293=0 0x334=0 0x249=0 0x3FD=0
  [FAIL] 没有任何对端注入帧
```

**这是正确行为**：台架对端（T2CAN）未接入，注入帧自然为 0。
接上 T2CAN 后按 §2–§5 执行，`0x39B` 应出现非零计数。

### 8.6 测试中发现并修复的缺陷

| # | 现象 | 根因 | 修复 |
|---|---|---|---|
| 1 | 串口帧流一直为 0 | 环形缓冲用索引游标，被覆盖后永远追不上 | 改用单调 seq 游标 |
| 2 | `!STAT` 等应答被截断 | `Serial.setTxTimeoutMs(0)` 缓冲满时静默丢字节 | 改为 30ms |
| 3 | 未装 MCP 的第二路刷出大量伪帧 | MISO 悬空读到 0xFF → ID=0x1FFFFFFF | 帧有效性校验 + 噪声计数 + 自动隔离 |
| 4 | 空台架下 txFail 暴涨、后续发送全堵 | 无人 ACK 时 MCP2515 无限重传占死 TXB0..2 | 默认 one-shot + ABTF/TXERR 回收 |
| 5 | **总线上一帧都不通，但寄存器看似正常** | `BFP(0x05)` 位修改指令在本批芯片上失效，CANCTRL 被写坏，芯片从未进入 CONFIG，CNF 写入被硬件丢弃 | 位修改全部改读-改-写；每次切模式前重写 CNF 并校验 |
| 6 | 探测永远报「链路正常」 | one-shot 下 TEC 不累加，无法判 ACK | 探测时临时关 one-shot，直接读 TEC 寄存器 |
| 7 | 长探测/扫描触发看门狗重启 | 长循环未喂狗 | 循环内 `esp_task_wdt_reset()` |
| 8 | 上位机解析不到 `!PROBE` 判定 | 固件只返回 `{text}`，上位机期望结构化字段 | 双方统一为 `text + verdict/level + 数值字段` |
| 9 | **上位机完全无法控制设备**（连上但发不出命令） | 写线程的队列空分支写成 `return`，线程启动后首次空轮询即退出 | 改为 `continue`，并加注说明 |

### 8.7 未验证项（受硬件限制）

- BUS C（TWAI）真实收发：**未接收发器**，只能确认控制器初始化成功、发送队列工作，无法确认线上波形。
- 与 T2CAN 的联合注入：对端未接入。
- MCP2515 双片共存：当前只装一片。