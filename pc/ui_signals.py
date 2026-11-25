"""ui_signals.py —— 信号曲线（Canvas 自绘，最多 4 条）

特性：时间窗（5/10/30/60s）、Y 轴自适应、图例、游标读数（十字准线 + 数值）、
      暂停 / 清空 / 选择信号（按 (bus,id).signal 组合）。
不依赖 matplotlib：全部用 create_line / create_text 绘制。
"""
from __future__ import annotations

import tkinter as tk
from collections import deque
from dataclasses import dataclass, field
from tkinter import ttk
from typing import Deque, Dict, List, Optional, Tuple

import decoder
import theme as T
from frames import DataFrame

MAX_CURVES = 4
MAX_POINTS = 3000

# 默认 4 条曲线：AP 状态机 / 两路 EPAS 扭矩 / 车速（t2can 演示都覆盖）
DEFAULT_CHOICES = [
    "A 0x399 DAS_status.DAS_autopilotState",
    "C 0x370 EPAS3P_sysStatus.EPAS3P_torsionBarTorque",
    "C 0x257 DI_speed.DI_uiSpeed",
    "C 0x2B9 DAS_control.DAS_setSpeed",
]


@dataclass
class Series:
    bus: str
    can_id: int
    signal: str
    label: str
    color: str
    unit: str = ""
    points: Deque[Tuple[float, float]] = field(default_factory=lambda: deque(maxlen=MAX_POINTS))

    @property
    def key(self) -> Tuple[str, int, str]:
        return (self.bus, self.can_id, self.signal)

    def add(self, t: float, v: float) -> None:
        self.points.append((t, v))

    def last(self) -> Optional[Tuple[float, float]]:
        return self.points[-1] if self.points else None


class SignalPanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self.series: List[Series] = []
        self.paused = False
        self.window_s = 10.0
        self._t_latest = 0.0
        self._cursor: Optional[Tuple[int, int]] = None
        self._build()

    # ------------------------------------------------------------
    def _build(self) -> None:
        top = ttk.Frame(self)
        top.pack(side="top", fill="x", padx=6, pady=4)

        ttk.Label(top, text="时间窗").pack(side="left")
        self.var_win = tk.StringVar(value="10 s")
        cbw = ttk.Combobox(top, textvariable=self.var_win, width=7, state="readonly",
                           values=("5 s", "10 s", "30 s", "60 s", "120 s"))
        cbw.pack(side="left", padx=(2, 10))
        cbw.bind("<<ComboboxSelected>>", self._on_window)

        self.btn_pause = ttk.Button(top, text="暂停", width=6, command=self.toggle_pause)
        self.btn_pause.pack(side="left")
        ttk.Button(top, text="清空", width=6, command=self.clear).pack(side="left", padx=4)
        ttk.Button(top, text="自动缩放", width=9,
                   command=self._autoscale_now).pack(side="left", padx=(0, 10))
        self.var_grid = tk.BooleanVar(value=True)
        ttk.Checkbutton(top, text="网格", variable=self.var_grid,
                        command=self.redraw).pack(side="left")

        # 曲线选择器：2 行 x 2 列，避免窄窗口下被挤出可视区
        sel = ttk.Frame(self)
        sel.pack(side="top", fill="x", padx=6, pady=(0, 4))
        choices = sorted(set(DEFAULT_CHOICES + decoder.signal_labels()))
        for i in range(MAX_CURVES):
            row = ttk.Frame(sel)
            row.grid(row=i // 2, column=i % 2, sticky="ew", padx=(0, 8), pady=1)
            ttk.Label(row, text="曲线%d" % (i + 1), foreground=T.CURVE_COLORS[i],
                      width=6).pack(side="left")
            var = tk.StringVar(value=DEFAULT_CHOICES[i] if i < len(DEFAULT_CHOICES) else "")
            cb = ttk.Combobox(row, textvariable=var, width=26, state="readonly",
                              values=["(无)"] + choices)
            cb.pack(side="left", fill="x", expand=True)
            cb.bind("<<ComboboxSelected>>",
                    lambda e, idx=i: self._apply_all())
            cb.bind("<Return>", lambda e, idx=i: self._apply_all())
            setattr(self, "var_sel%d" % i, var)
            setattr(self, "cb_sel%d" % i, cb)
        sel.columnconfigure(0, weight=1)
        sel.columnconfigure(1, weight=1)
        ttk.Button(sel, text="应用", command=self._apply_all).grid(
            row=0, column=2, rowspan=2, padx=(2, 0))

        self.canvas = T.make_canvas(self)
        self.canvas.pack(side="top", fill="both", expand=True, padx=6, pady=(0, 4))
        self.canvas.bind("<Configure>", lambda e: self.redraw())
        self.canvas.bind("<Motion>", self._on_motion)
        self.canvas.bind("<Leave>", self._on_leave)

        self.lbl_read = ttk.Label(self, text="游标：--", style="Dim.TLabel",
                                  font=T.FONT_MONO)
        self.lbl_read.pack(side="bottom", anchor="w", padx=8, pady=(0, 4))

        self._apply_all(initial=True)

    # ------------------------------------------------------------
    def _on_window(self, _evt=None) -> None:
        try:
            self.window_s = float(self.var_win.get().split()[0])
        except (ValueError, IndexError):
            self.window_s = 10.0
        self.redraw()

    def toggle_pause(self) -> None:
        self.paused = not self.paused
        self.btn_pause.configure(text="继续" if self.paused else "暂停")

    def clear(self) -> None:
        for s in self.series:
            s.points.clear()
        self.redraw()

    def _autoscale_now(self) -> None:
        self.redraw()

    # ------------------------------------------------------------
    def _on_select(self, idx: int, var: tk.StringVar) -> None:
        self._apply_all()

    def _apply_all(self, initial: bool = False) -> None:
        new: List[Series] = []
        for i in range(MAX_CURVES):
            var: tk.StringVar = getattr(self, "var_sel%d" % i)
            label = var.get().strip()
            if not label or label == "(无)":
                continue
            parsed = decoder.parse_label(label)
            if parsed is None:
                continue
            bus, cid, sig_name = parsed
            msg = decoder.get_message(bus, cid)
            unit = ""
            if msg is not None:
                s = msg.signal(sig_name)
                if s is not None:
                    unit = s.unit
            ser = Series(bus=bus, can_id=cid, signal=sig_name, label=label,
                         color=T.CURVE_COLORS[i], unit=unit)
            # 尽量保留原有历史
            for old in self.series:
                if old.key == ser.key:
                    ser.points = old.points
                    break
            new.append(ser)
        self.series = new[:MAX_CURVES]
        self.redraw()

    # ------------------------------------------------------------
    def feed(self, frames: List[DataFrame]) -> None:
        if self.paused or not self.series:
            if self.series and frames:
                self._t_latest = max(self._t_latest, frames[-1].t_us / 1e6)
            return
        by_key: Dict[Tuple[str, int], List[Series]] = {}
        for s in self.series:
            by_key.setdefault((s.bus, s.can_id), []).append(s)
        for f in frames:
            lst = by_key.get((f.bus, f.can_id))
            if not lst:
                continue
            t = f.t_us / 1e6
            self._t_latest = max(self._t_latest, t)
            data = f.data + bytes(max(0, 8 - len(f.data)))
            for s in lst:
                val = decoder.value_of(data, s.bus, s.can_id, s.signal)
                if val is not None:
                    s.add(t, float(val))
        self._prune()
        self.redraw()

    def _prune(self) -> None:
        tmin = self._t_latest - self.window_s * 3
        for s in self.series:
            while s.points and s.points[0][0] < tmin:
                s.points.popleft()

    # ------------------------------------------------------------
    def redraw(self) -> None:
        c = self.canvas
        c.delete("all")
        w = max(50, c.winfo_width())
        h = max(50, c.winfo_height())
        pad_l, pad_r, pad_t, pad_b = 62, 12, 22, 26
        x0, y0 = pad_l, pad_t
        x1, y1 = w - pad_r, h - pad_b
        if x1 <= x0 + 10 or y1 <= y0 + 10:
            return

        t_end = self._t_latest if self._t_latest else 1.0
        t_start = t_end - self.window_s
        if t_start <= 0:
            t_start = 0.0

        # ---- Y 轴范围 ----
        vals: List[float] = []
        for s in self.series:
            for t, v in s.points:
                if t_start <= t <= t_end:
                    vals.append(v)
        if vals:
            lo, hi = min(vals), max(vals)
        else:
            lo, hi = 0.0, 1.0
        if abs(hi - lo) < 1e-9:
            lo -= 1.0
            hi += 1.0
        margin = (hi - lo) * 0.12
        lo -= margin
        hi += margin

        def sx(t: float) -> float:
            return x0 + (t - t_start) / max(1e-9, (t_end - t_start)) * (x1 - x0)

        def sy(v: float) -> float:
            return y1 - (v - lo) / max(1e-9, (hi - lo)) * (y1 - y0)

        # ---- 背景与边框 ----
        c.create_rectangle(x0, y0, x1, y1, outline=T.GRID, fill=T.BG_INPUT)
        if self.var_grid.get():
            for i in range(1, 10):
                gx = x0 + (x1 - x0) * i / 10.0
                c.create_line(gx, y0, gx, y1, fill=T.GRID, dash=(2, 4))
            for i in range(1, 6):
                gy = y0 + (y1 - y0) * i / 6.0
                c.create_line(x0, gy, x1, gy, fill=T.GRID, dash=(2, 4))

        # ---- 坐标刻度 ----
        for i in range(6):
            v = lo + (hi - lo) * i / 5.0
            gy = sy(v)
            c.create_text(x0 - 6, gy, text=("" if abs(v) < 1e-12 else "%.4g" % v),
                          anchor="e", fill=T.FG_DIM, font=T.FONT_MONO_S)
        for i in range(6):
            t = t_start + (t_end - t_start) * i / 5.0
            gx = sx(t)
            c.create_text(gx, y1 + 12, text="%.1f" % t, fill=T.FG_DIM, font=T.FONT_MONO_S)
        c.create_text((x0 + x1) / 2, h - 4, text="时间 (s)", fill=T.FG_DIM,
                      font=T.FONT_MONO_S)

        # ---- 曲线 ----
        for s in self.series:
            pts = [(t, v) for t, v in s.points if t_start <= t <= t_end]
            if len(pts) < 2:
                if pts:
                    px, py = sx(pts[0][0]), sy(pts[0][1])
                    c.create_oval(px - 2, py - 2, px + 2, py + 2, fill=s.color,
                                  outline="")
                continue
            coords: List[float] = []
            for t, v in pts:
                coords.extend((sx(t), sy(v)))
            c.create_line(*coords, fill=s.color, width=1.5, smooth=False)

        # ---- 图例（左上纵向堆叠，避免长名互相压盖）----
        ly = y0 + 8
        for s in self.series:
            last = s.last()
            txt = s.label.split(" ", 1)[-1] if " " in s.label else s.label
            if len(txt) > 52:
                txt = txt[:52] + "…"
            tail = ("%.4g %s" % (last[1], s.unit)) if last else "--"
            c.create_rectangle(x0 + 6, ly - 4, x0 + 16, ly + 2, fill=s.color, outline="")
            c.create_text(x0 + 20, ly - 1, text="%s = %s" % (txt, tail), anchor="w",
                          fill=s.color, font=T.FONT_MONO_S)
            ly += 13

        # ---- 游标 ----
        if self._cursor and x0 <= self._cursor[0] <= x1:
            cx = self._cursor[0]
            c.create_line(cx, y0, cx, y1, fill=T.ACCENT, dash=(3, 3))
            t_at = t_start + (cx - x0) / max(1e-9, (x1 - x0)) * (t_end - t_start)
            parts = ["t=%.3fs" % t_at]
            for s in self.series:
                best: Optional[Tuple[float, float]] = None
                for t, v in s.points:
                    if best is None or abs(t - t_at) < abs(best[0] - t_at):
                        best = (t, v)
                if best:
                    parts.append("%s=%.4g" % (s.signal.split("_")[-1], best[1]))
                    py = sy(best[1])
                    if y0 <= py <= y1:
                        c.create_oval(cx - 3, py - 3, cx + 3, py + 3,
                                      outline=s.color, width=2)
            if t_at >= t_start:
                self.lbl_read.configure(text="游标： " + "   ".join(parts))
        else:
            info = "时间窗 %.0fs   采样点 %d" % (
                self.window_s, sum(len(s.points) for s in self.series))
            self.lbl_read.configure(text="游标： --    " + info)

    def _on_motion(self, evt) -> None:
        self._cursor = (evt.x, evt.y)
        self.redraw()

    def _on_leave(self, _evt) -> None:
        self._cursor = None
        self.redraw()
