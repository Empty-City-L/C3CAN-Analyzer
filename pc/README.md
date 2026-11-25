# C3CAN Analyzer 上位机（PC Host）

Windows 上的特斯拉 CAN 分析台上位机：串口 / TCP / 离线模拟三后端，实时报文表、
信号曲线、总线统计、发送、网关、车辆模拟、物理层工具、原始控制台。

- Python **3.11**，GUI 只用 **tkinter**（标准库），串口唯一依赖 **pyserial**
- 曲线用 Canvas 自绘，**不用 matplotlib**
- 单进程、单窗口，1280×800 可缩放，深色主题
- 协议契约：`../docs/PROTOCOL.md`（本工具逐条实现，勿私改）

---

## 1. 文件结构

| 文件 | 作用 |
|---|---|
| `main.py` | 入口：窗口、左右 Notebook、工具栏、事件泵（队列消费） |
| `canlink.py` | 串口 / TCP / 离线模拟三后端，行协议解析 `@CAN/@STAT/@ACK/@ERR`，重连，HTTP API 封装 |
| `decoder.py` | 特斯拉信号表（按 `(bus,id)` 匹配）、Intel/Motorola 位解码、Tesla 校验、编码 |
| `frames.py` | `DataFrame`、环形缓存、CSV/ASC 日志读写、回放线程 |
| `ui_trace.py` | 实时报文表（暂停/过滤/搜索/着色/固定列宽/行数上限/双击解码） |
| `ui_signals.py` | 信号曲线（4 条、时间窗、Y 轴自适应、图例、游标） |
| `ui_stats.py` | 总线统计 + ID 汇总（帧率、占用率、错误、周期、抖动、排序） |
| `ui_tx.py` | 单帧发送 + 周期发送表（增删改启停） |
| `ui_gateway.py` | 网关规则编辑 |
| `ui_sim.py` | 车辆模拟控制（档位、AP、手扶、扭矩、车速、挡位滑条） |
| `ui_tools.py` | 物理层探测、波特率扫描、台架自检、快照、链路配置 |
| `ui_console.py` | 原始收发控制台（手打任意 `!` 命令） |
| `theme.py` | 深色主题常量与 ttk 样式 |
| `selftest.py` | 无硬件自检（协议/解码/日志/回放/模拟后端），退出码 0/1 |
| `.gitignore` | 排除 `__pycache__/`、`logs/`、导出的 `*.csv/*.asc` |

---

## 2. 安装与启动

```bat
cd C:\Users\foam\Desktop\C3CAN-Analyzer
python -m pip install -r pc\requirements.txt

python pc\main.py                 :: 打开界面（默认离线模拟）
python pc\main.py --sim           :: 直接进入离线模拟（t2can）
python pc\main.py --port COM17    :: 直接连串口
python pc\main.py --tcp 192.168.4.1:3333
python pc\main.py --demo          :: 启动后自动回放一段内置演示数据
python pc\selftest.py             :: 无硬件全链路自检（退出码 0 = 全过）
```

---

## 3. 连接 COM17（推荐流程）

1. 设备 USB 口插电脑，`设备管理器 → 端口` 里确认出现了 `USB 串口设备 (COM17)`
   （ESP32-C3 是 USB-Serial/JTAG，不等同于 CH340；若显示黄色感叹号，先装
   USB-JTAG 驱动或换数据线）。
2. 界面顶部：`后端` 选 **串口** → 点 `刷新` 让它列出端口 → 选/填 `COM17`。
3. 波特率保持 **921600**（固件 `SERIAL_BAUD`），8N1，无流控。
4. 点 **连接**。状态灯变绿并显示 `已连接串口 COM17 @ 921600` 即成功。
5. 若没看到报文：控制台发 `!PING` 看是否有 `@ACK,!PING,{...}`；有应答说明链路通，
   再发 `!STREAM on`；仍无帧则是 CAN 侧问题（见第 6 节）。

