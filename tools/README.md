# 编译工具链说明

`build.ps1` 不需要把 esp32 核心装进你当前的 Arduino15 目录，也不改动它。

## 它做了什么

1. 找到 `arduino-cli`（依次尝试：`-ArduinoCli` 参数 → PATH → `%TEMP%\acli2` → `%TEMP%\acli` → `~\.arduino15`）。
   本机用的是 `%TEMP%\acli2\arduino-cli.exe`（v1.6.0）。
2. 在 `%TEMP%\c3can-acdata` 构造一个**隔离**的 Arduino 数据目录：
   - `packages/esp32/hardware/esp32/3.3.12` —— **复制**一份（约 74MB，首次一次性）
   - `packages/esp32/tools/*` —— **junction** 到原目录（不复制、不写入）
   - `user/libraries` —— **junction** 到 `~/Documents/Arduino/libraries`（复用已有库）
3. 用 `--config-file` 指向这个隔离目录编译，产物写到 `firmware/build-out/<时间戳>/`。

## 为什么这么做

真实的 `%LOCALAPPDATA%\Arduino15` 里有 6.4GB 的核心 + 6.7GB 的 staging 缓存，
直接复制代价太高；而直接使用又会在里面写 build 缓存，可能影响你 Arduino IDE 的既有工程。
junction 只读复用是最省事且零风险的做法。

## 依赖版本

| 组件 | 版本 |
|---|---|
| arduino-cli | 1.6.0 |
| esp32 核心 | 3.3.12 |
| ArduinoJson | 7.4.2（`~/Documents/Arduino/libraries`） |
| esptool | 5.3.1（核心自带） |
| riscv32-esp-elf-gcc | 14.2.0（核心自带） |

唯一的外部库依赖是 **ArduinoJson 7**。如果你的库里没有：

```powershell
arduino-cli lib install ArduinoJson
```

## 清理

隔离目录和临时 cli 都可以随时删：

```powershell
Remove-Item -Recurse -Force "$env:TEMP\c3can-acdata", "$env:TEMP\acli2"
```

删掉后下次 `build.ps1` 会重新准备（首次约 1 分钟）。
