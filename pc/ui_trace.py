"""ui_trace.py —— 实时报文表

功能：暂停 / 过滤（总线、ID、方向、搜索、仅已知、仅校验失败）/ 着色 /
      固定列宽 / 行数上限 / 双击展开解码（交给右侧详情面板）。
性能：批量插入 + 100ms 刷新节流，行数上限裁剪，绝不阻塞主线程。
"""
from __future__ import annotations

import time
import tkinter as tk
from tkinter import ttk
from typing import Dict, List

import decoder
from decoder import get_message, check_checksum
from frames import DataFrame
import theme as T

MAX_ROWS = 4000
FLUSH_MS = 100
BATCH_PER_FLUSH = 900


class TracePanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self.paused = False
        self.pending: List[DataFrame] = []
        self.rows: Dict[str, DataFrame] = {}
        self.row_count = 0
        self.filtered_out = 0
        self._last_flush = 0.0
        self._total = 0
        self._cols = ("idx", "time", "bus", "id", "dlc", "data", "dir", "csum", "name")
        self._build()
        self.after(FLUSH_MS, self._tick)

    # ------------------------------------------------------------
    def _build(self) -> None:
        # 两行工具栏：窄窗口（左栏 ~780px）下也不会把后半截控件挤掉
        top1 = ttk.Frame(self)
        top1.pack(side="top", fill="x", padx=6, pady=(4, 2))

        self.btn_pause = ttk.Button(top1, text="暂停", width=6, command=self.toggle_pause)
        self.btn_pause.pack(side="left")
        ttk.Button(top1, text="清空", width=6,
                   command=self.clear).pack(side="left", padx=(4, 10))

        ttk.Label(top1, text="总线").pack(side="left")
        self.var_bus = tk.StringVar(value="全部")
        cb = ttk.Combobox(top1, textvariable=self.var_bus, width=5, state="readonly",
                          values=("全部", "A", "B", "C"))
        cb.pack(side="left", padx=(2, 8))
        cb.bind("<<ComboboxSelected>>", lambda e: self.refilter())

        ttk.Label(top1, text="ID").pack(side="left")
        self.var_id = tk.StringVar()
        e = ttk.Entry(top1, textvariable=self.var_id, width=8)
        e.pack(side="left", padx=(2, 8))
        e.bind("<Return>", lambda ev: self.refilter())
        e.bind("<FocusOut>", lambda ev: self.refilter())

        ttk.Label(top1, text="方向").pack(side="left")
        self.var_dir = tk.StringVar(value="全部")
        cbd = ttk.Combobox(top1, textvariable=self.var_dir, width=5, state="readonly",
                           values=("全部", "RX", "TX"))
        cbd.pack(side="left", padx=(2, 8))
        cbd.bind("<<ComboboxSelected>>", lambda e: self.refilter())

        self.var_limit = tk.StringVar(value=str(MAX_ROWS))
        ttk.Label(top1, text="行数上限").pack(side="left")
        lim = ttk.Combobox(top1, textvariable=self.var_limit, width=6, state="readonly",
                           values=("500", "1000", "2000", "4000", "8000", "16000"))
        lim.pack(side="left", padx=2)
        lim.bind("<<ComboboxSelected>>", lambda e: self._apply_limit())

        top2 = ttk.Frame(self)
        top2.pack(side="top", fill="x", padx=6, pady=(0, 4))

        ttk.Label(top2, text="搜索").pack(side="left")
        self.var_search = tk.StringVar()
        es = ttk.Entry(top2, textvariable=self.var_search, width=18)
        es.pack(side="left", padx=(2, 4))
        es.bind("<Return>", lambda ev: self.refilter())
        es.bind("<FocusOut>", lambda ev: self.refilter())
        ttk.Button(top2, text="应用过滤", width=9,
                   command=self.refilter).pack(side="left", padx=(0, 10))

        self.var_known = tk.BooleanVar(value=False)
        ttk.Checkbutton(top2, text="仅已解码", variable=self.var_known,
                        command=self.refilter).pack(side="left", padx=(0, 6))
        self.var_bad = tk.BooleanVar(value=False)
        ttk.Checkbutton(top2, text="仅校验失败", variable=self.var_bad,
                        command=self.refilter).pack(side="left", padx=(0, 6))

        self.lbl_stat = ttk.Label(self, text="0 帧", style="Dim.TLabel")
        self.lbl_stat.pack(side="bottom", anchor="w", padx=8, pady=(0, 3))

        wrap = ttk.Frame(self)
        wrap.pack(side="top", fill="both", expand=True, padx=6, pady=(0, 2))

        self.icons = T.status_icons(self)
        # show="tree headings"：用 #0 树列承载红/绿状态圆点（ttk 无法给单元格独立着色，
        # 用图标实现「校验通过=绿、失败=红」的语义，同时保留整行 tag 着色）
        self.tree = ttk.Treeview(wrap, columns=self._cols, show="tree headings",
                                 selectmode="browse")
        self.tree.heading("#0", text="")
        self.tree.column("#0", width=26, minwidth=24, stretch=False, anchor="center")
        # 固定列宽：所有列 stretch=False，宽度不随窗口变化，超出部分用横向滚动条
        headers = (("idx", "#", 50, "e"), ("time", "时间(s)", 74, "e"),
                   ("bus", "总线", 36, "center"), ("id", "ID", 46, "center"),
                   ("dlc", "DLC", 36, "center"), ("data", "数据", 118, "w"),
                   ("dir", "方向", 34, "center"), ("csum", "校验", 36, "center"),
                   ("name", "解码", 180, "w"))
        for key, text, width, anchor in headers:
            self.tree.heading(key, text=text, anchor=anchor)
            self.tree.column(key, width=width, minwidth=26, stretch=False, anchor=anchor)

        vsb = ttk.Scrollbar(wrap, orient="vertical", command=self.tree.yview)
        hsb = ttk.Scrollbar(wrap, orient="horizontal", command=self.tree.xview)
        self.tree.configure(yscrollcommand=vsb.set, xscrollcommand=hsb.set)
        self.tree.grid(row=0, column=0, sticky="nsew")
        vsb.grid(row=0, column=1, sticky="ns")
        hsb.grid(row=1, column=0, sticky="ew")
        wrap.rowconfigure(0, weight=1)
        wrap.columnconfigure(0, weight=1)

        self.tree.tag_configure("A", foreground="#5ab0e8")
        self.tree.tag_configure("B", foreground="#5ecf9b")
        self.tree.tag_configure("C", foreground="#d9c05a")
        self.tree.tag_configure("TX", foreground=T.TX_COLOR)
        self.tree.tag_configure("BAD", foreground=T.ERR)
        self.tree.tag_configure("UNK", foreground=T.FG_DIM)

        self.tree.bind("<Double-1>", self._on_double)

    # ------------------------------------------------------------
    def toggle_pause(self) -> None:
        self.paused = not self.paused
        self.btn_pause.configure(text="继续" if self.paused else "暂停")
        self.lbl_stat.configure(
            text=("已暂停 · 缓存 %d 帧 · 共 %d 帧" % (len(self.pending), self._total))
            if self.paused else "%d 帧" % self._total)

    def _apply_limit(self) -> None:
        try:
            new_limit = int(self.var_limit.get())
        except ValueError:
            return
        while self.row_count > new_limit:
            self._drop_oldest()
        self.lbl_stat.configure(text="%d 帧（上限 %d）" % (self._total, new_limit))

    @property
    def limit(self) -> int:
        try:
            return max(100, int(self.var_limit.get()))
        except ValueError:
            return MAX_ROWS

    def clear(self) -> None:
        self.pending.clear()
        self.rows.clear()
        self.row_count = 0
        self.tree.delete(*self.tree.get_children())
        self._total = 0
        self.filtered_out = 0
        self.lbl_stat.configure(text="0 帧")

    def refilter(self) -> None:
        """过滤条件变化后按环形缓存重建表格（无需重新抓包）。"""
        self.clear()
        try:
            frames = self.app.ring.tail(min(self.limit, 20000))
        except Exception:
            frames = []
        for f in frames:
            self._total += 1
            if self._accept(f):
                self._insert(f)
            else:
                self.filtered_out += 1
        self.tree.yview_moveto(1.0)
        self.lbl_stat.configure(text="共 %d 帧 · 显示 %d · 过滤 %d"
                                % (self._total, self.row_count, self.filtered_out))

    # ------------------------------------------------------------
    def _accept(self, f: DataFrame) -> bool:
        bus = f.bus
        want = self.var_bus.get()
        if want != "全部" and bus != want:
            return False
        idtxt = self.var_id.get().strip()
        if idtxt:
            try:
                want_id = int(idtxt, 16)
                if f.can_id != want_id:
                    return False
            except ValueError:
                return False
        d = self.var_dir.get()
        if d == "RX" and f.tx:
            return False
        if d == "TX" and not f.tx:
            return False
        if self.var_known.get() and get_message(bus, f.can_id) is None:
            return False
        if self.var_search.get().strip():
            needle = self.var_search.get().strip().upper()
            hay = "%s %s %03X %s" % (bus, f.data_hex, f.can_id, f.dir)
            if needle not in hay:
                return False
        if self.var_bad.get():
            c = check_checksum(bus, f.can_id, f.data)
            if c is None or c[0]:
                return False
        return True

    def feed(self, frames: List[DataFrame]) -> None:
        if self.paused:
            for f in frames:
                if self._accept(f):
                    self.pending.append(f)
            if len(self.pending) > 20000:
                del self.pending[: len(self.pending) - 20000]
            return
        for f in frames:
            self._total += 1
            if self._accept(f):
                self.pending.append(f)
            else:
                self.filtered_out += 1

    def _tick(self) -> None:
        try:
            now = time.monotonic()
            if (not self.paused and self.pending
                    and (now - self._last_flush) * 1000 >= FLUSH_MS):
                self._flush()
            self.lbl_stat.configure(
                text="暂停 · 缓存 %d · 共 %d 帧" % (len(self.pending), self._total)
                if self.paused else "共 %d 帧 · 显示 %d · 过滤 %d"
                % (self._total, self.row_count, self.filtered_out))
        finally:
            self.after(FLUSH_MS, self._tick)

    def _flush(self) -> None:
        self._last_flush = time.monotonic()
        batch = self.pending[:BATCH_PER_FLUSH]
        del self.pending[:BATCH_PER_FLUSH]
        at_bottom = self.tree.yview()[1] > 0.99
        for f in batch:
            self._insert(f)
        while self.row_count > self.limit:
            self._drop_oldest()
        if at_bottom:
            self.tree.yview_moveto(1.0)

    def _insert(self, f: DataFrame) -> None:
        msg = get_message(f.bus, f.can_id)
        csum = check_checksum(f.bus, f.can_id, f.data)
        if csum is None:
            csum_txt = "-"
        else:
            csum_txt = "OK" if csum[0] else "BAD"
        name = msg.name if msg else ""
        if msg:
            try:
                dec = decoder.decode_frame(f)
                name = msg.name + "  " + dec.summary()
            except Exception:
                name = msg.name
        tag = f.bus
        if csum is not None and not csum[0]:
            tag = "BAD"
        elif f.tx:
            tag = "TX"
        elif msg is None:
            tag = "UNK"
        icon_key = "na" if csum is None else ("ok" if csum[0] else "bad")
        iid = self.tree.insert(
            "", "end", text="", image=self.icons[icon_key],
            values=("#%d" % f.seq, "%.6f" % (f.t_us / 1e6), f.bus,
                    f.id_hex.upper(), f.dlc, f.data_hex, f.dir, csum_txt, name),
            tags=(tag,))
        self.rows[iid] = f
        self.row_count += 1

    def _drop_oldest(self) -> None:
        kids = self.tree.get_children()
        if not kids:
            self.row_count = 0
            return
        iid = kids[0]
        self.rows.pop(iid, None)
        self.tree.delete(iid)
        self.row_count -= 1

    # ------------------------------------------------------------
    def _on_double(self, event) -> None:
        iid = self.tree.identify_row(event.y)
        if not iid or iid not in self.rows:
            return
        f = self.rows[iid]
        self.app.show_detail(f)
