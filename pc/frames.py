"""frames.py —— DataFrame 定义、环形缓存、CSV/ASC 日志写读、回放

协议来源: docs/PROTOCOL.md §1
    @CAN,<session>,<seq>,<t_us>,<bus>,<flags>,<ID>,<dlc>,<data>
flags: 0x1=扩展帧 0x2=远程帧 0x4=本机发送
"""
from __future__ import annotations

import csv
import os
import re
import threading
import time
from dataclasses import dataclass
from typing import Callable, Iterable, List, Optional, Sequence

BUS_LIST = ("A", "B", "C")
BUS_CHANNEL = {"A": 1, "B": 2, "C": 3}

FLAG_EXT = 0x1
FLAG_RTR = 0x2
FLAG_TX = 0x4

CSV_HEADER = ("t_us", "bus", "id", "dlc", "data", "dir")


# ============================================================
#  DataFrame
# ============================================================
@dataclass
class DataFrame:
    """一帧 CAN 报文（上位机内部统一表示）。"""

    t_us: int = 0
    bus: str = "A"
    can_id: int = 0
    dlc: int = 0
    data: bytes = b""
    seq: int = 0
    session: int = 0
    ext: bool = False
    rtr: bool = False
    tx: bool = False
    src: str = ""

    # ---- 派生属性 ----
    @property
    def flags(self) -> int:
        f = 0
        if self.ext:
            f |= FLAG_EXT
        if self.rtr:
            f |= FLAG_RTR
        if self.tx:
            f |= FLAG_TX
        return f

    @property
    def id_hex(self) -> str:
        return f"{self.can_id:03X}" if not self.ext else f"{self.can_id:08X}"

    @property
    def data_hex(self) -> str:
        return "".join(f"{b:02X}" for b in self.data)

    @property
    def dir(self) -> str:
        return "TX" if self.tx else "RX"

    @property
    def t_ms(self) -> float:
        return self.t_us / 1000.0

    @property
    def key(self):
        return (self.bus, self.can_id)

    @classmethod
    def from_flags(cls, t_us: int, bus: str, can_id: int, dlc: int, data: bytes,
                   flags: int, seq: int = 0, session: int = 0, src: str = "") -> "DataFrame":
        return cls(t_us=t_us, bus=(bus or "?").upper()[:1], can_id=can_id, dlc=dlc,
                   data=bytes(data), seq=seq, session=session,
                   ext=bool(flags & FLAG_EXT), rtr=bool(flags & FLAG_RTR),
                   tx=bool(flags & FLAG_TX), src=src)

    def copy(self) -> "DataFrame":
        return DataFrame(self.t_us, self.bus, self.can_id, self.dlc, self.data,
                         self.seq, self.session, self.ext, self.rtr, self.tx, self.src)


def hex_to_bytes(text: str, dlc: Optional[int] = None) -> bytes:
    """'05 10 A0' / '0510A0' → bytes；非法输入抛 ValueError。"""
    clean = re.sub(r"[\s,:_-]", "", text or "")
    if len(clean) % 2:
        raise ValueError("十六进制数据长度必须是偶数")
    if clean and not re.fullmatch(r"[0-9A-Fa-f]+", clean):
        raise ValueError("包含非十六进制字符")
    raw = bytes.fromhex(clean) if clean else b""
    if len(raw) > 8:
        raise ValueError("数据超过 8 字节")
    if dlc is not None and dlc < len(raw):
        raw = raw[:dlc]
    return raw


def parse_id(text: str) -> int:
    t = (text or "").strip().lower()
    if t.startswith("0x"):
        t = t[2:]
    if not t:
        raise ValueError("ID 为空")
    if not re.fullmatch(r"[0-9a-f]+", t):
        raise ValueError("ID 必须是十六进制")
    return int(t, 16)


# ============================================================
#  行协议
# ============================================================
_CAN_PREFIXES = ("@CAN,", "@can,")


def parse_can_line(line: str) -> Optional[DataFrame]:
    """解析 @CAN 行；不匹配返回 None。容忍字段前后空格与 CR。"""
    if not line:
        return None
    s = line.strip("\r\n\x00 ")
    if not s.upper().startswith("@CAN,"):
        return None
    parts = [p.strip() for p in s.split(",")]
    # @CAN,session,seq,t_us,bus,flags,ID,dlc,data
    if len(parts) < 8:
        return None
    try:
        session = int(parts[1] or 0)
        seq = int(parts[2] or 0)
        t_us = int(parts[3] or 0)
        bus = (parts[4] or "?")[:1].upper()
        flags = int(parts[5] or 0, 0)
        can_id = int(parts[6], 16)
        dlc = int(parts[7] or 0)
    except (ValueError, IndexError):
        return None
    data_txt = parts[8] if len(parts) > 8 else ""
    try:
        data = hex_to_bytes(data_txt)
    except ValueError:
        data = b""
    if dlc > 8:
        dlc = 8
    if len(data) > dlc:
        data = data[:dlc]
    return DataFrame.from_flags(t_us=t_us, bus=bus, can_id=can_id, dlc=dlc, data=data,
                                flags=flags, seq=seq, session=session)


