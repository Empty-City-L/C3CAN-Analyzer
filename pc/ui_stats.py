"""ui_stats.py —— 总线统计与 ID 汇总

- 每路总线：帧率（rx/tx）、占用率估算、错误计数（来自 @STAT）、TEC/REC
- 每 (bus,id)：计数、周期（EMA ms）、抖动（EMA 偏差）、DLC、最近数据、发送次数
- 两个表格都支持点表头排序

统计逻辑放在 IdTracker / BusLoadMeter 里，纯 Python，selftest 可直接调用。
"""
from __future__ import annotations

import time
import tkinter as tk
from dataclasses import dataclass
from tkinter import ttk
from typing import Any, Dict, List, Optional, Tuple

import decoder
from frames import DataFrame

# 每帧位数近似（含帧头/CRC/ACK/间隙），与固件 bus_core.cpp 的 130bit 估算对齐
BITS_PER_FRAME = 130


@dataclass
class IdEntry:
    bus: str = "A"
    can_id: int = 0
    count: int = 0
    tx_count: int = 0
    dlc: int = 0
    last_data: bytes = b""
    last_t_us: int = 0
    period_ms: float = 0.0
    jitter_ms: float = 0.0
    _first: bool = True
    count_at_reset: int = 0
    rate: float = 0.0
    rate_prev_count: int = 0
    rate_prev_t: float = 0.0

    @property
    def id_hex(self) -> str:
        return "%03X" % self.can_id

    @property
    def key(self) -> Tuple[str, int]:
        return (self.bus, self.can_id)


class IdTracker:
    """按 (bus,id) 统计周期/抖动/计数，与固件 idStatFeed 的 EMA 一致。"""

    def __init__(self) -> None:
        self.entries: Dict[Tuple[str, int], IdEntry] = {}
        self.total = 0

    def clear(self) -> None:
        self.entries.clear()
        self.total = 0

    def feed(self, f: DataFrame) -> None:
        key = (f.bus, f.can_id)
        e = self.entries.get(key)
        now = f.t_us / 1000.0
        if e is None:
            e = IdEntry(bus=f.bus, can_id=f.can_id)
            self.entries[key] = e
            e._first = True
        elif e.count and now > e.last_t_us / 1000.0:
            d = now - e.last_t_us / 1000.0
            if 0 < d < 60000:
                if e.period_ms <= 0:
                    e.period_ms = d
                else:
                    e.period_ms = (e.period_ms * 7 + d) / 8
                dev = abs(d - e.period_ms)
                e.jitter_ms = (e.jitter_ms * 7 + dev) / 8
        e.last_t_us = f.t_us
        e.count += 1
        e.dlc = f.dlc
        e.last_data = f.data
        if f.tx:
            e.tx_count += 1
        self.total += 1

    def feed_many(self, frames: List[DataFrame]) -> None:
        for f in frames:
            self.feed(f)

    def update_rates(self, now: float) -> None:
        for e in self.entries.values():
            if e.rate_prev_t <= 0:
                e.rate_prev_t = now
                e.rate_prev_count = e.count
                continue
            dt = now - e.rate_prev_t
            if dt >= 1.0:
                e.rate = (e.count - e.rate_prev_count) / dt
                e.rate_prev_t = now
                e.rate_prev_count = e.count

    def rows(self) -> List[IdEntry]:
        return list(self.entries.values())


class BusLoadMeter:
    """按 1s 滑动窗口估算各路总线的帧率与占用率。"""

    def __init__(self, bitrate: int = 500000) -> None:
        self.bitrate = bitrate
        self.counters: Dict[str, int] = {"A": 0, "B": 0, "C": 0}
        self.rates: Dict[str, float] = {"A": 0.0, "B": 0.0, "C": 0.0}
        self._prev: Dict[str, int] = {"A": 0, "B": 0, "C": 0}
        self._prev_t = time.monotonic()
        self.errors: Dict[str, Dict[str, int]] = {
            b: {"busOff": 0, "rxOverrun": 0, "txFail": 0} for b in ("A", "B", "C")}

    def feed(self, f: DataFrame) -> None:
        if f.bus in self.counters:
            self.counters[f.bus] += 1

    def update(self, now: Optional[float] = None) -> None:
        now = time.monotonic() if now is None else now
        dt = now - self._prev_t
        if dt < 0.5:
            return
        for b in self.counters:
            self.rates[b] = (self.counters[b] - self._prev[b]) / dt
            self._prev[b] = self.counters[b]
        self._prev_t = now

    def load_percent(self, bus: str) -> float:
        if not self.bitrate:
            return 0.0
        return min(100.0, self.rates.get(bus, 0.0) * BITS_PER_FRAME * 100.0 / self.bitrate)

    def apply_stat(self, stat: Dict[str, Any]) -> None:
        for b in stat.get("buses", []) or []:
            name = str(b.get("bus", "?"))[:1].upper()
            if name in self.errors:
                self.errors[name] = {
                    "busOff": int(b.get("busOff", 0) or 0),
                    "rxOverrun": int(b.get("rxOverrun", 0) or 0),
                    "txFail": int(b.get("txFail", 0) or 0),
                }
                br = int(b.get("bitrate", 0) or 0)
                if br:
                    self.bitrate = br


