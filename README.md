# C3CAN-Analyzer

ESP32-C3 三路 CAN **协议分析仪**，专门针对**特斯拉**总线调试，并用作 **T2CAN / P4CAN 双路固件**的台架对端。

> 从同目录下的 `C3VehicleSim`（原「C3 CAN 测试台」）演化而来：保留了能用的 MCP2515 驱动与报文模拟，
> 补齐了分析仪应有的全部能力，并把单路扩展到三路、串口协议对齐 T2CAN 的 `@CAN` 格式。

## 立刻开始

**双击 `C3CAN-Analyzer.exe`** —— 单文件，不需要装 Python。

第一次：后端选「串口」→ 端口选 COM17 → 点连接。
之后：自动记住，双击就直连。

详细步骤见 **[使用说明.md](使用说明.md)**。没有板子也能用：后端选「离线模拟」→ 点「演示数据」。

---

## 1. 它是什么

| 角色 | 说明 |
|---|---|
| **三路 CAN 分析仪** | 2 路 MCP2515（SPI） + 1 路 ESP32-C3 原生 TWAI，各自独立波特率/模式/滤波 |
| **特斯拉协议解码器** | 内建 2026.26.6.5（Model 3/Y）关键帧信号表，按 (总线, ID) 二元组解码，含 Tesla 私有校验 |
| **车辆报文模拟器** | 持续注入 0x399/0x39B/0x389/0x370/0x257/0x2B9/0x118/0x145，让 T2CAN/P4CAN 进入「有车」状态 |
| **台架自检工具** | 一键跑 N 秒，统计对端回注帧（0x39B/0x293/0x334/0x249/0x3FD），给出 PASS/FAIL 与排查清单 |
| **总线诊断** | 物理层探测（静听 + 试探发帧 + TEC/REC 判读）、6 档波特率自动扫描、bus-off 自动恢复计数 |
| **周期发送 / 网关** | 最多 24 条周期帧表；最多 12 条跨总线转发规则 |
| **PC 上位机** | `pc/` 下 Python + tkinter 桌面工具：波形、解码、统计、发送、日志、回放、离线演示 |

---

## 2. 硬件

### 2.1 拓扑开关（重点）

板载 MCP2515 片数在 `firmware/C3CANAnalyzer/cfg.h` 一处配置：

```c
#define MCP_COUNT 2      // 2 = 双 MCP（A + B + C 三路，当前配置）  1 = 单 MCP（A + C 两路）
```

**当前是 3CAN**：板载 MCP2515（A）+ 新购 MCP2515 模块（B）+ 原生 TWAI + 新购收发器（C）。

- `MCP_COUNT 2` 时启动会把两片都拉起来；某片不在位只影响那一路，其余照常工作。
- 冷启动时 5V 模块可能比 MCU 慢半拍，`busBringUpAll()` 会自动重试 4 次 × 45ms；
  仍不在位就 `!BUSUP` 手动重建一次再判断。
- 运行期可随时覆盖：`!BUS,B,on` / `!BUS,B,off`，网页「配置 → 通道开关」也有勾选框。
- 打开时会自动重新 `begin()`，不需要复位。

> 这个开关是必须的：MCP2515 的 MISO 在无片时悬空，会读回 0xFF，
> 表现为 ID=0x1FFFFFFF 的伪帧把环形缓冲刷满。固件同时做了帧有效性校验和
> 自动隔离（1 秒内 >200 个伪帧即停用该路），双保险。

### 2.2 接线

| 信号 | GPIO | 说明 |
|---|---|---|
| SPI SCK | 6 | 两片 MCP2515 共享 |
| SPI MISO | 2 | |
| SPI MOSI | 7 | |
| **MCP #1 CS** | 10 | BUS A |
| MCP #1 INT | 3 | 纯轮询用不到，留作可选中断 |
| **MCP #2 CS** | 5 | BUS B |
| MCP #2 INT | 4 | |
| **TWAI TX** | 0 | 需外接收发器（TJA1050/TJA1051） |
| **TWAI RX** | 4 | 与 `cfg.h` 的 `PIN_TWAI_RX` 一致；GPIO1 未使用 |
| LED | 8 | 板载单色蓝灯，**低电平点亮** |

### 2.3 关键硬件事实（沿用同批 CAN 工程结论）

