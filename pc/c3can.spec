# -*- mode: python ; coding: utf-8 -*-
"""PyInstaller 打包配置。

产物：dist/C3CAN-Analyzer.exe（单文件，双击即用，无需装 Python）
"""
import sys
from pathlib import Path

block_cipher = None
here = Path(SPECPATH)

# 把所有 pc/*.py 作为隐藏导入，避免 PyInstaller 漏掉只在运行期 import 的模块
hidden = [
    "canlink", "decoder", "frames", "theme", "settings",
    "ui_trace", "ui_signals", "ui_stats", "ui_tx",
    "ui_gateway", "ui_sim", "ui_tools", "ui_console",
    "serial", "serial.tools", "serial.tools.list_ports",
    "tkinter", "tkinter.ttk", "tkinter.filedialog",
    "tkinter.messagebox", "tkinter.font", "tkinter.colorchooser",
]

a = Analysis(
    [str(here / "main.py")],
    pathex=[str(here)],
    binaries=[],
    datas=[],
    hiddenimports=hidden,
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    excludes=["numpy", "pandas", "matplotlib", "PIL", "scipy", "pytest"],
    win_no_prefer_redirects=False,
    win_private_assemblies=False,
    cipher=block_cipher,
    noarchive=False,
)
pyz = PYZ(a.pure, a.zipped_data, cipher=block_cipher)

exe = EXE(
    pyz,
    a.scripts,
    a.binaries,
    a.zipfiles,
    a.datas,
    [],
    name="C3CAN-Analyzer",
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=False,
    upx_exclude=[],
    runtime_tmpdir=None,
    console=False,          # 无黑框，纯 GUI
    disable_windowed_traceback=False,
    argv_emulation=False,
    target_arch=None,
    codesign_identity=None,
    entitlements_file=None,
    icon=str(here / "app.ico") if (here / "app.ico").exists() else None,
    version=str(here / "version_info.txt") if (here / "version_info.txt").exists() else None,
)