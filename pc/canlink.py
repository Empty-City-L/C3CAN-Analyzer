"""canlink.py —— 串口 / TCP / 离线模拟 三种后端 + 行协议解析

契约见 docs/PROTOCOL.md：
  设备 -> PC  @CAN,<session>,<seq>,<t_us>,<bus>,<flags>,<ID>,<dlc>,<data>
  应答        @ACK,<cmd>,<json>   /  @ERR,<cmd>,<msg>   /  @STAT,<json>
  命令        !PING !STAT !STREAM !TX !SPEED !MODE !FILTER !CYCLIC !GW
              !SIM !SIMV !PROBE !AUTOBAUD !BENCH !SNAP !CLEAR !RESET

线程模型：每个后端一个读线程 + 一个写线程（串口用 pyserial，TCP 用 socket），
所有结果只通过 CanLink.queue 交给 UI；UI 主线程绝不碰 IO。
"""
from __future__ import annotations

import json
import queue
import socket
import threading
import time
import urllib.request
from typing import Any, Callable, Dict, List, Optional, Tuple

try:  # pyserial 已安装，但缺了也不能让整个程序炸掉
    import serial  # type: ignore
    from serial.tools import list_ports  # type: ignore
except Exception:  # pragma: no cover - 只在无 pyserial 环境触发
    serial = None  # type: ignore
    list_ports = None  # type: ignore

from decoder import tesla_checksum, write_le
from frames import DataFrame, hex_to_bytes, parse_can_line

DEFAULT_BAUD = 921600
DEVICE_AP_IP = "192.168.4.1"
DEVICE_TCP_PORT = 3333

COMMANDS = (
    "!PING", "!STAT", "!STREAM on|off", "!TX <bus>,<id>,<dlc>,<hex>[,ext][,rtr]",
    "!SPEED <bus>,<bitrate>", "!MODE <bus>,<normal|listen|loopback|oneshot>",
    "!BUS <bus>,on|off",
    "!BUSINFO",                       # 三路拓扑速览
    "!BUSUP [bitrate]",               # 三路整体重建
    "!LOOP <bus>",                    # 单路控制器回环（新装一路先测这个）
    "!XTAL <bus>,<hz>",               # 现场改正 MCP 晶振（8M/16M）
    "!REG [bus]",
    "!SPITEST [bus]",
    "!FILTER <bus>,<id>,<mask>", "!CYCLIC add|del|clr|on|off|list ...",
    "!GW <from>,<to>,<idlist|*>", "!SIM <off|t2can|p4can|3can>",
    "!SIMV key=value,...", "!PROBE <bus>[,ms]", "!AUTOBAUD <bus>",
    "!BENCH <sec>[,profile]", "!SNAP start|stop|dump", "!CLEAR", "!RESET",
)

# 三路专属 ID：台架自检时每路发这个，别的路收到就是串线。
# 与 firmware/cmd.cpp 的 BENCH_OWN_ID[] 必须保持一致（tests/test_protocol.py 会比对）。
BENCH_OWN_ID = {"A": 0x6A1, "B": 0x6A2, "C": 0x6A3}
BUS_LIST = ("A", "B", "C")


# ============================================================
#  事件类型（队列消息）
#   ("frame", DataFrame)
#   ("stat",  dict)
#   ("ack",   cmd, obj)           obj 为 dict / str / None
#   ("err",   cmd, msg)
#   ("line",  direction, text)   原始行，供控制台显示
#   ("state", connected: bool, text)
#   ("info",  text)
# ============================================================
Event = Tuple[Any, ...]


def parse_stat(line: str) -> Optional[Dict[str, Any]]:
    """'@STAT,{...}' -> dict"""
    body = line.strip()
    if body.upper().startswith("@STAT"):
        body = body[5:]
    body = body.lstrip(",").strip()
    if not body:
        return None
    try:
        obj = json.loads(body)
    except json.JSONDecodeError:
        return None
    return obj if isinstance(obj, dict) else None


def parse_ack(line: str) -> Tuple[Optional[str], Any]:
    """'@ACK,!TX,{"ok":true}' -> ("!TX", {"ok": True})"""
    body = line.strip()
    if body.upper().startswith("@ACK"):
        body = body[4:]
    body = body.lstrip(",")
    cmd, _, rest = body.partition(",")
    rest = rest.strip()
    obj: Any = None
    if rest:
        try:
            obj = json.loads(rest)
        except json.JSONDecodeError:
            obj = rest
    return cmd.strip(), obj


def parse_err(line: str) -> Tuple[str, str]:
    body = line.strip()
    if body.upper().startswith("@ERR"):
        body = body[4:]
    body = body.lstrip(",")
    cmd, _, msg = body.partition(",")
    return cmd.strip(), msg.strip()


def parse_line(line: str) -> Optional[Event]:
    """统一入口：任意一行 -> 事件。"""
    s = line.strip("\r\n ")
    if not s:
        return None
    u = s.upper()
    if u.startswith("@CAN,"):
        f = parse_can_line(s)
        return ("frame", f) if f is not None else None
    if u.startswith("@STAT"):
        st = parse_stat(s)
        return ("stat", st) if st is not None else ("info", s)
    if u.startswith("@ACK"):
        cmd, obj = parse_ack(s)
        return ("ack", cmd, obj)
    if u.startswith("@ERR"):
        cmd, msg = parse_err(s)
        return ("err", cmd, msg)
    return ("info", s)


