# C3CAN Analyzer 通信协议与 API 规范 v1.1（3CAN）

> 本文件是固件（`firmware/C3CANAnalyzer`）与上位机（`pc/`）之间的**唯一契约**。
> 任一端改动协议，必须同步改本文件与对端解析代码。

---

## 0. 设备概览

| 项 | 值 |
|---|---|
| MCU | ESP32-C3（4MB Flash，USB-Serial/JTAG） |
| 固件版本 | **1.0.2（3CAN）** |
| 总线 | BUS A = 板载 MCP2515（CHASSIS，CS=10）、BUS B = 新购 MCP2515 模块（BODY/VEH，CS=5）、BUS C = 原生 TWAI + 外接收发器（PARTY，TX=0/RX=1） |
| 编译期拓扑 | `MCP_COUNT 2` —— 两片 MCP2515 同时启用，TWAI 常开，共 **3 路** |
| 波特率 | 每路独立：125k / 250k / 500k / 1000k（默认 500k） |
| MCP 晶振 | 每片独立：`MCP_FOSC_A` / `MCP_FOSC_B`（默认都是 8 MHz；16 MHz 模块改 B，或运行期 `!XTAL,B,16000000`） |
| 串口 | USB CDC，921600 8N1 |
| 网络 | SoftAP `C3Analyzer` / `12345678`，设备 IP `192.168.4.1`，HTTP 80 |

**3CAN 的判据**：`@STAT.triple_ready == true`（三路都 enabled + ok + present）。
`can_mode` 字段给上位机直接显示 `3can` / `2can` / `1can`。

---

## 1. 串口帧流（设备 → PC）

一行一帧，UTF-8，`\n` 结尾。格式与 T2CAN 固件 `can_usb_logger` **完全一致**，
因此上位机可以直接解析 T2CAN / P4CAN 自己导出的串口日志。

```
@CAN,<session>,<seq>,<t_us>,<bus>,<flags>,<ID>,<dlc>,<data>
```

| 字段 | 说明 |
|---|---|
| session | 会话号，设备上电或 `!RESET` 后自增 |
| seq | 会话内单调递增序号（从 1 开始） |
| t_us | `esp_timer` 微秒时间戳（uint64） |
| bus | `A` / `B` / `C` |
| flags | 位域：0x1=扩展帧，0x2=远程帧，0x4=本机发送 |
| ID | 十六进制大写，无 0x 前缀 |
| dlc | 十进制 0..8 |
| data | 十六进制大写，无空格；远程帧为空 |

示例：
```
@CAN,3,10241,182349922, A,0,399,8,0510000000A0000C5
```
（注：实际输出不含空格）

---

## 2. 串口控制（PC → 设备）

每行一条命令，`\n` 结尾，ASCII，字段逗号分隔，大小写不敏感。
所有命令都有应答：`@ACK,<cmd>,<json>` 或 `@ERR,<cmd>,<msg>`。

