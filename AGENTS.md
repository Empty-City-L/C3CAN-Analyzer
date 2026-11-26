# C3CAN-Analyzer 项目约定

## 硬件事实（同批 CAN 工程共用，不要改错）

| 项 | 值 |
|---|---|
| MCP2515 晶振 | **8MHz**（`cfg.h` 的 `MCP_FOSC` 必须 8000000，写错会跑成半速） |
| 收发器 | **TJA1015**（5V 器件），VCC 接 5V |
| 电平 | 5V 模块 + 3.3V GPIO 存在门限临界（VIH=3.5V vs 输出 3.3V），MISO/INT 有 5V 回灌风险 |
| RST | **模块无此脚**，复位靠 SPI 指令 `0xC0` |
| CLKOUT | **无**，无法直接测晶振频率 |
| INT | 有，但本固件纯轮询不用中断 |
| 本工程 MCP2515 引脚 | SCK=6, MISO=2, MOSI=7, CS_A=10, INT_A=3, CS_B=5, INT_B=4 |
| 本工程 TWAI 引脚 | TX=0, RX=1（需外接收发器） |
| **板载 LED** | GPIO8 是**普通单色蓝灯，低电平点亮**（`digitalWrite(8, LOW)` 亮）。不是 WS2812 |

## 当前台架配置

`cfg.h` 里 `MCP_COUNT = 1`：只装一片 MCP2515（BUS A），BUS B 自动隔离，实际两路（A + C）。
要接第二片时改成 `2` 重新编译，或运行期 `!BUS,B,on`。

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

5. **GPIO8 是普通单色 LED，不是 WS2812**（v1.0.1 曾误判成 WS2812 并改用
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
改任何一端的协议必须同步改文档与对端，并跑 `tests/test_protocol.py`。