# ============================================================
#  离线车辆模拟（不接硬件也能演示 / 自检）
# ============================================================
class SimVehicle:
    """按 firmware/sim.cpp 的位布局生成特斯拉帧（0x399/0x39B/0x389/0x370/...）。"""

    PROFILES = ("t2can", "p4can", "3can", "off")

    def __init__(self, profile: str = "3can") -> None:
        self.profile = profile if profile in self.PROFILES else "3can"
        self.running = True
        self.ap = 5
        self.hands = 0
        self.hands_on_level = 1
        self.torque = 2050          # 0.01 Nm/LSB，2050 = 0 Nm
        self.speed = 0              # kph
        self.gear = 4               # 4 = D
        self.system_state = 4
        self.acc_state = 0
        self.esp_mode = 1
        self.brake = 0
        self.pedal = 0.0
        self.speed_limit_mph = 45.0
        self.counter399 = 0
        self.counter39B = 0
        self.counter370 = 0
        self.counter257 = 0
        self.counter2B9 = 0
        self.counter145 = 0
        self.counter118 = 0
        self.sent = 0
        self.tick = 0

    def _csum(self, d: bytearray, can_id: int, idx: int = 7) -> None:
        d[idx] = tesla_checksum(can_id, d, idx)

    # ---- 帧构造（与固件 sim.cpp 逐位一致）----
    def build_399(self) -> bytes:
        d = bytearray(8)
        write_le(d, 0, 4, self.ap & 0x0F)
        write_le(d, 42, 4, self.hands & 0x0F)
        write_le(d, 52, 4, self.counter399 & 0x0F)
        self._csum(d, 0x399)
        return bytes(d)

    def build_39B(self) -> bytes:
        d = bytearray(8)
        write_le(d, 0, 4, self.ap & 0x0F)
        write_le(d, 42, 4, self.hands & 0x0F)
        write_le(d, 52, 4, self.counter39B & 0x0F)
        self._csum(d, 0x39B)
        return bytes(d)

    def build_389(self) -> bytes:
        d = bytearray(8)
        lim = int(self.speed_limit_mph / 0.4 + 0.5) & 0x1FF
        write_le(d, 0, 9, lim)
        write_le(d, 52, 4, self.counter399 & 0x0F)
        self._csum(d, 0x389)
        return bytes(d)

    def build_370(self) -> bytes:
        d = bytearray(8)
        raw = self.torque & 0x0FFF
        d[2] = (d[2] & 0xF0) | ((raw >> 8) & 0x0F)
        d[3] = raw & 0xFF
        write_le(d, 38, 2, self.hands_on_level & 0x03)
        write_le(d, 48, 4, self.counter370 & 0x0F)
        self._csum(d, 0x370)
        return bytes(d)

    def build_257(self) -> bytes:
        d = bytearray(8)
        write_le(d, 8, 4, self.counter257 & 0x0F)
        write_le(d, 24, 9, self.speed & 0x1FF)
        vs = int((self.speed + 40.0) / 0.08 + 0.5) & 0x1FFF
        write_le(d, 43, 13, vs)
        self._csum(d, 0x257, 0)
        return bytes(d)

    def build_2B9(self) -> bytes:
        d = bytearray(8)
        write_le(d, 0, 12, int(self.speed * 10) & 0xFFF)
        write_le(d, 12, 4, self.acc_state & 0x0F)
        write_le(d, 53, 3, self.counter2B9 & 0x07)
        self._csum(d, 0x2B9)
        return bytes(d)

    def build_118(self) -> bytes:
        d = bytearray(8)
        write_le(d, 8, 4, self.counter118 & 0x0F)
        write_le(d, 16, 3, self.system_state & 0x07)
        write_le(d, 21, 3, self.gear & 0x07)
        write_le(d, 32, 8, int(self.pedal / 0.4 + 0.5) & 0xFF)
        self._csum(d, 0x118, 0)
        return bytes(d)

    def build_145(self) -> bytes:
        d = bytearray(8)
        write_le(d, 8, 4, self.counter145 & 0x0F)
        write_le(d, 12, 2, self.esp_mode & 0x03)
        write_le(d, 20, 1, 1 if self.brake else 0)
        self._csum(d, 0x145, 0)
        return bytes(d)

    def build_zero(self, can_id: int) -> bytes:
        """全零载荷 + 正确校验（0x3E9/0x3F5/0x2E1 这类演示帧）。"""
        d = bytearray(8)
        self._csum(d, can_id)
        return bytes(d)  # 已含校验（_csum 写入 csum_index 位）

    # ---- 一周期 ----
    def tick_frames(self) -> List[Tuple[str, int, bytes]]:
        if not self.running:
            return []
        self.tick += 1
        self.counter399 = (self.counter399 + 1) & 0x0F
        self.counter39B = (self.counter39B + 1) & 0x0F
        self.counter257 = (self.counter257 + 1) & 0x0F
        self.counter2B9 = (self.counter2B9 + 1) & 0x07
        self.counter145 = (self.counter145 + 1) & 0x0F
        self.counter118 = (self.counter118 + 1) & 0x0F
        self.counter370 = (self.counter370 + 1) & 0x0F
        if not self.running or self.profile == "off":
            return []
        out: List[Tuple[str, int, bytes]] = []
        # 三路都打：A=CHASSIS，B=BODY/VEH，C=PARTY。
        # 各路的 ID 集合刻意不重叠，台架自检才能靠"某路出现别路 ID"判串线。
        out.append(("A", 0x399, self.build_399()))
        out.append(("A", 0x39B, self.build_39B()))
        if self.tick % 5 == 0:
            out.append(("A", 0x389, self.build_389()))
        if self.profile in ("t2can", "3can"):
            out.append(("C", 0x370, self.build_370()))
            if self.tick % 5 == 0:
                out.append(("C", 0x257, self.build_257()))
            if self.tick % 10 == 0:
                out.append(("C", 0x2B9, self.build_2B9()))
                out.append(("C", 0x145, self.build_145()))
        if self.profile == "3can":
            out.append(("B", 0x118, self.build_118()))
            if self.tick % 4 == 0:
                out.append(("B", 0x145, self.build_145()))
        if self.tick % 10 == 0:
            if self.profile != "3can":
                out.append(("B", 0x118, self.build_118()))
                out.append(("B", 0x145, self.build_145()))
            out.append(("B", 0x3E9, self.build_zero(0x3E9)))
            out.append(("B", 0x3F5, self.build_zero(0x3F5)))
            out.append(("B", 0x2E1, self.build_zero(0x2E1)))
        self.sent += len(out)
        return out

    def period_s(self) -> float:
        if self.profile == "p4can":
            return 0.010
        return 0.020

    def status(self, session: int, seq: int, uptime_ms: int) -> Dict[str, Any]:
        def bus(name: str, drv: str, ref_hz: int = 0) -> Dict[str, Any]:
            return {"bus": name, "drv": drv, "ctrl": drv, "ok": True,
                    "present": True, "enabled": True,
                    "bitrate": 500000, "mode": "normal",
                    "ref_hz": ref_hz, "one_shot": True,
                    "rx": self.sent + 1200, "tx": 0, "txFail": 0,
                    "rxRate": int(4 / self.period_s() * 0.25), "txRate": 0,
                    "tec": 0, "rec": 0, "eflg": 0, "busOff": 0,
                    "rxOverrun": 0, "rxNoise": 0, "queueFlush": 0, "load": 31}

        return {
            "fw": "C3CAN-Analyzer (sim)", "ver": "1.0.0", "uptime_ms": uptime_ms,
            "session": session, "seq": seq, "free_heap": 182344,
            "min_heap": 150000, "loop_max_us": 3400, "ring_dropped": 0,
            "stream": self.running, "snapshot": False,
            "active_buses": 3, "present_buses": 3,
            "triple_ready": True, "can_mode": "3can", "mcp_count": 2,
            "buses": [bus("A", "MCP2515", 8000000), bus("B", "MCP2515", 8000000),
                      bus("C", "TWAI", 8000000)],
            "sim": {"profile": self.profile, "running": self.running,
                    "sent": self.sent, "ap": self.ap, "hands": self.hands,
                    "torque": self.torque, "speed": self.speed, "gear": self.gear,
                    "handsOnLevel": self.hands_on_level},
            "gw": [], "cyclic": [],
        }


