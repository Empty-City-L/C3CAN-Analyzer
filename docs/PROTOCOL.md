# C3CAN Analyzer 通信协议与 API 规范 v1.0

> 本文件是固件（`firmware/C3CANAnalyzer`）与上位机（`pc/`）之间的**唯一契约**。
> 任一端改动协议，必须同步改本文件与对端解析代码。

---

## 0. 设备概览

| 项 | 值 |
|---|---|
| MCU | ESP32-C3（4MB Flash，USB-Serial/JTAG） |
| 总线 | BUS A = MCP2515 #1（特斯拉 BODY）、BUS B = MCP2515 #2（特斯拉 CHASSIS）、BUS C = 原生 TWAI（特斯拉 PARTY） |
| 波特率 | 每路独立：125k / 250k / 500k / 1000k（默认 500k） |
| 串口 | USB CDC，921600 8N1 |
| 网络 | SoftAP `C3Analyzer` / `12345678`，设备 IP `192.168.4.1`，HTTP 80 |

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
| `!SIM` | `<profile>` | 车辆模拟：`off|t2can|p4can` |
| `!SIMV` | `key=value,…` | 修改模拟参数：`ap,hands,torque,speed,gear` |
| `!PROBE` | `<bus>[,ms]` | 物理层探测（静听 + ACK 试探 + TEC 判读） |
| `!REG` | `[,bus]` | 原始寄存器转储（MCP2515 全部关键寄存器） |
| `!SPITEST` | `[,bus]` | 逐位 SPI / 模式切换自检，用于排查「通信看似正常但时序全错」 |
| `!AUTOBAUD` | `<bus>` | 波特率自动扫描 |
| `!BENCH` | `<sec>` | 台架自检（模拟 + 抓对端注入） |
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
| POST | `/api/bench` | `{"sec":20,"profile":"t2can"}` |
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

## 6. 台架映射（测试 T2CAN 2 路固件）

```
分析仪 BUS A (MCP) ──── T2CAN CAN A (MCP, BODY)
分析仪 BUS C (TWAI) ─── T2CAN CAN B (TWAI)
分析仪 BUS B (MCP) ──── 备用 / 真车 CHASSIS 监听
```

- BUS A 注入 `0x399`（AP 门）+ `0x39B`（TSL9 源），T2CAN 应回注 `0x39B` / `0x293` / `0x334`。
- BUS C 注入 `0x370`（EPAS3P，handsOnLevel 变化）+ `0x257`（车速），用于扭矩 nag 路径。
- 判据：`@CAN` 流中出现 flags&4==0（接收）且 ID ∈ {0x39B,0x293,0x334,0x249,0x3FD} 即视为对端注入生效。