#Requires -Version 5.1
<#
.SYNOPSIS
  C3CAN-Analyzer 上位机一键打包
.DESCRIPTION
  在隔离的 .venv-build 里用 PyInstaller 打出单文件 exe，产物放到工程根目录。
  不会污染系统 Python，也不会动 esp32 的 Python 环境。
.PARAMETER Clean
  先删掉 .venv-build 重新装依赖
#>
[CmdletBinding()]
param(
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$pc = Join-Path $root 'pc'
$venv = Join-Path $root '.venv-build'
$venvPy = Join-Path $venv 'Scripts\python.exe'

if (-not (Test-Path (Join-Path $pc 'main.py'))) { throw "缺少 pc\main.py" }

# ---------- 准备隔离环境 ----------
if ($Clean -and (Test-Path $venv)) {
    Write-Host '清理旧打包环境…'
    Remove-Item -Recurse -Force $venv
}

if (-not (Test-Path $venvPy)) {
    Write-Host '创建打包环境（首次约 1-2 分钟）…'
    python -m venv $venv
    if ($LASTEXITCODE -ne 0) { throw '创建 venv 失败，请确认 python 在 PATH 里' }
}
Write-Host '安装打包依赖…'
& $venvPy -m pip install --quiet --upgrade pip
& $venvPy -m pip install --quiet pyinstaller pyserial
if ($LASTEXITCODE -ne 0) { throw 'pip 安装失败（检查网络）' }

# ---------- 图标 ----------
$ico = Join-Path $pc 'app.ico'
if (-not (Test-Path $ico)) {
    Write-Host '生成图标…'
    $mk = Join-Path $env:TEMP 'c3can_mkico.py'
    @'
from PIL import Image, ImageDraw
import math, sys
S = 256
img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
d.rounded_rectangle([8, 8, S-8, S-8], radius=44, fill=(17, 22, 28, 255),
                    outline=(45, 58, 72, 255), width=4)
ys = [86, 128, 170]
cols = [(126, 231, 135), (88, 166, 255), (240, 180, 41)]
for y, c in zip(ys, cols):
    d.line([(40, y), (216, y)], fill=c + (255,), width=6)
    d.ellipse([31, y-9, 49, y+9], fill=c + (255,))
    d.ellipse([207, y-9, 225, y+9], fill=c + (255,))
pts = [(x, 128 + int(26 * math.sin((x-52)/18.0))) for x in range(52, 204, 4)]
d.line(pts, fill=(230, 237, 243, 255), width=5)
img.save(sys.argv[1], sizes=[(16,16),(24,24),(32,32),(48,48),(64,64),(128,128),(256,256)])
'@ | Set-Content -Path $mk -Encoding utf8
    & $venvPy -m pip install --quiet pillow
    & $venvPy $mk $ico
}

# ---------- 打包 ----------
Write-Host ''
Write-Host '开始打包…' -ForegroundColor Cyan
Push-Location $pc
try {
    & $venvPy -m PyInstaller --noconfirm --clean (Join-Path $pc 'c3can.spec') 2>&1 |
        Tee-Object -FilePath (Join-Path $root 'build-exe.log')
    if ($LASTEXITCODE -ne 0) { throw "PyInstaller 失败，见 build-exe.log" }
} finally {
    Pop-Location
}

$out = Join-Path $pc 'dist\C3CAN-Analyzer.exe'
if (-not (Test-Path $out)) { throw "未生成 $out" }

$dest = Join-Path $root 'C3CAN-Analyzer.exe'
Copy-Item $out $dest -Force

$mb = [math]::Round((Get-Item $dest).Length / 1MB, 1)
Write-Host ''
Write-Host "打包完成: $dest  ($mb MB)" -ForegroundColor Green
Write-Host '双击即可运行，不需要安装 Python。'