# ============================================================
#  后端基类
# ============================================================
class LinkBase:
    name = "base"

    def __init__(self, emit: Callable[[Event], None]) -> None:
        self.emit = emit
        self._stop = threading.Event()
        self._write_q: "queue.Queue[str]" = queue.Queue()
        self._reader: Optional[threading.Thread] = None
        self._writer: Optional[threading.Thread] = None
        self.connected = False
        self.session = 0
        self.seq = 0
        self.t_us = 0

    # ---- 生命周期 ----
    def start(self) -> None:
        self._stop.clear()
        self._reader = threading.Thread(target=self._run_read, daemon=True,
                                        name=self.name + "-rx")
        self._reader.start()
        self._writer = threading.Thread(target=self._run_write, daemon=True,
                                        name=self.name + "-tx")
        self._writer.start()

    def stop(self) -> None:
        self._stop.set()
        self._close_transport()
        cur = threading.current_thread()
        for t in (self._reader, self._writer):
            if t and t.is_alive() and t is not cur:
                t.join(timeout=1.0)
        self.connected = False

    def write_line(self, line: str) -> None:
        self._write_q.put(line if line.endswith("\n") else line + "\n")

    # ---- 子类实现 ----
    def _run_read(self) -> None:  # pragma: no cover
        raise NotImplementedError

    def _run_write(self) -> None:
        self._pump_writes()

    def _close_transport(self) -> None:
        pass

    def _send_bytes(self, text: str) -> None:  # pragma: no cover
        raise NotImplementedError

    def _pump_writes(self) -> None:
        # 注意：队列空时必须 continue 而不是 return。
        # 之前的写法让写线程在启动后第一次空轮询就退出，
        # 之后所有 send_cmd 都只入队、永远发不出去。
        while not self._stop.is_set():
            try:
                line = self._write_q.get(timeout=0.05)
            except queue.Empty:
                continue
            try:
                self._send_bytes(line)
            except Exception as exc:  # 断线写失败不致命
                self.emit(("line", "ERR", "发送失败: %s" % exc))

    # ---- 行分发 ----
    def feed_line(self, line: str) -> None:
        ev = parse_line(line)
        if ev is None:
            return
        if ev[0] == "frame":
            f = ev[1]
            self.session = f.session or self.session
            self.seq = f.seq or self.seq
            self.t_us = f.t_us or self.t_us
        self.emit(ev)


# ============================================================
#  串口后端
# ============================================================
class SerialLink(LinkBase):
    name = "serial"

    def __init__(self, emit: Callable[[Event], None], port: str,
                 baud: int = DEFAULT_BAUD, reconnect: bool = True) -> None:
        super().__init__(emit)
        self.port = port
        self.baud = baud
        self.reconnect = reconnect
        self._ser = None
        self._io_lock = threading.Lock()
        self._backoff = 0.5

    def _open(self) -> bool:
        if serial is None:
            self.emit(("state", False, "未安装 pyserial，无法使用串口"))
            return False
        try:
            self._ser = serial.Serial(self.port, self.baud, timeout=0.05,
                                      write_timeout=0.5)
            try:
                self._ser.reset_input_buffer()
            except Exception:
                pass
            self.connected = True
            self._backoff = 0.5
            self.emit(("state", True, "已连接串口 %s @ %d" % (self.port, self.baud)))
            return True
        except Exception as exc:
            self.connected = False
            self.emit(("state", False, "打开 %s 失败: %s" % (self.port, exc)))
            return False

    def _run_read(self) -> None:
        while not self._stop.is_set():
            with self._io_lock:
                ser = self._ser
            if ser is None:
                if not self._open():
                    if not self.reconnect:
                        return
                    if self._stop.wait(self._backoff):
                        return
                    self._backoff = min(5.0, self._backoff * 1.6)
                    continue
            try:
                with self._io_lock:
                    raw = self._ser.readline() if self._ser else b""
                if not raw:
                    continue
                text = raw.decode("utf-8", "replace")
                for line in text.replace("\r", "\n").split("\n"):
                    if line.strip():
                        self.feed_line(line)
            except Exception as exc:
                self.emit(("state", False, "串口读失败: %s" % exc))
                self.connected = False
                self._close_transport()
                if not self.reconnect:
                    return

    def _send_bytes(self, text: str) -> None:
        data = text.encode("ascii", "replace")
        with self._io_lock:
            if self._ser is None:
                raise IOError("串口未打开")
            self._ser.write(data)
            self._ser.flush()
            self.emit(("line", "TX", text.rstrip("\n")))

    def _close_transport(self) -> None:
        with self._io_lock:
            ser, self._ser = self._ser, None
        if ser is not None:
            try:
                ser.close()
            except Exception:
                pass


