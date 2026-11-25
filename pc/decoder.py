"""decoder.py —— 特斯拉 CAN 信号解码 / 编码 / 校验

信号表按 (bus, id) 二元组匹配：同一个 ID 在不同总线上语义不同
（例如 0x370 在 A 是 EPAS3S、在 C 是 EPAS3P），这是本工具的核心约束。

位布局:
  order="le"  → Intel 小端（@1），bit0 = data[0].bit0，按 LSB-first 连续
  order="be"  → Motorola 大端（@0），start 为 MSB 位置，逐位向 LSB 走，
                字节内到 bit0 后跳到下一字节的 bit7

校验（特斯拉私有）:
  checksum = ((id >> 8) + (id & 0xFF) + sum(data[0..6])) & 0xFF
  默认与 data[7] 比对；0x257 / 0x118 / 0x145 的校验位在 data[0]
  （此时求和跳过 data[0]，与固件 sim.cpp 的写法一致）
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence, Tuple

CSUM_DEFAULT = 7
IdKey = Tuple[str, int]


# ============================================================
#  数据结构
# ============================================================
@dataclass(frozen=True)
class Signal:
    name: str
    start: int
    length: int
    order: str = "le"          # "le" = Intel(@1) / "be" = Motorola(@0)
    signed: bool = False
    scale: float = 1.0
    offset: float = 0.0
    unit: str = ""
    enum: Tuple[Tuple[int, str], ...] = ()
    note: str = ""

    def raw_to_phys(self, raw: int) -> float:
        return raw * self.scale + self.offset

    def phys_to_raw(self, value: float) -> int:
        if not self.scale:
            return int(round(value))
        return int(round((value - self.offset) / self.scale))

    def enum_label(self, raw: int) -> str:
        for k, v in self.enum:
            if k == raw:
                return v
        return ""

    @property
    def bits(self) -> str:
        return f"@{self.start}|{self.length}"


@dataclass(frozen=True)
class Message:
    bus: str
    can_id: int
    name: str
    signals: Tuple[Signal, ...]
    dlc: int = 8
    csum_index: Optional[int] = CSUM_DEFAULT   # None = 不校验

    @property
    def key(self) -> IdKey:
        return (self.bus, self.can_id)

    def signal(self, name: str) -> Optional[Signal]:
        for s in self.signals:
            if s.name == name:
                return s
        return None


@dataclass
class DecodedSignal:
    name: str
    bits: str
    raw: int
    value: float
    unit: str
    label: str = ""
    order: str = "le"

    @property
    def text(self) -> str:
        val = fmt_num(self.value)
        return f"{val} {self.unit}".strip() + (f" ({self.label})" if self.label else "")


@dataclass
class Decoded:
    bus: str
    can_id: int
    name: str
    signals: List[DecodedSignal]
    csum_ok: Optional[bool] = None
    csum_calc: Optional[int] = None
    csum_got: Optional[int] = None
    known: bool = True
    dlc: int = 8
    data: bytes = b""

    def summary(self) -> str:
        if not self.known:
            return ""
        parts: List[str] = []
        for s in self.signals:
            if is_checksum_name(s.name):
                continue
            short = s.name.split("_", 1)[-1]
            parts.append(f"{short}={s.text}")
            if len(parts) >= 3:
                break
        txt = " ".join(parts)
        if self.csum_ok is None:
            return txt
        return txt + ("  校验✓" if self.csum_ok else "  校验×")

    def text(self) -> str:
        head = f"{self.bus}  0x{self.can_id:03X}  {self.name}  dlc={self.dlc}"
        lines = [head, "data : " + " ".join(f"{b:02X}" for b in self.data)]
        if self.csum_calc is None:
            lines.append("校验 : -")
        else:
            flag = "通过" if self.csum_ok else "失败"
            lines.append(
                f"校验 : 收到 0x{self.csum_got:02X}  计算 0x{self.csum_calc:02X}  {flag}"
            )
        if not self.known:
            lines.append("该 (总线,ID) 组合不在内建信号表中，仅显示原始数据。")
            return "\n".join(lines)
        lines.append("-" * 64)
        lines.append(f"{'信号':<32}{'位域':<10}{'raw':>6}   物理值")
        for s in self.signals:
            lines.append(f"{s.name:<32}{s.bits:<10}{s.raw:>6}   {s.text}")
        return "\n".join(lines)


def fmt_num(v: float) -> str:
    if v is None:
        return "-"
    if abs(v - round(v)) < 1e-9:
        return str(int(round(v)))
    return f"{v:.3f}".rstrip("0").rstrip(".")


def is_checksum_name(name: str) -> bool:
    return "checksum" in name.lower()


# ============================================================
#  位读写
# ============================================================
def _byte(data: Sequence[int], index: int) -> int:
    if 0 <= index < len(data):
        return data[index] & 0xFF
    return 0


def read_le(data: Sequence[int], start: int, length: int) -> int:
    v = 0
    for i in range(length):
        bit = start + i
        if (_byte(data, bit >> 3) >> (bit & 7)) & 1:
            v |= 1 << i
    return v


def read_be(data: Sequence[int], start: int, length: int) -> int:
    v = 0
    pos = start
    for _ in range(length):
        byte, bit = divmod(pos, 8)
        v = (v << 1) | ((_byte(data, byte) >> bit) & 1)
        pos = (byte + 1) * 8 + 7 if bit == 0 else pos - 1
    return v


def write_le(buf: bytearray, start: int, length: int, value: int) -> None:
    for i in range(length):
        bit = start + i
        byte, off = divmod(bit, 8)
        if byte >= len(buf):
            return
        if (value >> i) & 1:
            buf[byte] |= 1 << off
        else:
            buf[byte] &= ~(1 << off) & 0xFF


def write_be(buf: bytearray, start: int, length: int, value: int) -> None:
    pos = start
    for i in range(length - 1, -1, -1):
        byte, bit = divmod(pos, 8)
        if byte >= len(buf):
            return
        if (value >> i) & 1:
            buf[byte] |= 1 << bit
        else:
            buf[byte] &= ~(1 << bit) & 0xFF
        pos = (byte + 1) * 8 + 7 if bit == 0 else pos - 1


def _sign_extend(raw: int, length: int) -> int:
    if length <= 0:
        return raw
    if raw & (1 << (length - 1)):
        return raw - (1 << length)
    return raw


def read_signal(data: Sequence[int], sig: Signal) -> int:
    raw = read_be(data, sig.start, sig.length) if sig.order == "be" \
        else read_le(data, sig.start, sig.length)
    if sig.signed:
        raw = _sign_extend(raw, sig.length)
    return raw


def signal_value(data: Sequence[int], sig: Signal) -> float:
    return sig.raw_to_phys(read_signal(data, sig))


# ============================================================
#  枚举
# ============================================================
AP_ENUM = ((0, "NONE"), (1, "STANDBY"), (2, "READY"), (3, "AUTOSTEER"),
           (4, "AP"), (5, "NOA"), (6, "FSD"), (7, "ABORT"))
HANDS_ENUM = ((0, "NONE"), (1, "HANDS_ON"), (2, "WARN"), (3, "ESCALATE"))
HO_LEVEL = ((0, "NONE"), (1, "LEVEL1"), (2, "LEVEL2"), (3, "LEVEL3"))
GEAR_ENUM = ((0, "INVALID"), (1, "P"), (2, "R"), (3, "N"), (4, "D"))
SYS_ENUM = ((0, "SLEEP"), (1, "ACC"), (2, "ACCESSORY"), (3, "ON"), (4, "READY"), (5, "DRIVE"))
ACC_ENUM = ((0, "OFF"), (1, "STANDBY"), (2, "ACTIVE"), (3, "HOLD"), (4, "FAULT"))
TURN_ENUM = ((0, "NONE"), (1, "LEFT"), (2, "RIGHT"), (3, "BOTH"))
ONOFF = ((0, "OFF"), (1, "ON"))
ESP_ENUM = ((0, "OFF"), (1, "ON"), (2, "SPORT"), (3, "FAULT"))
LANE_ENUM = ((0, "DISABLED"), (1, "ENABLED"))


# ============================================================
#  信号表（(bus, id) 二元组）
# ============================================================
def _sig(name: str, start: int, length: int, order: str = "le", signed: bool = False,
         scale: float = 1.0, offset: float = 0.0, unit: str = "",
         enum: Sequence[Tuple[int, str]] = (), note: str = "") -> Signal:
    return Signal(name=name, start=start, length=length, order=order, signed=signed,
                  scale=scale, offset=offset, unit=unit, enum=tuple(enum), note=note)


def _msg(bus: str, cid: int, name: str, signals: Sequence[Signal],
         csum_index: Optional[int] = CSUM_DEFAULT, dlc: int = 8) -> Message:
    return Message(bus=bus, can_id=cid, name=name, signals=tuple(signals),
                   dlc=dlc, csum_index=csum_index)


MESSAGES: Dict[IdKey, Message] = {}
SIGNAL_TABLE = MESSAGES


def _add(m: Message) -> None:
    MESSAGES[(m.bus, m.can_id)] = m


# ---- BUS A（CHASSIS）----
_add(_msg("A", 0x399, "DAS_status", [
    _sig("DAS_autopilotState", 0, 4, enum=AP_ENUM),
    _sig("DAS_autopilotHandsOnState", 42, 4, enum=HANDS_ENUM),
    _sig("DAS_statusCounter", 52, 4),
    _sig("DAS_statusChecksum", 56, 8),
]))

_add(_msg("A", 0x389, "DAS_status2", [
    _sig("DAS_accSpeedLimit", 0, 9, scale=0.4, unit="mph", enum=()),
    _sig("DAS_status2Counter", 52, 4),
    _sig("DAS_status2Checksum", 56, 8),
]))

_epas_signals_s = [
    _sig("EPAS3S_torsionBarTorque", 19, 12, order="be", scale=0.01, offset=-20.5, unit="Nm"),
    _sig("EPAS3S_handsOnLevel", 38, 2, enum=HO_LEVEL),
    _sig("EPAS3S_counter", 48, 4),
    _sig("EPAS3S_checksum", 56, 8),
]
_add(_msg("A", 0x370, "EPAS3S_sysStatus", _epas_signals_s))

# 0x39B 在真车走 BODY，但台架映射把 0x39B 注入在分析仪 BUS A（PROTOCOL §6），
# 两个总线上都给定义，保证演示/台架都能解码出信号名。
_add(_msg("A", 0x39B, "DAS_status2_legacy", [
    _sig("DAS_autopilotState", 0, 4, enum=AP_ENUM),
    _sig("DAS_autopilotHandsOnState", 42, 4, enum=HANDS_ENUM),
    _sig("DAS_statusCounter", 52, 4),
    _sig("DAS_statusChecksum", 56, 8),
]))

_add(_msg("A", 0x293, "UI_chassisControl", [
    _sig("UI_laneChangeEnable", 0, 2, enum=LANE_ENUM),
    _sig("UI_chassisCounter", 8, 4),
    _sig("UI_chassisChecksum", 56, 8),
]))

# PROTOCOL §0: BUS A = BODY，BUS B = CHASSIS。台架会把 0x399/0x39B 都注入到 A，
# 真车监听时 0x399 又在 B —— 两个总线都登记，避免接线换口后信号名丢失。
_add(_msg("A", 0x118, "DI_systemStatus", [
    _sig("DI_systemState", 16, 3, enum=SYS_ENUM),
    _sig("DI_gear", 21, 3, enum=GEAR_ENUM),
    _sig("DI_accelPedalPos", 32, 8, scale=0.4, unit="%"),
    _sig("DI_counter", 8, 4),
    _sig("DI_checksum", 0, 8),
], csum_index=0))

_add(_msg("A", 0x3E9, "DAS_bodyControls", [
    _sig("DAS_turnIndicatorRequest", 8, 3, enum=TURN_ENUM),
    _sig("DAS_bodyCounter", 52, 4),
    _sig("DAS_bodyChecksum", 56, 8),
]))

_add(_msg("A", 0x3F5, "VCFRONT_lighting", [
    _sig("VCFRONT_lowBeamStatus", 0, 1, enum=ONOFF),
    _sig("VCFRONT_highBeamStatus", 1, 1, enum=ONOFF),
    _sig("VCFRONT_lightChecksum", 56, 8),
]))

_add(_msg("A", 0x2E1, "VCFRONT_status", [
    _sig("VCFRONT_parkLampStatus", 4, 1, enum=ONOFF),
    _sig("VCFRONT_statusChecksum", 56, 8),
]))

# ---- BUS B（BODY / VEH）----
_add(_msg("B", 0x399, "DAS_status", [
    _sig("DAS_autopilotState", 0, 4, enum=AP_ENUM),
    _sig("DAS_autopilotHandsOnState", 42, 4, enum=HANDS_ENUM),
    _sig("DAS_statusCounter", 52, 4),
    _sig("DAS_statusChecksum", 56, 8),
]))

_add(_msg("B", 0x389, "DAS_status2", [
    _sig("DAS_accSpeedLimit", 0, 9, scale=0.4, unit="mph"),
    _sig("DAS_status2Counter", 52, 4),
    _sig("DAS_status2Checksum", 56, 8),
]))

_add(_msg("B", 0x293, "UI_chassisControl", [
    _sig("UI_laneChangeEnable", 0, 2, enum=LANE_ENUM),
    _sig("UI_chassisCounter", 8, 4),
    _sig("UI_chassisChecksum", 56, 8),
]))

_add(_msg("B", 0x39B, "DAS_status2_legacy", [
    _sig("DAS_autopilotState", 0, 4, enum=AP_ENUM),
    _sig("DAS_autopilotHandsOnState", 42, 4, enum=HANDS_ENUM),
    _sig("DAS_statusCounter", 52, 4),
    _sig("DAS_statusChecksum", 56, 8),
]))

_add(_msg("B", 0x118, "DI_systemStatus", [
    _sig("DI_systemState", 16, 3, enum=SYS_ENUM),
    _sig("DI_gear", 21, 3, enum=GEAR_ENUM),
    _sig("DI_accelPedalPos", 32, 8, scale=0.4, unit="%"),
    _sig("DI_counter", 8, 4),
    _sig("DI_checksum", 0, 8),
], csum_index=0))

_add(_msg("B", 0x3E9, "DAS_bodyControls", [
    _sig("DAS_turnIndicatorRequest", 8, 3, enum=TURN_ENUM),
    _sig("DAS_bodyCounter", 52, 4),
    _sig("DAS_bodyChecksum", 56, 8),
]))

# 注意：PROTOCOL §5 明确 0x370 在 VEH 上是 SCS_alertMatrix2（完全不同语义），
# 因此 B 总线不登记 0x370 —— 宁可不解码，也不要把扭矩解成告警矩阵。
_add(_msg("B", 0x145, "ESP_status", [
    _sig("ESP_espModeActive", 12, 2, enum=ESP_ENUM),
    _sig("ESP_brakeApply", 20, 1, enum=ONOFF),
    _sig("ESP_counter", 8, 4),
    _sig("ESP_checksum", 0, 8),
], csum_index=0))

_add(_msg("B", 0x3F5, "VCFRONT_lighting", [
    _sig("VCFRONT_lowBeamStatus", 0, 1, enum=ONOFF),
    _sig("VCFRONT_highBeamStatus", 1, 1, enum=ONOFF),
    _sig("VCFRONT_lightChecksum", 56, 8),
]))

_add(_msg("B", 0x2E1, "VCFRONT_status", [
    _sig("VCFRONT_parkLampStatus", 4, 1, enum=ONOFF),
    _sig("VCFRONT_statusChecksum", 56, 8),
]))

# ---- BUS C（PARTY）----
_epas_signals_p = [
    _sig("EPAS3P_torsionBarTorque", 19, 12, order="be", scale=0.01, offset=-20.5, unit="Nm"),
    _sig("EPAS3P_handsOnLevel", 38, 2, enum=HO_LEVEL),
    _sig("EPAS3P_counter", 48, 4),
    _sig("EPAS3P_checksum", 56, 8),
]
_add(_msg("C", 0x370, "EPAS3P_sysStatus", _epas_signals_p))

_add(_msg("C", 0x257, "DI_speed", [
    _sig("DI_uiSpeed", 24, 9, unit="kph"),
    _sig("DI_vehicleSpeed", 43, 13, scale=0.08, offset=-40.0, unit="kph"),
    _sig("DI_counter", 8, 4),
    _sig("DI_checksum", 0, 8),
], csum_index=0))

_add(_msg("C", 0x2B9, "DAS_control", [
    _sig("DAS_setSpeed", 0, 12, scale=0.1, unit="kph"),
    _sig("DAS_accState", 12, 4, enum=ACC_ENUM),
    _sig("DAS_controlCounter", 53, 3),
    _sig("DAS_controlChecksum", 56, 8),
]))

_add(_msg("C", 0x145, "ESP_status", [
    _sig("ESP_espModeActive", 12, 2, enum=ESP_ENUM),
    _sig("ESP_brakeApply", 20, 1, enum=ONOFF),
    _sig("ESP_counter", 8, 4),
    _sig("ESP_checksum", 0, 8),
], csum_index=0))


# ============================================================
#  校验
# ============================================================
def tesla_checksum(can_id: int, data: Sequence[int], csum_index: int = CSUM_DEFAULT) -> int:
    """特斯拉私有校验: (id>>8)+(id&0xFF)+sum(data[0..6]) & 0xFF。

    csum_index 指定校验字节位置；该字节本身不参与求和（0x257/0x118/0x145 在 byte0）。
    """
    total = (can_id >> 8) + (can_id & 0xFF)
    for i in range(min(7, len(data))):
        if i == csum_index:
            continue
        total += data[i] & 0xFF
    return total & 0xFF


def get_message(bus: str, can_id: int) -> Optional[Message]:
    return MESSAGES.get((bus.upper()[:1], can_id))


def check_checksum(bus: str, can_id: int, data: Sequence[int]) -> Optional[Tuple[bool, int, int]]:
    msg = get_message(bus, can_id)
    if msg is None or msg.csum_index is None or len(data) < 8:
        return None
    calc = tesla_checksum(can_id, data, msg.csum_index)
    got = data[msg.csum_index] & 0xFF
    return (calc == got, calc, got)


# ============================================================
#  解码
# ============================================================
def decode_frame(frame) -> Decoded:
    """frame 只需有 bus / can_id / data 属性（DataFrame 或同名鸭子类型）。"""
    bus = str(getattr(frame, "bus", "?")).upper()[:1]
    cid = int(getattr(frame, "can_id", 0))
    data = bytes(getattr(frame, "data", b""))
    dlc = int(getattr(frame, "dlc", len(data)))
    if len(data) < 8:
        data = data + bytes(8 - len(data))
    msg = get_message(bus, cid)
    if msg is None:
        dec = Decoded(bus=bus, can_id=cid, name=f"0x{cid:03X}", signals=[],
                      known=False, dlc=dlc, data=data[:dlc])
        return dec

    rows: List[DecodedSignal] = []
    for sig in msg.signals:
        raw = read_signal(data, sig)
        value = sig.raw_to_phys(raw)
        rows.append(DecodedSignal(name=sig.name, bits=sig.bits, raw=raw, value=value,
                                  unit=sig.unit, label=sig.enum_label(raw), order=sig.order))
    csum = check_checksum(bus, cid, data)
    if csum is None:
        ok, calc, got = None, None, None
    else:
        ok, calc, got = csum
    return Decoded(bus=bus, can_id=cid, name=msg.name, signals=rows, csum_ok=ok,
                   csum_calc=calc, csum_got=got, known=True, dlc=dlc, data=data[:dlc])


def decode_hex(bus: str, can_id: int, data_hex: str) -> Decoded:
    raw = bytes.fromhex(data_hex.replace(" ", "")) if data_hex.strip() else b""

    class _F:
        pass

    f = _F()
    f.bus, f.can_id, f.dlc, f.data = bus, can_id, len(raw), raw
    return decode_frame(f)


# ============================================================
#  编码（演示数据 / 发送预设）
# ============================================================
def encode_message(bus: str, can_id: int, values: Dict[str, float], dlc: int = 8) -> bytes:
    buf = bytearray(max(8, dlc))
    msg = get_message(bus, can_id)
    if msg is None:
        return bytes(buf)
    for sig in msg.signals:
        if sig.name not in values:
            continue
        raw = sig.phys_to_raw(float(values[sig.name]))
        raw &= (1 << sig.length) - 1
        if sig.order == "be":
            write_be(buf, sig.start, sig.length, raw)
        else:
            write_le(buf, sig.start, sig.length, raw)
    if msg.csum_index is not None:
        buf[msg.csum_index] = tesla_checksum(can_id, buf, msg.csum_index)
    return bytes(buf)


def signal_labels() -> List[str]:
    """曲线选择用的信号标签列表（跳过校验字段）。"""
    out: List[str] = []
    for (bus, cid), msg in sorted(MESSAGES.items(), key=lambda kv: (kv[0][0], kv[0][1])):
        for sig in msg.signals:
            if is_checksum_name(sig.name):
                continue
            out.append(f"{bus} 0x{cid:03X} {msg.name}.{sig.name}")
    return out


def parse_label(label: str) -> Optional[Tuple[str, int, str]]:
    """把 signal_labels() 的标签还原成 (bus, id, signal_name)。"""
    try:
        bus, idtxt, rest = label.split(" ", 2)
        cid = int(idtxt, 16)
        sig_name = rest.split(".", 1)[1]
    except (ValueError, IndexError):
        return None
    return bus.upper()[:1], cid, sig_name


def value_of(data: Sequence[int], bus: str, can_id: int, signal_name: str) -> Optional[float]:
    msg = get_message(bus, can_id)
    if msg is None:
        return None
    sig = msg.signal(signal_name)
    if sig is None:
        return None
    return signal_value(data, sig)
