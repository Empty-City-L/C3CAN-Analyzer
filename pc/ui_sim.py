"""ui_sim.py —— 车辆模拟控制面板

命令：!SIM <off|t2can|p4can>、!SIMV ap=..,hands=..,torque=..,speed=..,gear=..
物理量映射（与固件 sim.cpp 一致）：
  ap          DAS_autopilotState 0..7
  hands       DAS_autopilotHandsOnState 0..3
  housesOnLevel EPAS handsOnLevel 0..3（这里用 handslevel 键）
  torque      raw = (Nm + 20.5)/0.01，即 2050 = 0 Nm
  speed       kph
  gear        1=P 2=R 3=N 4=D
"""
from __future__ import annotations

import tkinter as tk
from tkinter import ttk

import theme as T

AP_CHOICES = (("0 NONE", 0), ("1 STANDBY", 1), ("2 READY", 2), ("3 AUTOSTEER", 3),
              ("4 AP", 4), ("5 NOA", 5), ("6 FSD", 6), ("7 ABORT", 7))
HANDS_CHOICES = (("0 NONE", 0), ("1 HANDS_ON", 1), ("2 WARN", 2), ("3 ESCALATE", 3))
LEVEL_CHOICES = (("0 NONE", 0), ("1 LEVEL1", 1), ("2 LEVEL2", 2), ("3 LEVEL3", 3))
GEAR_CHOICES = (("P", 1), ("R", 2), ("N", 3), ("D", 4))