def serial_ports() -> List[str]:
    if list_ports is None:
        return []
    try:
        return [p.device for p in list_ports.comports()]
    except Exception:
        return []


# ============================================================
#  TCP 后端（设备串口透传 / socat 桥）
# ============================================================
class TcpLink(LinkBase):
    name = "tcp"

    def __init__(self, emit: Callable[[Event], None], host: str = DEVICE_AP_IP,
                 port: int = DEVICE_TCP_PORT, reconnect: bool = True) -> None:
        super().__init__(emit)
        self.host = host
        self.port = int(port)
        self.reconnect = reconnect
        self._sock: Optional[socket.socket] = None
        self._buf = b""
        self._io_lock = threading.Lock()

    def _open(self) -> bool:
        try:
            s = socket.create_connection((self.host, self.port), timeout=3.0)
            s.settimeout(0.2)
            try:
                s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            except Exception:
                pass
            with self._io_lock:
                self._sock = s
            self._buf = b""
            self.connected = True
            self.emit(("state", True,
                       "已连接 TCP %s:%d" % (self.host, self.port)))
            return True
        except Exception as exc:
            self.connected = False
            self.emit(("state", False, "TCP 连接 %s:%d 失败: %s"
                       % (self.host, self.port, exc)))
            return False

    def _run_read(self) -> None:
        backoff = 0.5
        while not self._stop.is_set():
            with self._io_lock:
                sock = self._sock
            if sock is None:
                if not self._open():
                    if not self.reconnect:
                        return
                    if self._stop.wait(backoff):
                        return
                    backoff = min(5.0, backoff * 1.6)
                    continue
                backoff = 0.5
            try:
                chunk = sock.recv(8192)
                if not chunk:
                    raise ConnectionError("对端关闭连接")
                self._buf += chunk
                while b"\n" in self._buf:
                    raw, self._buf = self._buf.split(b"\n", 1)
                    line = raw.decode("utf-8", "replace").strip()
                    if line:
                        self.feed_line(line)
            except socket.timeout:
                continue
            except Exception as exc:
                self.emit(("state", False, "TCP 读失败: %s" % exc))
                self.connected = False
                self._close_transport()
                if not self.reconnect:
                    return

    def _send_bytes(self, text: str) -> None:
        with self._io_lock:
            if self._sock is None:
                raise IOError("TCP 未连接")
            self._sock.sendall(text.encode("ascii", "replace"))
            self.emit(("line", "TX", text.rstrip("\n")))

    def _close_transport(self) -> None:
        with self._io_lock:
            s, self._sock = self._sock, None
        if s is not None:
            try:
                s.close()
            except Exception:
                pass