`后端 = TCP` 用于无线/远程：设备 SoftAP `C3Analyzer / 12345678`，网关 `192.168.4.1`。
本工具默认连 `192.168.4.1:3333`（需设备或 `socat` 提供串口透传）。

`后端 = 离线模拟` 不需要任何硬件，自身按 `firmware/sim.cpp` 的位布局发
`0x399 / 0x39B / 0x389 / 0x370 / 0x257 / 0x2B9 / 0x118 / 0x145` 等帧。

---

## 4. 接线

| 分析仪 | 车/台架 | 说明 |
|---|---|---|
| BUS A（MCP2515 #1） | 特斯拉 **CHASSIS**（CH） | 0x399 / 0x389 / 0x370(EPAS3S) |
| BUS B（MCP2515 #2） | 特斯拉 **BODY/VEH** | 0x118 / 0x3E9 / 0x3F5 / 0x2E1 |
| BUS C（TWAI） | 特斯拉 **PARTY** | 0x370(EPAS3P) / 0x257 / 0x2B9 / 0x145 |

- CAN_H ↔ CAN_H、CAN_L ↔ CAN_L，**GND 必须共地**，总线两端各一个 120Ω 终端电阻，
  中间节点不要加。
- MCP2515 模块 **8MHz 晶振**（写错会跑半速，表现为全部错误帧）；TWAI 侧 3.3V 电平。
- 5V 供电的 MCP2515 模块与 3.3V GPIO 存在门限临界，MISO/INT 有回灌风险，
  长期使用建议加电平转换。
- 台架映射（测 T2CAN 两路固件）：

```
分析仪 BUS A ── T2CAN CAN A（BODY）
分析仪 BUS C ── T2CAN CAN B（TWAI）
分析仪 BUS B ── 备用 / 真车 CHASSIS 监听
判定注入生效：@CAN 中出现 flags&4==0 且 ID ∈ {0x39B,0x293,0x334,0x249,0x3FD}
```

- 某一路接错或想临时静音：工具页 `启用该路 / 隔离该路`（对应 `!BUS <bus>,on|off`），
  隔离后该路既不采集也不发送，其余两路不受影响。

---

## 5. 界面速查

**左侧**
- **实时报文**：暂停（缓存不丢）、总线/ID/方向/文本过滤、仅已解码、仅校验失败、
  行数上限、双击任意行 → 右侧「解码」页逐位展开。最左侧圆点绿=校验通过、
  红=校验失败、灰=该帧种无校验规则。
- **信号曲线**：4 条曲线下拉选择（`总线 0xID 报文.信号`），时间窗 5/10/30/60/120s，
  Y 轴自适应，鼠标移动出十字游标并显示各曲线该时刻读数。
- **统计 / ID 汇总**：总线帧率、占用率（130 bit/帧估算）、TEC/REC/BusOff/溢出/发送失败；
  ID 表可点表头排序，导出 CSV。没有 `@STAT` 时表里标注「本地统计 / 本地」，
  不要当成设备状态。

**右侧**
- **解码**：逐位信号表 + 校验收到/计算值。
- **发送**：单帧（可一键算校验）+ 周期表（增删改、启停、全部下发）。
- **网关**：源→目标 + ID 列表或 `*`，快捷按钮给台架常用规则。
- **模拟**：`off / t2can(50Hz) / p4can(100Hz)`，AP、手扶、EPAS handsOnLevel、扭矩、
  车速、挡位（单选 + 滑条），以及「NOA+告警」「扭矩 nag」一键场景。
- **工具**：`!SPEED / !MODE / !BUS / !FILTER`、`!PROBE`、`!AUTOBAUD`、
  `!BENCH`、`!SNAP`，以及 HTTP 只读接口一键拉取（后台线程执行）。
- **控制台**：任意 `!` 命令 + 原始应答，↑↓ 翻历史。

**工具栏**：后端选择、连接/断开、`开始记录`（CSV / ASC / 双格式）、`回放`、`演示数据`。

