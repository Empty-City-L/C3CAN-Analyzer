# C3CAN-Analyzer 项目约定

## 硬件事实（同批 CAN 工程共用，不要改错）

| 项 | 值 |
|---|---|
| MCP2515 晶振 | 同批老片 **8MHz**；新购模块可能是 **16MHz**。现已拆成 `MCP_FOSC_A` / `MCP_FOSC_B` 两套宏，写错会跑成半速 |
| 收发器 | **TJA1015**（5V 器件），VCC 接 5V |
| 电平 | 5V 模块 + 3.3V GPIO 存在门限临界（VIH=3.5V vs 输出 3.3V），MISO/INT 有 5V 回灌风险 |
| RST | **模块无此脚**，复位靠 SPI 指令 `0xC0` |
| CLKOUT | **无**，无法直接测晶振频率 |
| INT | 有，但本固件纯轮询不用中断 |
| 本工程 MCP2515 引脚 | SCK=6, MISO=2, MOSI=7, CS_A=10, INT_A=3, CS_B=5, INT_B=4 |
| 本工程 TWAI 引脚 | TX=0, RX=1（需外接收发器） |
| **当前拓扑** | `MCP_COUNT 2` —— 板载片 + 新购片 + 新购 TWAI 收发器 = **3CAN** |
| **晶振** | 每片独立：`MCP_FOSC_A` / `MCP_FOSC_B`（新购模块常是 16MHz，见下） |
| **板载 LED** | GPIO8 是**普通单色蓝灯，低电平点亮**（`digitalWrite(8, LOW)` 亮）。不是 WS2812 |

## 当前台架配置（3CAN）

`cfg.h` 里 `MCP_COUNT = 2`：两片 MCP2515 同时启用 + TWAI 常开 = **三路 A/B/C**。

| 路 | 硬件 | 用途 | 排查入口 |
|---|---|---|---|
| A | 板载 MCP2515（CS=10） | CHASSIS | `!LOOP,A` / `!PROBE,A` |
| B | **新购 MCP2515 模块**（CS=5） | BODY/VEH | `!LOOP,B` / `!XTAL,B,<hz>` |
| C | **原生 TWAI + 新购收发器**（TX=0/RX=1） | PARTY | `!LOOP,C` / `!PROBE,C` |

三路就绪判据：`@STAT.triple_ready == true`；`can_mode` 显示 `3can`/`2can`/`1can`。

## 已踩过的坑（改动驱动前必读）

1. **MCP2515 位修改不能用 BFP(0x05)**。本批芯片上该指令静默失效，
   CANCTRL 写坏后芯片永远进不了 CONFIG，CNF 被硬件丢弃但 SPI 时序看着正常。
   驱动已全部改为读-改-写，并在每次切模式前重写 CNF 校验。改回 BFP 会立刻复发。

2. **无人 ACK 必须 one-shot**。默认重传语义下空台架会把 TXB0..2 永久占死。
   `MCP_ONESHOT_DEFAULT=1` 不能关，除非确实接了对端。

3. **探测要临时关 one-shot**。否则 TEC 不累加，`!PROBE` 会永远报"链路正常"。
   `ackProbe()` 专门绕开这一点。

4. **MISO 悬空会读回 0xFF**。无片时产生 ID=0x1FFFFFFF 的伪帧。
   驱动有有效性校验 + 自动隔离，不要移除。

5. **两片 MCP2515 的晶振可以不同**。`MCP_FOSC` 会同时作用于两片，
   新购模块若是 16MHz 而宏写 8MHz，那一路会跑成半速：SPI 正常、回环正常、
   `!REG` 里 CNF 读回也「符合期望」，但就是上不了总线。
   现已拆成 `MCP_FOSC_A` / `MCP_FOSC_B`，并支持运行期 `!XTAL,<bus>,<hz>` 现场改正。
   **新装一路必须先 `!LOOP,<bus>`，通过再接总线。**

