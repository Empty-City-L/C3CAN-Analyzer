"""main.py —— C3CAN Analyzer 上位机入口

python pc\main.py
    --sim            启动即进入离线模拟模式（t2can）
    --port COM17     启动即连接串口
    --tcp HOST:PORT  启动即连接 TCP
    --demo           启动后立刻回放一段内置演示数据

设计要点：
  * 单进程 tkinter，左侧 Notebook（报文表 / 信号曲线 / 统计），
    右侧 Notebook（解码 / 发送 / 网关 / 模拟 / 工具 / 控制台）。
  * 所有 IO 在 canlink 的后台线程里；UI 主线程只做 after() 轮询队列。
  * 深色主题，1280x800，可缩放。
"""
from __future__ import annotations

import argparse
import json
import os
import queue
import sys
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk
from typing import List, Optional

import decoder
import settings
import theme as T
from canlink import (
    DEFAULT_BAUD, DEVICE_AP_IP, DEVICE_TCP_PORT, CanLink, demo_frames, serial_ports,
)
from frames import (
    DataFrame, ReplayPlayer, RingBuffer, frames_from_log, open_log_writer,
)

POLL_MS = 40
BATCH_LIMIT = 6000


def _geometry_ok(geo: str) -> bool:
    """`geometry()` 在窗口还没真正布局时返回 `1x1+0+0`，存下来下次就会开出
    1x1 的窗口，等于把程序废掉。这里只接受尺寸合理的值。"""
    try:
        size = geo.split("+")[0].split("-")[0]
        w, h = size.split("x")
        return int(w) >= 800 and int(h) >= 500
    except Exception:
        return False