- **MCP2515 晶振要与宏一致**。现在两片各有一套：`MCP_FOSC_A` / `MCP_FOSC_B`。
  市售模块 8MHz 与 16MHz 外观一致，配错会跑成半速或双速 —— 而 SPI、回环全都显示正常，
  只有上总线才异常，极难发现。运行期可用 `!XTAL,B,16000000` 现场改正。
- **收发器 TJA1015 是 5V 器件**，VCC 接 5V；5V 模块 + 3.3V GPIO 存在门限临界（VIH=3.5V vs 输出 3.3V），
  MISO/INT 有 5V 回灌风险 —— 建议 MISO 串 1kΩ、INT 不接（本工程默认纯轮询，不开中断）。
- **MCP2515 模块无 RST 引脚**，复位走 SPI 指令 `0xC0`（驱动已实现，不占 GPIO）。
- **模块无 CLKOUT**，无法直接测晶振频率；只能靠通信是否成功反推。
- **整条总线终端电阻合计应为 60Ω**（两端各 120Ω）。

### 2.4 台架拓扑（3CAN：三条独立双绞线）

```
┌──────────────┐  BUS A  MCP2515#1  ┌──────────────┐
│ C3CAN-       │◄──────────────────►│ CHASSIS      │ 0x399 AP 门 / 0x39B TSL9 源 / 0x389
│ Analyzer     │                    │ (T2CAN CAN A)│
│  3CAN        │  BUS B  MCP2515#2  │              │
│              │◄──────────────────►│ BODY / VEH   │ 0x118 挡位 / 0x3E9 转向灯 / 0x3F5 / 0x2E1
│              │                    │              │
│              │  BUS C  TWAI       │              │
│              │◄──────────────────►│ PARTY        │ 0x370 EPAS 扭矩 / 0x257 车速 / 0x2B9
└──────────────┘                    └──────────────┘
```

**三路不能并到同一条线上**：并线后每路都能收帧、ACK 也会被自己人应答，看起来完全正常。
`!BENCH` 的第 2 阶段（三路隔离）用专属 ID（A=0x6A1 / B=0x6A2 / C=0x6A3）专门抓这个。

### 2.5 三路验收（上电后按顺序做）

| 步 | 命令 | 通过标准 |
|---|---|---|
| 1 | `!BUSINFO` | A/B/C 都 `present=1 enabled=1 ok=1` |
| 2 | `!LOOP,A` / `!LOOP,B` | 回环通（B 是 16MHz 模块时先 `!XTAL,B,16000000`） |
| 3 | `!LOOP,C` | 显示「该控制器无自环能力」= 正常，跳过（见下） |
| 4 | `!BENCH,20,3can` | 没有 `[FAIL]`，`crosstalk=0` |

> **为什么 C 路没有回环结果**：ESP32-C3 的 TWAI 在本固件里取不到自发自收的帧
> （self-test 位已置、发送返回成功，但发送队列不推进、接收缓冲恒空）。
> 这是控制器层面的行为，不是接线问题。C 路标 `loop_applicable=false`，**不计入 PASS/FAIL**；
> C 路请用 `!PROBE,C` 的帧数 / TEC / REC 判读。

**为什么 BUS C 用原生 TWAI**：T2CAN 的 CAN B 本来就是 ESP32-S3 的 TWAI，用原生控制器对原生控制器，
时序与错误行为最接近真车，且不占用 SPI 带宽。C3 的 TWAI 需要外部收发器，不能直接接总线。

> **3CAN 台架连法**：分析仪 BUS A（板载 MCP）↔ T2CAN CAN A；
> BUS B（新模块 MCP）↔ T2CAN CAN B 或真车 BODY；BUS C（TWAI + 收发器）↔ PARTY。
> 三条线各自独立、各自 60Ω 终端、单点共地。

### 2.6 对 P4CAN 全流程台架

同一套三根线，换个档案就能跑 P4 固件的全部功能（R79 / TLSSC / 灯光四项）：

```powershell
# 串口 921600
!SIM,p4can
!SIMV,ap=5,speed=60,gear=4
```

一次喂满 19 个 ID，三路各 10 拍一轮、每拍每路 1 帧。详细帧表、`!SIMV` 全部键、
灯光手势时序见 [`docs/PROTOCOL.md` §6.3](PROTOCOL.md)。