日志写在启动目录的 `logs\c3can_<时间戳>.csv|.asc`：
- CSV：`t_us,bus,id,dlc,data,dir`
- ASC：Vector 风格文本（`date / base hex / timestamps absolute / Begin Triggerblock`，
  通道 1/2/3 对应 A/B/C，`Rx/Tx` 区分方向）


---

## 6. 常见问题

**连上了但一帧都没有**
1. 控制台 `!PING` → 无应答：串口/波特率/线材问题（换线、确认 921600）。
2. 有应答无帧：`!STREAM on`；`!STAT` 看 `buses[].ok` 与 `bitrate`。
3. `ok:false` → 该路 MCP2515 未初始化成功：查 SPI 接线（SCK=6/MOSI=7/MISO=2/CS=10）、
   模块 5V 供电、8MHz 晶振。
4. 波特率不对：工具页 `!AUTOBAUD A` 扫 125k/250k/500k/1M。

**全是错误帧 / 校验全红**
- 校验红但数据看得懂：多半是**校验位不在 byte7**的帧种（0x257/0x118/0x145 在 byte0），
  本工具已按帧种区分；若仍红，用「发送页 → 计算校验并填入」核对公式。
- 错误帧成片：终端电阻、共地、双绞、波特率，或 MCP2515 晶振不是 8MHz（跑半速）。

**曲线是空的**
- 曲线的 `(总线, ID)` 组合必须与信号表一致。0x370 在 **A=BUS CHASSIS(EPAS3S)**，
  在 **C=PARTY(EPAS3P)**；只看 B 总线上没有 0x370，属于正常。

**中文乱码**
- 终端里跑 `selftest.py` 若显示乱码：`chcp 65001` 或 `set PYTHONIOENCODING=utf-8`。
  界面本身用 `Microsoft YaHei UI`，不受影响。

**窗口卡顿**
- 报文表默认上限 4000 行，调到 8000/16000 前先「暂停」；
  100Hz 以上的总线长期抓包建议直接开记录，事后用「回放」看。

**权限/占用**
- 串口被占用（另一个串口助手/IDE 监视器开着）会 `打开 COMxx 失败: Access is denied`，
  关掉占用方即可；本工具断开时会正常释放。

---

## 7. 协议要点（实现对照）

```
@CAN,<session>,<seq>,<t_us>,<bus>,<flags>,<ID>,<dlc>,<data>   # 设备→PC，一行一帧
@ACK,<cmd>,<json>                                            # 命令应答
@ERR,<cmd>,<msg>
@STAT,{...}                                                  # !STAT 应答 / 周期状态
PC→设备：!PING !STAT !STREAM !TX !SPEED !MODE !BUS !FILTER !CYCLIC !GW
         !SIM !SIMV !PROBE !AUTOBAUD !BENCH !SNAP !CLEAR !RESET
```

- `flags`：`0x1` 扩展、`0x2` 远程、`0x4` 本机发送。
- 解码按 **(bus,id) 二元组**匹配，同一 ID 在不同总线语义不同（0x370 是三例）。
- 特斯拉校验：`(id>>8) + (id&0xFF) + sum(data[0..6]) & 0xFF`，与校验字节比对；
  校验字节在 byte0 的帧种（0x257 / 0x118 / 0x145）求和时跳过该字节。
- `order`：`le` = Intel（`@1`，LSB-first），`be` = Motorola（`@0`，MSB 起、跨字节跳 8 位）。

---

## 8. 自检

```bat
python pc\selftest.py
```

覆盖：Intel/Motorola 位读写与有符号扩展、0x399/0x389/0x370/0x257/0x2B9/0x118/0x3E9/0x145
已知向量、Tesla 校验（含 byte0 特例）、`@CAN/@ACK/@ERR/@STAT` 解析、环形缓存、
CSV/ASC 写读往返、回放顺序、模拟后端命令应答、ID 统计周期/抖动、编码往返。
输出 `总计 N 项：PASS N / FAIL 0` 且退出码 0。