class App(tk.Tk):
    # ------------------------------------------------------------
    def __init__(self, args: argparse.Namespace) -> None:
        super().__init__()
        self.args = args
        self.title("C3CAN Analyzer 上位机  v1.1  —  3CAN 特斯拉分析台")
        self.geometry("1280x800")
        self.minsize(1100, 680)
        T.apply_theme(self)

        self.link = CanLink()
        self.ring = RingBuffer(60000)
        self.last_detail: Optional[DataFrame] = None
        self.recorders: List[object] = []
        self.record_paths: List[str] = []
        self.logging_on = False
        self._replay: Optional[ReplayPlayer] = None
        self._replay_q: "queue.Queue[DataFrame]" = queue.Queue(maxsize=200000)
        self._frame_count = 0
        self._last_fps_t = time.monotonic()
        self._last_fps_n = 0
        self._fps = 0.0

        self._build()
        self._init_3can_state()
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        self.after(POLL_MS, self._pump)
        self.after(1000, self._refresh_counters)

        # 命令行优先，其次上次使用的配置，最后才是默认的离线模拟
        self._restore_settings()

        if args.sim:
            self.connect_sim("3can")
        elif args.port:
            self.var_backend.set("串口")
            self.var_port.set(args.port)
            self.connect_serial()
        elif args.tcp:
            host, _, port = args.tcp.partition(":")
            self.var_backend.set("TCP")
            self.var_host.set(host or DEVICE_AP_IP)
            self.var_tcp_port.set(port or str(DEVICE_TCP_PORT))
            self.connect_tcp()
        elif self._autoconnect_hint:
            self._auto_connect_last()
        if args.demo:
            self.after(400, self.load_demo)

    # ============================================================
    #  3CAN 在线状态
    # ============================================================
    def _init_3can_state(self) -> None:
        """连上后自动拉拓扑，并保持 @STAT 轮询 —— 三路灯要靠它变色。"""
        self._3can_polled = False
        self._last_stat_req = 0.0
        self.after(1500, self._3can_bootstrap)
        self.after(3000, self._stat_tick)

    def _3can_bootstrap(self) -> None:
        if self._3can_polled:
            return
        if self.link.backend is not None:
            self._3can_polled = True
            try:
                self.link.send_businfo()
                self.link.send_cmd("!STAT")
            except Exception:
                pass
            return
        self.after(1500, self._3can_bootstrap)

    def _stat_tick(self) -> None:
        """每 3 秒问一次 @STAT：3CAN 拓扑/串线灯不是一次性的，要持续可见。"""
        try:
            now = time.monotonic()
            if (self.link.backend is not None
                    and now - self._last_stat_req >= 3.0):
                self._last_stat_req = now
                self.link.send_cmd("!STAT")
        except Exception:
            pass
        finally:
            self.after(2000, self._stat_tick)

    # ============================================================
    #  配置记忆
    # ============================================================
    def _restore_settings(self) -> None:
        """把上次的串口/波特率/窗口大小恢复出来。"""
        st = settings.load()
        self._settings = st
        self._autoconnect_hint = False
        try:
            port = str(st.get("port") or "").strip()
            if port:
                self.var_port.set(port)
            baud = str(st.get("baud") or "").strip()
            if baud:
                self.var_baud.set(baud)
            host = str(st.get("host") or "").strip()
            if host:
                self.var_host.set(host)
            tcp_port = str(st.get("tcp_port") or "").strip()
            if tcp_port:
                self.var_tcp_port.set(tcp_port)
            backend = str(st.get("backend") or "").strip()
            if backend in ("串口", "TCP"):
                self.var_backend.set(backend)
                self._autoconnect_hint = bool(st.get("autoconnect", True)) and bool(port)
            geo = str(st.get("geometry") or "").strip()
            if _geometry_ok(geo):
                self.geometry(geo)
        except Exception:
            pass

    def _auto_connect_last(self) -> None:
        """双击打开时自动连上次用的串口。连不上会自己退避重试，不弹框。"""
        backend = str(self.var_backend.get())
        try:
            if backend == "串口":
                self.connect_serial()
            elif backend == "TCP":
                self.connect_tcp()
        except Exception as exc:
            self.set_status("自动连接失败: %s" % exc)

    def _save_settings(self) -> None:
        try:
            st = dict(getattr(self, "_settings", None) or settings.load())
            st["backend"] = str(self.var_backend.get())
            st["port"] = str(self.var_port.get()).strip()
            st["baud"] = str(self.var_baud.get()).strip()
            st["host"] = str(self.var_host.get()).strip()
            st["tcp_port"] = str(self.var_tcp_port.get()).strip()
            geo = self.geometry()
            if _geometry_ok(geo):
                st["geometry"] = geo
            st["autoconnect"] = True
            settings.save(st)
        except Exception:
            pass

    # ============================================================
    #  布局
    # ============================================================
    def _build(self) -> None:
        self._build_toolbar()

        self.paned = ttk.PanedWindow(self, orient="horizontal")
        self.paned.pack(side="top", fill="both", expand=True, padx=6, pady=(0, 4))

        left = ttk.Frame(self.paned)
        self.nb_left = ttk.Notebook(left)
        self.nb_left.pack(fill="both", expand=True)
        self.paned.add(left, weight=4)

        from ui_trace import TracePanel
        from ui_signals import SignalPanel
        from ui_stats import StatsPanel

        self.trace = TracePanel(self.nb_left, self)
        self.nb_left.add(self.trace, text="实时报文")
        self.signals = SignalPanel(self.nb_left, self)
        self.nb_left.add(self.signals, text="信号曲线")
        self.stats = StatsPanel(self.nb_left, self)
        self.nb_left.add(self.stats, text="统计 / ID")

        right = ttk.Frame(self.paned)
        self.nb_right = ttk.Notebook(right)
        self.nb_right.pack(fill="both", expand=True)
        self.paned.add(right, weight=2)

        self._build_detail(self.nb_right)

        from ui_tx import TxPanel
        from ui_gateway import GatewayPanel
        from ui_console import ConsolePanel
        from ui_sim import SimPanel
        from ui_tools import ToolsPanel
        from ui_3can import ThreeCanPanel
        from ui_expect import ExpectPanel

        # 3CAN 页放在最前面：新装两路的第一站就是它
        self.three = ThreeCanPanel(self.nb_right, self)
        self.nb_right.insert(0, self.three, text="3CAN")

        self.tx = TxPanel(self.nb_right, self)
        self.nb_right.add(self.tx, text="发送")
        self.gw = GatewayPanel(self.nb_right, self)
        self.nb_right.add(self.gw, text="网关")
        self.sim = SimPanel(self.nb_right, self)
        self.nb_right.add(self.sim, text="模拟")
        self.expect = ExpectPanel(self.nb_right, self)
        self.nb_right.add(self.expect, text="验收")
        self.tools = ToolsPanel(self.nb_right, self)
        self.nb_right.add(self.tools, text="工具")
        self.console = ConsolePanel(self.nb_right, self)
        self.nb_right.add(self.console, text="控制台")

        self._build_statusbar()
        self.after(120, self._init_sash)

    def _init_sash(self) -> None:
        """左右分栏初次分配。

        右侧现在有 7 个标签（3CAN / 解码 / 发送 / 网关 / 模拟 / 验收 / 工具 / 控制台），
        38% 宽度下标签本身就被挤掉，"验收"页会看不见。给到 44% 后能全部展开。"""
        try:
            self.update_idletasks()
            total = self.paned.winfo_width()
            if total > 200:
                self.paned.sashpos(0, int(total * 0.455))
        except tk.TclError:
            pass

    def _build_toolbar(self) -> None:
        bar = ttk.Frame(self)
        bar.pack(side="top", fill="x", padx=6, pady=6)

        ttk.Label(bar, text="后端").pack(side="left")
        self.var_backend = tk.StringVar(value="离线模拟 (3can)")
        cb = ttk.Combobox(bar, textvariable=self.var_backend, width=16, state="readonly",
                          values=("串口", "TCP", "离线模拟 (3can)",
                                  "离线模拟 (t2can)", "离线模拟 (p4can)"))
        cb.pack(side="left", padx=(2, 8))
        cb.bind("<<ComboboxSelected>>", lambda e: self._on_backend_change())

        self.frm_serial = ttk.Frame(bar)
        ttk.Label(self.frm_serial, text="串口").pack(side="left")
        self.var_port = tk.StringVar(value=self._guess_port())
        self.cb_port = ttk.Combobox(self.frm_serial, textvariable=self.var_port, width=9)
        self.cb_port.pack(side="left", padx=(2, 4))
        ttk.Button(self.frm_serial, text="刷新", width=5,
                   command=self._refresh_ports).pack(side="left", padx=(0, 8))
        ttk.Label(self.frm_serial, text="波特率").pack(side="left")
        self.var_baud = tk.StringVar(value=str(DEFAULT_BAUD))
        ttk.Combobox(self.frm_serial, textvariable=self.var_baud, width=8, state="readonly",
                     values=("921600", "460800", "230400", "115200")).pack(side="left",
                                                                          padx=(2, 8))

        self.frm_tcp = ttk.Frame(bar)
        ttk.Label(self.frm_tcp, text="主机").pack(side="left")
        self.var_host = tk.StringVar(value=DEVICE_AP_IP)
        ttk.Entry(self.frm_tcp, textvariable=self.var_host, width=14).pack(side="left",
                                                                         padx=(2, 6))
        ttk.Label(self.frm_tcp, text="端口").pack(side="left")
        self.var_tcp_port = tk.StringVar(value=str(DEVICE_TCP_PORT))
        ttk.Entry(self.frm_tcp, textvariable=self.var_tcp_port, width=6).pack(side="left",
                                                                            padx=(2, 8))

        self.btn_conn = ttk.Button(bar, text="连接", style="Accent.TButton", width=8,
                                   command=self._toggle_connect)
        self.btn_conn.pack(side="left", padx=(0, 6))
        ttk.Button(bar, text="断开", width=6, command=self.disconnect).pack(side="left")

        self.lbl_conn = ttk.Label(bar, text="未连接", style="Err.TLabel")
        self.lbl_conn.pack(side="left", padx=10)

        ttk.Button(bar, text="3CAN 自检", style="Accent.TButton", width=10,
                   command=self.quick_bench3).pack(side="right", padx=(4, 0))
        ttk.Button(bar, text="回放", width=6, command=self.open_replay).pack(side="right")
        ttk.Button(bar, text="演示数据", width=9,
                   command=self.load_demo).pack(side="right", padx=4)
        self.btn_log = ttk.Button(bar, text="开始记录", width=10, command=self._toggle_log)
        self.btn_log.pack(side="right", padx=4)
        ttk.Label(bar, text="格式").pack(side="right")
        self.var_logfmt = tk.StringVar(value="CSV + ASC")
        ttk.Combobox(bar, textvariable=self.var_logfmt, width=10, state="readonly",
                     values=("CSV + ASC", "仅 CSV", "仅 ASC")).pack(side="right", padx=(2, 6))

        self._on_backend_change()

    def _build_detail(self, parent: ttk.Notebook) -> None:
        frame = ttk.Frame(parent)
        parent.add(frame, text=" 解码 ")

        top = ttk.Frame(frame)
        top.pack(side="top", fill="x", padx=6, pady=4)
        self.lbl_detail = ttk.Label(top, text="双击报文表中的任意一行查看逐位解码",
                                    style="Dim.TLabel")
        self.lbl_detail.pack(side="left")
        ttk.Button(top, text="复制", width=6,
                   command=self._copy_detail).pack(side="right", padx=2)
        ttk.Button(top, text="转发送页", width=9,
                   command=self._detail_to_tx).pack(side="right", padx=2)

        self.txt_detail = T.make_text(frame, height=30, wrap="none")
        vsb = ttk.Scrollbar(frame, orient="vertical", command=self.txt_detail.yview)
        self.txt_detail.configure(yscrollcommand=vsb.set, state="disabled")
        self.txt_detail.pack(side="left", fill="both", expand=True, padx=(6, 0), pady=(0, 6))
        vsb.pack(side="right", fill="y", padx=(0, 6), pady=(0, 6))

    def _build_statusbar(self) -> None:
        bar = ttk.Frame(self)
        bar.pack(side="bottom", fill="x", padx=6, pady=(0, 4))
        self.lbl_status = ttk.Label(bar, text="就绪", style="Dim.TLabel")
        self.lbl_status.pack(side="left")
        self.lbl_counters = ttk.Label(bar, text="帧 0 · TX 0 · 0 fps · 记录 关",
                                      style="Dim.TLabel", font=T.FONT_MONO)
        self.lbl_counters.pack(side="right")

    # ============================================================
    #  连接管理
    # ============================================================
    @staticmethod
    def _guess_port() -> str:
        ports = serial_ports()
        for p in ports:
            if "usb" in p.lower():
                return p
        if ports:
            return ports[0]
        return "COM17"

    def _refresh_ports(self) -> None:
        ports = serial_ports()
        self.cb_port.configure(values=ports)
        if ports and self.var_port.get() not in ports:
            self.var_port.set(ports[0])
        self.set_status("检测到串口: %s" % (", ".join(ports) if ports else "无"))

    def _on_backend_change(self) -> None:
        name = self.var_backend.get()
        self.frm_serial.pack_forget()
        self.frm_tcp.pack_forget()
        if name == "串口":
            self.frm_serial.pack(side="left", before=self.btn_conn)
            self._refresh_ports()
        elif name == "TCP":
            self.frm_tcp.pack(side="left", before=self.btn_conn)

    def _toggle_connect(self) -> None:
        if self.link.backend is not None:
            self.disconnect()
            return
        name = self.var_backend.get()
        if name == "串口":
            self.connect_serial()
        elif name == "TCP":
            self.connect_tcp()
        else:
            self.connect_sim("p4can" if "p4can" in name else "t2can")

    def connect_serial(self) -> None:
        port = self.var_port.get().strip()
        if not port:
            messagebox.showwarning("缺少串口", "请先选择或输入串口名（如 COM17）")
            return
        self._save_settings()
        try:
            baud = int(self.var_baud.get())
        except ValueError:
            baud = DEFAULT_BAUD
        self.link.open_serial(port, baud, reconnect=True)
        self.set_status("正在连接串口 %s @ %d …" % (port, baud))

    def connect_tcp(self) -> None:
        host = self.var_host.get().strip() or DEVICE_AP_IP
        try:
            port = int(self.var_tcp_port.get())
        except ValueError:
            port = DEVICE_TCP_PORT
        self._save_settings()
        self.link.open_tcp(host, port, reconnect=True)
        self.set_status("正在连接 TCP %s:%d …" % (host, port))

    def connect_sim(self, profile: str = "3can") -> None:
        if not str(self.var_backend.get()).startswith("离线"):
            self.var_backend.set("离线模拟 (%s)" % profile)
        self.link.open_sim(profile)
        self.set_status("离线模拟模式已启动（%s）" % profile)

    def disconnect(self) -> None:
        self.link.close()
        self._set_conn_label(False, "未连接")
        self.set_status("已断开")

    def _set_conn_label(self, ok: bool, text: str) -> None:
        self.lbl_conn.configure(text=text, style="Ok.TLabel" if ok else "Err.TLabel")

    # ============================================================
    #  事件泵
    # ============================================================
    def _pump(self) -> None:
        try:
            self._pump_once()
        except Exception as exc:  # UI 永不因单帧问题挂掉
            self.set_status("内部错误: %s" % exc)
        finally:
            self.after(POLL_MS, self._pump)

    def _pump_once(self) -> None:
        events = self.link.poll(BATCH_LIMIT)
        frames: List[DataFrame] = []

        for _ in range(BATCH_LIMIT):
            try:
                frames.append(self._replay_q.get_nowait())
            except queue.Empty:
                break

        for ev in events:
            kind = ev[0]
            if kind == "frame":
                frames.append(ev[1])
            elif kind == "stat":
                self._on_stat(ev[1])
            elif kind == "ack":
                self._on_ack(ev[1], ev[2])
            elif kind == "err":
                self.console.on_line("ERR", "@ERR,%s,%s" % (ev[1], ev[2]))
                self.set_status("设备报错 [%s] %s" % (ev[1], ev[2]))
            elif kind == "line":
                self.console.on_line(ev[1], ev[2])
            elif kind == "state":
                self._set_conn_label(bool(ev[1]), str(ev[2]))
                self.set_status(str(ev[2]))
            elif kind == "info":
                self.console.on_line("RX", str(ev[1]))

        if frames:
            self._dispatch_frames(frames)

    def _dispatch_frames(self, frames: List[DataFrame]) -> None:
        self.ring.extend(frames)
        self._frame_count += len(frames)
        self.trace.feed(frames)
        self.signals.feed(frames)
        self.stats.feed(frames)
        if self.logging_on:
            for w in self.recorders:
                try:
                    w.write_many(frames)
                except Exception:
                    pass
        if self.console.show_frames.get():
            self.console.on_frame(frames[-1])

    def _on_stat(self, stat) -> None:
        if not isinstance(stat, dict):
            return
        try:
            line = json.dumps(stat, ensure_ascii=False, separators=(",", ":"))
        except (TypeError, ValueError):
            line = str(stat)
        self.console.on_line("RX", "@STAT," + line[:2000])
        self.stats.apply_stat(stat)
        self.sim.apply_stat(stat)
        self.tx.apply_stat(stat)
        self.gw.apply_stat(stat)
        try:
            self.three.apply_stat(stat)
            self.tools.update_bus_badges(stat)
        except Exception:
            pass

    def _on_ack(self, cmd: str, obj) -> None:
        short = obj if isinstance(obj, str) else (
            "OK" if isinstance(obj, dict) and obj.get("ok", True) else str(obj))
        self.set_status("%s → %s" % (cmd, str(short)[:90]))
        # 控制台里还原成协议原文，便于对照 PROTOCOL.md 排查
        if isinstance(obj, str):
            body = obj
        else:
            try:
                body = json.dumps(obj, ensure_ascii=False, separators=(",", ":"))
            except (TypeError, ValueError):
                body = str(obj)
        self.console.on_line("RX", "@ACK,%s,%s" % (cmd, body or "{}"))
        self.tools.on_ack(cmd, obj)
        try:
            self.three.on_ack(cmd, obj)
        except Exception:
            pass
        try:
            self.expect.on_ack(cmd, obj)
        except Exception:
            pass

    # ============================================================
    #  解码详情
    # ============================================================
    def show_detail(self, frame: DataFrame) -> None:
        self.last_detail = frame
        try:
            text = decoder.decode_frame(frame).text()
        except Exception as exc:
            text = "解码失败: %s" % exc
        self.txt_detail.configure(state="normal")
        self.txt_detail.delete("1.0", "end")
        self.txt_detail.insert("1.0", text)
        self.txt_detail.configure(state="disabled")
        msg = decoder.get_message(frame.bus, frame.can_id)
        self.lbl_detail.configure(
            text="%s 0x%03X  %s" % (frame.bus, frame.can_id,
                                    msg.name if msg else "未知报文"))
        self.nb_right.select(0)

    def _copy_detail(self) -> None:
        text = self.txt_detail.get("1.0", "end").strip()
        if not text:
            return
        self.clipboard_clear()
        self.clipboard_append(text)
        self.set_status("解码结果已复制到剪贴板")

    def _detail_to_tx(self) -> None:
        if self.last_detail is None:
            return
        f = self.last_detail
        self.tx.var_bus.set(f.bus)
        self.tx.var_id.set("%X" % f.can_id)
        self.tx.var_dlc.set(str(f.dlc))
        self.tx.var_data.set(" ".join("%02X" % b for b in f.data))
        self.tx.var_ext.set(f.ext)
        self.nb_right.select(1)

    # ============================================================
    #  日志记录
    # ============================================================
    def _toggle_log(self) -> None:
        if self.logging_on:
            self._stop_log()
            return
        name = time.strftime("c3can_%Y%m%d_%H%M%S")
        base = os.path.join(os.getcwd(), "logs")
        try:
            os.makedirs(base, exist_ok=True)
        except OSError:
            base = os.getcwd()
        fmt = self.var_logfmt.get()
        paths: List[str] = []
        if fmt in ("CSV + ASC", "仅 CSV"):
            paths.append(os.path.join(base, name + ".csv"))
        if fmt in ("CSV + ASC", "仅 ASC"):
            paths.append(os.path.join(base, name + ".asc"))
        try:
            self.recorders = [open_log_writer(p) for p in paths]
        except OSError as exc:
            messagebox.showerror("无法写日志", str(exc))
            return
        self.record_paths = paths
        self.logging_on = True
        self.btn_log.configure(text="停止记录")
        self.set_status("开始记录: %s" % ", ".join(paths))

    def _stop_log(self) -> None:
        self.logging_on = False
        for w in self.recorders:
            try:
                w.close()
            except Exception:
                pass
        self.recorders = []
        self.btn_log.configure(text="开始记录")
        self.set_status("记录已保存: %s" % ", ".join(self.record_paths))

    # ============================================================
    #  回放 / 演示
    # ============================================================
    def open_replay(self) -> None:
        path = filedialog.askopenfilename(
            title="选择回放日志", filetypes=[("CAN 日志", "*.csv *.asc"),
                                            ("CSV", "*.csv"), ("ASC", "*.asc"),
                                            ("所有文件", "*.*")])
        if not path:
            return
        try:
            frames = frames_from_log(path, rebase=True)
        except OSError as exc:
            messagebox.showerror("读取失败", str(exc))
            return
        if not frames:
            messagebox.showwarning("空日志", "该文件没有解析到任何帧")
            return
        self._start_replay(frames, speed=1.0, label=os.path.basename(path))

    def load_demo(self) -> None:
        frames = demo_frames(1600, "t2can")
        if frames:
            self._start_replay(frames, speed=6.0, label="内置演示数据")

    def _start_replay(self, frames: List[DataFrame], speed: float, label: str) -> None:
        self._stop_replay()
        self._replay = ReplayPlayer(frames, self._replay_emit, speed=speed, loop=False)
        self._replay.start()
        self.set_status("回放：%s（%d 帧，速度 %.1fx）" % (label, len(frames), speed))

    def _replay_emit(self, f: DataFrame) -> None:
        try:
            self._replay_q.put_nowait(f)
        except queue.Full:
            pass

    def _stop_replay(self) -> None:
        if self._replay is not None:
            self._replay.stop()
            self._replay = None

    # ============================================================
    #  杂项
    # ============================================================
    def send_cmd(self, cmd: str) -> None:
        self.link.send_cmd(cmd)

    def quick_bench3(self) -> None:
        """顶栏一键：跑 3CAN 自检并把结果导到 3CAN 页 + 状态栏。"""
        self.nb_right.select(self.three)
        self.set_status("3CAN 自检开始（约 20 秒，三路回环 + 隔离 + 流量）…")
        self.three._bench()

    def set_status(self, text: str) -> None:
        lbl = getattr(self, "lbl_status", None)
        if lbl is not None:
            lbl.configure(text=text)

    def _refresh_counters(self) -> None:
        try:
            now = time.monotonic()
            dt = now - self._last_fps_t
            if dt >= 1.0:
                self._fps = (self._frame_count - self._last_fps_n) / dt
                self._last_fps_t = now
                self._last_fps_n = self._frame_count
            backend = {"serial": "串口", "tcp": "TCP", "sim": "模拟",
                       "none": "-"}.get(self.link.kind, self.link.kind)
            cross = getattr(self.link, "crosstalk_count", 0)
            self.lbl_counters.configure(
                text="帧 %d · TX %d · %.0f fps · 缓存 %d · 掉帧 %d · 记录 %s · 后端 %s "
                     "· %s · 串线 %d"
                % (self._frame_count, self.link.tx_frames, self._fps,
                   len(self.ring), self.link.dropped,
                   "开" if self.logging_on else "关", backend,
                   self.link.can_mode().upper(), cross),
                foreground=T.ERR if cross else T.FG_DIM)
        finally:
            self.after(1000, self._refresh_counters)

    def _on_close(self) -> None:
        try:
            self._save_settings()
            self._stop_replay()
            if self.logging_on:
                self._stop_log()
            self.link.close()
        finally:
            self.destroy()


# ============================================================
def build_argparser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="C3CAN Analyzer 上位机")
    p.add_argument("--sim", action="store_true", help="启动即进入离线模拟模式")
    p.add_argument("--port", help="启动即连接串口，如 COM17")
    p.add_argument("--tcp", help="启动即连接 TCP，如 192.168.4.1:3333")
    p.add_argument("--demo", action="store_true", help="启动后回放内置演示数据")
    return p


def main(argv: Optional[List[str]] = None) -> int:
    args = build_argparser().parse_args(argv)
    app = App(args)
    app.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())