> **P4 侧车型必须选标准 3/Y 拓扑**（BODY + CHASSIS + PARTY）。
> 选 Model Y L 会把 0x399 改走 PARTY，CAN 2 上的 AP 帧不再被采纳，
> 页面永远停在「AP · state unknown」—— 这不是接线问题。

**结果判读**：上位机右上「验收」页签 → 选场景 → 开始判读。
逐项给 通过 / 失败 / 待定，失败项直接写"下一步查什么"。
串口等价命令：`!EXP,r79` 切场景、`!EXP` 取判定。详见 `docs/PROTOCOL.md` §4.1.3。

---

## 3. 快速开始

### 3.1 编译烧录

```powershell
# 只编译
.\build.ps1 -NoFlash

# 编译 + 烧录（自动找唯一 USB 串口）
.\build.ps1

# 编译 + 烧录到指定串口 + 打开串口监视
.\build.ps1 -Port COM17 -Monitor
```

脚本特性：
- 在 `%TEMP%\c3can-acdata` 构造**隔离**的 Arduino 数据目录（核心复制、工具目录 junction），
  **绝不写入** `%LOCALAPPDATA%\Arduino15`。
- 产物落在 `firmware/build-out/<时间戳>/`，含 `artifacts/`（.bin/.elf）与 `compile.log`。
- 自动用 esptool 生成 `C3CANAnalyzer.FULLFLASH.bin`（0x0 引导 + 0x8000 分区 + 0x10000 应用）。

### 3.2 上电后

| 项 | 值 |
|---|---|
| 串口 | 921600 8N1（USB CDC，插上就有，无需 CH340） |
| Wi-Fi | SSID `C3Analyzer` / 密码 `12345678` |
| 网页 | http://192.168.4.1 |

串口会持续输出 `@CAN,...` 帧流；输入 `!PING` 可验证链路。

### 3.3 PC 上位机

**发布版（推荐）**

```
双击 C3CAN-Analyzer.exe
```

**开发版**

```powershell
cd pc
python -m pip install -r requirements.txt
python main.py                     # 打开 GUI
python main.py --port COM17        # 直连
python selftest.py                 # 147 项无硬件自检
python main.py --sim               # 离线 3CAN 模拟（三路都有帧）
```

**重新打包 exe**（改过 pc/ 之后）

```powershell
.\build-exe.ps1
```

用隔离的 `.venv-build` 环境，不碰系统 Python。产物 11.5MB，启动 0.3 秒。

---

## 4. 目录结构

```
C3CAN-Analyzer/
├─ C3CAN-Analyzer.exe        上位机（双击即用，不需要 Python）
├─ build-exe.ps1             重新打包 exe
├─ 使用说明.md                中文操作手册（先看这个）
├─ build.ps1                 固件编译/烧录脚本（隔离工具链）
├─ docs/
│  ├─ PROTOCOL.md            串口 + HTTP 协议契约（固件与上位机共用）
│  ├─ WIRING.md              接线与电气注意事项
│  └─ BENCH-TEST.md          T2CAN 台架测试步骤与判据
├─ firmware/C3CANAnalyzer/
│  ├─ C3CANAnalyzer.ino      主 sketch：setup/loop、串口行处理、看门狗
│  ├─ cfg.h                  引脚与编译期配置
│  ├─ frame.h/.cpp           帧结构、环形缓冲、ID 统计
│  ├─ bus.h                  CanBus 抽象接口
│  ├─ bus_mcp.cpp            MCP2515 驱动（双片）
│  ├─ bus_twai.cpp           原生 TWAI 驱动
│  ├─ bus_core.cpp           总线注册、速率/负载计算
│  ├─ sim.h/.cpp             特斯拉报文模拟 + 校验
│  ├─ app.h/.cpp             全局状态、JSON 序列化
│  ├─ app_tx.cpp             发送、周期表、网关、主循环
│  ├─ cmd.cpp                命令解析、探测、自动波特率、台架自检
│  ├─ web.cpp                HTTP API
│  └─ index_html.h           内嵌 Web UI
├─ pc/                       Python 上位机
└─ tests/                    协议与解码的一致性测试
```

---

## 5. 特斯拉关键帧速查