class SimPanel(ttk.Frame):
    def __init__(self, master: tk.Misc, app) -> None:
        super().__init__(master)
        self.app = app
        self._last_sim = {}
        self._build()
        self.after(400, self._refresh)

    def _build(self) -> None:
        top = ttk.LabelFrame(self, text="模拟档案 (!SIM)")
        top.pack(side="top", fill="x", padx=8, pady=8)
        row = ttk.Frame(top)
        row.pack(side="top", fill="x", padx=6, pady=6)

        self.var_profile = tk.StringVar(value="3can")
        for text, val in (("关闭", "off"), ("3CAN", "3can"),
                          ("T2CAN", "t2can"), ("P4CAN", "p4can")):
            ttk.Radiobutton(row, text=text, value=val, variable=self.var_profile,
                            command=self._apply_profile).pack(side="left", padx=6)

        ttk.Label(row, text="|").pack(side="left", padx=4)
        ttk.Button(row, text="启动", width=5, style="Accent.TButton",
                   command=lambda: self._set_profile(self.var_profile.get())
                   ).pack(side="left", padx=2)
        ttk.Button(row, text="停止", width=5, command=lambda: self._set_profile("off")
                   ).pack(side="left", padx=2)
        ttk.Button(row, text="!STAT", width=6,
                   command=lambda: self.app.send_cmd("!STAT")).pack(side="left", padx=2)

        # ---- 参数 ----
        body = ttk.Frame(self)
        body.pack(side="top", fill="both", expand=True, padx=8)

        def group(title: str) -> ttk.LabelFrame:
            g = ttk.LabelFrame(body, text=title)
            g.pack(side="top", fill="x", pady=4)
            return g

        g1 = group("AP / 手扶")
        self.var_ap = tk.StringVar(value=AP_CHOICES[5][0])
        self._combo_row(g1, "DAS_autopilotState", self.var_ap,
                        [c[0] for c in AP_CHOICES], "ap", AP_CHOICES)
        self.var_hands = tk.StringVar(value=HANDS_CHOICES[0][0])
        self._combo_row(g1, "DAS_autopilotHandsOnState", self.var_hands,
                        [c[0] for c in HANDS_CHOICES], "hands", HANDS_CHOICES)
        self.var_level = tk.StringVar(value=LEVEL_CHOICES[1][0])
        self._combo_row(g1, "EPAS handsOnLevel", self.var_level,
                        [c[0] for c in LEVEL_CHOICES], "handslevel", LEVEL_CHOICES)

        g2 = group("扭矩 / 车速")
        trow = ttk.Frame(g2)
        trow.pack(side="top", fill="x", padx=6, pady=4)
        ttk.Label(trow, text="扭矩 bar", width=12).pack(side="left")
        self.var_torque = tk.DoubleVar(value=0.0)   # Nm
        self.scale_torque = ttk.Scale(trow, from_=-20.5, to=20.4, orient="horizontal",
                                      variable=self.var_torque, command=self._on_torque)
        self.scale_torque.pack(side="left", fill="x", expand=True, padx=6)
        self.lbl_torque = ttk.Label(trow, text="0.00 Nm / raw 2050", width=21,
                                    font=T.FONT_MONO)
        self.lbl_torque.pack(side="left")

        srow = ttk.Frame(g2)
        srow.pack(side="top", fill="x", padx=6, pady=4)
        ttk.Label(srow, text="车速 kph", width=12).pack(side="left")
        self.var_speed = tk.DoubleVar(value=0.0)
        ttk.Scale(srow, from_=0, to=200, orient="horizontal", variable=self.var_speed,
                  command=self._on_speed).pack(side="left", fill="x", expand=True, padx=6)
        self.lbl_speed = ttk.Label(srow, text="0 kph / uiSpeed 0", width=21,
                                   font=T.FONT_MONO)
        self.lbl_speed.pack(side="left")

        g3 = group("挡位 / 其他")
        grow = ttk.Frame(g3)
        grow.pack(side="top", fill="x", padx=6, pady=4)
        ttk.Label(grow, text="挡位", width=12).pack(side="left")
        self.var_gear = tk.StringVar(value="D")
        for text, val in GEAR_CHOICES:
            ttk.Radiobutton(grow, text=text, value=text, variable=self.var_gear,
                            command=self._apply_gear).pack(side="left", padx=4)

        # 挡位滑条：1=P 2=R 3=N 4=D，拖动即切挡（无级滑条 + 离散吸附）
        srow_g = ttk.Frame(g3)
        srow_g.pack(side="top", fill="x", padx=6, pady=(0, 4))
        ttk.Label(srow_g, text="挡位滑条", width=12).pack(side="left")
        self.var_gear_scale = tk.DoubleVar(value=4.0)
        self.scale_gear = ttk.Scale(srow_g, from_=1, to=4, orient="horizontal",
                                    variable=self.var_gear_scale,
                                    command=self._on_gear_scale)
        self.scale_gear.pack(side="left", fill="x", expand=True, padx=6)
        self.lbl_gear = ttk.Label(srow_g, text="D (4)", width=16, font=T.FONT_MONO)
        self.lbl_gear.pack(side="left")
        self.var_auto = tk.BooleanVar(value=True)
        ttk.Checkbutton(grow, text="滑条自动下发", variable=self.var_auto
                        ).pack(side="left", padx=10)

        brow = ttk.Frame(g3)
        brow.pack(side="top", fill="x", padx=6, pady=(0, 6))
        ttk.Button(brow, text="应用全部", width=8, style="Accent.TButton",
                   command=self.push_all).pack(side="left")
        ttk.Button(brow, text="NOA+告警", width=8,
                   command=lambda: self._scenario("noa_warn")).pack(side="left", padx=2)
        ttk.Button(brow, text="扭矩nag", width=8,
                   command=lambda: self._scenario("torque_nag")).pack(side="left", padx=2)
        ttk.Button(brow, text="复位", width=5,
                   command=self._scenario_reset).pack(side="left", padx=2)

        # ---- 回显 ----
        echo = ttk.LabelFrame(self, text="设备回显 (@STAT.sim)")
        echo.pack(side="top", fill="x", padx=8, pady=(4, 8))
        self.lbl_echo = ttk.Label(echo, text="--", font=T.FONT_MONO, justify="left",
                                  anchor="w")
        self.lbl_echo.pack(side="top", fill="x", padx=8, pady=6)

    # ------------------------------------------------------------
    def _combo_row(self, parent: ttk.Frame, label: str, var: tk.StringVar,
                   values, key: str, choices) -> None:
        row = ttk.Frame(parent)
        row.pack(side="top", fill="x", padx=6, pady=3)
        ttk.Label(row, text=label, width=21).pack(side="left")
        cb = ttk.Combobox(row, textvariable=var, width=13, state="readonly",
                          values=values)
        cb.pack(side="left", padx=4)
        cb.bind("<<ComboboxSelected>>", lambda e, k=key: self._apply_combo(k, var, choices))

    @staticmethod
    def _enum_value(var: tk.StringVar, choices) -> int:
        text = var.get()
        for label, val in choices:
            if label == text:
                return val
        try:
            return int(text.split()[0])
        except (ValueError, IndexError):
            return 0

    def _apply_combo(self, key: str, var: tk.StringVar, choices) -> None:
        val = self._enum_value(var, choices)
        self.app.link.sim_set(**{key: val})
        self.app.set_status("!SIMV %s=%d" % (key, val))

    def _apply_profile(self) -> None:
        self._set_profile(self.var_profile.get())

    def _set_profile(self, profile: str) -> None:
        self.var_profile.set(profile)
        self.app.link.send_cmd("!SIM,%s" % profile)
        self.app.set_status("!SIM %s" % profile)

    # ---- 滑条 ----
    def _on_torque(self, _val=None) -> None:
        nm = self.var_torque.get()
        raw = int(round((nm + 20.5) / 0.01))
        raw = max(0, min(0xFFF, raw))
        self.lbl_torque.configure(text="%.2f Nm / raw %d" % (nm, raw))
        if self.var_auto.get():
            self.app.link.sim_set(torque=raw)

    def _on_speed(self, _val=None) -> None:
        kph = self.var_speed.get()
        self.lbl_speed.configure(text="%.0f kph / uiSpeed %d" % (kph, int(kph)))
        if self.var_auto.get():
            self.app.link.sim_set(speed=int(kph))

    GEAR_MAP = {"P": 1, "R": 2, "N": 3, "D": 4}
    GEAR_NAMES = {1: "P", 2: "R", 3: "N", 4: "D"}

    def _apply_gear(self) -> None:
        g = self.GEAR_MAP.get(self.var_gear.get(), 4)
        self.var_gear_scale.set(float(g))
        self.lbl_gear.configure(text="%s (%d)" % (self.GEAR_NAMES.get(g, "?"), g))
        self.app.link.sim_set(gear=g)
        self.app.set_status("!SIMV gear=%d" % g)

    def _on_gear_scale(self, _val=None) -> None:
        g = max(1, min(4, int(round(self.var_gear_scale.get()))))
        name = self.GEAR_NAMES.get(g, "?")
        self.lbl_gear.configure(text="%s (%d)" % (name, g))
        if self.var_gear.get() != name:
            self.var_gear.set(name)
            if self.var_auto.get():
                self.app.link.sim_set(gear=g)
                self.app.set_status("!SIMV gear=%d" % g)

    def push_all(self) -> None:
        ap = self._enum_value(self.var_ap, AP_CHOICES)
        hands = self._enum_value(self.var_hands, HANDS_CHOICES)
        level = self._enum_value(self.var_level, LEVEL_CHOICES)
        raw = max(0, min(0xFFF, int(round((self.var_torque.get() + 20.5) / 0.01))))
        gear = {"P": 1, "R": 2, "N": 3, "D": 4}.get(self.var_gear.get(), 4)
        self.app.link.sim_set(ap=ap, hands=hands, handslevel=level,
                              torque=raw, speed=int(self.var_speed.get()), gear=gear)
        self.app.set_status("已下发全部模拟参数")

    # ---- 场景 ----
    def _scenario(self, name: str) -> None:
        if name == "noa_warn":
            self.var_ap.set(AP_CHOICES[5][0])
            self.var_hands.set(HANDS_CHOICES[2][0])
            self.var_level.set(LEVEL_CHOICES[2][0])
            self.app.link.send_cmd("!SIMV,ap=5,hands=2,handslevel=2")
            self.app.set_status("场景：NOA + 手扶告警")
        elif name == "torque_nag":
            self.var_torque.set(12.0)
            self._on_torque()
            self.var_level.set(LEVEL_CHOICES[3][0])
            self.app.link.send_cmd("!SIMV,torque=%d,handslevel=3"
                                   % int(round((12.0 + 20.5) / 0.01)))
            self.app.set_status("场景：正向扭矩 nag")

    def _scenario_reset(self) -> None:
        self.var_ap.set(AP_CHOICES[5][0])
        self.var_hands.set(HANDS_CHOICES[0][0])
        self.var_level.set(LEVEL_CHOICES[1][0])
        self.var_torque.set(0.0)
        self.var_speed.set(0.0)
        self.var_gear.set("D")
        self.var_gear_scale.set(4.0)
        self.lbl_gear.configure(text="D (4)")
        self._on_torque()
        self._on_speed()
        self.app.link.send_cmd("!SIMV,ap=5,hands=0,handslevel=1,torque=2050,speed=0,gear=4")
        self.app.set_status("模拟参数已复位")

    # ---- 回显 ----
    def apply_stat(self, stat: dict) -> None:
        """@STAT 到达时立即刷新回显（图省事：只缓存，_refresh 统一渲染）。"""
        sim = stat.get("sim") if isinstance(stat, dict) else None
        if isinstance(sim, dict):
            self._last_sim = sim

    def _refresh(self) -> None:
        try:
            st = (self.app.link.last_stat or {}).get("sim") or self._last_sim or None
            if st:
                self.lbl_echo.configure(
                    text=("profile=%-5s running=%-5s sent=%-7s ap=%-2s hands=%-2s "
                          "level=%-2s torque=%-5s speed=%-4s gear=%s"
                          % (st.get("profile", "-"), st.get("running", "-"),
                             st.get("sent", "-"), st.get("ap", "-"),
                             st.get("hands", "-"), st.get("handsOnLevel", "-"),
                             st.get("torque", "-"), st.get("speed", "-"),
                             st.get("gear", "-"))))
            else:
                self.lbl_echo.configure(text="（等待 @STAT …）")
        finally:
            self.after(700, self._refresh)


def sim_command(profile: str, **params) -> str:
    """供 selftest / HTTP 复用：构造 !SIM / !SIMV 命令行。"""
    if profile in ("off", "t2can", "p4can") and not params:
        return "!SIM,%s" % profile
    kv = ",".join("%s=%s" % (k, v) for k, v in params.items())
    return "!SIMV," + kv if kv else "!SIM,%s" % profile