6. **三路串线会「假通过」**。三路并到同一条双绞线上时，每路都能收帧、ACK 也会被
   自己人应答，看起来一切正常。`!BENCH` 的隔离阶段用专属 ID
   （A=0x6A1 / B=0x6A2 / C=0x6A3，固件与上位机必须一致）来暴露它。
   `tests/test_protocol.py::TestThreeCan::test_bench_own_id_matches_host` 会校验两端同步。

7. **MCP 回环模式下 RXM 必须是 11**。写成 RXM=10（只收自己发的）时，
   掩码寄存器默认全 0 会把回环帧意外滤掉，`!LOOP` 永远报不通。

   另外两条实测结论（v1.0.3 修复）：
   - **切 loopback 必须校验 CANSTAT**。上电后第一次 `setModeRaw(2)` 常"写进去但没生效"，
     读回仍是 native=0（normal），于是帧当普通帧发出去、无人 ACK、RX 永远空 —— 误报"回环不通"。
     现在 `beginSelfTest()` 会重试到 CANSTAT 的模式位真的变成 2 为止。
   - **回环要连发几次**。RXB 里若压着残留帧（上电 / 模拟阶段的队列），第一帧会被挤掉。
     连发 3 次即可稳定命中。

8. **MCP2515 冷启动会"掉片"，必须重试**。5V 成品模块上电比 MCU 慢，
   固件跑到 `begin()` 时它还没准备好，`present` 直接判成 0，
   之后**不会自己恢复**（3CAN 少一路，且状态看着像"没接线"）。
   `busBringUpAll()` 现在对两片各补最多 4 次、每次间隔 45ms。
   现场遇到"某路突然没了"时，先 `!BUSUP` 重建一次再判断是不是硬件问题。

9. **MCP2515 的 TEC/REC 只能在 CONFIG 模式清零**。在 normal 下写 `R_TEC=0` 会被硬件丢弃，
   计数器卡在上一轮的值（典型是 128）。此时 `ackProbe()` 判「探测前后 TEC 不变」
   就会得出「有人 ACK」——而实际是**空台架**。方向完全反了。
   `ackProbe()` 现在显式进 CONFIG 清零再回工作模式。

10. **ACK 的真实含义：TEC 不涨 = 线上有活着的对端**（ACK 位是对端收完整帧才驱动的）。
   所以「发送成功 + TEC 保持 0 + 静听 0 帧」不是接收故障，而是**对端活着但不发帧**
   （对端注入开关没开）。判读文案与 `peer_silent` 字段都按这个方向写；
   写成「接收路径有问题」会把用户引到错误的排查方向。

11. **TWAI 的 TEC 完全不能当 ACK 判据**。实测：把 TWAI 的 RX 换到悬空 GPIO4
    （绝对收不到任何东西），`msgs_to_tx` 仍恒为 3 不下降、TEC 仍恒为 0。
    按 TEC 判就会得出「有对端 ACK」的假象。
    正确判据是 **`msgs_to_tx` 是否归零**（队列排空才算真发出去）。
    `tx_stuck=true` 时一律记 `ack=false`，并明确报「发送未完成」。

12. **`!PINS` 是分辨「引脚被外部拉低」与「芯片坏」的唯一可靠手段**。
    实测：GPIO1(RX)=200/200 全低，而 GPIO3/4/20/21/9 空闲全高 —— 说明外部拉低，不是芯片。
    `!PINSET,0,<rx>` 可运行期换脚复验，不用重烧。

13. **TWAI 发送第一步是「确认总线空闲」—— 读 RX 脚。RX 显性（低）时永远不开始发送**。
    实测：第一颗收发器（杂牌）RXD 恒低（200/200 采样全低，5 个空闲脚全高），
    TWAI 的 msgs_to_tx 卡住、TEC 恒 0、tx_failed 恒 0 —— 连一次发送尝试都没有，
    而按 TEC 判就会误读成「有人 ACK」。
    换 SN65HVD230 后立刻全部正常。
    **杂牌 CAN 收发器（TJA1050 山寨等）RXD 可能是开漏或故障态钳低，买 SN65HVD230/TJA1051。**