| 命令 | 参数 | 说明 |
|---|---|---|
| `!PING` | — | 心跳，应答含固件版本 |
| `!STAT` | — | 立即返回一次 `@STAT` |
| `!STREAM` | `on|off` | 打开/关闭 `@CAN` 流（默认 on） |
| `!TX` | `<bus>,<id>,<dlc>,<hexdata>[,ext][,rtr]` | 单次发送 |
| `!SPEED` | `<bus>,<bitrate>` | 改波特率（内部会重新初始化该路） |
| `!MODE` | `<bus>,<normal|listen|loopback|oneshot>` | 工作模式 |
| `!FILTER` | `<bus>,<id>,<mask>` | 硬件验收滤波器（0 = 全通过） |
| `!BUS` | `<bus>,on\|off` | 启用/隔离某一路（隔离后不采集也不发送） |
| `!LED` | `[,off\|status\|heartbeat]` | 板载 WS2812 状态灯：关闭 / 状态色 / 纯心跳 |
| `!CYCLIC` | `add|del|clr|on|off|list` … | 周期发送表 |
| `!GW` | `<from>,<to>,<idlist|*>` | 网关转发规则 |
| `!SIM` | `<profile>` | 车辆模拟：`off|t2can|p4can|3can`（**p4can = P4 全流程档案**，见 §6.3；3can = 三路隔离自检） |
| `!SIMV` | `key=value,…` | 修改模拟参数（`ap,hands,torque,speed,gear,brake,light` 等，完整键表见 §6.3） |
| `!EXP` | `[,<scene>\|reset]` | **验收判读**：不带参数出当前判定；带场景名切场景并重新计时；`reset` 只清计数（详见 §4.1.3） |
| `!PROBE` | `<bus>[,ms]` | 物理层探测（静听 + ACK 试探 + TEC 判读） |
| `!REG` | `[,bus]` | 原始寄存器转储（MCP2515 全部关键寄存器） |
| `!SPITEST` | `[,bus]` | 逐位 SPI / 模式切换自检，用于排查「通信看似正常但时序全错」 |
| `!AUTOBAUD` | `<bus>` | 波特率自动扫描 |
| `!BENCH` | `<sec>[,profile]` | **3CAN 台架自检**（回环 → 三路隔离 → 流量 → 物理层），profile: `3can\|t2can\|p4can\|off` |
| `!BUSINFO` | — | 三路拓扑速览（present/enabled/ok/晶振/波特率/模式） |
| `!LOOP` | `<bus>` | **单路控制器回环**：不接总线也能验 SPI / 控制器 / 位时序 |
| `!BUSUP` | `[bitrate]` | 三路整体重建（重新探测片数并重新初始化） |
| `!XTAL` | `<bus>,<hz>` | 现场改正 MCP 晶振认定（8000000 / 16000000），立即重建 CNF |
| `!PINS` | `[,bus]` | **引脚电平实测**（绕开 TEC 推断）：TWAI 量 RX 空闲电平，MCP 量 MISO；再附带 5 个空闲脚做对照 |
| `!PINSET` | `<tx_gpio>,<rx_gpio>` | 运行期换 TWAI 引脚（验证某脚是否被外部拉低），换完自动重装驱动 |
| `!CSTAT` | — | 不切模式直接读 TWAI 硬件状态（队列深度/错误计数现场读数） |
| `!SNAP` | `start|stop|dump` | 快照抓包到 RTT/串口辅助缓冲 |
| `!CLEAR` | — | 清统计与环形缓冲 |
| `!RESET` | — | 软复位 |

### 应答格式

`@ACK,!TX,{"ok":true,"t_us":182349999}`

`@STAT,{...}` 单行 JSON，结构见 §4.1。

---

## 3. HTTP API

基址 `http://192.168.4.1`。除 `/api/status` 外均为 JSON。

