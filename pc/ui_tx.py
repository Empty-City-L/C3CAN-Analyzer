"""ui_tx.py —— 单帧发送 + 周期发送表

单帧：!TX <bus>,<id>,<dlc>,<hex>[,ext][,rtr]
周期：!CYCLIC add|del|clr|on|off|list …
      本地表保留完整参数（周期/数据），设备端只存 bus/id/period/enabled，
      因此本工具在设备侧用 !CYCLIC 下发索引，数据与周期靠本地表记录。
"""
from __future__ import annotations

import tkinter as tk
from dataclasses import dataclass
from tkinter import messagebox, ttk
from typing import List, Optional

import decoder
import theme as T
from frames import hex_to_bytes, parse_id


@dataclass
class CyclicRow:
    idx: int = 0
    bus: str = "A"
    can_id: int = 0x399
    period: int = 100
    dlc: int = 8
    data: bytes = bytes(8)
    ext: bool = False
    enabled: bool = True
    sent: int = 0
    fail: int = 0

    @property
    def id_hex(self) -> str:
        return "%03X" % self.can_id


class TxPanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self.cyclic: List[CyclicRow] = []
        self._build()

    # ------------------------------------------------------------
    def _build(self) -> None:
        # ---- 单帧 ----
        one = ttk.LabelFrame(self, text="单帧发送 (!TX)")
        one.pack(side="top", fill="x", padx=6, pady=6)

        row0 = ttk.Frame(one)
        row0.pack(side="top", fill="x", padx=6, pady=(4, 0))
        ttk.Label(row0, text="总线").pack(side="left")
        self.var_bus = tk.StringVar(value="A")
        ttk.Combobox(row0, textvariable=self.var_bus, width=3, state="readonly",
                     values=("A", "B", "C")).pack(side="left", padx=(2, 6))
        ttk.Label(row0, text="ID").pack(side="left")
        self.var_id = tk.StringVar(value="399")
        e = ttk.Entry(row0, textvariable=self.var_id, width=7)
        e.pack(side="left", padx=(2, 6))
        ttk.Label(row0, text="DLC").pack(side="left")
        self.var_dlc = tk.StringVar(value="8")
        ttk.Combobox(row0, textvariable=self.var_dlc, width=2, state="readonly",
                     values=tuple(str(i) for i in range(9))).pack(side="left", padx=(2, 6))
        self.var_ext = tk.BooleanVar(value=False)
        ttk.Checkbutton(row0, text="扩展", variable=self.var_ext).pack(side="left")
        self.var_rtr = tk.BooleanVar(value=False)
        ttk.Checkbutton(row0, text="远程", variable=self.var_rtr).pack(side="left", padx=4)

        row1 = ttk.Frame(one)
        row1.pack(side="top", fill="x", padx=6, pady=(0, 0))

        row2 = ttk.Frame(one)
        row2.pack(side="top", fill="x", padx=6, pady=(0, 6))
        ttk.Label(row2, text="数据").pack(side="left")
        self.var_data = tk.StringVar(value="05 10 00 00 00 00 A0 00")
        ent = ttk.Entry(row2, textvariable=self.var_data, width=26, font=T.FONT_MONO)
        ent.pack(side="left", padx=(2, 8), fill="x", expand=True)
        ent.bind("<Return>", lambda ev: self.send_once())
        ttk.Button(row2, text="发送", style="Accent.TButton", width=6,
                   command=self.send_once).pack(side="left")
        ttk.Button(row2, text="算校验", width=7,
                   command=self._fill_csum).pack(side="left", padx=4)
        ttk.Button(row2, text="取帧", width=6,
                   command=self._load_decode).pack(side="left")
        self.lbl_preview = ttk.Label(row2, text="", style="Dim.TLabel")
        self.lbl_preview.pack(side="left", padx=6)
        self.var_data.trace_add("write", lambda *a: self._preview())

        # 预设
        pre = ttk.Frame(one)
        pre.pack(side="top", fill="x", padx=6, pady=(0, 6))
        ttk.Label(pre, text="快捷预设").pack(side="left")
        presets = [
            ("0x399 AP=NOA", "A", 0x399, "0500000000A00000"),
            ("0x399 hands=1", "A", 0x399, "0500040000A00000"),
            ("0x370 torque 0", "A", 0x370, "0000020000000C00"),
            ("0x257 0 kph", "C", 0x257, "0000000014F00000"),
            ("0x3E9 左转灯", "B", 0x3E9, "0001000000000000"),
        ]
        pre2 = ttk.Frame(one)
        pre2.pack(side="top", fill="x", padx=6, pady=(0, 6))
        for i, (text, bus, cid, data) in enumerate(presets):
            ttk.Button(pre if i < 3 else pre2, text=text, width=12,
                       command=lambda b=bus, c=cid, d=data: self._apply_preset(b, c, d)
                       ).pack(side="left", padx=2)

        # ---- 周期表 ----
        cyc = ttk.LabelFrame(self, text="周期发送表 (!CYCLIC)")
        cyc.pack(side="top", fill="both", expand=True, padx=6, pady=(0, 6))

        tools = ttk.Frame(cyc)
        tools.pack(side="top", fill="x", padx=6, pady=4)
        t1 = ttk.Frame(tools)
        t1.pack(side="top", fill="x")
        ttk.Button(t1, text="新增", width=6, command=self._add_row).pack(side="left")
        ttk.Button(t1, text="删除选中", width=9,
                   command=self._del_row).pack(side="left", padx=3)
        ttk.Button(t1, text="应用修改", width=9,
                   command=self._modify_row).pack(side="left")
        ttk.Button(t1, text="启用", width=6,
                   command=lambda: self._set_enabled(True)).pack(side="left", padx=(6, 2))
        ttk.Button(t1, text="禁用", width=6,
                   command=lambda: self._set_enabled(False)).pack(side="left")
        t2 = ttk.Frame(tools)
        t2.pack(side="top", fill="x", pady=(2, 0))
        ttk.Button(t2, text="全部下发", width=9,
                   command=self._apply_all).pack(side="left")
        ttk.Button(t2, text="清空设备", width=9,
                   command=self._clear_device).pack(side="left", padx=4)
        self.lbl_cyc = ttk.Label(t2, text="", style="Dim.TLabel")
        self.lbl_cyc.pack(side="left", padx=6)

        cols = ("idx", "bus", "id", "period", "dlc", "data", "ext", "enabled", "sent", "fail")
        self.tree = ttk.Treeview(cyc, columns=cols, show="headings", height=9)
        heads = (("idx", "#", 32), ("bus", "总线", 36), ("id", "ID", 48),
                 ("period", "周期", 46), ("dlc", "DLC", 34), ("data", "数据", 122),
                 ("ext", "扩展", 36), ("enabled", "启用", 38),
                 ("sent", "已发", 40), ("fail", "失败", 40))
        for key, text, width in heads:
            self.tree.heading(key, text=text)
            self.tree.column(key, width=width, anchor="center")
        self.tree.column("data", anchor="w")
        self.tree.pack(fill="both", expand=True, padx=6, pady=(0, 6))
        self.tree.bind("<Double-1>", self._load_selected)

        edit = ttk.Frame(cyc)
        edit.pack(side="bottom", fill="x", padx=6, pady=(0, 6))
        r1 = ttk.Frame(edit)
        r1.pack(side="top", fill="x", pady=1)
        ttk.Label(r1, text="总线").pack(side="left")
        self.e_bus = tk.StringVar(value="A")
        ttk.Combobox(r1, textvariable=self.e_bus, width=4, state="readonly",
                     values=("A", "B", "C")).pack(side="left", padx=(2, 8))
        ttk.Label(r1, text="ID").pack(side="left")
        self.e_id = tk.StringVar(value="399")
        ttk.Entry(r1, textvariable=self.e_id, width=8).pack(side="left", padx=(2, 8))
        ttk.Label(r1, text="周期ms").pack(side="left")
        self.e_period = tk.StringVar(value="100")
        ttk.Entry(r1, textvariable=self.e_period, width=6).pack(side="left", padx=(2, 8))
        ttk.Label(r1, text="DLC").pack(side="left")
        self.e_dlc = tk.StringVar(value="8")
        ttk.Combobox(r1, textvariable=self.e_dlc, width=3, state="readonly",
                     values=tuple(str(i) for i in range(9))).pack(side="left", padx=(2, 8))
        self.e_ext = tk.BooleanVar(value=False)
        ttk.Checkbutton(r1, text="扩展帧", variable=self.e_ext).pack(side="left")

        r2 = ttk.Frame(edit)
        r2.pack(side="top", fill="x", pady=1)
        ttk.Label(r2, text="数据").pack(side="left")
        self.e_data = tk.StringVar(value="00 00 00 00 00 00 00 00")
        ttk.Entry(r2, textvariable=self.e_data, width=26,
                  font=T.FONT_MONO).pack(side="left", padx=(2, 4), fill="x", expand=True)

    # ------------------------------------------------------------
    def _apply_preset(self, bus: str, cid: int, data: str) -> None:
        self.var_bus.set(bus)
        self.var_id.set("%X" % cid)
        self.var_dlc.set("8")
        self.var_data.set(data)
        self._preview()

    def _current_data(self) -> Optional[bytes]:
        try:
            return hex_to_bytes(self.var_data.get())
        except ValueError as exc:
            messagebox.showerror("数据格式错误", str(exc), parent=self)
            return None

    def _preview(self) -> None:
        try:
            bus = self.var_bus.get()
            cid = parse_id(self.var_id.get())
            data = hex_to_bytes(self.var_data.get())
        except ValueError:
            self.lbl_preview.configure(text="")
            return
        csum = decoder.check_checksum(bus, cid, data + bytes(max(0, 8 - len(data))))
        if csum is None:
            self.lbl_preview.configure(text="(无内建校验规则)")
            return
        ok, calc, got = csum
        self.lbl_preview.configure(
            text="校验 %s  收到%02X 计算%02X" % ("OK" if ok else "BAD", got, calc),
            foreground=T.OK if ok else T.ERR)

    def _fill_csum(self) -> None:
        data = self._current_data()
        if data is None:
            return
        try:
            bus = self.var_bus.get()
            cid = parse_id(self.var_id.get())
        except ValueError as exc:
            messagebox.showerror("ID 错误", str(exc), parent=self)
            return
        msg = decoder.get_message(bus, cid)
        if msg is None or msg.csum_index is None:
            self.app.set_status("该 (总线,ID) 没有内建校验规则")
            return
        buf = bytearray(data + bytes(max(0, 8 - len(data))))
        buf[msg.csum_index] = decoder.tesla_checksum(cid, buf, msg.csum_index)
        self.var_data.set(" ".join("%02X" % b for b in buf))
        self._preview()

    def _load_decode(self) -> None:
        frame = self.app.last_detail
        if frame is None:
            self.app.set_status("先双击报文表里的一帧")
            return
        self.var_bus.set(frame.bus)
        self.var_id.set("%X" % frame.can_id)
        self.var_dlc.set(str(frame.dlc))
        self.var_data.set(" ".join("%02X" % b for b in frame.data))
        self.var_ext.set(frame.ext)

    def send_once(self) -> None:
        data = self._current_data()
        if data is None:
            return
        try:
            bus = self.var_bus.get()
            cid = parse_id(self.var_id.get())
            dlc = int(self.var_dlc.get())
        except ValueError as exc:
            messagebox.showerror("参数错误", str(exc), parent=self)
            return
        if dlc < len(data):
            data = data[:dlc]
        self.app.link.send_tx(bus, cid, dlc, data.hex().upper(),
                              self.var_ext.get(), self.var_rtr.get())
        self.app.set_status("已发送 !TX %s %03X dlc=%d" % (bus, cid, dlc))

    # ---- 周期表操作 ----
    def _read_edit(self) -> Optional[CyclicRow]:
        try:
            data = hex_to_bytes(self.e_data.get())
            row = CyclicRow(idx=max([r.idx for r in self.cyclic], default=-1) + 1,
                            bus=self.e_bus.get(), can_id=parse_id(self.e_id.get()),
                            period=max(1, int(self.e_period.get())),
                            dlc=int(self.e_dlc.get()), data=data, ext=self.e_ext.get())
        except ValueError as exc:
            messagebox.showerror("参数错误", str(exc), parent=self)
            return None
        return row

    def _add_row(self) -> None:
        row = self._read_edit()
        if row is None:
            return
        row.dlc = max(row.dlc, len(row.data))
        self.cyclic.append(row)
        self._render()
        self.app.link.send_cmd("!CYCLIC,add,%s,%X,%d,%d,%s"
                               % (row.bus, row.can_id, row.period, row.dlc,
                                  row.data.hex().upper()))
        self.app.set_status("周期帧已添加: %s %03X 每 %dms" % (row.bus, row.can_id, row.period))

    def _selected_row(self) -> Optional[CyclicRow]:
        sel = self.tree.selection()
        if not sel:
            return None
        try:
            idx = int(self.tree.item(sel[0], "values")[0])
        except (ValueError, IndexError):
            return None
        for r in self.cyclic:
            if r.idx == idx:
                return r
        return None

    def _del_row(self) -> None:
        row = self._selected_row()
        if row is None:
            return
        self.cyclic = [r for r in self.cyclic if r.idx != row.idx]
        self._render()
        self.app.link.send_cmd("!CYCLIC,del,%d" % row.idx)
        self.app.set_status("周期帧已删除 idx=%d" % row.idx)

    def _modify_row(self) -> None:
        row = self._selected_row()
        new = self._read_edit()
        if row is None or new is None:
            return
        row.bus, row.can_id, row.period = new.bus, new.can_id, new.period
        row.data, row.dlc, row.ext = new.data, max(new.dlc, len(new.data)), new.ext
        self._render()
        self.app.link.send_cmd("!CYCLIC,del,%d" % row.idx)
        self.app.link.send_cmd("!CYCLIC,add,%s,%X,%d,%d,%s"
                               % (row.bus, row.can_id, row.period, row.dlc,
                                  row.data.hex().upper()))
        self.app.set_status("周期帧已修改 idx=%d" % row.idx)

    def _set_enabled(self, on: bool) -> None:
        row = self._selected_row()
        if row is None:
            return
        row.enabled = on
        self._render()
        self.app.link.send_cmd("!CYCLIC,%s" % ("on" if on else "off"))
        self.app.set_status("周期帧 %s: idx=%d" % ("启用" if on else "禁用", row.idx))

    def _apply_all(self) -> None:
        self.app.link.send_cmd("!CYCLIC,clr")
        for r in self.cyclic:
            if not r.enabled:
                continue
            self.app.link.send_cmd("!CYCLIC,add,%s,%X,%d,%d,%s"
                                   % (r.bus, r.can_id, r.period, r.dlc,
                                      r.data.hex().upper()))
        self.app.set_status("周期表已全部下发（%d 条）" % len(self.cyclic))

    def _clear_device(self) -> None:
        self.app.link.send_cmd("!CYCLIC,clr")
        self.cyclic.clear()
        self._render()
        self.app.set_status("设备周期表已清空")

    def _load_selected(self, _evt=None) -> None:
        row = self._selected_row()
        if row is None:
            return
        self.e_bus.set(row.bus)
        self.e_id.set("%X" % row.can_id)
        self.e_period.set(str(row.period))
        self.e_dlc.set(str(row.dlc))
        self.e_data.set(" ".join("%02X" % b for b in row.data))
        self.e_ext.set(row.ext)

    def _render(self) -> None:
        self.tree.delete(*self.tree.get_children())
        for r in self.cyclic:
            self.tree.insert("", "end", values=(
                r.idx, r.bus, r.id_hex, r.period, r.dlc,
                " ".join("%02X" % b for b in r.data),
                "YES" if r.ext else "-", "ON" if r.enabled else "OFF",
                r.sent, r.fail))
        self.lbl_cyc.configure(text="共 %d 条" % len(self.cyclic))

    def apply_stat(self, stat: dict) -> None:
        """把设备侧 cyclic 的 sent/fail 合并进本地表。"""
        dev = stat.get("cyclic") or []
        if not dev:
            return
        changed = False
        for d in dev:
            try:
                idx = int(d.get("idx"))
                cid = int(d.get("id"))
            except (TypeError, ValueError):
                continue
            for r in self.cyclic:
                if r.idx == idx:
                    r.sent = int(d.get("sent", r.sent) or 0)
                    r.fail = int(d.get("fail", r.fail) or 0)
                    r.enabled = bool(d.get("enabled", r.enabled))
                    changed = True
        if changed:
            self._render()