14. **TX=RX 同脚（!PINSET,3,3）是验证「控制器+矩阵是否正常」的最快手段**：
    同脚时 RX 读到的就是 TX 自己的输出，位级一致必然发送成功。
    TEC 涨 = 控制器好；TEC 不涨 = 控制器/矩阵有问题。分脚后行为差异就是收发器的锅。

15. **MCP2515 的 INT 脚真的不需要接**。GPIO4 曾同时是 BUS B 的 INT(INPUT_PULLUP)
    和 TWAI 的 RX，pinMode 会互相打架。现 PIN_INT_B=0xFF 禁用。

16. **TWAI 在本板（C3 + IDF 3.3.12）取不到自环帧**。现象：`MODE.STM=1` 已置、
   `twai_transmit` 返回 OK、`msgs_to_tx` 卡在 1~3 不下降、`RBS=0`、`TEC=0`。
   置 `self`（SRR 自接收）与置 `ss`（单次）两种写法都试过，结果相同。
   结论：**这一路不能用"控制器回环"当判据**。
   `!LOOP,C` / `!BENCH` 会把它标成 `loop_applicable=false`、`verdict="no selftest"`，
   **不计入 PASS/FAIL**（否则一路红到底，掩盖真正的故障）。
   C 路是否正常请看总线级判据：`!PROBE,C`（静听帧数 / TEC 判 ACK / REC 判波特率）、
   接对端后 `!BENCH` 的 RX / ACK / peer_frames。

17. **GPIO8 是普通单色 LED，不是 WS2812**（v1.0.1 曾误判成 WS2812 并改用
   `rgbLedWrite`，那对单色灯就是高频脉冲，灯会一直半亮/乱抖，已回退）。

   判断依据：v1.0.0 用 `digitalWrite` 驱动时是**干净的 500ms 方波**闪烁；
   若真是 WS2812，`digitalWrite` 只会喂乱码，绝不可能产生稳定 1Hz 闪。
   **拿示波器/肉眼看波形是最快的验证手段，不要只看变体头文件里的
   `PIN_RGB_LED`** —— 那是 esp32c3 通用变体定义，不代表具体板子。

   `cfg.h` 里 `LED_KIND_MONO` / `LED_ACTIVE_LOW` 控制驱动方式与极性。
   换到真 WS2812 板子时切 `LED_KIND_RGB`。

## 固件工程默认使用 Git 仓库

- 新建或复制固件工程时立即 `git init` 并做首次提交。
- `.gitignore` 排除编译产物：`build/`、`build-out/`、`.build-cache/`、`Final-Build/`、`*.bin`、`*.elf`、`*.map`。
- 用户未明确要求时不 `git push`；本地提交可以主动做。

## 与兄弟工程的关系

| 工程 | 关系 |
|---|---|
| `Desktop\C3VehicleSim` | 本工程的源起（单片 .ino）。**只读**，不要改 |
| `Desktop\T2CAN-MCP-Main` | 台架对端（被测固件）。**只读**，不要改 |
| `Desktop\TeslaCAN信号库-talas9` | 帧定义来源（DBC/CSV）。**只读** |

本工程的改动一律限制在 `C3CAN-Analyzer\` 目录内。
编译工具链在 `%TEMP%` 隔离运行，不写 `%LOCALAPPDATA%\Arduino15`。

## 协议契约

`docs/PROTOCOL.md` 是固件与上位机的唯一契约。
改任何一端的协议必须同步改文档与对端，并跑 `tests/test_protocol.py`（现 38 项）。

3CAN 相关契约：`!BUSINFO` / `!LOOP` / `!XTAL` / `!BUSUP` / `!BENCH,<sec>,3can`，
以及 `/api/businfo` `/api/loop` `/api/xtal` `/api/busup` `/api/bench3`。