| 总线 | ID | 名称 | 关键信号 |
|---|---|---|---|
| A (BODY) | 0x399 | DAS_status | `DAS_autopilotState` @0\|4、`handsOnState` @42\|4、counter @52\|4、chk @56\|8 |
| A (BODY) | 0x39B | DAS_status2(legacy) | 同 0x399 结构，T2CAN TSL9 注入源 |
| A (BODY) | 0x389 | DAS_status2 | `accSpeedLimit` @0\|9 ×0.4 mph |
| B/C | 0x370 | EPAS3S/EPAS3P | `torsionBarTorque` @19\|12 ×0.01 −20.5、`handsOnLevel` @38\|2 |
| C (PARTY) | 0x257 | DI_speed | `uiSpeed` @24\|9、`vehicleSpeed` @43\|13 ×0.08 −40 |
| C (PARTY) | 0x2B9 | DAS_control | `setSpeed` @0\|12 ×0.1、`accState` @12\|4 |
| B (VEH) | 0x118 | DI_systemStatus | `gear` @21\|3、`systemState` @16\|3 |

**同一 ID 在不同总线语义不同**（0x370 在 CHASSIS 是 EPAS3S，在 PARTY 是 EPAS3P，在 VEH 是 SCS_alertMatrix2）。
解码一律按 `(bus, id)` 二元组匹配。

**Tesla 私有校验**：`chk = (id>>8) + (id&0xFF) + sum(data[0..6]) & 0xFF`。
注意部分帧（如 0x257、0x118、0x145）校验位在 **byte0**，计数器在 byte1 —— 模拟器已按各自 DBC 处理。

---

## 6. 与原 `C3VehicleSim` 的关系

本工程是**独立的新工程**，源文件从 `C3VehicleSim` 的单片 `C3VehicleSim.ino` 拆分扩展而来：

| 保留 | 改进 |
|---|---|
| MCP2515 最小驱动与 8MHz 精确时序表 | 双片共存、模式切换、硬件滤波、bus-off 恢复 |
| 0x399/0x39B/0x370/0x257 的构造与注入思路 | 补齐计数器与 Tesla 校验、加 0x389/0x2B9/0x118/0x145 |
| 物理层探测的判读逻辑 | 扩展成 6 档自动波特率扫描 + 台架自检 |
| Web 监控界面 | 重做成 7 个标签页 + 深色主题 + 内嵌信号解码 |

**原工程未被修改**。

---

## 7. 关键实现要点

### 7.1 MCP2515 驱动的三个坑（都已踩过并修好）

1. **位修改不能用 BFP 指令**。`0x05` 在本批芯片上失效，写 CANCTRL 时静默失败，
   芯片从未进入 CONFIG 模式 → CNF 写入被硬件丢弃 → 寄存器读回全 0，
   但 SPI 时序看起来完全正常。驱动改用读-改-写，并在每次切模式前重写 CNF 校验。

2. **无人 ACK 时必须 one-shot**。默认重传语义下，空台架上三个 TXB 会被永久占死，
   之后所有发送都失败。固件默认 one-shot（`cfg.h` 的 `MCP_ONESHOT_DEFAULT`），
   同时在 service() 里回收 ABTF/TXERR 标志。

3. **探测要临时关 one-shot**。one-shot 失败即释放、TEC 不累加，会造成「永远 TEC=0」
   的假象。`!PROBE` 用驱动内建的 `ackProbe()` 直接读 TEC 寄存器判断有没有人 ACK。

### 7.2 帧有效性校验

MCP2515 的 MISO 在无片时悬空读回 0xFF。固件对每帧做校验
（扩展帧 ID=0x1FFFFFFF、标准帧 ID>0x7FF、DLC>8 都判为伪帧），
计入 `rxNoise`，1 秒窗口内超过 200 个即自动停用该路（`garbage=true`）。
网页上该路会显示「隔离」并可在配置页手动恢复。

### 7.3 串口流控

`SERIAL_TX_BUDGET=2048` 字节 / `SERIAL_FRAME_MAX=60` 帧每 loop，
配合 2048 帧环形缓冲与单调 seq 游标，保证高负载下不阻塞 USB CDC 也不丢帧。
`Serial.setTxTimeoutMs(30)` 防止缓冲满时静默丢字节截断命令应答。

## 8. 验收记录

见 `docs/BENCH-TEST.md` §8：编译结果、23 项串口冒烟、8 项关键功能验证、
以及**测试中发现并修复的 8 个缺陷清单**（含 MCP2515 BFP 失效这个最难的）。