### 3.1 只读

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/status` | 设备与总线状态 |
| GET | `/api/stats` | 统计（可带 `reset=1` 先清零） |
| GET | `/api/frames?since=<seq>&bus=A&id=399&limit=512` | 增量取帧，返回 JSON 数组 |
| GET | `/api/stream?since=<seq>` | 增量取帧，返回 `@CAN` 文本（给 web 用） |
| GET | `/api/ids` | 各总线出现过的 ID 汇总（count/period/last） |
| GET | `/api/signals` | Tesla 信号表（解码用） |
| GET | `/api/config` | 全部可持久化配置 |
| GET | `/api/health` | `{"ok":true}` |
| GET | `/api/expect` | **验收判读**当前结果（同 `!EXP`） |
| GET | `/api/expect?scene=r79` | 切场景并重新计时后返回判定 |
| GET | `/api/expect?reset=1` | 只清计数，场景不变 |

### 3.2 控制

| 方法 | 路径 | body |
|---|---|---|
| POST | `/api/tx` | `{"bus":"A","id":873,"ext":false,"rtr":false,"dlc":8,"data":[5,16,...]}` |
| POST | `/api/bus` | `{"bus":"A","bitrate":500000,"mode":"normal"}` |
| POST | `/api/filter` | `{"bus":"A","id":873,"mask":2047}` |
| POST | `/api/cyclic` | `{"act":"add|del|clr|on|off","idx":0,"bus":"A","id":873,"period":50,"dlc":8,"data":[...],"enabled":true}` |
| POST | `/api/gateway` | `{"act":"add|del|clr","from":"A","to":"B","ids":[873,923]}` |
| POST | `/api/sim` | `{"profile":"t2can"}` 或 `{"act":1}` / `{"ap":5,"hands":0,"torque":2050,"speed":1500}` |
| POST | `/api/probe` | `{"bus":"A","ms":2500}` |
| POST | `/api/autobaud` | `{"bus":"A"}` |
| POST | `/api/bench` | `{"sec":20,"profile":"3can"}` —— 3CAN 全量自检，**耗时 = sec 秒**，客户端超时要 ≥ sec+5s |
| POST | `/api/bench3` | 同 `/api/bench`（别名，语义更明确） |
| GET | `/api/businfo` | 三路拓扑速览 |
| GET | `/api/pins` | 引脚电平实测（同 `!PINS`） |
| POST | `/api/loop` | `{"bus":"B"}` 单路控制器回环 |
| POST | `/api/xtal` | `{"bus":"B","hz":16000000}` 改正 MCP 晶振 |
| POST | `/api/busup` | `{"bitrate":500000}` 三路整体重建 |
| POST | `/api/snapshot` | `{"act":"start|stop|dump"}` |
| POST | `/api/clear` | `{}` |
| POST | `/api/reset` | `{}` |

---

## 4. JSON 结构

### 4.1 `/api/status` 与 `@STAT`

```json
{
  "fw": "C3CAN-Analyzer", "ver": "1.0.0", "uptime_ms": 123456,
  "session": 3, "seq": 10241, "free_heap": 182344,
  "buses": [
    {"bus":"A","drv":"MCP2515","ok":true,"bitrate":500000,"mode":"normal",
     "rx":12441,"tx":9321,"rxRate":812,"txRate":410,"tec":0,"rec":0,"eflg":0,
     "busOff":0,"rxOverrun":0,"txFail":0,"load":31},
    {"bus":"B","drv":"MCP2515","ok":true,"bitrate":500000,...},
    {"bus":"C","drv":"TWAI","ok":true,"bitrate":500000,...}
  ],
  "sim": {"profile":"t2can","running":true,"ap":5,"hands":0,"torque":2050,"speed":1500},
  "gw": [{"from":"A","to":"B","ids":"*"}],
  "cyclic": [{"idx":0,"bus":"A","id":873,"period":50,"enabled":true}],
  "stream": true
}
```

### 4.1.1 3CAN 专属字段（bus 对象）

每路 bus 对象在原有字段之外新增：

| 字段 | 说明 |
|---|---|
| `present` | 控制器是否在位（MCP 读不到 CNF = 不在位；TWAI 装不上 = 不在位） |
| `enabled` | 拓扑上是否启用（关掉后不采集也不发送） |
| `garbage` | 是否因噪声被自动隔离 |
| `ref_hz` | 参考时钟：MCP = **外部晶振实测认定值**；TWAI = 内部量化时钟 |
| `one_shot` | 是否单次发送（分析仪默认 true，空台架不堵发送缓冲） |
| `ctrl` / `drv` | `MCP2515` 或 `TWAI` |

顶层新增：`present_buses`、`triple_ready`（三路全就绪）、`can_mode`（`3can`/`2can`/`1can`）。

### 4.1.2 `!BENCH` / `/api/bench` 结果（3CAN 自检）

```json
{
  "level": "ok|warn|fail", "verdict": "一句话结论",
  "active_buses": 3, "triple_pass": true, "crosstalk": 0,
  "total_rx": 4210, "total_tx": 900, "peer_frames": 0,
  "buses": [
    {"bus":"A","drv":"MCP2515","present":true,"enabled":true,"ok":true,
     "bitrate":500000,"ref_hz":8000000,
     "loopback":true,"loop_applicable":true,"loop_sent":true,"loop_rx":1,
     "own_id":1697,"own_tx":80,"crosstalk":[],
     "rx":1420,"tx":300,"ids":5,"tec":0,"rec":0,
     "ack":true,"ack_unknown":false,"pass":true},
    {"bus":"B", "...":"同上"},
    {"bus":"C","drv":"TWAI","crosstalk":[{"to":"A","count":3}], "...":"..."}
  ],
  "text": "人类可读的完整报告（含逐路排查建议）"
}
```

**`loop_applicable` 与 `verdict="no selftest"`**
某个控制器在本固件里取不到自环帧时（实测 **TWAI 在 ESP32-C3 + IDF 3.3.12 上就是这样**：
MOD.STM 已置、`twai_transmit` 返回 OK，但 TX 队列推不动、RBS 恒为 0），
该路会返回 `loop_applicable=false`、`!LOOP` 的 `verdict="no selftest"`、`ok=true`。
**这是信息项，不是故障**，也不计入 `triple_pass` 的回环条件 ——
否则一路恒红会把真正的故障盖掉。C 路请用总线级判据：`!PROBE,C` 的帧数/TEC/REC，
以及接对端后的 RX / `ack` / `peer_frames`。

**三段式判据**（`!BENCH` 依次执行）：

1. **控制器回环**（每路）：发一帧从控制器内部收回。
   - MCP2515 → `LOOPBACK` 模式（切模式后必须校验 `CANSTAT` 真变成 native=2，
     否则会误判成"不通"）；TWAI → `NO_ACK` + `self` 自接收位（见上文，本板取不到帧）。
   - 通过 = SPI / 控制器 / 位时序都正常，**与收发器、终端电阻、对端无关**。
   - 不通过 → 问题在控制器侧，先看 `!REG`（CNF 是否与期望一致）与 `!XTAL`（晶振认定值）。
2. **三路隔离**：每路发自己的专属 ID（**A=0x6A1 / B=0x6A2 / C=0x6A3**），
   若在别路上收到 → `crosstalk` 计数增加，说明两路接到了同一条总线或收发器 CANH/CANL 并接。
3. **流量 + 物理层**：按 profile 灌模拟帧（内部会自己喂 `simTick`，因为自检期间
   主循环被占着），统计每路 RX/TX/ID 数，再发一帧看 TEC 判 ACK。
   - **ACK 的语义**：TEC 不涨 = 有人在这帧的 ACK 位打了显性位 = **线上有活着的对端**
     （ACK 是对端收完整帧之后才驱动的）。
     - `ack=true, ack_unknown=false`：有对端，且在发帧。
     - `ack=true, ack_unknown=true`：**对端活着但没开注入**（一帧不发）。这不是故障。
     - `ack=false`：真的没人应答 = 空台架（或对端没上电 / 波特率不符）。
   - MCP 的 TEC/REC **只能在 CONFIG 模式清零**，否则会卡在 128 导致"假 ACK"，驱动已处理。
   - **`tx_stuck` 分两种**（实测 TX=RX 同脚自环对照得出）：
     - `tx_stuck=true` 且 **TEC 在涨**（≥128）→ 帧已上总线，只是无人 ACK，队列重传导致
       "排不空"的假象。发送链路是好的。
     - `tx_stuck=true` 且 **TEC 恒 0** → 帧根本没离开控制器。TWAI 发送第一步是确认总线
       空闲（读 RX 脚）；**RX 被拉低（显性）时控制器永远不开始发送**。典型原因：
       收发器 RXD 钳低（开漏无上拉 / 故障保护 / 芯片损坏）。用 `!PINS` + `!CSTAT` 定位。
     - 实测案例：第一颗收发器 RXD 恒低（200/200 采样全低，5 个空闲脚全高），
       TWAI 拒绝发送；换 SN65HVD230 后一切正常。
   - **`tx_stuck`：发送队列没排空 = 帧根本没离开控制器**，此时「有没有 ACK」这个问题
     本身不成立。实测把 TWAI 的 RX 换到悬空 GPIO4 也照样 `msgs_to_tx` 恒为 3、TEC 恒为 0 ——
     按 TEC 判就会得出"有 ACK"的假象。判据改为看 `msgs_to_tx` 是否归零。
     `tx_stuck=true` 时该路一律记 `ack=false`，并在报告里明确写「发送未完成」。
   - 单机台架 `total_rx` 恒为 0 属正常（没有第二个节点），报告会给 `[NOTE]` 而不是 `[FAIL]`。

`triple_pass = (active_buses>=3) && (每一路"可自环的"都回环通) && crosstalk==0 && (total_rx>0 || 任一路拿到 ACK)`。

**为什么接受"只有 ACK、没有帧"**：三路都在位、回环通、互不串线，且对端确实应答了，
说明整条物理链是好的；对端不发帧是它自己的注入开关问题，不该把分析仪判成没就绪。

### 4.1.3 `/api/expect` 与 `!EXP`（验收判读）

判读引擎把文档里的判据写成可执行清单，**纯被动观察，绝不发帧**。
切换场景后重新计时；每项独立给 `PASS / FAIL / PENDING / SKIP`。

```json
{
  "active": true,
  "scene": "ap",
  "desc": "AP 门控：0x399 在 CAN B(CHASSIS)，state 必须是 3..6",
  "elapsedMs": 3000,
  "ok": true, "pass": 5, "fail": 0, "pending": 0, "skip": 0,
  "items": [
    {"label":"0x399 到达","bus":"A","id":"0x399","kind":"RATE",
     "status":"PASS","required":true,"seen":30,"txSeen":0,"measured":9,"minHz":5},
    {"label":"AP state=3..6","bus":"A","id":"0x399","kind":"BIT",
     "status":"PASS","required":true,"seen":30,"txSeen":0,"measured":5,
     "want":5,"bitStart":0,"bitLen":4}
  ]
}
```

| 字段 | 含义 |
|---|---|
| `kind` | `PRESENT` 只判存在 / `RATE` 判帧率 / `BIT` 判载荷位 / `ABSENT` 判"不该有" |
| `status` | `PENDING` 观察不足 2 s 不下结论；`PASS`；`FAIL`；`SKIP` |
| `measured` | RATE 给 Hz，BIT 给实测值，PRESENT 给帧数 |
| `required` | 为 true 的项 FAIL 才把总判 `ok` 拉成 false |
| `hint` | 仅 FAIL 项有，按 ID 给出**具体**排查方向（不是"检查配置"） |

**六个场景**

| 场景 | 判什么 | 对应固件消费点 |
|---|---|---|
| `ap` | 0x399 帧率 + AP state 3..6 + 0x118 + 0x257 | `can_runtime.h` case 921 → `handle921` |
| `r79` | 0x3FD 到达 + mux=1 + 回发 | `r79LabObserve3fdMux1` → `r79LabTransmitOnce` |
| `tlssc` | 0x331 到达 + d0 低6位=0x1B | `doInjectTlsscRestore` |
| `lighting` | 0x249/0x3C2/0x3E9/0x3F5/0x145/0x39D + 0x273 出口 | `ffLightingObserve` / `ffLightingService` |
| `blink` | 0x24A 行为位 2/3 + 0x249 出口 | `case VISUAL_DEBUG_ID` → `autoBlinkerCurrentRequestDir` |
| `all` | 以上全部 | — |

> **PASS 的含义有限**：它只说明"帧到位且载荷位对"，即这条 CAN 因果链是通的。
> 车上功能是否真生效，还取决于车机接受度 —— 那部分台架测不了。

### 4.2 帧对象

```json
{"seq":10241,"t":182349922,"bus":"A","id":873,"dlc":8,
 "data":[5,16,0,0,0,0,0,197],"ext":false,"rtr":false,"tx":false}
