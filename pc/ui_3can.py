"""ui_3can.py —— 3CAN 专属面板：三路拓扑 / 单路回环 / 三路隔离 / 台架自检

为什么单独开一页：
  * 两路 MCP2515（板载 + 新购模块）的判读标准与 TWAI 不同，混在"工具"里看不出谁是谁；
  * 3CAN 台架的核心问题是"三路都在跑，而且互不串线"，这需要一个能同时看三路的面；
  * 新装硬件的第一件事是单路回环（不接总线），必须一眼可达。

命令来源见 docs/PROTOCOL.md §2：
  !BUSINFO              拓扑速览
  !LOOP <bus>           单路控制器回环
  !BENCH <sec>[,profile] 3CAN 全量自检
  !XTAL <bus>,<hz>      改正 MCP 晶振认定
  !BUSUP [bitrate]      三路整体重建
"""
from __future__ import annotations

import json
import tkinter as tk
from tkinter import ttk
from typing import Any, Dict, List

import theme as T
from canlink import BENCH_OWN_ID

BUSES = ("A", "B", "C")
BUS_DUTY = {
    "A": "MCP2515 #1 · CHASSIS",
    "B": "MCP2515 #2 · BODY/VEH",
    "C": "TWAI · PARTY",
}


class ThreeCanPanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self._rows: Dict[str, Dict[str, Any]] = {}
        self._build()

    # ------------------------------------------------------------
    def _build(self) -> None:
        head = ttk.LabelFrame(self, text="三路拓扑")
        head.pack(side="top", fill="x", padx=8, pady=(8, 4))

        bar = ttk.Frame(head)
        bar.pack(side="top", fill="x", padx=6, pady=(6, 4))
        ttk.Button(bar, text="刷新拓扑", width=9,
                   command=self.refresh).pack(side="left")
        ttk.Button(bar, text="三路重建", width=9,
                   command=self._busup).pack(side="left", padx=3)
        ttk.Button(bar, text="3CAN 自检", style="Accent.TButton", width=11,
                   command=self._bench).pack(side="left", padx=(8, 3))
        ttk.Label(bar, text="时长 s").pack(side="left", padx=(8, 2))
        self.var_sec = tk.StringVar(value="20")
        ttk.Entry(bar, textvariable=self.var_sec, width=5).pack(side="left")
        self.lbl_mode = ttk.Label(bar, text="--", font=T.FONT_MONO,
                                  foreground=T.FG_DIM)
        self.lbl_mode.pack(side="right")

        cols = ("bus", "ctrl", "duty", "present", "enabled", "ok", "bitrate",
                "ref", "mode", "rx", "tx", "tec", "loop")
        self.tree = ttk.Treeview(head, columns=cols, show="headings", height=3)
        heads = (("bus", "路", 30), ("ctrl", "控制器", 78), ("duty", "用途", 150),
                 ("present", "在位", 40), ("enabled", "启用", 40), ("ok", "就绪", 40),
                 ("bitrate", "波特率", 62), ("ref", "参考时钟", 78),
                 ("mode", "模式", 62), ("rx", "RX", 60), ("tx", "TX", 60),
                 ("tec", "TEC", 38), ("loop", "回环", 50))
        for key, text, width in heads:
            self.tree.heading(key, text=text)
            self.tree.column(key, width=width, minwidth=26, stretch=(key == "duty"),
                             anchor="center" if key != "duty" else "w")
        self.tree.pack(side="top", fill="x", padx=6, pady=(0, 6))

        # ---- 单路回环 ----
        loop = ttk.LabelFrame(self, text="单路控制器回环（不接总线也能测）")
        loop.pack(side="top", fill="x", padx=8, pady=4)
        lrow = ttk.Frame(loop)
        lrow.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Label(lrow, text="只发一帧并从控制器内部收回：验 SPI / 控制器 / 位时序，"
                             "不依赖收发器与终端电阻").pack(side="left")
        lrow2 = ttk.Frame(loop)
        lrow2.pack(side="top", fill="x", padx=6, pady=(0, 6))
        for b in BUSES:
            ttk.Button(lrow2, text="回环 %s" % b, width=8,
                       command=lambda bb=b: self._loop(bb)).pack(side="left", padx=2)
        ttk.Label(lrow2, text="   MCP 晶振改判:", style="Dim.TLabel").pack(side="left")
        self.var_xtal_bus = tk.StringVar(value="B")
        ttk.Combobox(lrow2, textvariable=self.var_xtal_bus, width=3, state="readonly",
                     values=("A", "B")).pack(side="left", padx=2)
        self.var_xtal_hz = tk.StringVar(value="8000000")
        ttk.Combobox(lrow2, textvariable=self.var_xtal_hz, width=10, state="readonly",
                     values=("8000000", "16000000", "12000000")).pack(side="left", padx=2)
        ttk.Button(lrow2, text="应用", width=5,
                   command=self._xtal).pack(side="left", padx=2)

        # ---- 串线监视 ----
        cross = ttk.LabelFrame(self, text="串线监视（实时）")
        cross.pack(side="top", fill="x", padx=8, pady=4)
        ct = ttk.Frame(cross)
        ct.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Label(ct, text="每路专属 ID：").pack(side="left")
        for b in BUSES:
            ttk.Label(ct, text="%s=0x%03X" % (b, BENCH_OWN_ID[b]),
                      font=T.FONT_MONO).pack(side="left", padx=(0, 10))
        ttk.Button(ct, text="清零", width=5,
                   command=self._reset_cross).pack(side="left", padx=6)
        self.lbl_cross = ttk.Label(ct, text="串线事件 0", font=T.FONT_MONO,
                                   foreground=T.FG_DIM)
        self.lbl_cross.pack(side="left", padx=6)
        self.txt_cross = T.make_text(cross, height=4, wrap="none")
        self.txt_cross.configure(state="disabled")
        self.txt_cross.pack(side="top", fill="x", padx=6, pady=(0, 6))

        # ---- 结果 ----
        out = ttk.LabelFrame(self, text="结果")
        out.pack(side="top", fill="both", expand=True, padx=8, pady=(4, 8))
        self.txt = T.make_text(out, height=10, wrap="word")
        vsb = ttk.Scrollbar(out, orient="vertical", command=self.txt.yview)
        self.txt.configure(yscrollcommand=vsb.set, state="disabled")
        self.txt.pack(side="left", fill="both", expand=True, padx=(4, 0), pady=4)
        vsb.pack(side="right", fill="y", padx=(0, 4), pady=4)

        self.after(800, self._poll)

    # ------------------------------------------------------------
    def log(self, text: str) -> None:
        self.txt.configure(state="normal")
        self.txt.insert("end", text + "\n")
        self.txt.see("end")
        self.txt.configure(state="disabled")

    def clear(self) -> None:
        self.txt.configure(state="normal")
        self.txt.delete("1.0", "end")
        self.txt.configure(state="disabled")

    # ---- 动作 ----
    def refresh(self) -> None:
        self.app.link.send_businfo()

    def _busup(self) -> None:
        self.app.link.send_busup()

    def _bench(self) -> None:
        try:
            sec = max(3, min(120, int(self.var_sec.get())))
        except ValueError:
            sec = 20
        self.clear()
        self.log("3CAN 自检开始（%d 秒）：回环 → 三路隔离 → 流量 → 物理层" % sec)
        self.app.link.send_bench3(sec, "3can")

    def _loop(self, bus: str) -> None:
        self.log("— 回环 BUS %s —" % bus)
        self.app.link.send_loop(bus)

    def _xtal(self) -> None:
        try:
            hz = int(self.var_xtal_hz.get())
        except ValueError:
            return
        self.app.link.send_xtal(self.var_xtal_bus.get(), hz)

    def _reset_cross(self) -> None:
        self.app.link.crosstalk.clear()
        self.app.link.crosstalk_count = 0
        self._render_cross()

    # ---- 状态同步 ----
    def apply_stat(self, stat: Dict[str, Any]) -> None:
        buses = (stat or {}).get("buses") or []
        if not buses:
            return
        self.tree.delete(*self.tree.get_children())
        for b in buses:
            name = str(b.get("bus", "?"))[:1].upper()
            ref = b.get("ref_hz", 0) or 0
            ref_txt = ("%d MHz" % (int(ref) // 1000000)) if ref else "-"
            self.tree.insert("", "end", values=(
                name, b.get("drv", "-"), BUS_DUTY.get(name, ""),
                "是" if b.get("present") else "否",
                "是" if b.get("enabled", True) else "否",
                "是" if b.get("ok") else "否",
                int(b.get("bitrate", 0) or 0), ref_txt, b.get("mode", "-"),
                b.get("rx", 0), b.get("tx", 0), b.get("tec", 0),
                self._loop_state.get(name, "-")))
        mode = stat.get("can_mode") or "-"
        ready = stat.get("triple_ready")
        self.lbl_mode.configure(
            text="当前拓扑: %s  三路就绪: %s" % (mode, "是" if ready else "否"),
            foreground=T.OK if ready else T.WARN)

    _loop_state: Dict[str, str] = {}

    def _render_cross(self) -> None:
        link = self.app.link
        n = getattr(link, "crosstalk_count", 0)
        self.lbl_cross.configure(text="串线事件 %d" % n,
                                 foreground=T.ERR if n else T.FG_DIM)
        self.txt_cross.configure(state="normal")
        self.txt_cross.delete("1.0", "end")
        for src, seen, cid in list(getattr(link, "crosstalk", []))[-20:]:
            self.txt_cross.insert(
                "end", "路 %s 的专属 0x%03X 出现在路 %s —— 两路接同一条总线？\n"
                % (src, cid, seen))
        self.txt_cross.configure(state="disabled")

    def _poll(self) -> None:
        try:
            self._render_cross()
        finally:
            self.after(900, self._poll)

    # ---- 应答 ----
    def on_ack(self, cmd: str, obj: Any) -> None:
        if not isinstance(obj, dict):
            return
        if cmd == "!BUSINFO":
            self.log("— 三路拓扑 —")
            for line in str(obj.get("text") or "").splitlines():
                if line.strip():
                    self.log(line)
        elif cmd == "!LOOP":
            bus = str(obj.get("bus", "?"))
            ok = bool(obj.get("ok"))
            applicable = obj.get("applicable", True)
            if not applicable:
                self._loop_state[bus] = "无自环"
            else:
                self._loop_state[bus] = "通" if ok else "断"
            self.log("[BUS %s] 回环%s" % (bus, "通过" if ok else "未通过"))
            for line in str(obj.get("text") or "").splitlines():
                if line.strip():
                    self.log("   " + line)
            self.refresh()
        elif cmd == "!BENCH":
            self.clear()
            self.log("=== 3CAN 自检结果 %s ===" %
                     (obj.get("level") or "").upper())
            txt = obj.get("text") or ""
            for line in str(txt).splitlines():
                self.log(line)
            for b in obj.get("buses", []) or []:
                name = str(b.get("bus"))[:1]
                if b.get("loop_applicable", True) is False:
                    self._loop_state[name] = "无自环"
                else:
                    self._loop_state[name] = "通" if b.get("loopback") else "断"
            self.refresh()
        elif cmd == "!XTAL":
            self.log("[XTAL] BUS %s 晶振 %d → %d Hz  %s"
                     % (obj.get("bus"), obj.get("before", 0), obj.get("now", 0),
                        "ok" if obj.get("ok") else "失败"))
        elif cmd == "!BUSUP":
            self.log("— 三路重建完成（bitrate=%s）—" % obj.get("bitrate"))
            for line in str(obj.get("text") or "").splitlines():
                if line.strip():
                    self.log(line)


def bench_summary(obj: Any) -> str:
    """给状态栏/日志复用的单行摘要。"""
    if not isinstance(obj, dict):
        return str(obj)
    return ("%s 路 · RX %s · 串线 %s · %s"
            % (obj.get("active_buses"), obj.get("total_rx"),
               obj.get("crosstalk"), obj.get("verdict", "")))