def format_can_line(f: DataFrame) -> str:
    return (f"@CAN,{f.session},{f.seq},{f.t_us},{f.bus},{f.flags},"
            f"{f.id_hex.upper()},{f.dlc},{f.data_hex}")


# ============================================================
#  环形缓存
# ============================================================
class RingBuffer:
    """固定容量环形缓存：超容量丢最旧，记录 dropped 计数。"""

    def __init__(self, capacity: int = 50000) -> None:
        self.capacity = max(2, int(capacity))
        self._buf: List[Optional[DataFrame]] = [None] * self.capacity
        self._head = 0
        self._count = 0
        self.total = 0
        self.dropped = 0
        self._lock = threading.Lock()

    def clear(self) -> None:
        with self._lock:
            self._head = 0
            self._count = 0

    def push(self, f: DataFrame) -> None:
        with self._lock:
            if self._count >= self.capacity:
                self._head = (self._head + 1) % self.capacity
                self._count -= 1
                self.dropped += 1
            self._buf[(self._head + self._count) % self.capacity] = f
            self._count += 1
            self.total += 1

    def extend(self, frames: Iterable[DataFrame]) -> None:
        for f in frames:
            self.push(f)

    def snapshot(self) -> List[DataFrame]:
        with self._lock:
            return [self._buf[(self._head + i) % self.capacity] for i in range(self._count)]

    def tail(self, n: int) -> List[DataFrame]:
        with self._lock:
            n = min(n, self._count)
            start = self._count - n
            return [self._buf[(self._head + start + i) % self.capacity] for i in range(n)]

    def __len__(self) -> int:
        return self._count

    def __getitem__(self, idx: int) -> DataFrame:
        with self._lock:
            if idx < 0:
                idx += self._count
            if not 0 <= idx < self._count:
                raise IndexError(idx)
            return self._buf[(self._head + idx) % self.capacity]


# ============================================================
#  日志写入
# ============================================================
class CsvLogWriter:
    """t_us,bus,id,dlc,data,dir"""

    def __init__(self, path: str, append: bool = False) -> None:
        self.path = path
        d = os.path.dirname(os.path.abspath(path))
        if d:
            os.makedirs(d, exist_ok=True)
        self._fh = open(path, "a" if append else "w", newline="", encoding="utf-8")
        self._csv = csv.writer(self._fh)
        if not append or os.path.getsize(path) == 0:
            self._csv.writerow(CSV_HEADER)
        self.count = 0

    def write(self, f: DataFrame) -> None:
        self._csv.writerow((f.t_us, f.bus, f"{f.can_id:X}", f.dlc, f.data_hex, f.dir))
        self.count += 1

    def write_many(self, frames: Iterable[DataFrame]) -> None:
        for f in frames:
            self.write(f)

    def flush(self) -> None:
        try:
            self._fh.flush()
        except ValueError:
            pass

    def close(self) -> None:
        try:
            self._fh.close()
        except ValueError:
            pass


class AscLogWriter:
    """Vector ASC 风格文本日志（可被 CANoe / 本工具读回）。"""

    def __init__(self, path: str, bus_comment: str = "") -> None:
        self.path = path
        d = os.path.dirname(os.path.abspath(path))
        if d:
            os.makedirs(d, exist_ok=True)
        self._fh = open(path, "w", encoding="utf-8", newline="\n")
        self.count = 0
        self._t0: Optional[int] = None
        stamp = time.strftime("%a %b %d %H:%M:%S %Y")
        self._fh.write(f"date {stamp}\n")
        self._fh.write("base hex  timestamps absolute\n")
        self._fh.write("no internal events logged\n")
        self._fh.write("// C3CAN-Analyzer pc host log, version 1.0.0\n")
        if bus_comment:
            self._fh.write(f"// {bus_comment}\n")
        self._fh.write(f"Begin Triggerblock {stamp}\n")
        self._fh.write("   0.000000 Start of measurement\n")

    def write(self, f: DataFrame) -> None:
        if self._t0 is None:
            self._t0 = f.t_us
        t = (f.t_us - self._t0) / 1_000_000.0
        ch = BUS_CHANNEL.get(f.bus, 0)
        rid = f"{f.can_id:03X}" + ("x" if f.ext else "")
        direction = "Tx" if f.tx else "Rx"
        if f.rtr:
            body = f"r {f.dlc}"
        else:
            body = f"d {f.dlc} " + " ".join(f"{b:02X}" for b in f.data)
        self._fh.write(f"{t:11.6f} {ch:>2}  {rid:<15} {direction:<3}  {body}\n")
        self.count += 1

    def write_many(self, frames: Iterable[DataFrame]) -> None:
        for f in frames:
            self.write(f)

    def flush(self) -> None:
        try:
            self._fh.flush()
        except ValueError:
            pass

    def close(self) -> None:
        try:
            self._fh.write("End TriggerBlock\n")
            self._fh.close()
        except ValueError:
            pass


