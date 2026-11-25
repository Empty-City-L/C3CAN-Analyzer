"""ui_tools.py —— 物理层探测 / 波特率扫描 / 台架自检 / 快照

命令：
  !PROBE <bus>[,ms]     物理层探测（dominant / 极性 / 边沿数）
  !AUTOBAUD <bus>       波特率自动扫描
  !BENCH <sec>          台架自检（模拟 + 抓对端注入）
  !SNAP start|stop|dump 快照抓包
  !SPEED / !MODE / !FILTER 也放这里，属于链路配置
"""
from __future__ import annotations

import json
import queue
import threading
import tkinter as tk
from tkinter import messagebox, ttk
from typing import Any

import theme as T
from canlink import HttpApi

BITRATES = (125000, 250000, 500000, 1000000)
MODES = ("normal", "listen", "loopback", "oneshot")


class ToolsPanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self._snapshot_on = False
        self._http_q: "queue.Queue[tuple]" = queue.Queue()
        self._build()
        self.after(200, self._poll_http)

    def _build(self) -> None:
        # ---- 链路配置 ----
        cfg = ttk.LabelFrame(self, text="链路配置 (!SPEED / !MODE / !FILTER)")
        cfg.pack(side="top", fill="x", padx=8, pady=(6, 3))

        r1 = ttk.Frame(cfg)
        r1.pack(side="top", fill="x", padx=6, pady=3)
        ttk.Label(r1, text="总线").pack(side="left")
        self.var_bus = tk.StringVar(value="A")
        ttk.Combobox(r1, textvariable=self.var_bus, width=3, state="readonly",
                     values=("A", "B", "C")).pack(side="left", padx=(2, 8))
        ttk.Label(r1, text="波特率").pack(side="left")
        self.var_bitrate = tk.StringVar(value="500000")
        ttk.Combobox(r1, textvariable=self.var_bitrate, width=8, state="readonly",
                     values=tuple(str(b) for b in BITRATES)).pack(side="left", padx=(2, 4))
        ttk.Button(r1, text="应用", width=5,
                   command=self._apply_speed).pack(side="left")

        r1b = ttk.Frame(cfg)
        r1b.pack(side="top", fill="x", padx=6, pady=1)
        ttk.Label(r1b, text="模式").pack(side="left")
        self.var_mode = tk.StringVar(value="normal")
        ttk.Combobox(r1b, textvariable=self.var_mode, width=9, state="readonly",
                     values=MODES).pack(side="left", padx=(2, 4))
        ttk.Button(r1b, text="应用", width=5,
                   command=self._apply_mode).pack(side="left", padx=(0, 8))
        ttk.Button(r1b, text="启用该路", width=8,
                   command=lambda: self._apply_bus(True)).pack(side="left", padx=2)
        ttk.Button(r1b, text="隔离该路", width=8,
                   command=lambda: self._apply_bus(False)).pack(side="left", padx=2)

        r1c = ttk.Frame(cfg)
        r1c.pack(side="top", fill="x", padx=6, pady=(1, 3))
        ttk.Label(r1c, text="硬件滤波 ID").pack(side="left")
        self.var_fid = tk.StringVar(value="0")
        ttk.Entry(r1c, textvariable=self.var_fid, width=5).pack(side="left", padx=(2, 3))
        ttk.Label(r1c, text="掩码").pack(side="left")
        self.var_fmask = tk.StringVar(value="0")
        ttk.Entry(r1c, textvariable=self.var_fmask, width=5).pack(side="left", padx=(2, 3))
        ttk.Button(r1c, text="应用", width=5,
                   command=self._apply_filter).pack(side="left")

        ttk.Label(cfg, text="滤波 0/0 = 全通过；改波特率会重新初始化该路 CAN",
                  style="Dim.TLabel", wraplength=420, justify="left"
                  ).pack(side="top", anchor="w", padx=8, pady=(0, 4))

        # ---- 探测 ----
        probe = ttk.LabelFrame(self, text="物理层探测 (!PROBE)")
        probe.pack(side="top", fill="x", padx=8, pady=4)
        p1 = ttk.Frame(probe)
        p1.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Label(p1, text="总线").pack(side="left")
        self.var_pbus = tk.StringVar(value="A")
        ttk.Combobox(p1, textvariable=self.var_pbus, width=3, state="readonly",
                     values=("A", "B", "C")).pack(side="left", padx=(2, 6))
        ttk.Label(p1, text="时长ms").pack(side="left")
        self.var_pms = tk.StringVar(value="2500")
        ttk.Entry(p1, textvariable=self.var_pms, width=6).pack(side="left", padx=(2, 6))
        ttk.Button(p1, text="开始探测", style="Accent.TButton", width=9,
                   command=self._probe).pack(side="left")
        ttk.Button(p1, text="寄存器", width=7,
                   command=self._regs).pack(side="left", padx=(6, 2))
        ttk.Button(p1, text="SPI自检", width=7,
                   command=self._spitest).pack(side="left", padx=2)
        ttk.Label(p1, text="空台架无人 ACK 时 TEC 0→128 属正常",
                  style="Dim.TLabel").pack(side="left", padx=6)

        # ---- 自动波特率 ----
        ab = ttk.LabelFrame(self, text="波特率自动扫描 (!AUTOBAUD)")
        ab.pack(side="top", fill="x", padx=8, pady=4)
        a1 = ttk.Frame(ab)
        a1.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Label(a1, text="总线").pack(side="left")
        self.var_abus = tk.StringVar(value="A")
        ttk.Combobox(a1, textvariable=self.var_abus, width=4, state="readonly",
                     values=("A", "B", "C")).pack(side="left", padx=(2, 10))
        ttk.Button(a1, text="扫描 125k/250k/500k/1M", width=22,
                   command=self._autobaud).pack(side="left")

        # ---- 台架 ----
        bench = ttk.LabelFrame(self, text="台架自检 (!BENCH)")
        bench.pack(side="top", fill="x", padx=8, pady=4)
        b1 = ttk.Frame(bench)
        b1.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Label(b1, text="时长 s").pack(side="left")
        self.var_bench = tk.StringVar(value="20")
        ttk.Entry(b1, textvariable=self.var_bench, width=6).pack(side="left", padx=(2, 10))
        ttk.Button(b1, text="开始自检", style="Accent.TButton", width=9,
                   command=self._bench).pack(side="left")
        ttk.Label(b1, text="自检期间勿改模式", style="Dim.TLabel"
                  ).pack(side="left", padx=6)

        # ---- 快照 ----
        snap = ttk.LabelFrame(self, text="快照 (!SNAP)")
        snap.pack(side="top", fill="x", padx=8, pady=4)
        s1 = ttk.Frame(snap)
        s1.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Button(s1, text="开始", width=6,
                   command=lambda: self._snap("start")).pack(side="left")
        ttk.Button(s1, text="停止", width=6,
                   command=lambda: self._snap("stop")).pack(side="left", padx=3)
        ttk.Button(s1, text="导出", width=6,
                   command=lambda: self._snap("dump")).pack(side="left")
        self.lbl_snap = ttk.Label(s1, text="未抓包", style="Dim.TLabel")
        self.lbl_snap.pack(side="left", padx=10)

        # ---- HTTP（SoftAP 上的 REST 接口，全部在后台线程执行）----
        http = ttk.LabelFrame(self, text="HTTP API（后台线程，不阻塞界面）")
        http.pack(side="top", fill="x", padx=8, pady=4)
        h1 = ttk.Frame(http)
        h1.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Label(h1, text="主机").pack(side="left")
        self.var_http_host = tk.StringVar(value="192.168.4.1")
        ttk.Entry(h1, textvariable=self.var_http_host, width=13).pack(side="left",
                                                                     padx=(2, 4))
        ttk.Button(h1, text="status", width=7,
                   command=lambda: self._http("status")).pack(side="left", padx=2)
        ttk.Button(h1, text="ids", width=5,
                   command=lambda: self._http("ids")).pack(side="left", padx=2)
        ttk.Button(h1, text="health", width=7,
                   command=lambda: self._http("health")).pack(side="left", padx=2)
        ttk.Button(h1, text="clear", width=6,
                   command=lambda: self._http("clear")).pack(side="left", padx=2)
        self.lbl_http = ttk.Label(h1, text="", style="Dim.TLabel")
        self.lbl_http.pack(side="left", padx=4)

        # ---- 输出 ----
        out = ttk.LabelFrame(self, text="结果")
        out.pack(side="top", fill="both", expand=True, padx=8, pady=(4, 8))
        self.txt = T.make_text(out, height=6, wrap="word")
        vsb = ttk.Scrollbar(out, orient="vertical", command=self.txt.yview)
        self.txt.configure(yscrollcommand=vsb.set, state="disabled")
        self.txt.pack(side="left", fill="both", expand=True, padx=(4, 0), pady=4)
        vsb.pack(side="right", fill="y", padx=(0, 4), pady=4)

    # ------------------------------------------------------------
    def log(self, text: str) -> None:
        self.txt.configure(state="normal")
        self.txt.insert("end", text + "\n")
        self.txt.see("end")
        self.txt.configure(state="disabled")

    def clear_log(self) -> None:
        self.txt.configure(state="normal")
        self.txt.delete("1.0", "end")
        self.txt.configure(state="disabled")

    # ---- 链路 ----
    def _apply_speed(self) -> None:
        try:
            br = int(self.var_bitrate.get())
        except ValueError:
            return
        self.app.link.send_cmd("!SPEED,%s,%d" % (self.var_bus.get(), br))
        self.log("[SPEED] %s -> %d" % (self.var_bus.get(), br))

    def _apply_mode(self) -> None:
        self.app.link.send_cmd("!MODE,%s,%s" % (self.var_bus.get(), self.var_mode.get()))
        self.log("[MODE] %s -> %s" % (self.var_bus.get(), self.var_mode.get()))

    def _apply_bus(self, on: bool) -> None:
        """!BUS <bus>,on|off —— 隔离后该路不采集也不发送。"""
        bus = self.var_bus.get()
        self.app.link.send_cmd("!BUS,%s,%s" % (bus, "on" if on else "off"))
        self.log("[BUS] %s -> %s" % (bus, "启用" if on else "隔离"))

    def _apply_filter(self) -> None:
        try:
            fid = int(self.var_fid.get(), 16)
            fmask = int(self.var_fmask.get(), 16)
        except ValueError:
            messagebox.showerror("参数错误", "ID / 掩码必须是十六进制", parent=self)
            return
        self.app.link.send_cmd("!FILTER,%s,%X,%X" % (self.var_bus.get(), fid, fmask))
        self.log("[FILTER] %s id=%03X mask=%03X" % (self.var_bus.get(), fid, fmask))

    # ---- 探测 ----
    def _probe(self) -> None:
        bus = self.var_pbus.get()
        try:
            ms = int(self.var_pms.get())
        except ValueError:
            ms = 2500
        self.app.link.send_cmd("!PROBE,%s,%d" % (bus, ms))
        self.log("[PROBE] bus=%s ms=%d 已发送，等待 @ACK…" % (bus, ms))

    def _regs(self) -> None:
        """!REG —— 原始寄存器转储"""
        self.app.link.send_cmd("!REG,%s" % self.var_pbus.get())
        self.log("[REG] bus=%s 已请求" % self.var_pbus.get())

    def _spitest(self) -> None:
        """!SPITEST —— 逐位 SPI / 模式切换自检（会短暂破坏该路配置）"""
        bus = self.var_pbus.get()
        if not messagebox.askyesno("SPI 自检",
                                   "将对该路做 SPI 与 CONFIG 模式逐位自检，"
                                   "结束后自动按原波特率重建。继续？", parent=self):
            return
        self.app.link.send_cmd("!SPITEST,%s" % bus)
        self.log("[SPITEST] bus=%s 已开始" % bus)

    def _autobaud(self) -> None:
        bus = self.var_abus.get()
        self.app.link.send_cmd("!AUTOBAUD,%s" % bus)
        self.log("[AUTOBAUD] bus=%s 已开始扫描…" % bus)

    def _bench(self) -> None:
        try:
            sec = int(self.var_bench.get())
        except ValueError:
            sec = 20
        self.app.link.send_cmd("!BENCH,%d" % sec)
        self.log("[BENCH] %d 秒自检开始…" % sec)

    def _snap(self, act: str) -> None:
        self.app.link.send_cmd("!SNAP,%s" % act)
        self._snapshot_on = act == "start"
        self.lbl_snap.configure(text={"start": "抓包中…", "stop": "已停止",
                                      "dump": "已导出"}.get(act, act))
        self.log("[SNAP] %s" % act)

    # ---- HTTP（线程 + 队列，UI 只做 after 轮询）----
    def _http(self, what: str) -> None:
        host = self.var_http_host.get().strip() or "192.168.4.1"
        self.lbl_http.configure(text="请求中…")
        self.log("[HTTP] %s %s" % (what.upper(), host))

        def worker() -> None:
            try:
                api = HttpApi(host, timeout=3.0)
                if what == "clear":
                    result = api.clear()
                else:
                    result = getattr(api, what)()
                self._http_q.put(("ok", what, result))
            except Exception as exc:  # 网络错误只上报，不抛到主线程
                self._http_q.put(("err", what, "%s: %s" % (type(exc).__name__, exc)))

        threading.Thread(target=worker, daemon=True, name="http-" + what).start()

    def _poll_http(self) -> None:
        try:
            while True:
                kind, what, payload = self._http_q.get_nowait()
                if kind == "ok":
                    self.lbl_http.configure(text="完成")
                    text = payload if isinstance(payload, str) else \
                        json.dumps(payload, ensure_ascii=False)
                    self.log("[HTTP %s] %s" % (what, text[:1500]))
                else:
                    self.lbl_http.configure(text="失败")
                    self.log("[HTTP %s] 失败 %s" % (what, payload))
        except queue.Empty:
            pass
        finally:
            self.after(200, self._poll_http)

    # ---- 结果回填 ----
    def on_ack(self, cmd: str, obj: Any) -> None:
        if cmd == "!PROBE" and isinstance(obj, dict):
            # 固件返回：text / verdict / level / frames / noise / tecBefore / tecAfter / rec / sent
            lvl = (obj.get("level") or "").upper()
            self.log("[PROBE %s] bus=%s 帧=%s 噪声=%s TEC %s->%s REC=%s sent=%s"
                     % (lvl, obj.get("bus", "?"), obj.get("frames"),
                        obj.get("noise"), obj.get("tecBefore"),
                        obj.get("tecAfter"), obj.get("rec"), obj.get("sent")))
            if obj.get("verdict"):
                self.log("   判定: %s" % obj.get("verdict"))
            txt = obj.get("text")
            if txt:
                for line in str(txt).splitlines():
                    if line.strip():
                        self.log("   " + line)
        elif cmd == "!AUTOBAUD" and isinstance(obj, dict):
            best = obj.get("best") or 0
            if best:
                self.log("[AUTOBAUD 命中] %d bps" % best)
            else:
                self.log("[AUTOBAUD] 全部未命中 —— 检查接线 / 终端电阻 / 对端供电")
            for r in obj.get("results", []) or []:
                self.log("   %8s bps  帧=%s  %s"
                         % (r.get("bitrate"), r.get("frames"),
                            "命中" if r.get("hit") else ""))
        elif cmd == "!BENCH" and isinstance(obj, dict):
            self.log("[BENCH %s] %s"
                     % ((obj.get("level") or "").upper(),
                        obj.get("verdict", "?")))
            rx = obj.get("rx") or {}
            self.log("   收帧增量 A=%s B=%s C=%s"
                     % (rx.get("A"), rx.get("B"), rx.get("C")))
            hits = obj.get("hits") or {}
            self.log("   对端注入 0x39B=%s 0x293=%s 0x334=%s 0x249=%s 0x3FD=%s"
                     % (hits.get("39B"), hits.get("293"), hits.get("334"),
                        hits.get("249"), hits.get("3FD")))
            self.log("   通过: %s" % (", ".join(obj.get("pass", []) or []) or "无"))
            self.log("   失败: %s" % (", ".join(obj.get("fail", []) or []) or "无"))
        elif cmd == "!SNAP" and isinstance(obj, dict):
            self.log("[SNAP] %s 帧=%s" % (obj.get("act", "?"), obj.get("frames", "?")))
        elif cmd in ("!REG", "!SPITEST") and isinstance(obj, dict):
            txt = obj.get("text") or self._fmt(obj)
            for line in str(txt).splitlines():
                if line.strip():
                    self.log("   " + line)
        elif cmd in ("!SPEED", "!MODE", "!FILTER", "!BUS"):
            self.log("[%s] %s" % (cmd, self._fmt(obj)))

    @staticmethod
    def _fmt(obj: Any) -> str:
        if isinstance(obj, dict):
            return " ".join("%s=%s" % (k, v) for k, v in obj.items())
        return str(obj)