# ============================================================
#  离线模拟后端（实现与固件一致的命令应答）
# ============================================================
class SimLink(LinkBase):
    name = "sim"

    def __init__(self, emit: Callable[[Event], None], profile: str = "t2can") -> None:
        super().__init__(emit)
        self.veh = SimVehicle(profile)
        self.session = 7
        self.seq = 0
        self._cyclic: List[Dict[str, Any]] = []
        self._gw: List[Dict[str, Any]] = []
        self._started = time.monotonic()
        self.connected = True
        self._tick_lock = threading.Lock()

    def start(self) -> None:
        self.emit(("state", True, "离线模拟模式（%s）" % self.veh.profile))
        super().start()

    def set_profile(self, profile: str) -> None:
        profile = profile if profile in SimVehicle.PROFILES else "3can"
        with self._tick_lock:
            self.veh.profile = profile
            self.veh.running = profile != "off"

    def _uptime_ms(self) -> int:
        return int((time.monotonic() - self._started) * 1000)

    def _run_read(self) -> None:
        next_tick = time.monotonic()
        while not self._stop.is_set():
            now = time.monotonic()
            if now >= next_tick:
                next_tick = now + self.veh.period_s()
                with self._tick_lock:
                    batch = self.veh.tick_frames()
                for bus, cid, data in batch:
                    self.seq += 1
                    t_us = int((time.monotonic() - self._started) * 1_000_000)
                    f = DataFrame(t_us=t_us, bus=bus, can_id=cid, dlc=len(data),
                                  data=data, seq=self.seq, session=self.session,
                                  src="SIM")
                    self.emit(("frame", f))
            self._pump_writes()
            time.sleep(0.002)

    def _run_write(self) -> None:
        # 写队列由读线程循环里的 _pump_writes 消费
        while not self._stop.is_set():
            time.sleep(0.1)

    def _send_bytes(self, text: str) -> None:
        self.emit(("line", "TX", text.rstrip("\n")))
        self._handle_command(text.strip())

    # ---- 命令模拟 ----
    def _ack(self, cmd: str, obj: Any) -> None:
        self.emit(("ack", cmd, obj))

    def _err(self, cmd: str, msg: str) -> None:
        self.emit(("err", cmd, msg))

    def _handle_command(self, line: str) -> None:
        if not line.startswith("!"):
            self._err("?", "命令必须以 ! 开头")
            return
        parts = line.split(",")
        cmd = parts[0].strip().upper()
        args = [p.strip() for p in parts[1:]]
        v = self.veh

        if cmd == "!PING":
            self._ack("!PING", {"ok": True, "fw": "C3CAN-Analyzer", "ver": "1.0.0",
                                "sim": True, "uptime_ms": self._uptime_ms()})
        elif cmd == "!STAT":
            st = v.status(self.session, self.seq, self._uptime_ms())
            st["cyclic"] = list(self._cyclic)
            st["gw"] = list(self._gw)
            self.emit(("stat", st))
        elif cmd == "!STREAM":
            on = (args[0].lower() if args else "on") == "on"
            with self._tick_lock:
                v.running = on
            self._ack("!STREAM", {"ok": True, "stream": on})
        elif cmd == "!TX":
            try:
                bus = args[0].upper()[:1]
                cid = int(args[1], 16)
                dlc = int(args[2])
                data = hex_to_bytes(args[3] if len(args) > 3 else "")
                ext = len(args) > 4 and args[4].lower() == "ext"
                rtr = len(args) > 5 and args[5].lower() == "rtr"
            except (IndexError, ValueError) as exc:
                self._err("!TX", "参数错误: %s" % exc)
                return
            self.seq += 1
            f = DataFrame(t_us=int((time.monotonic() - self._started) * 1_000_000),
                          bus=bus, can_id=cid, dlc=dlc, data=data[:8],
                          seq=self.seq, session=self.session,
                          ext=ext, rtr=rtr, tx=True, src="SIM-TX")
            self.emit(("frame", f))
            self._ack("!TX", {"ok": True, "t_us": f.t_us})
        elif cmd == "!SPEED":
            self._ack("!SPEED", {"ok": True,
                                 "bus": args[0].upper()[:1] if args else "A",
                                 "bitrate": int(args[1]) if len(args) > 1
                                 and args[1].isdigit() else 500000})
        elif cmd == "!MODE":
            self._ack("!MODE", {"ok": True,
                                "bus": args[0].upper()[:1] if args else "A",
                                "mode": args[1].lower() if len(args) > 1 else "normal"})
        elif cmd == "!FILTER":
            self._ack("!FILTER", {"ok": True})
        elif cmd == "!BUS":
            bus = args[0].upper()[:1] if args else "A"
            on = (args[1].lower() if len(args) > 1 else "on") in ("on", "1", "true")
            self._ack("!BUS", {"ok": True, "bus": bus, "enabled": on})
        elif cmd == "!REG":
            self._ack("!REG", {"text": "MCP2515 @CS=10  present=1  (模拟后端)\n"
                                       "  CANSTAT=0x00 CANCTRL=0x0F EFLG=0x00\n"
                                       "  CNF1=0x00 CNF2=0x90 CNF3=0x82"})
        elif cmd == "!SPITEST":
            self._ack("!SPITEST", {"text": "模拟后端不执行 SPI 自检"})
        elif cmd == "!CYCLIC":
            act = args[0].lower() if args else "list"
            if act == "add":
                try:
                    entry = {"idx": len(self._cyclic), "bus": args[1].upper()[:1],
                             "id": int(args[2], 16), "period": int(args[3]),
                             "dlc": int(args[4]) if len(args) > 4 else 8,
                             "enabled": True, "sent": 0, "fail": 0}
                    self._cyclic.append(entry)
                    self._ack("!CYCLIC", {"ok": True, "idx": entry["idx"]})
                except (IndexError, ValueError) as exc:
                    self._err("!CYCLIC", "参数错误: %s" % exc)
            elif act == "clr":
                self._cyclic.clear()
                self._ack("!CYCLIC", {"ok": True, "count": 0})
            elif act in ("on", "off"):
                for e in self._cyclic:
                    e["enabled"] = act == "on"
                self._ack("!CYCLIC", {"ok": True})
            elif act == "del":
                if args and args[1].isdigit():
                    idx = int(args[1])
                    self._cyclic = [e for e in self._cyclic if e["idx"] != idx]
                self._ack("!CYCLIC", {"ok": True})
            else:
                self._ack("!CYCLIC", {"ok": True, "cyclic": self._cyclic})
        elif cmd == "!GW":
            if len(args) >= 3:
                self._gw.append({"from": args[0].upper()[:1],
                                 "to": args[1].upper()[:1], "ids": args[2]})
            self._ack("!GW", {"ok": True, "gw": self._gw})
        elif cmd == "!SIM":
            prof = args[0].lower() if args else "off"
            if prof in ("1",):
                prof = "t2can"
            elif prof in ("2",):
                prof = "p4can"
            elif prof in ("3",):
                prof = "3can"
            self.set_profile(prof)
            self._ack("!SIM", {"ok": True, "profile": prof, "running": v.running})
        elif cmd == "!SIMV":
            applied: Dict[str, Any] = {}
            for kv in args:
                if "=" not in kv:
                    continue
                k, _, val = kv.partition("=")
                k = k.strip().lower()
                try:
                    num = float(val)
                except ValueError:
                    continue
                with self._tick_lock:
                    if k == "ap":
                        v.ap = int(num) & 0x0F
                    elif k == "hands":
                        v.hands = int(num) & 0x0F
                    elif k in ("handslevel", "hol"):
                        v.hands_on_level = int(num) & 0x03
                    elif k == "torque":
                        v.torque = int(num) & 0x0FFF
                    elif k == "speed":
                        v.speed = max(0, int(num))
                    elif k == "gear":
                        v.gear = int(num) & 0x07
                    else:
                        continue
                applied[k] = num
            self._ack("!SIMV", {"ok": True, "applied": applied})
        elif cmd == "!PROBE":
            bus = args[0].upper()[:1] if args else "A"
            ms = int(args[1]) if len(args) > 1 and args[1].isdigit() else 2500
            self._ack("!PROBE", {"ok": True, "bus": bus, "ms": ms, "frames": 412,
                                 "edges": 90, "dominant": True,
                                 "polarity": "normal", "verdict": "PASS(sim)"})
        elif cmd == "!AUTOBAUD":
            bus = args[0].upper()[:1] if args else "A"
            self._ack("!AUTOBAUD", {"ok": True, "bus": bus,
                                    "results": [{"bitrate": 500000, "frames": 512,
                                                 "errors": 0, "score": 100},
                                                {"bitrate": 250000, "frames": 0,
                                                 "errors": 0, "score": 0}],
                                    "best": 500000})
        elif cmd == "!BENCH":
            sec = int(args[0]) if args and args[0].isdigit() else 20
            prof = args[1].lower() if len(args) > 1 else v.profile
            buses = []
            for name, drv, ref in (("A", "MCP2515", 8000000),
                                   ("B", "MCP2515", 8000000),
                                   ("C", "TWAI", 8000000)):
                buses.append({
                    "bus": name, "drv": drv, "present": True, "enabled": True,
                    "ok": True, "bitrate": 500000, "ref_hz": ref,
                    "loopback": (name != "C"),
                    "loop_applicable": (name != "C"),
                    "loop_sent": True, "loop_rx": 1,
                    "own_id": BENCH_OWN_ID[name], "own_tx": sec * 50,
                    "rx": sec * 40, "tx": sec * 50, "ids": 5,
                    "tec": 0, "rec": 0, "ack": True, "ack_unknown": False,
                    "pass": True, "crosstalk": []})
            # 模拟后端的报告也要跟固件同构，否则界面上一片空白，看不出字段对不对
            lines = ["[SIM] 3CAN 自检（离线模拟，非真实硬件）", "",
                     "--- [1/3] 控制器回环 ---"]
            for b in buses:
                if b.get("loop_applicable", True):
                    lines.append("  BUS %s : %-8s 回环通（模拟）" % (b["bus"], b["drv"]))
                else:
                    lines.append("  BUS %s : %-8s 无自环能力(不计入判定)"
                                 % (b["bus"], b["drv"]))
            lines.append("")
            lines.append("--- [2/3] 三路隔离（专属 ID A=0x6A1 B=0x6A2 C=0x6A3）---")
            for b in buses:
                lines.append("  BUS %s 专属 0x%03X 发 %lu 次:  无串线"
                             % (b["bus"], b["own_id"], b["own_tx"]))
            lines.append("")
            lines.append("--- [3/3] 流量 + 物理层 ---")
            for b in buses:
                lines.append(
                    "  BUS %s : RX+%lu TX+%lu TEC=%u REC=%u ACK=%s ID数=%lu"
                    % (b["bus"], b["rx"], b["tx"], b["tec"], b["rec"],
                       "有应答" if b["ack"] else "无应答", b["ids"]))
            lines += ["", "--- 判定 ---",
                      "  [PASS] 三路控制器全部就绪（A/B=MCP2515，C=TWAI）",
                      "  [PASS] 可自环的控制器回环都通",
                      "  [PASS] 三路互不串线",
                      "  [PASS] 三路合计收到 %d 帧" % (sec * 120),
                      "  结论: 3CAN 台架就绪（模拟数据）"]
            self._ack("!BENCH", {
                "ok": True, "sec": sec, "profile": prof,
                "verdict": "3CAN 台架就绪：三路在位、回环通、无串线、有流量 (sim)",
                "level": "ok", "active_buses": 3, "triple_pass": True,
                "crosstalk": 0, "total_rx": sec * 120, "total_tx": sec * 150,
                "peer_frames": 0, "buses": buses,
                "text": "\n".join(lines)})
        elif cmd == "!BUSINFO":
            self._ack("!BUSINFO", {
                "ok": True, "active": 3, "mcp_count": 2,
                "text": "=== 3CAN 拓扑 (sim) ===\n BUS A : MCP2515\n"
                        " BUS B : MCP2515\n BUS C : TWAI",
                "buses": [{"bus": "A", "drv": "MCP2515", "present": True,
                           "enabled": True, "ok": True, "ref_hz": 8000000,
                           "bitrate": 500000, "mode": "normal"},
                          {"bus": "B", "drv": "MCP2515", "present": True,
                           "enabled": True, "ok": True, "ref_hz": 8000000,
                           "bitrate": 500000, "mode": "normal"},
                          {"bus": "C", "drv": "TWAI", "present": True,
                           "enabled": True, "ok": True, "ref_hz": 8000000,
                           "bitrate": 500000, "mode": "normal"}]})
        elif cmd == "!LOOP":
            bus = args[0].upper()[:1] if args else "A"
            # 与真机一致：TWAI 在本固件里没有自环能力，标成不适用而不是"通过"，
            # 免得演示时给人"三路都能自环"的错觉。
            if bus == "C":
                self._ack("!LOOP", {
                    "ok": True, "applicable": False, "bus": bus,
                    "verdict": "no selftest",
                    "text": "[SIM] BUS C：TWAI 不提供控制器自环（与真机一致）\n"
                            "用 !PROBE,C 做总线级判读"})
            else:
                self._ack("!LOOP", {"ok": True, "applicable": True, "bus": bus,
                                    "verdict": "ok",
                                    "text": "[SIM] BUS %s 回环通过（模拟）" % bus})
        elif cmd == "!XTAL":
            bus = args[0].upper()[:1] if args else "A"
            hz = int(args[1]) if len(args) > 1 and args[1].isdigit() else 8000000
            self._ack("!XTAL", {"ok": True, "bus": bus, "before": hz, "now": hz,
                                "bitrate": 500000})
        elif cmd == "!BUSUP":
            self._ack("!BUSUP", {"ok": True, "active": 3, "bitrate": 500000,
                                 "text": "[SIM] 三路已重建"})
        elif cmd == "!SNAP":
            act = args[0].lower() if args else "start"
            self._ack("!SNAP", {"ok": True, "act": act, "frames": 512})
        elif cmd == "!CLEAR":
            self._ack("!CLEAR", {"ok": True, "cleared": ["stats", "ring"]})
        elif cmd == "!RESET":
            self.session += 1
            self.seq = 0
            self._ack("!RESET", {"ok": True, "session": self.session})
        else:
            self._err(cmd, "未知命令(sim)")