def open_log_writer(path: str, append: bool = False):
    ext = os.path.splitext(path)[1].lower()
    if ext == ".asc":
        return AscLogWriter(path)
    return CsvLogWriter(path, append=append)


# ============================================================
#  日志读取
# ============================================================
def read_csv(path: str) -> List[DataFrame]:
    out: List[DataFrame] = []
    with open(path, "r", encoding="utf-8-sig", newline="") as fh:
        reader = csv.reader(fh)
        header = next(reader, None)
        for row in reader:
            if not row or len(row) < 5:
                continue
            try:
                t_us = int(float(row[0]))
                bus = (row[1] or "?")[:1].upper()
                can_id = int(row[2], 16)
                dlc = int(row[3])
                data = hex_to_bytes(row[4])
                direction = (row[5] if len(row) > 5 else "RX").strip().upper()
            except (ValueError, IndexError):
                continue
            if dlc > 8:
                dlc = 8
            out.append(DataFrame(t_us=t_us, bus=bus, can_id=can_id, dlc=dlc,
                                 data=data[:dlc], tx=(direction == "TX"), src="CSV"))
    return out


_ASC_RE = re.compile(
    r"^\s*(?P<t>\d+\.\d+)\s+(?P<ch>\d+)\s+(?P<id>[0-9A-Fa-f]+)x?\s+"
    r"(?P<dir>Rx|Tx)\s+(?P<kind>[dr])\s+(?P<dlc>\d+)\s*(?P<rest>.*)$"
)


def read_asc(path: str) -> List[DataFrame]:
    out: List[DataFrame] = []
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = _ASC_RE.match(line)
            if not m:
                continue
            can_id = int(m.group("id"), 16)
            ext = line.strip().split()[2].lower().endswith("x")
            dlc = int(m.group("dlc"))
            data = b""
            if m.group("kind") == "d":
                try:
                    data = hex_to_bytes(m.group("rest"))
                except ValueError:
                    data = b""
            ch = int(m.group("ch"))
            bus = {1: "A", 2: "B", 3: "C"}.get(ch, "?")
            out.append(DataFrame(t_us=int(float(m.group("t")) * 1_000_000),
                                 bus=bus, can_id=can_id, dlc=min(dlc, 8),
                                 data=data[:8], ext=ext,
                                 tx=m.group("dir") == "Tx", src="ASC"))
    return out


def read_log(path: str) -> List[DataFrame]:
    ext = os.path.splitext(path)[1].lower()
    if ext == ".asc":
        return read_asc(path)
    return read_csv(path)


# ============================================================
#  回放
# ============================================================
class ReplayPlayer(threading.Thread):
    """按原始时间戳回放帧列表。

    emit(frame) 由调用方提供，通常把帧塞进 UI 队列，保证线程安全。
    speed: 1.0 = 实时；0 = 尽快（不限速）。
    """

    def __init__(self, frames: Sequence[DataFrame], emit: Callable[[DataFrame], None],
                 speed: float = 1.0, loop: bool = False) -> None:
        super().__init__(daemon=True, name="ReplayPlayer")
        self.frames = list(frames)
        self.emit = emit
        self.speed = speed
        self.loop = loop
        self._stop = threading.Event()
        self.position = 0
        self.finished = threading.Event()

    def stop(self) -> None:
        self._stop.set()

    def run(self) -> None:
        if not self.frames:
            self.finished.set()
            return
        while not self._stop.is_set():
            base_wall = time.monotonic()
            base_ts = self.frames[0].t_us
            for i, f in enumerate(self.frames):
                if self._stop.is_set():
                    self.finished.set()
                    return
                if self.speed > 0:
                    target = base_wall + (f.t_us - base_ts) / 1_000_000.0 / self.speed
                    delay = target - time.monotonic()
                    if delay > 0:
                        if self._stop.wait(delay):
                            self.finished.set()
                            return
                self.position = i
                self.emit(f)
            if not self.loop:
                break
        self.finished.set()


def frames_from_log(path: str, rebase: bool = True) -> List[DataFrame]:
    """读日志并把时间戳归零（回放更直观）。"""
    frames = read_log(path)
    if rebase and frames:
        t0 = frames[0].t_us
        for f in frames:
            f.t_us -= t0
    return frames
