"""settings.py —— 记住上次用的配置，双击 exe 就能直接连上。

存到 %APPDATA%\\C3CAN-Analyzer\\settings.json，不写注册表，不污染工程目录。
任何读写失败都静默降级（配置损坏时用默认值，绝不因此打不开窗口）。
"""
from __future__ import annotations

import json
import os
from pathlib import Path
from typing import Any, Dict

APP_NAME = "C3CAN-Analyzer"

DEFAULTS: Dict[str, Any] = {
    "backend": "离线模拟 (t2can)",
    "port": "",
    "baud": "921600",
    "host": "192.168.4.1",
    "tcp_port": "3333",
    "autoconnect": True,
    "geometry": "1280x800",
    "last_dir": "",
}


def config_dir() -> Path:
    base = os.environ.get("APPDATA") or os.environ.get("XDG_CONFIG_HOME") or "."
    return Path(base) / APP_NAME


def config_path() -> Path:
    return config_dir() / "settings.json"


def load() -> Dict[str, Any]:
    data = dict(DEFAULTS)
    p = config_path()
    try:
        if p.is_file():
            raw = json.loads(p.read_text(encoding="utf-8"))
            if isinstance(raw, dict):
                for k, v in raw.items():
                    if k in DEFAULTS or k.startswith("_"):
                        data[k] = v
    except Exception:
        pass
    return data


def save(data: Dict[str, Any]) -> bool:
    try:
        d = config_dir()
        d.mkdir(parents=True, exist_ok=True)
        p = config_path()
        tmp = p.with_suffix(".tmp")
        tmp.write_text(json.dumps(data, ensure_ascii=False, indent=1),
                       encoding="utf-8")
        os.replace(tmp, p)
        return True
    except Exception:
        return False


def merged(**kw: Any) -> Dict[str, Any]:
    d = load()
    d.update({k: v for k, v in kw.items() if v is not None})
    return d