# ============================================================
#  统一入口
# ============================================================
class CanLink:
    """管理当前后端 + 事件队列 + 收发统计。UI 只与它打交道。"""

    QUEUE_MAX = 200_000

    def __init__(self) -> None:
        self.queue: "queue.Queue[Event]" = queue.Queue(maxsize=self.QUEUE_MAX)
        self.backend: Optional[LinkBase] = None
        self.dropped = 0
        self.frames_seen = 0
        self.tx_frames = 0
        self.err_events = 0
        self.last_stat: Dict[str, Any] = {}
        self.state_text = "未连接"
        self.connected = False
        # ---- 3CAN 在线串线监视 ----
        # 每路专属 ID（与固件 BENCH_OWN_ID 一致）。台架/自检发这些 ID 时，
        # 若在别的路上收到，就是两路接到了同一条总线。
        self.watch_own_ids = dict(BENCH_OWN_ID)
        self.crosstalk: List[Tuple[str, str, int]] = []   # (src_bus, seen_bus, id)
        self.crosstalk_count = 0
        self.bus_frames: Dict[str, int] = {b: 0 for b in BUS_LIST}
        self.bus_tx: Dict[str, int] = {b: 0 for b in BUS_LIST}

    # ---- 事件出口（被后端线程调用）----
    def _emit(self, ev: Event) -> None:
        kind = ev[0]
        if kind == "frame":
            f = ev[1]
            self.frames_seen += 1
            if f.bus in self.bus_frames:
                self.bus_frames[f.bus] += 1
            if f.tx:
                self.tx_frames += 1
                if f.bus in self.bus_tx:
                    self.bus_tx[f.bus] += 1
            else:
                self._check_crosstalk(f)
        elif kind == "err":
            self.err_events += 1
        elif kind == "stat":
            self.last_stat = ev[1] or {}
        elif kind == "state":
            self.connected = bool(ev[1])
            self.state_text = str(ev[2])
        try:
            self.queue.put_nowait(ev)
        except queue.Full:
            self.dropped += 1

    def _check_crosstalk(self, f) -> None:
        """收到帧时判串线：某路的专属 ID 出现在另一条路上。"""
        for src_bus, own in self.watch_own_ids.items():
            if f.can_id != own or f.bus == src_bus:
                continue
            self.crosstalk_count += 1
            if len(self.crosstalk) < 200:
                self.crosstalk.append((src_bus, f.bus, own))
            return

    def reset_counters(self) -> None:
        self.frames_seen = 0
        self.tx_frames = 0
        self.err_events = 0
        self.crosstalk.clear()
        self.crosstalk_count = 0
        for b in BUS_LIST:
            self.bus_frames[b] = 0
            self.bus_tx[b] = 0

    def bus_online(self) -> List[str]:
        """从最近一次 @STAT 判断哪几路真的在位且启用。"""
        out: List[str] = []
        for b in (self.last_stat or {}).get("buses", []) or []:
            name = str(b.get("bus", "?"))[:1].upper()
            if b.get("enabled", True) and b.get("ok", True) and b.get("present", True):
                out.append(name)
        return out

    def can_mode(self) -> str:
        """'3can' / '2can' / '1can' / '-'，供 UI 顶栏显示。"""
        st = self.last_stat or {}
        if st.get("can_mode"):
            return str(st["can_mode"])
        n = len(self.bus_online())
        return "3can" if n >= 3 else ("2can" if n == 2 else ("1can" if n == 1 else "-"))

    # ---- 连接管理 ----
    def _swap(self, backend: LinkBase) -> None:
        self.close()
        self.backend = backend
        backend.start()

    def open_sim(self, profile: str = "3can") -> None:
        self._swap(SimLink(self._emit, profile))

    def open_serial(self, port: str, baud: int = DEFAULT_BAUD,
                    reconnect: bool = True) -> None:
        self._swap(SerialLink(self._emit, port, baud, reconnect))

    def open_tcp(self, host: str = DEVICE_AP_IP, port: int = DEVICE_TCP_PORT,
                 reconnect: bool = True) -> None:
        self._swap(TcpLink(self._emit, host, port, reconnect))

    def close(self) -> None:
        if self.backend is not None:
            try:
                self.backend.stop()
            except Exception:
                pass
            self.backend = None
        self.connected = False
        self.state_text = "未连接"

    @property
    def kind(self) -> str:
        return self.backend.name if self.backend else "none"

    # ---- 发送 ----
    def send_cmd(self, line: str) -> bool:
        if self.backend is None:
            self._emit(("info", "未连接：命令未发送"))
            return False
        cmd = line.strip()
        if cmd and not cmd.startswith("!"):
            cmd = "!" + cmd
        self.backend.write_line(cmd)
        return True

    def send_tx(self, bus: str, can_id: int, dlc: int, data_hex: str,
                ext: bool = False, rtr: bool = False) -> bool:
        parts = ["!TX", bus.upper()[:1], "%X" % can_id, str(dlc), data_hex.upper()]
        if ext:
            parts.append("ext")
        if rtr:
            parts.append("rtr")
        return self.send_cmd(",".join(parts))

    def send_loop(self, bus: str) -> bool:
        """单路控制器回环自检。"""
        return self.send_cmd("!LOOP,%s" % bus.upper()[:1])

    def send_businfo(self) -> bool:
        return self.send_cmd("!BUSINFO")

    def send_busup(self, bitrate: Optional[int] = None) -> bool:
        if bitrate:
            return self.send_cmd("!BUSUP,%d" % int(bitrate))
        return self.send_cmd("!BUSUP")

    def send_xtal(self, bus: str, hz: int) -> bool:
        return self.send_cmd("!XTAL,%s,%d" % (bus.upper()[:1], int(hz)))

    def send_bench3(self, sec: int = 20, profile: str = "3can") -> bool:
        return self.send_cmd("!BENCH,%d,%s" % (int(sec), profile))

    def sim_set(self, **kwargs: float) -> None:
        if not kwargs:
            return
        kv = ",".join("%s=%s" % (k, v) for k, v in kwargs.items())
        self.send_cmd("!SIMV," + kv)

    def poll(self, max_items: int = 4000) -> List[Event]:
        out: List[Event] = []
        for _ in range(max_items):
            try:
                out.append(self.queue.get_nowait())
            except queue.Empty:
                break
        return out


