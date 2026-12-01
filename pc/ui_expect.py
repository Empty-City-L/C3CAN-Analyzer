"""ui_expect.py —— 验收判读面板（!EXP / /api/expect）

为什么单独开一页：
  * 分析仪原来只会"发命令 + 打日志"，判据全在文档里，要人肉对着表格看；
  * P4 固件每个功能都是"有帧进来 + 有帧回出去"的因果链，链上任何一环断了
    表现都一样（对端页面不动），靠猜要试很多轮。

这一页把判据变成可执行清单：选场景 -> 引擎被动观察 -> 逐项 PASS/FAIL/PENDING
-> FAIL 项直接给"下一步查什么"。

命令来源见 docs/PROTOCOL.md §2：
  !EXP                 出当前判定
  !EXP,<scene>         切场景并重新计时（ap / r79 / tlssc / lighting / blink / all）
  !EXP,reset           只清计数
"""
from __future__ import annotations

import tkinter as tk
from tkinter import ttk
from typing import Any, Dict, List

import theme as T

SCENES = (
    ("off", "未选择"),
    ("ap", "AP 门控 · 0x399 state 3..6"),
    ("r79", "R79 · 0x3FD mux1 模板 + 回发"),
    ("tlssc", "TLSSC · 0x331 d0 低6位=0x1B"),
    ("lighting", "灯光四项 · 手势 + 出口帧"),
    ("blink", "Auto Blinker · 0x24A 行为位"),
    ("all", "全部"),
)

STATUS_STYLE = {
    "PASS": (T.OK, "通过"),
    "FAIL": (T.ERR, "失败"),
    "PENDING": (T.WARN, "待定"),
    "SKIP": (T.FG_DIM, "跳过"),
}


class ExpectPanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self._data: Dict[str, Any] = {}
        self._auto = tk.BooleanVar(value=True)
        self._timer = None
        self._build()
        self._tick()

    # ------------------------------------------------------------
    def _build(self) -> None:
        head = ttk.LabelFrame(self, text="验收判读 —— 把文档里的判据变成可执行清单")
        head.pack(side="top", fill="x", padx=8, pady=(8, 4))

        row = ttk.Frame(head)
        row.pack(side="top", fill="x", padx=6, pady=(6, 2))
        ttk.Label(row, text="场景").pack(side="left")
        self.var_scene = tk.StringVar(value=SCENES[0][0])
        self.cb_scene = ttk.Combobox(
            row, textvariable=self.var_scene, width=26, state="readonly",
            values=[label for _key, label in SCENES])
        self.cb_scene.current(0)
        self.cb_scene.pack(side="left", padx=6)

        ttk.Button(row, text="开始判读", style="Accent.TButton", width=9,
                   command=self.start).pack(side="left", padx=2)
        ttk.Button(row, text="重新计时", width=8,
                   command=self.reset).pack(side="left", padx=2)
        ttk.Button(row, text="立即刷新", width=8,
                   command=self.refresh).pack(side="left", padx=2)
        ttk.Checkbutton(row, text="自动刷新 1s", variable=self._auto,
                        command=self._on_auto).pack(side="left", padx=(10, 2))

        self.lbl_verdict = ttk.Label(row, text="判定 —", font=T.FONT_UI_B,
                                     foreground=T.FG_DIM)
        self.lbl_verdict.pack(side="right")
        self.lbl_time = ttk.Label(row, text="已观察 0 s", font=T.FONT_MONO,
                                  foreground=T.FG_DIM)
        self.lbl_time.pack(side="right", padx=(0, 10))

        self.lbl_desc = ttk.Label(head, text="选一个场景后点「开始判读」——"
                                             "引擎被动观察总线，不发任何帧。",
                                  style="Dim.TLabel", wraplength=760, justify="left")
        self.lbl_desc.pack(side="top", fill="x", padx=8, pady=(0, 6))

        # ---- 明细表 ----
        mid = ttk.LabelFrame(self, text="判读明细")
        mid.pack(side="top", fill="both", expand=True, padx=8, pady=4)
        cols = ("status", "bus", "id", "kind", "label", "measured", "required")
        self.tree = ttk.Treeview(mid, columns=cols, show="headings", height=10)
        heads = (("status", "判定", 62), ("bus", "路", 28), ("id", "ID", 56),
                 ("kind", "类型", 66), ("label", "项目", 210),
                 ("measured", "实测", 120), ("required", "必需", 44))
        for key, text, width in heads:
            self.tree.heading(key, text=text)
            self.tree.column(key, width=width, minwidth=24,
                             stretch=(key == "label"),
                             anchor="w" if key == "label" else "center")
        for st, (color, _cn) in STATUS_STYLE.items():
            self.tree.tag_configure(st, foreground=color)
        vsb = ttk.Scrollbar(mid, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=vsb.set)
        self.tree.pack(side="left", fill="both", expand=True, padx=(4, 0), pady=4)
        vsb.pack(side="right", fill="y", padx=(0, 4), pady=4)

        # ---- 修复方向 ----
        hint = ttk.LabelFrame(self, text="修复方向（只列 FAIL 项）")
        hint.pack(side="top", fill="x", padx=8, pady=4)
        self.txt_hint = T.make_text(hint, height=5, wrap="word")
        self.txt_hint.configure(state="disabled")
        self.txt_hint.pack(side="top", fill="x", padx=4, pady=4)

        # ---- 一键流程 ----
        demo = ttk.LabelFrame(self, text="一键跑完整流程")
        demo.pack(side="top", fill="x", padx=8, pady=(4, 8))
        drow = ttk.Frame(demo)
        drow.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Button(drow, text="① 开 P4CAN 模拟 + AP 判读", width=26,
                   command=self.demo_ap).pack(side="left", padx=2)
        ttk.Button(drow, text="② 切灯光判读 + 触发爆闪", width=26,
                   command=self.demo_light).pack(side="left", padx=2)
        ttk.Button(drow, text="停止模拟", width=9,
                   command=self.demo_stop).pack(side="left", padx=2)
        ttk.Label(demo, text="顺序：P4 车型先设成标准 3/Y 拓扑（BODY + CHASSIS + PARTY），"
                             "接好三根线，再点 ①。判读 PASS 表示这条因果链通了"
                             "（帧到位 + 载荷位对），不代表车上功能一定生效。",
                  style="Dim.TLabel", wraplength=760, justify="left"
                  ).pack(side="top", fill="x", padx=8, pady=(0, 6))

    # ------------------------------------------------------------
    def _scene_key(self) -> str:
        idx = self.cb_scene.current()
        return SCENES[idx][0] if 0 <= idx < len(SCENES) else "off"

    def start(self) -> None:
        key = self._scene_key()
        self.app.link.send_cmd("!EXP,%s" % key)
        self.app.set_status("验收判读：%s" % key)

    def reset(self) -> None:
        self.app.link.send_cmd("!EXP,reset")

    def refresh(self) -> None:
        self.app.link.send_cmd("!EXP")

    def _on_auto(self) -> None:
        if not self._auto.get() and self._timer is not None:
            self.after_cancel(self._timer)
            self._timer = None

    def _tick(self) -> None:
        try:
            if self._auto.get() and self.app.link.backend is not None:
                self.refresh()
        finally:
            self._timer = self.after(1000, self._tick)

    # ---- 一键流程 ----
    def demo_ap(self) -> None:
        self.app.link.send_cmd("!SIM,p4can")
        self.app.link.sim_set(ap=5, speed=60, gear=4)
        self.cb_scene.set(SCENES[1][1])
        self.start()

    def demo_light(self) -> None:
        self.cb_scene.set(SCENES[4][1])
        self.start()
        self.app.link.sim_set(light="strobe")

    def demo_stop(self) -> None:
        self.app.link.send_cmd("!SIM,off")

    # ---- 渲染 ----
    def apply_expect(self, d: Any) -> None:
        if not isinstance(d, dict):
            return
        self._data = d
        verdict = ("PASS" if d.get("ok")
                   else ("FAIL" if d.get("fail")
                         else ("PENDING" if d.get("pending") else "—")))
        color = {"PASS": T.OK, "FAIL": T.ERR, "PENDING": T.WARN}.get(verdict, T.FG_DIM)
        self.lbl_verdict.configure(text="判定 %s  通过 %s / 失败 %s / 待定 %s"
                                        % (verdict, d.get("pass", 0),
                                           d.get("fail", 0), d.get("pending", 0)),
                                   foreground=color)
        self.lbl_time.configure(
            text="已观察 %.0f s" % ((d.get("elapsedMs") or 0) / 1000.0))
        self.lbl_desc.configure(text=d.get("desc") or "—")

        self.tree.delete(*self.tree.get_children())
        hints: List[str] = []
        for it in d.get("items") or []:
            st = str(it.get("status", "PENDING"))
            kind = str(it.get("kind", ""))
            if kind == "RATE":
                meas = "%d Hz / 需 %s" % (it.get("measured") or 0, it.get("minHz", 0))
            elif kind == "BIT":
                meas = "实测 %s · 期望 %s" % (it.get("measured", "-"), it.get("want", "-"))
            else:
                meas = "%s 帧" % it.get("seen", 0)
            self.tree.insert("", "end", tags=(st,), values=(
                STATUS_STYLE.get(st, (T.FG_DIM, st))[1],
                it.get("bus", "-"), it.get("id", "-"), kind,
                it.get("label", "-"), meas,
                "是" if it.get("required") else "可选"))
            if st == "FAIL" and it.get("hint"):
                hints.append("[%s %s %s] %s" % (it.get("bus"), it.get("id"),
                                                it.get("label"), it.get("hint")))

        self.txt_hint.configure(state="normal")
        self.txt_hint.delete("1.0", "end")
        if hints:
            for line in hints:
                self.txt_hint.insert("end", line + "\n")
        else:
            self.txt_hint.insert("end", "（没有 FAIL 项）\n")
        self.txt_hint.configure(state="disabled")

    def on_ack(self, cmd: str, obj: Any) -> None:
        if cmd.upper() == "!EXP":
            self.apply_expect(obj)
