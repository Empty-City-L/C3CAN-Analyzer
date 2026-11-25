"""ui_console.py —— 原始收发控制台

手打任意 ! 命令，看原始应答（@ACK / @ERR / @STAT / 非协议输出）。
"""
from __future__ import annotations

import time
import tkinter as tk
from tkinter import ttk
from typing import List

import theme as T


class ConsolePanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self.history: List[str] = []
        self._hist_pos = 0
        self._count = 0
        self.show_frames = tk.BooleanVar(value=False)
        self._build()

    def _build(self) -> None:
        top = ttk.Frame(self)
        top.pack(side="top", fill="x", padx=6, pady=4)
        ttk.Label(top, text="命令").pack(side="left")
        self.var_cmd = tk.StringVar(value="!PING")
        self.entry = ttk.Entry(top, textvariable=self.var_cmd, font=T.FONT_MONO)
        self.entry.pack(side="left", fill="x", expand=True, padx=(4, 4))
        self.entry.bind("<Return>", lambda e: self.send())
        self.entry.bind("<Up>", self._hist_up)
        self.entry.bind("<Down>", self._hist_down)
        ttk.Button(top, text="发送", style="Accent.TButton",
                   command=self.send).pack(side="left")
        ttk.Button(top, text="清屏", width=6, command=self.clear).pack(side="left", padx=4)

        quick = ttk.Frame(self)
        quick.pack(side="top", fill="x", padx=6, pady=(0, 4))
        cmds = ("!PING", "!STAT", "!STREAM on", "!STREAM off", "!CLEAR",
                "!BUS,A,on", "!BUS,A,off", "!SNAP dump", "!SIM t2can", "!RESET")
        for row in range(2):
            line = ttk.Frame(quick)
            line.pack(side="top", fill="x", pady=1)
            for cmd in cmds[row * 5:(row + 1) * 5]:
                ttk.Button(line, text=cmd, width=9,
                           command=lambda c=cmd: self._run(c)).pack(side="left", padx=1)
            if row == 0:
                ttk.Checkbutton(line, text="显示 @CAN", variable=self.show_frames
                                ).pack(side="left", padx=4)

        body = ttk.Frame(self)
        body.pack(side="top", fill="both", expand=True, padx=6, pady=(0, 6))
        self.txt = T.make_text(body, height=20, wrap="char")
        vsb = ttk.Scrollbar(body, orient="vertical", command=self.txt.yview)
        self.txt.configure(yscrollcommand=vsb.set, state="disabled")
        self.txt.pack(side="left", fill="both", expand=True)
        vsb.pack(side="right", fill="y")

        self.txt.tag_configure("TX", foreground=T.ACCENT)
        self.txt.tag_configure("RX", foreground=T.FG)
        self.txt.tag_configure("ERR", foreground=T.ERR)
        self.txt.tag_configure("FRAME", foreground=T.FG_DIM)
        self.txt.tag_configure("INFO", foreground=T.WARN)

        self.lbl = ttk.Label(self, text="", style="Dim.TLabel")
        self.lbl.pack(side="bottom", anchor="w", padx=8, pady=(0, 2))

    # ------------------------------------------------------------
    def send(self) -> None:
        cmd = self.var_cmd.get().strip()
        if cmd:
            self._run(cmd)

    def _run(self, cmd: str) -> None:
        self.var_cmd.set(cmd)
        if not cmd.startswith("!"):
            cmd = "!" + cmd
        self.history.append(cmd)
        self._hist_pos = len(self.history)
        if not self.app.link.send_cmd(cmd):
            self.append("ERR", "未连接，命令未发送: " + cmd)

    def _hist_up(self, _evt=None) -> str:
        if self.history:
            self._hist_pos = max(0, self._hist_pos - 1)
            self.var_cmd.set(self.history[self._hist_pos])
            self.entry.icursor("end")
        return "break"

    def _hist_down(self, _evt=None) -> str:
        if self.history:
            self._hist_pos = min(len(self.history), self._hist_pos + 1)
            if self._hist_pos >= len(self.history):
                self.var_cmd.set("")
            else:
                self.var_cmd.set(self.history[self._hist_pos])
        return "break"

    def append(self, tag: str, text: str) -> None:
        self.txt.configure(state="normal")
        stamp = time.strftime("%H:%M:%S")
        self.txt.insert("end", "%s  %s\n" % (stamp, text), tag)
        self._count += 1
        if self._count > 4000:
            self.txt.delete("1.0", "2000.0")
            self._count = 2000
        self.txt.see("end")
        self.txt.configure(state="disabled")

    def clear(self) -> None:
        self.txt.configure(state="normal")
        self.txt.delete("1.0", "end")
        self.txt.configure(state="disabled")
        self._count = 0

    # ---- 事件接入 ----
    def on_line(self, direction: str, text: str) -> None:
        if direction == "TX":
            self.append("TX", ">>> " + text)
        elif direction == "ERR":
            self.append("ERR", "<<< " + text)
        else:
            self.append("RX", "<<< " + text)
        self.lbl.configure(text="会话行数 %d" % self._count)

    def on_frame(self, frame) -> None:
        if not self.show_frames.get():
            return
        self.append("FRAME", "  %s %s %s" % (frame.bus, frame.id_hex, frame.data_hex))


def raw_line(line: str) -> str:
    """供 selftest 复用：把任意协议行格式化成控制台样式。"""
    if line.startswith("@"):
        return "<<< " + line
    return "??? " + line