# ============================================================
#  HTTP API（PROTOCOL §3）—— 纯 urllib，零依赖
# ============================================================
class HttpApi:
    """设备 SoftAP 上的 REST 接口封装，调用方负责放到后台线程执行。"""

    def __init__(self, host: str = DEVICE_AP_IP, timeout: float = 3.0) -> None:
        self.base = "http://" + host
        self.timeout = timeout

    def _req(self, path: str, data: Optional[dict] = None) -> Any:
        url = self.base + path
        body = None
        headers = {"Accept": "application/json"}
        if data is not None:
            body = json.dumps(data).encode("utf-8")
            headers["Content-Type"] = "application/json"
        req = urllib.request.Request(url, data=body, headers=headers,
                                     method="POST" if data is not None else "GET")
        with urllib.request.urlopen(req, timeout=self.timeout) as resp:
            raw = resp.read()
        text = raw.decode("utf-8", "replace").strip()
        if text.startswith("@"):
            return text
        try:
            return json.loads(text)
        except json.JSONDecodeError:
            return text

    def status(self) -> Any:
        return self._req("/api/status")

    def stats(self, reset: bool = False) -> Any:
        return self._req("/api/stats" + ("?reset=1" if reset else ""))

    def frames(self, since: int = 0, bus: Optional[str] = None,
               can_id: Optional[int] = None, limit: int = 512) -> Any:
        q = ["since=%d" % since, "limit=%d" % limit]
        if bus:
            q.append("bus=" + bus)
        if can_id is not None:
            q.append("id=%X" % can_id)
        return self._req("/api/frames?" + "&".join(q))

    def stream(self, since: int = 0) -> Any:
        return self._req("/api/stream?since=%d" % since)

    def ids(self) -> Any:
        return self._req("/api/ids")

    def signals(self) -> Any:
        return self._req("/api/signals")

    def config(self) -> Any:
        return self._req("/api/config")

    def health(self) -> Any:
        return self._req("/api/health")

    def tx(self, bus: str, can_id: int, data: List[int], ext: bool = False,
           rtr: bool = False) -> Any:
        return self._req("/api/tx", {"bus": bus, "id": can_id, "ext": ext,
                                     "rtr": rtr, "dlc": len(data),
                                     "data": list(data)})

    def bus(self, bus: str, bitrate: int, mode: str = "normal") -> Any:
        return self._req("/api/bus", {"bus": bus, "bitrate": bitrate, "mode": mode})

    def filter(self, bus: str, can_id: int, mask: int) -> Any:
        return self._req("/api/filter", {"bus": bus, "id": can_id, "mask": mask})

    def cyclic(self, act: str, **kw: Any) -> Any:
        payload = {"act": act}
        payload.update(kw)
        return self._req("/api/cyclic", payload)

    def gateway(self, act: str, **kw: Any) -> Any:
        payload = {"act": act}
        payload.update(kw)
        return self._req("/api/gateway", payload)

    def sim(self, **kw: Any) -> Any:
        return self._req("/api/sim", kw)

    def expect(self, scene: Optional[str] = None, reset: bool = False) -> Any:
        q = []
        if scene:
            q.append("scene=" + scene)
        if reset:
            q.append("reset=1")
        return self._req("/api/expect" + (("?" + "&".join(q)) if q else ""))

    def probe(self, bus: str, ms: int = 2500) -> Any:
        return self._req("/api/probe", {"bus": bus, "ms": ms})

    def autobaud(self, bus: str) -> Any:
        return self._req("/api/autobaud", {"bus": bus})

    def bench(self, sec: int = 20, profile: str = "3can") -> Any:
        # 3CAN 全量自检耗时 = sec 秒（回环+隔离+流量），超时要放宽
        old = self.timeout
        self.timeout = max(old, float(sec) + 8.0)
        try:
            return self._req("/api/bench", {"sec": sec, "profile": profile})
        finally:
            self.timeout = old

    def businfo(self) -> Any:
        return self._req("/api/businfo")

    def loop(self, bus: str) -> Any:
        return self._req("/api/loop", {"bus": bus})

    def xtal(self, bus: str, hz: int) -> Any:
        return self._req("/api/xtal", {"bus": bus, "hz": int(hz)})

    def busup(self, bitrate: int = 500000) -> Any:
        return self._req("/api/busup", {"bitrate": int(bitrate)})

    def snapshot(self, act: str) -> Any:
        return self._req("/api/snapshot", {"act": act})

    def clear(self) -> Any:
        return self._req("/api/clear", {})

    def reset(self) -> Any:
        return self._req("/api/reset", {})


def demo_frames(count: int = 600, profile: str = "3can") -> List[DataFrame]:
    """离线演示/自检用：从模拟车辆批量生成连续帧（20ms 一个周期）。"""
    veh = SimVehicle(profile)
    out: List[DataFrame] = []
    t_us = 0
    seq = 0
    while len(out) < count:
        batch = veh.tick_frames()
        if not batch:
            break
        for bus, cid, data in batch:
            seq += 1
            t_us += 300
            out.append(DataFrame(t_us=t_us, bus=bus, can_id=cid, dlc=len(data),
                                 data=data, seq=seq, session=1, src="DEMO"))
            if len(out) >= count:
                break
    return out