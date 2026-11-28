#Requires -Version 5.1
<#
.SYNOPSIS
  C3CAN-Analyzer 固件编译/烧录脚本
.DESCRIPTION
  在隔离的 Arduino 数据目录中编译，绝不改动 %LOCALAPPDATA%\Arduino15 原目录。
  产物输出到 firmware/build-out/<时间戳>/。
.PARAMETER Port
  可选：编译后烧录到该串口（如 COM17）。省略时自动找唯一 USB 串口。
#>
[CmdletBinding()]
param(
    [string]$Port = '',
    [switch]$Monitor,
    [string]$ArduinoCli = '',
    [string]$OutputRoot = '',
    [switch]$NoFlash,
    [string]$Fqbn = 'esp32:esp32:esp32c3:CDCOnBoot=cdc,PartitionScheme=min_spiffs,CPUFreq=160,FlashMode=qio,FlashFreq=80,FlashSize=4M'
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$sketchDir = Join-Path $root 'firmware\C3CANAnalyzer'
if (-not (Test-Path $sketchDir)) { throw "缺少固件目录: $sketchDir" }
if (-not (Test-Path (Join-Path $sketchDir 'C3CANAnalyzer.ino'))) { throw "缺少主文件 C3CANAnalyzer.ino" }

# ---------- 定位 arduino-cli ----------
function Find-Cli {
    param([string]$Hint)
    if ($Hint -and (Test-Path $Hint)) { return (Resolve-Path $Hint).Path }
    $c = Get-Command arduino-cli -CommandType Application -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    $cands = @(
        (Join-Path $env:TEMP 'acli2\arduino-cli.exe'),
        (Join-Path $env:TEMP 'acli\arduino-cli.exe'),
        (Join-Path $env:USERPROFILE '.arduino15\arduino-cli.exe'),
        'C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe'
    )
    foreach ($p in $cands) { if (Test-Path $p) { return (Resolve-Path $p).Path } }
    throw '找不到 arduino-cli。请安装 arduino-cli 或用 -ArduinoCli 指定路径。'
}

$cli = Find-Cli -Hint $ArduinoCli
Write-Host "arduino-cli : $cli"

# ---------- 隔离数据目录 ----------
$srcData = Join-Path $env:LOCALAPPDATA 'Arduino15'
$isoData = Join-Path $env:TEMP 'c3can-acdata'

if (-not (Test-Path (Join-Path $srcData 'packages\esp32\hardware\esp32\3.3.12'))) {
    throw "未找到 esp32 核心 3.3.12（$srcData）。请先在 Arduino IDE 安装 ESP32 by Espressif。"
}

$coreDst = Join-Path $isoData 'packages\esp32\hardware\esp32\3.3.12'
if (-not (Test-Path (Join-Path $coreDst 'cores'))) {
    Write-Host '准备隔离数据目录（首次约需 1 分钟）...'
    New-Item -ItemType Directory -Force -Path (Split-Path $coreDst) | Out-Null
    Copy-Item -Recurse -Force (Join-Path $srcData 'packages\esp32\hardware\esp32\3.3.12') $coreDst
}

$toolsDst = Join-Path $isoData 'packages\esp32\tools'
New-Item -ItemType Directory -Force -Path $toolsDst | Out-Null
Get-ChildItem (Join-Path $srcData 'packages\esp32\tools') -Directory | ForEach-Object {
    $link = Join-Path $toolsDst $_.Name
    if (-not (Test-Path $link)) {
        New-Item -ItemType Junction -Path $link -Target $_.FullName | Out-Null
    }
}

# 注意：arduino-cli 的用户库目录是 <directories.user>/libraries
$userDir = Join-Path $isoData 'user'
$libsSrc = Join-Path $env:USERPROFILE 'Documents\Arduino\libraries'
$libsDst = Join-Path $userDir 'libraries'
New-Item -ItemType Directory -Force -Path $userDir | Out-Null
if (-not (Test-Path $libsDst)) {
    if (Test-Path $libsSrc) {
        New-Item -ItemType Junction -Path $libsDst -Target $libsSrc | Out-Null
    } else {
        New-Item -ItemType Directory -Force -Path $libsDst | Out-Null
    }
}

$cfgFile = Join-Path $isoData 'cli.yaml'
$lines = @(
    'directories:'
    ('  data: ' + ($isoData -replace [regex]::Escape('\'), '/'))
    ('  downloads: ' + ((Join-Path $isoData 'staging') -replace [regex]::Escape('\'), '/'))
    ('  user: ' + ($userDir -replace [regex]::Escape('\'), '/'))
)
Set-Content -Path $cfgFile -Value $lines -Encoding ascii

# ---------- 输出目录 ----------
if ([string]::IsNullOrWhiteSpace($OutputRoot)) {
    $OutputRoot = Join-Path $root 'firmware\build-out'
}
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$outDir = Join-Path $OutputRoot $stamp

# 每次构建会往 build-out 写几十 MB（elf/map），不清理会很快堆到 GB 级。
# 这里只保留最近 3 次，更早的自动删掉。
if (Test-Path $OutputRoot) {
    $old = @(Get-ChildItem $OutputRoot -Directory -ErrorAction SilentlyContinue |
             Sort-Object Name -Descending | Select-Object -Skip 3)
    foreach ($d in $old) {
        Remove-Item -Recurse -Force $d.FullName -ErrorAction SilentlyContinue
    }
    if ($old.Count) { Write-Host ("清理旧构建: " + $old.Count + " 个") }
}
# 稳定的编译缓存目录：跨次复用，增量编译快很多
$buildDir = Join-Path $root 'firmware\.build-cache'
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
$artDir = Join-Path $outDir 'artifacts'
New-Item -ItemType Directory -Force -Path $buildDir, $artDir | Out-Null

Write-Host "sketch      : $sketchDir"
Write-Host "fqbn        : $Fqbn"
Write-Host "output      : $outDir"
Write-Host ''

# ---------- 编译 ----------
$log = Join-Path $outDir 'compile.log'
$cliArgs = @('--config-file', $cfgFile, 'compile', '--fqbn', $Fqbn, '--build-path', $buildDir, '--output-dir', $artDir, '--warnings', 'all', $sketchDir)

& $cli @cliArgs 2>&1 | Tee-Object -FilePath $log
$code = $LASTEXITCODE

if ($code -ne 0) {
    Write-Host ''
    Write-Host "编译失败 (exit $code)。完整日志: $log" -ForegroundColor Red
    exit $code
}

Write-Host ''
Write-Host '编译成功。产物：' -ForegroundColor Green
Get-ChildItem $artDir | Select-Object Name, Length | Format-Table -AutoSize | Out-String | Write-Host

# ---------- 合并 bin ----------
# esptool 会把告警写到 stderr；在 EAP=Stop 下会被当成终止错误，这里临时放宽
$prevEap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'

$bin  = Get-ChildItem $artDir -Filter '*.ino.bin'            | Select-Object -First 1
$boot = Get-ChildItem $artDir -Filter '*.ino.bootloader.bin' | Select-Object -First 1
$part = Get-ChildItem $artDir -Filter '*.ino.partitions.bin' | Select-Object -First 1
$full = Join-Path $artDir 'C3CANAnalyzer.FULLFLASH.bin'

if ($bin -and $boot -and $part) {
    # 必须强制成标量：Get-ChildItem 可能返回 0 个或多个（多版本并存），
    # 直接管道给 Select-Object 有时仍留下数组，后面 & $esptool.Source 会报"无效对象"
    $esptool = @(Get-ChildItem (Join-Path $srcData 'packages\esp32\tools\esptool_py') -Recurse -Filter 'esptool.exe' -ErrorAction SilentlyContinue)[0]
    if (-not $esptool) {
        $esptool = @(Get-ChildItem (Join-Path $isoData 'packages\esp32\tools\esptool_py') -Recurse -Filter 'esptool.exe' -ErrorAction SilentlyContinue)[0]
    }
    # FileInfo 没有 .Source 属性（旧代码写成 $esptool.Source，展开成 $null，
    # & 直接报"无效对象"，于是合并永远失败）。这里统一取 FullName。
    $esptoolExe = if ($esptool) { $esptool.FullName } else { '' }
    if ($esptoolExe -and -not (Test-Path $esptoolExe)) { $esptoolExe = '' }
    if ($esptoolExe) {
        $verTxt = (& $esptoolExe version 2>&1) -join ' '
        $mergeCmd = if ($verTxt -match 'v5\.') { 'merge-bin' } else { 'merge_bin' }
        $margs = @('--chip', 'esp32c3', $mergeCmd, '-o', $full,
                   '--flash-mode', 'dio', '--flash-freq', '80m', '--flash-size', '4MB',
                   '0x0', $boot.FullName, '0x8000', $part.FullName, '0x10000', $bin.FullName)
        $mergeOut = (& $esptoolExe @margs 2>&1) -join [Environment]::NewLine
        if (-not (Test-Path $full)) {
            Write-Host '合并失败，esptool 输出：' -ForegroundColor Yellow
            Write-Host $mergeOut -ForegroundColor DarkGray
        }
    }
}

if (-not (Test-Path $full)) {
    $ardMerged = Get-ChildItem $artDir -Filter '*.ino.merged.bin' -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($ardMerged) {
        Copy-Item $ardMerged.FullName $full -Force
    }
}
if (Test-Path $full) {
    Write-Host ('一键烧录镜像: ' + $full) -ForegroundColor Green
}

# 同时留一份到 firmware/Final-Build，方便直接给 flash_download_tool 用
$fb = Join-Path $root 'firmware\Final-Build'
New-Item -ItemType Directory -Force -Path $fb | Out-Null
if (Test-Path $full) { Copy-Item $full (Join-Path $fb 'C3CANAnalyzer.FULLFLASH.bin') -Force }
if ($bin)  { Copy-Item $bin.FullName  (Join-Path $fb 'C3CANAnalyzer.app.bin') -Force }
Write-Host ('发布目录: ' + $fb) -ForegroundColor Green

$ErrorActionPreference = $prevEap

# ---------- 烧录 ----------
if (-not $NoFlash) {
    if ([string]::IsNullOrWhiteSpace($Port)) {
        $ports = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
                   Where-Object { $_.Name -match '\(COM\d+\)' -and $_.Name -match 'USB' } |
                   ForEach-Object { [regex]::Match($_.Name, 'COM\d+').Value } | Select-Object -Unique)
        if ($ports.Count -eq 1) { $Port = $ports[0] }
    }
    if ([string]::IsNullOrWhiteSpace($Port)) {
        Write-Host ''
        Write-Host '未指定 -Port 且无唯一 USB 串口，跳过烧录。用法：' -ForegroundColor Yellow
        Write-Host '  .\build.ps1 -Port COM17'
    } else {
        Write-Host ''
        Write-Host "烧录到 $Port ..." -ForegroundColor Cyan
        & $cli --config-file $cfgFile upload -p $Port --fqbn $Fqbn --input-dir $artDir $sketchDir 2>&1 | Tee-Object -FilePath (Join-Path $outDir 'upload.log') | Write-Host
        if ($LASTEXITCODE -ne 0) {
            Write-Host "烧录失败 (exit $LASTEXITCODE)，见 upload.log" -ForegroundColor Red
            exit $LASTEXITCODE
        }
        Write-Host '烧录完成。' -ForegroundColor Green
        if ($Monitor) {
            & $cli --config-file $cfgFile monitor -p $Port --config baudrate=921600
        }
    }
}

# arduino-cli 有时会在 sketch 目录下留一份 build/，几十 MB，顺手清掉
$sketchBuild = Join-Path $sketchDir 'build'
if (Test-Path $sketchBuild) { Remove-Item -Recurse -Force $sketchBuild -ErrorAction SilentlyContinue }

Write-Host ''
Write-Host "产物目录: $outDir"