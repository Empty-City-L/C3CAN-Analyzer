"""ui_gateway.py —— 网关转发规则编辑

命令：!GW <from>,<to>,<idlist|*>
      设备侧 MAX_GATES=12，每条规则支持 ID 列表或 *（全转发）。
HTTP 镜像：POST /api/gateway {"act":"add|del|clr","from":"A","to":"B","ids":[...]}
"""
from __future__ import annotations

import tkinter as tk
from dataclasses import dataclass, field
from tkinter import messagebox, ttk
from typing import List

import theme as T
from frames import parse_id

MAX_GATES = 12
MAX_IDS = 24


@dataclass
class GateRule:
    idx: int = 0
    src: str = "A"
    dst: str = "B"
    ids: List[int] = field(default_factory=list)
    all_ids: bool = False
    forwarded: int = 0

    @property
    def id_text(self) -> str:
        if self.all_ids or not self.ids:
            return "*"
        return ",".join("%03X" % i for i in self.ids)


def parse_id_list(text: str) -> "tuple[bool, List[int]]":
    """'*' -> (True, [])；'399,3E9' -> (False, [0x399, 0x3E9])。"""
    t = (text or "").strip()
    if t in ("*", "all", "ALL", ""):
        return True, []
    out: List[int] = []
    for part in t.replace(" ", "").split(","):
        if not part:
            continue
        out.append(parse_id(part))
    return False, out


class GatewayPanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self.rules: List[GateRule] = []
        self._build()

    def _build(self) -> None:
        info = ttk.Label(
            self,
            text="网关：源总线 → 目标总线，ID 列表或 * 全转发（最多 %d 条，每条 %d 个 ID）。"
                 % (MAX_GATES, MAX_IDS),
            style="Dim.TLabel", wraplength=430, justify="left")
        info.pack(side="top", anchor="w", padx=8, pady=(8, 4))

        form = ttk.LabelFrame(self, text="规则")
        form.pack(side="top", fill="x", padx=8, pady=4)

        row = ttk.Frame(form)
        row.pack(side="top", fill="x", padx=6, pady=6)
        ttk.Label(row, text="源总线").pack(side="left")
        self.var_from = tk.StringVar(value="A")
        ttk.Combobox(row, textvariable=self.var_from, width=4, state="readonly",
                     values=("A", "B", "C")).pack(side="left", padx=(2, 10))
        ttk.Label(row, text="→ 目标总线").pack(side="left")
        self.var_to = tk.StringVar(value="B")
        ttk.Combobox(row, textvariable=self.var_to, width=4, state="readonly",
                     values=("A", "B", "C")).pack(side="left", padx=(2, 10))
        ttk.Label(row, text="ID(*=全部)").pack(side="left")
        self.var_ids = tk.StringVar(value="*")
        ttk.Entry(row, textvariable=self.var_ids, width=14,
                  font=T.FONT_MONO).pack(side="left", padx=(2, 6))

        btns = ttk.Frame(form)
        btns.pack(side="top", fill="x", padx=6, pady=(0, 4))
        ttk.Button(btns, text="添加", style="Accent.TButton", width=6,
                   command=self._add).pack(side="left")
        ttk.Button(btns, text="删除选中", width=9, command=self._del
                   ).pack(side="left", padx=4)
        ttk.Button(btns, text="全部下发", width=9, command=self._apply_all
                   ).pack(side="left")
        ttk.Button(btns, text="清空本地", width=9, command=self._clear
                   ).pack(side="left", padx=4)

        quick = ttk.Frame(form)
        quick.pack(side="top", fill="x", padx=6, pady=(0, 6))
        ttk.Label(quick, text="快捷").pack(side="left")
        for text, src, dst, ids in (
                ("A→B 全转发", "A", "B", "*"),
                ("A→C 0x399/0x39B", "A", "C", "399,39B"),
                ("C→A 0x370/0x257", "C", "A", "370,257"),
                ("B→A 0x118", "B", "A", "118"),
        ):
            ttk.Button(quick, text=text, width=13,
                       command=lambda s=src, d=dst, i=ids: self._quick(s, d, i)
                       ).pack(side="left", padx=1)

        cols = ("idx", "from", "to", "ids", "count", "forwarded")
        self.tree = ttk.Treeview(self, columns=cols, show="headings", height=10)
        heads = (("idx", "#", 36), ("from", "源", 44), ("to", "目标", 46),
                 ("ids", "ID 列表", 150), ("count", "ID 数", 52),
                 ("forwarded", "已转发", 58))
        for key, text, width in heads:
            self.tree.heading(key, text=text)
            self.tree.column(key, width=width, anchor="center")
        self.tree.column("ids", anchor="w")
        self.tree.pack(side="top", fill="both", expand=True, padx=8, pady=4)
        self.tree.bind("<<TreeviewSelect>>", self._on_select)

        self.lbl = ttk.Label(self, text="0 条规则", style="Dim.TLabel")
        self.lbl.pack(side="bottom", anchor="w", padx=10, pady=(0, 6))

    # ------------------------------------------------------------
    def _quick(self, src: str, dst: str, ids: str) -> None:
        self.var_from.set(src)
        self.var_to.set(dst)
        self.var_ids.set(ids)
        self._add()

    def _on_select(self, _evt=None) -> None:
        sel = self.tree.selection()
        if not sel:
            return
        vals = self.tree.item(sel[0], "values")
        try:
            idx = int(vals[0])
        except (ValueError, IndexError):
            return
        for r in self.rules:
            if r.idx == idx:
                self.var_from.set(r.src)
                self.var_to.set(r.dst)
                self.var_ids.set(r.id_text)
                break

    def _add(self) -> None:
        src, dst = self.var_from.get(), self.var_to.get()
        if src == dst:
            messagebox.showwarning("规则无效", "源总线与目标总线不能相同", parent=self)
            return
        if len(self.rules) >= MAX_GATES:
            messagebox.showwarning("规则过多", "最多 %d 条规则" % MAX_GATES, parent=self)
            return
        try:
            all_ids, ids = parse_id_list(self.var_ids.get())
        except ValueError as exc:
            messagebox.showerror("ID 列表错误", str(exc), parent=self)
            return
        if not all_ids and not ids:
            messagebox.showerror("ID 列表错误", "至少需要一个 ID 或 *", parent=self)
            return
        if len(ids) > MAX_IDS:
            messagebox.showerror("ID 列表错误", "每条规则最多 %d 个 ID" % MAX_IDS,
                                 parent=self)
            return
        rule = GateRule(idx=max([r.idx for r in self.rules], default=-1) + 1,
                        src=src, dst=dst, ids=ids, all_ids=all_ids)
        self.rules.append(rule)
        self._render()
        self.app.link.send_cmd("!GW,%s,%s,%s" % (src, dst, rule.id_text))
        self.app.set_status("网关规则已添加: %s→%s %s" % (src, dst, rule.id_text))

    def _del(self) -> None:
        sel = self.tree.selection()
        if not sel:
            return
        try:
            idx = int(self.tree.item(sel[0], "values")[0])
        except (ValueError, IndexError):
            return
        self.rules = [r for r in self.rules if r.idx != idx]
        self._render()
        self.app.set_status("本地删除规则 idx=%d；设备侧请用『全部下发』重刷" % idx)

    def _apply_all(self) -> None:
        # 串口 !GW 只有“追加”语义（无 del/clr 子命令），重发会在设备侧累加；
        # 需要真正重建时走 HTTP: POST /api/gateway {"act":"clr"} 后再逐条 add。
        for r in self.rules:
            self.app.link.send_cmd("!GW,%s,%s,%s" % (r.src, r.dst, r.id_text))
        self.app.set_status("已逐条下发网关规则 %d 条（设备侧为追加语义）"
                            % len(self.rules))

    def _clear(self) -> None:
        self.rules.clear()
        self._render()
        self.app.set_status("本地规则已清空；设备侧请用 HTTP /api/gateway act=clr 复位")

    def _render(self) -> None:
        self.tree.delete(*self.tree.get_children())
        for r in self.rules:
            self.tree.insert("", "end", values=(
                r.idx, r.src, r.dst, r.id_text,
                0 if r.all_ids else len(r.ids), r.forwarded))
        self.lbl.configure(text="%d 条规则（上限 %d）" % (len(self.rules), MAX_GATES))

    def apply_stat(self, stat: dict) -> None:
        dev = stat.get("gw") or []
        if not dev:
            return
        for d in dev:
            try:
                idx = int(d.get("idx"))
            except (TypeError, ValueError):
                continue
            for r in self.rules:
                if r.idx == idx:
                    r.forwarded = int(d.get("forwarded", r.forwarded) or 0)
        self._render()


def gateway_json(rules: List[GateRule]) -> str:
    """给 HTTP 后端复用：把规则转成 /api/gateway 的 body。"""
    import json
    return json.dumps({"act": "add", "from": rules[0].src if rules else "A",
                       "to": rules[0].dst if rules else "B",
                       "ids": rules[0].ids if rules else []})