```

### 4.3 信号表 `/api/signals`

```json
[{"bus":"A","id":873,"name":"DAS_status","sig":"DAS_autopilotState",
  "start":0,"len":4,"order":"le","signed":false,"scale":1,"offset":0,
  "min":0,"max":14,"unit":"","enum":{"3":"AUTOSTEER","4":"AP","5":"NOA","6":"FSD"}}]
```

`order`: `le` = Intel（@1），`be` = Motorola（@0）。

---

## 5. Tesla 关键帧（2026.26.6.5 / Model3&Y）

| 总线 | ID | 名称 | 说明 |
|---|---|---|---|
| CHASSIS | 0x399 | DAS_status | AP 状态 @0、手扶 @42、计数器 @52、校验 @56 |
| CHASSIS | 0x389 | DAS_status2 | 限速 / 驾驶员交互 |
| CHASSIS | 0x370 | EPAS3S_sysStatus | 扭矩 @19、handsOnLevel @38 |
| CHASSIS | 0x293 | UI_chassisControl | 变道使能 |
| BODY | 0x39B | DAS_status2(legacy 路由) | T2CAN TSL9 注入源帧 |
| PARTY | 0x370 | EPAS3P_sysStatus | 扭矩 / handsOnLevel |
| PARTY | 0x257 | DI_speed | 车速 @24 / @43 |
| PARTY | 0x145 | ESP_status | 制动 / 稳定控制 |
| PARTY | 0x2B9 | DAS_control | ACC 目标 |
| VEH | 0x118 | DI_systemStatus | 挡位 / 系统状态 |
| VEH | 0x3E9 | DAS_bodyControls | 灯光 / 雨刮 |
| VEH | 0x3F5 | VCFRONT_lighting | 转向灯 |
| VEH | 0x2E1 | VCFRONT_status | 车身状态 |

**注意：同一 ID 在不同总线上语义不同**（0x370 在 CHASSIS 是 EPAS3S，在 PARTY 是 EPAS3P，在 VEH 是 SCS_alertMatrix2）。
解码必须按 `(bus,id)` 二元组匹配，不能只按 ID。

校验算法（特斯拉私有）：`checksum = (id>>8) + (id&0xFF) + sum(data[0..6]) & 0xFF`。

---

## 6. 台架映射

### 6.1 3CAN 拓扑（当前硬件）

```
分析仪 BUS A  板载 MCP2515 (CS=10) ─── CHASSIS（0x399 / 0x39B / 0x389 / 0x370）
分析仪 BUS B  新购 MCP2515 (CS=5)  ─── BODY / VEH（0x118 / 0x3E9 / 0x3F5 / 0x2E1 / 0x145）
分析仪 BUS C  原生 TWAI (TX=0 RX=4) + 外接收发器 ─── PARTY（0x370 / 0x257 / 0x2B9 / 0x145）
```

三条线**必须是三条独立的双绞线**。若两路接到同一条线，`!BENCH` 的隔离阶段会立刻报
`crosstalk`；上位机的"串线监视"也会在实时流里点亮。

### 6.2 对 T2CAN（2 路固件）的台架

```
分析仪 BUS A (MCP2515) ──── T2CAN CAN A (MCP2515, BODY)
分析仪 BUS C (TWAI)    ──── T2CAN CAN B (TWAI)
分析仪 BUS B (MCP2515) ──── 真车 CHASSIS 监听 / 备用
```

- BUS A 注入 `0x399`（AP 门）+ `0x39B`（TSL9 源），T2CAN 应回注 `0x39B` / `0x293` / `0x334`。
- BUS C 注入 `0x370`（EPAS3P，handsOnLevel 变化）+ `0x257`（车速），用于扭矩 nag 路径。
- 判据：`@CAN` 流中出现 flags&4==0（接收）且 ID ∈ {0x39B,0x293,0x334,0x249,0x3FD} 即视为对端注入生效。

### 6.3 对 P4CAN（三路固件）的全流程台架 —— `!SIM,p4can`

P4 固件（P4can-unlock-more）功能多于 T2CAN：**R79 注入、TLSSC 免重启、Auto Blinker、
灯光四项**都依赖各自的输入帧。C3 用 `!SIM,p4can` 一次把这些观测点全部喂满。

**接线（角色与 3CAN 完全相同，只是内容不同）**

```
分析仪 BUS A (MCP2515, CS=10) ──── P4 CAN 2 = CHASSIS
分析仪 BUS B (MCP2515, CS=5)  ──── P4 CAN 1 = BODY
分析仪 BUS C (TWAI, TX=0 RX=4) ──── P4 CAN 3 = PARTY
```

**P4 侧的车型配置必须是标准 3/Y 拓扑**（Model 3 Legacy / Highland / Model Y Legacy / Juniper，
拓扑选 `BODY + CHASSIS + PARTY`）。选 **Model Y L 会让 0x399 改走 PARTY**，此时
CAN 2 上的 0x399 不再被采纳，AP 门控永远停在「state unknown」——
这不是接线问题，是 `p4_can.h` 的路由表。

**`!SIM,p4can` 发出的帧（19 个 ID，三路各 10 拍一轮，每拍每路 1 帧）**

| 总线 | 帧 → 消费它的 P4 功能 |
|---|---|
| BUS A → CHASSIS | `0x399` AP 门控 / ALC · `0x24A` Auto Blinker · `0x3FD` R79 模板 + TLSSC · `0x331` TLSSC 恢复源 · `0x145`/ `0x39D` 刹车双路 · `0x118` 挡位 · `0x389` 限速 · `0x3F8` SPR |
| BUS B → BODY | `0x249` 爆闪 / AP 远光手势 · `0x3C2` 后雾灯手势 · `0x3E9` 动态刹车 / AP 远光模板 · `0x273` 后雾灯执行 · `0x3F5` / `0x3F6` 远光反馈 |
| BUS C → PARTY | `0x370` EPAS 扭矩 / 握持 · `0x257` 车速 · `0x2B9` DAS_control · `0x145` ESP |

> **每拍每路只发 1 帧是硬约束**。MCP2515 只有 3 个 TXB，同一 tick 连塞 6 帧会触发驱动的
> 强制回收（`wr(TXBCTRL,0x03)` 中止在发的帧），夹在中间那帧被静默丢掉 ——
> 表现就是「某个 ID 永远上不了总线」。改这一节前先看 `sim.cpp` 的相位表注释。

**`!SIMV` 的全部键**

| 键 | 取值 | 作用 |
|---|---|---|
| `ap` | 0..15 | DAS_autopilotState（3/4 = Autosteer，5/6 = NOA） |
| `hands` | 0..15 | DAS_autopilotHandsOnState |
| `holt` | 0..3 | EPAS handsOnLevel |
| `torque` | 0..4095 | 扭矩 raw（2050 = 0 Nm，LSB 0.01 Nm） |
| `speed` | 0..511 | 车速 km/h（写进 0x257 的 bit12..23） |
| `gear` | 1/2/3/4 | P / R / N / D |
| `accel` | 0..100 | 油门百分比 |
| `brake` | 0/1 | 刹车（0x145 d3 bit6 + 0x39D d2 bit1） |
| `hard` | 0/1 | 深踩（0x145 d5≥38 / 0x39D d3≥81） |
| `alc` | 0..31 | DAS_autoLaneChangeState（6=LEFT 7=RIGHT 8=READY） |
| `behav` | 0/2/3 | 0x24A DAS_behaviorType（2=LEFT 3=RIGHT） |
| `stalk` | 0/1/2 | 0x249 拨杆（0 IDLE / 1 PULL / 2 PUSH） |
| `eap` | 十六进制 | 0x331 byte0（低 6 位 ≠ 0x1B 才看得出 TLSSC 补丁） |
| `beam` | 0/1 | 远光灯反馈（0x3F5 / 0x3F6 一起翻） |
| `mux` | 0/1/2 | 强制 0x3FD 的 MUX 值（默认自动轮转） |
| `light` | `strobe`/`strobe-stop`/`fog`/`apbeam` | 触发一次灯光手势序列，跑完自动复位 |

**灯光手势（`light=`）的时序**

| 手势 | 做了什么 | P4 侧判据 |
|---|---|---|
| `strobe` | 0x249 走 3 轮 PULL/IDLE，每格 400 ms | 40 ms 去抖 + 3 s 窗口 + 三次 PULL 起爆 |
| `strobe-stop` | 单次 PULL | 运行中再拉一次即停（600 ms 保护期后） |
| `fog` | 0x3C2 按住右滚轮 + 左滚轮下滚，保持 300 ms | 瞬时电平，松手即停 |
| `apbeam` | 0x249 PUSH 200 ms | 上升沿切换 AP 强制远光 |

**验收一条命令起手**

```
!SIM,p4can
!SIMV,ap=5,speed=60,gear=4
```

P4 网页应同时看到：AP 点亮（NOA）、R79 从 `WAIT TEMPLATE` 变 `ACTIVE`、三路 traffic 全 LIVE。
再按需 `!SIMV,light=strobe` / `!SIMV,brake=1,hard=1` 逐项触发。

---

## 7. 新装两路的验收顺序（照做即可定位问题）

| 步 | 命令 | 通过标准 | 不通过说明什么 |
|---|---|---|---|
| 1 | `!BUSINFO` | A/B/C 三行 `present=1 enabled=1 ok=1` | 缺片/CS 错/供电/晶振不工作 |
| 2 | `!LOOP,B` | `回环通` | 控制器侧问题，与总线无关 |
| 3 | `!LOOP,C` | `回环通` | TWAI 引脚/内核配置问题（此步不需要收发器） |
| 4 | `!XTAL,B,8000000` 或 `16000000` | `now` 等于设定值 | 晶振认定值错会跑半速/双速 |
| 5 | `!PROBE,B` | 静听有帧 / TEC 判读符合预期 | 波特率不匹配或收发器未供电 |
| 6 | `!BENCH,20,3can` | `triple_pass=true` 且 `crosstalk=0` | 按报告里的 [FAIL] 项逐条排查 |

`!BENCH` 的隔离阶段用的是 A=0x6A1 / B=0x6A2 / C=0x6A3 三个专属 ID，
固件与上位机必须用同一组值（`tests/test_protocol.py` 会校验两端一致）。