# ============================================================
#   面板
# ============================================================
class StatsPanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self.tracker = IdTracker()
        self.load = BusLoadMeter()
        self._sort_id: Tuple[str, bool] = ("count", True)
        self._last_refresh = 0.0
        self._build()

    def _build(self) -> None:
        top = ttk.Frame(self)
        top.pack(side="top", fill="x", padx=6, pady=4)
        ttk.Button(top, text="清零统计", width=10, command=self.clear).pack(side="left")
        ttk.Button(top, text="导出 ID 汇总", width=13,
                   command=self._export).pack(side="left", padx=4)
        ttk.Button(top, text="向设备请求 @STAT", width=16,
                   command=lambda: self.app.send_cmd("!STAT")).pack(side="left", padx=4)
        self.lbl = ttk.Label(top, text="", style="Dim.TLabel")
        self.lbl.pack(side="left", padx=10)

        # 总线概览
        bus_frame = ttk.LabelFrame(self, text="总线")
        bus_frame.pack(side="top", fill="x", padx=6, pady=(0, 4))
        cols = ("bus", "drv", "ok", "bitrate", "mode", "rxRate", "txRate", "load",
                "tec", "rec", "busOff", "rxOverrun", "txFail")
        bus_inner = ttk.Frame(bus_frame)
        bus_inner.pack(side="top", fill="x", padx=4, pady=4)
        self.tree_bus = ttk.Treeview(bus_inner, columns=cols, show="headings", height=3)
        heads = (("bus", "总线", 36), ("drv", "驱动", 74), ("ok", "状态", 40),
                 ("bitrate", "波特率", 62), ("mode", "模式", 52),
                 ("rxRate", "RX/s", 48), ("txRate", "TX/s", 48), ("load", "占用%", 48),
                 ("tec", "TEC", 36), ("rec", "REC", 36), ("busOff", "BusOff", 48),
                 ("rxOverrun", "溢出", 40), ("txFail", "发送失败", 52))
        for key, text, width in heads:
            self.tree_bus.heading(key, text=text)
            self.tree_bus.column(key, width=width, minwidth=26, stretch=False,
                                 anchor="center")
        bus_hsb = ttk.Scrollbar(bus_inner, orient="horizontal",
                                command=self.tree_bus.xview)
        self.tree_bus.configure(xscrollcommand=bus_hsb.set)
        self.tree_bus.pack(side="top", fill="x")
        bus_hsb.pack(side="top", fill="x")

        # ID 汇总
        id_frame = ttk.LabelFrame(self, text="ID 汇总（点表头排序）")
        id_frame.pack(side="top", fill="both", expand=True, padx=6, pady=(0, 6))
        id_inner = ttk.Frame(id_frame)
        id_inner.pack(side="top", fill="both", expand=True, padx=4, pady=4)
        cols2 = ("bus", "id", "name", "count", "rate", "period", "jitter", "dlc",
                 "tx", "data")
        self.tree_id = ttk.Treeview(id_inner, columns=cols2, show="headings")
        heads2 = (("bus", "总线", 36), ("id", "ID", 48), ("name", "报文名", 132),
                  ("count", "计数", 52), ("rate", "帧/秒", 50),
                  ("period", "周期ms", 54), ("jitter", "抖动ms", 54),
                  ("dlc", "DLC", 34), ("tx", "TX数", 44), ("data", "最近数据", 128))
        for key, text, width in heads2:
            self.tree_id.heading(key, text=text,
                                 command=lambda k=key: self._sort_by(k))
            self.tree_id.column(key, width=width, minwidth=36, stretch=(key == "name"),
                                anchor="center" if key not in ("name", "data") else "w")
        vsb = ttk.Scrollbar(id_inner, orient="vertical", command=self.tree_id.yview)
        hsb = ttk.Scrollbar(id_inner, orient="horizontal", command=self.tree_id.xview)
        self.tree_id.configure(yscrollcommand=vsb.set, xscrollcommand=hsb.set)
        self.tree_id.grid(row=0, column=0, sticky="nsew")
        vsb.grid(row=0, column=1, sticky="ns")
        hsb.grid(row=1, column=0, sticky="ew")
        id_inner.rowconfigure(0, weight=1)
        id_inner.columnconfigure(0, weight=1)

        self.after(500, self._refresh)

    # ------------------------------------------------------------
    def feed(self, frames: List[DataFrame]) -> None:
        self.tracker.feed_many(frames)
        for f in frames:
            self.load.feed(f)
        self.load.update()

    def apply_stat(self, stat: Dict[str, Any]) -> None:
        self.load.apply_stat(stat)
        self._render_bus(stat)

    def clear(self) -> None:
        self.tracker.clear()
        self.load = BusLoadMeter(self.load.bitrate)
        self.tree_id.delete(*self.tree_id.get_children())
        self.tree_bus.delete(*self.tree_bus.get_children())

    def _sort_by(self, key: str) -> None:
        cur_key, desc = self._sort_id
        self._sort_id = (key, not desc if cur_key == key else True)
        self._render_ids()

    def _render_bus(self, stat: Optional[Dict[str, Any]]) -> None:
        buses = []
        if stat:
            buses = stat.get("buses", []) or []
        if not buses:
            # 没有 @STAT 时用本地计数估算，明确标注为本地统计，避免误读成设备状态
            buses = [{"bus": b, "drv": "本地统计", "ok": None,
                      "bitrate": self.load.bitrate, "mode": "-",
                      "rxRate": int(round(self.load.rates.get(b, 0.0))), "txRate": 0,
                      "load": round(self.load.load_percent(b), 1),
                      "tec": 0, "rec": 0, "busOff": self.load.errors[b]["busOff"],
                      "rxOverrun": self.load.errors[b]["rxOverrun"],
                      "txFail": self.load.errors[b]["txFail"]} for b in ("A", "B", "C")]
        self.tree_bus.delete(*self.tree_bus.get_children())
        for b in buses:
            name = str(b.get("bus", "?"))[:1].upper()
            load = b.get("load")
            if isinstance(load, (int, float)) and load > 1000:
                load_txt = "%.1f" % (load / 10.0)      # 固件 load 是千分比
            elif isinstance(load, (int, float)):
                load_txt = "%.1f" % float(load)
            else:
                load_txt = "%.1f" % self.load.load_percent(name)
            ok = b.get("ok")
            ok_txt = "OK" if ok is True else ("NG" if ok is False else "本地")
            self.tree_bus.insert("", "end", values=(
                name, b.get("drv", "-"), ok_txt,
                b.get("bitrate", 0), b.get("mode", "-"),
                b.get("rxRate", int(self.load.rates.get(name, 0))),
                b.get("txRate", 0), load_txt,
                b.get("tec", 0), b.get("rec", 0), b.get("busOff", 0),
                b.get("rxOverrun", 0), b.get("txFail", 0)))

    def _render_ids(self) -> None:
        key, desc = self._sort_id
        rows = self.tracker.rows()

        def sort_key(e):
            if key == "name":
                msg = decoder.get_message(e.bus, e.can_id)
                return msg.name if msg else ""
            if key == "id":
                return e.can_id
            return getattr(e, key, 0)

        rows.sort(key=sort_key, reverse=desc)
        self.tree_id.delete(*self.tree_id.get_children())
        for e in rows[:400]:
            msg = decoder.get_message(e.bus, e.can_id)
            self.tree_id.insert("", "end", values=(
                e.bus, e.id_hex, msg.name if msg else "(未知)", e.count,
                "%.1f" % e.rate, "%.2f" % e.period_ms, "%.2f" % e.jitter_ms,
                e.dlc, e.tx_count, e.last_data.hex().upper()))
        self.lbl.configure(text="帧总数 %d · ID 数 %d" % (self.tracker.total, len(rows)))

    def _refresh(self) -> None:
        try:
            self.tracker.update_rates(time.monotonic())
            self._render_bus(self.app.link.last_stat or None)
            self._render_ids()
        except Exception:
            pass
        finally:
            self.after(700, self._refresh)

    def _export(self) -> None:
        from tkinter import filedialog
        path = filedialog.asksaveasfilename(
            title="导出 ID 汇总", defaultextension=".csv",
            filetypes=[("CSV", "*.csv"), ("所有文件", "*.*")])
        if not path:
            return
        import csv
        with open(path, "w", newline="", encoding="utf-8-sig") as fh:
            w = csv.writer(fh)
            w.writerow(("bus", "id", "name", "count", "rate", "period_ms",
                        "jitter_ms", "dlc", "tx_count", "last_data"))
            for e in self.tracker.rows():
                msg = decoder.get_message(e.bus, e.can_id)
                w.writerow((e.bus, e.id_hex, msg.name if msg else "", e.count,
                            "%.2f" % e.rate, "%.2f" % e.period_ms,
                            "%.2f" % e.jitter_ms, e.dlc, e.tx_count,
                            e.last_data.hex().upper()))
        self.app.set_status("ID 汇总已导出: %s" % path)
