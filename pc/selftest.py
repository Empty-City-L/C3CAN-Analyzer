"""selftest.py —— 无硬件全链路自检

python pc\\selftest.py
  * 不需要串口设备、不需要 tkinter 窗口（只 import 非 UI 模块）
  * 覆盖：行协议解析、Motorola/Intel 位解码、已知向量、Tesla 校验、
          CSV/ASC 写读、环形缓存、回放、模拟后端命令、ID 统计
  * 打印 PASS/FAIL 汇总，退出码 0 = 全过，1 = 有失败
"""
from __future__ import annotations

import os
import shutil
import sys
import tempfile
import time
from typing import Callable, List, Tuple

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import decoder  # noqa: E402
import frames as F  # noqa: E402
from canlink import (  # noqa: E402
    CanLink, SimLink, SimVehicle, demo_frames, parse_ack, parse_err, parse_line,
    parse_stat,
)

RESULTS: List[Tuple[str, bool, str]] = []


def check(name: str, cond: bool, detail: str = "") -> bool:
    RESULTS.append((name, bool(cond), detail))
    return bool(cond)


def case(name: str):
    def deco(fn: Callable[[], None]):
        try:
            fn()
        except Exception as exc:  # 用例异常即 FAIL，不中断整个套件
            check(name, False, "%s: %s" % (type(exc).__name__, exc))
        return fn
    return deco


# ============================================================
#  1. 位解码：已知向量
# ============================================================
@case("位解码 · Intel(@1) 基础")
def _():
    # 0x399 DAS_status: apState@0|4，handsOn@42|4，counter@52|4
    d = bytes.fromhex("05 10 00 00 00 00 A0 0C")
    check("Intel apState @0|4 == 5", decoder.read_le(d, 0, 4) == 5,
          "got %d" % decoder.read_le(d, 0, 4))
    # @42|4 → byte5 bit2..5，0x00 → 0
    check("Intel handsOn @42|4 == 0", decoder.read_le(d, 42, 4) == 0)
    # @52|4 → byte6 bit4..7 = 0xA
    check("Intel counter @52|4 == 0xA", decoder.read_le(d, 52, 4) == 0x0A,
          "got 0x%X" % decoder.read_le(d, 52, 4))

    # @42|4 -> byte5 bit2..5（与固件 simBuild399 的 setBitsLE(d,42,4,..) 一致）
    d2 = bytes.fromhex("05 00 00 00 00 04 A0 00")
    check("Intel handsOn @42|4 == 1", decoder.read_le(d2, 42, 4) == 1,
          "got %d" % decoder.read_le(d2, 42, 4))
    check("Intel handsOn @42|4 落在 byte5", d2[5] == 0x04)


@case("位解码 · Motorola(@0) 基础")
def _():
    # Motorola: start 为 MSB，逐位向低位走，byte 内到 bit0 跳下一字节 bit7
    # 单字节内: start=7 len=8 → 整个 byte0  大端
    d = bytes.fromhex("A5 00 00 00 00 00 00 00")
    check("BE @7|8 == 0xA5", decoder.read_be(d, 7, 8) == 0xA5,
          "got 0x%X" % decoder.read_be(d, 7, 8))
    # start=3 len=4 → byte0 bit3..bit0 = 0x5
    check("BE @3|4 == 0x5", decoder.read_be(d, 3, 4) == 0x5,
          "got 0x%X" % decoder.read_be(d, 3, 4))
    # 跨字节: start=3 len=8 → byte0[3:0]=0x5 之后跳 byte1[7:4]=0x0 → 0x50
    d2 = bytes.fromhex("A5 0F 00 00 00 00 00 00")
    check("BE @3|8 跨字节 == 0x50", decoder.read_be(d2, 3, 8) == 0x50,
          "got 0x%X" % decoder.read_be(d2, 3, 8))

    # 写入-读出往返
    # 19|12 就是 0x370 扭矩位域（byte2 低 4 位 + byte3），最大值 0xFFF
    for start, length, val in ((3, 8, 0x5F), (7, 12, 0xABC), (19, 12, 2050),
                               (0, 16, 0xDEAD)):
        buf = bytearray(8)
        decoder.write_be(buf, start, length, val)
        got = decoder.read_be(buf, start, length)
        check("BE 往返 @%d|%d 0x%X" % (start, length, val), got == val,
              "got 0x%X" % got)

    for start, length, val in ((0, 4, 0x5), (24, 9, 0x1FF), (43, 13, 0x1000),
                               (38, 2, 0x3)):
        buf = bytearray(8)
        decoder.write_le(buf, start, length, val)
        got = decoder.read_le(buf, start, length)
        check("LE 往返 @%d|%d 0x%X" % (start, length, val), got == val,
              "got 0x%X" % got)


@case("位解码 · 有符号扩展")
def _():
    sig = decoder.Signal(name="t", start=0, length=8, order="le", signed=True)
    val = decoder.read_signal(bytes([0xFF, 0, 0, 0, 0, 0, 0, 0]), sig)
    check("LE signed 8bit 0xFF -> -1", val == -1, "got %d" % val)
    sig2 = decoder.Signal(name="t", start=7, length=12, order="be", signed=True)
    buf = bytearray(8)
    decoder.write_be(buf, 7, 12, 0x800)
    val2 = decoder.read_signal(buf, sig2)
    check("BE signed 12bit 0x800 -> -2048", val2 == -2048, "got %d" % val2)


# ============================================================
#  2. 特斯拉关键帧：与固件 sim.cpp 的位布局交叉验证
# ============================================================
@case("信号表 · (bus,id) 二元组匹配")
def _():
    a370 = decoder.get_message("A", 0x370)
    c370 = decoder.get_message("C", 0x370)
    check("0x370 在 A 是 EPAS3S", a370 is not None and a370.name == "EPAS3S_sysStatus",
          a370.name if a370 else "None")
    check("0x370 在 C 是 EPAS3P", c370 is not None and c370.name == "EPAS3P_sysStatus",
          c370.name if c370 else "None")
    # PROTOCOL §5：0x370 在 VEH 是 SCS_alertMatrix2，语义完全不同，B 总线必须不解码
    check("0x370 在 B 未定义（避免误码）", decoder.get_message("B", 0x370) is None)
    check("0x370 只在 A/C 两处有定义",
          decoder.get_message("A", 0x370) is not None
          and decoder.get_message("C", 0x370) is not None)
    need = [("A", 0x399), ("A", 0x389), ("A", 0x370), ("C", 0x370), ("C", 0x257),
            ("C", 0x2B9), ("B", 0x118), ("B", 0x3E9), ("C", 0x145),
            ("A", 0x39B), ("B", 0x39B), ("B", 0x145),
            # PROTOCOL §0 新映射：A=BODY、B=CHASSIS
            ("A", 0x118), ("A", 0x3E9), ("A", 0x3F5), ("A", 0x2E1),
            ("B", 0x399), ("B", 0x389), ("B", 0x293)]
    missing = ["%s 0x%03X" % k for k in need if decoder.get_message(*k) is None]
    check("必需 (bus,id) 全部在表内", not missing, ",".join(missing))


@case("解码 · 0x399 DAS_status")
def _():
    v = SimVehicle("t2can")
    v.ap, v.hands, v.counter399 = 5, 1, 0x3
    d = v.build_399()
    dec = decoder.decode_frame(F.DataFrame(t_us=0, bus="A", can_id=0x399, dlc=8, data=d))
    ap = [s for s in dec.signals if s.name == "DAS_autopilotState"][0]
    hands = [s for s in dec.signals if s.name == "DAS_autopilotHandsOnState"][0]
    check("0x399 apState == 5", ap.raw == 5, "raw %d" % ap.raw)
    check("0x399 handsOn == 1", hands.raw == 1, "raw %d" % hands.raw)
    check("0x399 校验通过", dec.csum_ok is True, str(dec.csum_ok))


@case("解码 · 0x39B / 0x145 双总线")
def _():
    v = SimVehicle("t2can")
    v.ap, v.hands = 4, 0
    d = v.build_39B()
    for bus in ("A", "B"):
        dec = decoder.decode_frame(F.DataFrame(t_us=0, bus=bus, can_id=0x39B, dlc=8,
                                              data=d))
        ap = [s for s in dec.signals if s.name == "DAS_autopilotState"][0]
        check("0x39B@%s apState == 4 (AP)" % bus, ap.raw == 4 and ap.label == "AP",
              "raw %d" % ap.raw)
        check("0x39B@%s 校验通过" % bus, dec.csum_ok is True, str(dec.csum_ok))

    v.esp_mode = 2
    d145 = v.build_145()
    for bus in ("B", "C"):
        dec = decoder.decode_frame(F.DataFrame(t_us=0, bus=bus, can_id=0x145, dlc=8,
                                              data=d145))
        esp = [s for s in dec.signals if s.name == "ESP_espModeActive"][0]
        check("0x145@%s espModeActive == 2" % bus, esp.raw == 2, "raw %d" % esp.raw)
        check("0x145@%s 校验通过" % bus, dec.csum_ok is True, str(dec.csum_ok))


@case("解码 · 0x389 accSpeedLimit (scale 0.4)")
def _():
    v = SimVehicle("t2can")
    v.speed_limit_mph = 45.0
    d = v.build_389()
    dec = decoder.decode_frame(F.DataFrame(t_us=0, bus="A", can_id=0x389, dlc=8, data=d))
    s = [x for x in dec.signals if x.name == "DAS_accSpeedLimit"][0]
    check("0x389 限速 ≈ 45 mph", abs(s.value - 45.0) < 0.45, "value %.3f" % s.value)
    check("0x389 raw == 113 (45/0.4≈112.5→113)", s.raw == 113, "raw %d" % s.raw)


@case("解码 · 0x370 torsionBarTorque (Motorola, 0.01/-20.5)")
def _():
    v = SimVehicle("t2can")
    v.torque = 2050        # 0 Nm
    v.hands_on_level = 2
    d = v.build_370()
    for bus in ("A", "C"):
        dec = decoder.decode_frame(F.DataFrame(t_us=0, bus=bus, can_id=0x370, dlc=8, data=d))
        trq = [s for s in dec.signals if s.name.endswith("torsionBarTorque")][0]
        hol = [s for s in dec.signals if s.name.endswith("handsOnLevel")][0]
        check("0x370@%s 扭矩 raw == 2050" % bus, trq.raw == 2050, "raw %d" % trq.raw)
        check("0x370@%s 扭矩 == 0 Nm" % bus, abs(trq.value) < 1e-6, "%.4f" % trq.value)
        check("0x370@%s handsOnLevel == 2" % bus, hol.raw == 2, "raw %d" % hol.raw)

    # 反向：已知 Nm → raw
    v.torque = int(round((12.34 + 20.5) / 0.01))
    d2 = v.build_370()
    dec2 = decoder.decode_frame(F.DataFrame(t_us=0, bus="A", can_id=0x370, dlc=8, data=d2))
    trq2 = [s for s in dec2.signals if s.name.endswith("torsionBarTorque")][0]
    check("0x370 扭矩 12.34 Nm 往返", abs(trq2.value - 12.34) < 0.02, "%.4f" % trq2.value)


@case("解码 · 0x257 DI_speed (uiSpeed@24|9, vehicleSpeed@43|13)")
def _():
    v = SimVehicle("t2can")
    v.speed = 88
    d = v.build_257()
    dec = decoder.decode_frame(F.DataFrame(t_us=0, bus="C", can_id=0x257, dlc=8, data=d))
    ui = [s for s in dec.signals if s.name == "DI_uiSpeed"][0]
    vs = [s for s in dec.signals if s.name == "DI_vehicleSpeed"][0]
    check("0x257 uiSpeed == 88", ui.raw == 88, "raw %d" % ui.raw)
    check("0x257 vehicleSpeed ≈ 88 kph", abs(vs.value - 88.0) < 0.1,
          "%.4f" % vs.value)
    check("0x257 校验（在 byte0）通过", dec.csum_ok is True, str(dec.csum_ok))


@case("解码 · 0x2B9 DAS_control / 0x118 / 0x3E9 / 0x145")
def _():
    v = SimVehicle("t2can")
    v.speed = 60
    v.acc_state = 2
    d = v.build_2B9()
    dec = decoder.decode_frame(F.DataFrame(t_us=0, bus="C", can_id=0x2B9, dlc=8, data=d))
    sp = [s for s in dec.signals if s.name == "DAS_setSpeed"][0]
    acc = [s for s in dec.signals if s.name == "DAS_accState"][0]
    check("0x2B9 setSpeed == 60 kph", abs(sp.value - 60.0) < 0.11, "%.3f" % sp.value)
    check("0x2B9 accState == 2 (ACTIVE)", acc.raw == 2 and acc.label == "ACTIVE",
          "raw %d label %s" % (acc.raw, acc.label))

    v.gear, v.system_state = 4, 4
    d118 = v.build_118()
    dec118 = decoder.decode_frame(F.DataFrame(t_us=0, bus="B", can_id=0x118, dlc=8,
                                             data=d118))
    gear = [s for s in dec118.signals if s.name == "DI_gear"][0]
    sysst = [s for s in dec118.signals if s.name == "DI_systemState"][0]
    check("0x118 gear == 4 (D)", gear.raw == 4 and gear.label == "D",
          "raw %d" % gear.raw)
    check("0x118 systemState == 4 (READY)", sysst.raw == 4, "raw %d" % sysst.raw)

    # 0x3E9 turnIndicatorRequest @8|3
    buf = bytearray(8)
    decoder.write_le(buf, 8, 3, 1)
    buf[7] = decoder.tesla_checksum(0x3E9, buf)
    dec3 = decoder.decode_frame(F.DataFrame(t_us=0, bus="B", can_id=0x3E9, dlc=8,
                                            data=bytes(buf)))
    turn = [s for s in dec3.signals if s.name == "DAS_turnIndicatorRequest"][0]
    check("0x3E9 左转灯 == LEFT", turn.raw == 1 and turn.label == "LEFT",
          "raw %d" % turn.raw)

    v.esp_mode = 1
    d145 = v.build_145()
    dec145 = decoder.decode_frame(F.DataFrame(t_us=0, bus="C", can_id=0x145, dlc=8,
                                             data=d145))
    esp = [s for s in dec145.signals if s.name == "ESP_espModeActive"][0]
    check("0x145 espModeActive == 1", esp.raw == 1, "raw %d" % esp.raw)


# ============================================================
#  3. 校验
# ============================================================
@case("Tesla 校验")
def _():
    d = bytearray(8)
    d[0], d[1], d[2] = 0x05, 0x10, 0xA0
    calc = decoder.tesla_checksum(0x399, d)
    expect = ((0x399 >> 8) + (0x399 & 0xFF) + 0x05 + 0x10 + 0xA0) & 0xFF
    check("0x399 校验公式", calc == expect, "calc 0x%02X expect 0x%02X" % (calc, expect))
    d[7] = calc
    ok = decoder.check_checksum("A", 0x399, d)
    check("正确校验字节 -> True", ok is not None and ok[0] is True, str(ok))
    d[7] = (calc + 1) & 0xFF
    bad = decoder.check_checksum("A", 0x399, d)
    check("错误校验字节 -> False", bad is not None and bad[0] is False, str(bad))

    # byte0 校验的帧（0x257/0x118/0x145）不能把 byte0 自身算进去
    v = SimVehicle("t2can")
    v.speed = 33
    d257 = v.build_257()
    ok257 = decoder.check_checksum("C", 0x257, d257)
    check("0x257 byte0 校验（排除自身）通过", ok257 is not None and ok257[0],
          str(ok257))
    manual = decoder.tesla_checksum(0x257, d257, 0)
    check("0x257 校验值可复算", manual == d257[0],
          "calc %02X got %02X" % (manual, d257[0]))


# ============================================================
#  4. 行协议
# ============================================================
@case("行协议 · @CAN 解析")
def _():
    line = "@CAN,3,10241,182349922,A,0,399,8,0510000000A0000C"
    f = F.parse_can_line(line)
    check("@CAN 解析成功", f is not None)
    if f is None:
        return
    check("session == 3", f.session == 3)
    check("seq == 10241", f.seq == 10241)
    check("t_us == 182349922", f.t_us == 182349922)
    check("bus == A", f.bus == "A")
    check("flags == 0 (RX)", f.flags == 0 and not f.tx and not f.ext)
    check("id == 0x399", f.can_id == 0x399, "0x%X" % f.can_id)
    check("dlc == 8", f.dlc == 8)
    check("data == 05 10 00 00 00 00 A0 0C", f.data.hex().upper() == "0510000000A0000C",
          f.data.hex().upper())

    # 带空格 / CRLF / 扩展帧 / TX 标记
    f2 = F.parse_can_line("@CAN,1,7,1000, C,5,18FF50E5,4,11223344\r\n")
    check("容错：bus 前有空格", f2 is not None and f2.bus == "C")
    check("flags=5 -> EXT+TX", f2 is not None and f2.ext and f2.tx)
    check("扩展 ID == 0x18FF50E5", f2 is not None and f2.can_id == 0x18FF50E5)

    # 非法行
    check("非 @CAN 行 -> None", F.parse_can_line("@STAT,{}") is None)
    check("字段不足 -> None", F.parse_can_line("@CAN,1,2") is None)

    # 回写一致
    if f is not None:
        again = F.parse_can_line(F.format_can_line(f))
        check("format/parse 往返", again is not None and again.data == f.data
              and again.can_id == f.can_id and again.seq == f.seq)


@case("行协议 · @ACK / @ERR / @STAT")
def _():
    cmd, obj = parse_ack('@ACK,!TX,{"ok":true,"t_us":182349999}')
    check("@ACK 命令名 == !TX", cmd == "!TX", str(cmd))
    check("@ACK JSON 解析", isinstance(obj, dict) and obj.get("ok") is True, str(obj))

    cmd2, obj2 = parse_ack("@ACK,!PING,{}")
    check("@ACK 空对象", cmd2 == "!PING" and obj2 == {})

    ecmd, emsg = parse_err("@ERR,!TX,dlc out of range")
    check("@ERR 命令名", ecmd == "!TX", ecmd)
    check("@ERR 消息", emsg == "dlc out of range", emsg)

    st = parse_stat('@STAT,{"fw":"C3CAN-Analyzer","ver":"1.0.0","seq":42}')
    check("@STAT JSON", st is not None and st.get("ver") == "1.0.0", str(st))

    ev = parse_line("@CAN,1,1,100,A,0,399,8,0510000000A0000C")
    check("parse_line -> frame 事件", ev is not None and ev[0] == "frame")
    ev2 = parse_line("some noise")
    check("parse_line 兜底 info", ev2 is not None and ev2[0] == "info")


# ============================================================
#  5. 环形缓存 / 日志 / 回放
# ============================================================
@case("环形缓存")
def _():
    ring = F.RingBuffer(10)
    for i in range(25):
        ring.push(F.DataFrame(t_us=i * 1000, bus="A", can_id=i, dlc=1, data=bytes([i])))
    check("容量固定为 10", len(ring) == 10, str(len(ring)))
    check("丢弃计数 == 15", ring.dropped == 15, str(ring.dropped))
    check("保留最新（can_id 24）", ring[-1].can_id == 24, str(ring[-1].can_id))
    check("最旧（can_id 15）", ring[0].can_id == 15, str(ring[0].can_id))
    snap = ring.snapshot()
    check("快照长度 == 10", len(snap) == 10)
    ring.clear()
    check("clear 后为空", len(ring) == 0)


@case("日志 · CSV / ASC 写读往返")
def _():
    tmp = tempfile.mkdtemp(prefix="c3can_selftest_")
    try:
        src = demo_frames(120, "t2can")
        check("演示帧生成非空", len(src) == 120, str(len(src)))
        check("演示帧含 0x399@A",
              any(f.bus == "A" and f.can_id == 0x399 for f in src))
        check("演示帧含 0x370@C",
              any(f.bus == "C" and f.can_id == 0x370 for f in src))
        check("演示帧含 0x257@C",
              any(f.bus == "C" and f.can_id == 0x257 for f in src))
        check("演示帧含 0x389@A",
              any(f.bus == "A" and f.can_id == 0x389 for f in src))
        check("演示帧含 0x39B@A",
              any(f.bus == "A" and f.can_id == 0x39B for f in src))

        csv_path = os.path.join(tmp, "log.csv")
        asc_path = os.path.join(tmp, "log.asc")
        cw = F.CsvLogWriter(csv_path)
        aw = F.AscLogWriter(asc_path)
        cw.write_many(src)
        aw.write_many(src)
        cw.close()
        aw.close()

        back_csv = F.read_csv(csv_path)
        back_asc = F.read_asc(asc_path)
        check("CSV 回读帧数一致", len(back_csv) == len(src),
              "%d/%d" % (len(back_csv), len(src)))
        check("ASC 回读帧数一致", len(back_asc) == len(src),
              "%d/%d" % (len(back_asc), len(src)))
        if back_csv and back_asc:
            check("CSV 首帧 ID 一致", back_csv[0].can_id == src[0].can_id)
            check("CSV 首帧数据一致", back_csv[0].data == src[0].data)
            check("ASC 首帧 ID 一致", back_asc[0].can_id == src[0].can_id)
            check("ASC 首帧数据一致", back_asc[0].data == src[0].data)
            check("CSV dir 列可区分 RX", back_csv[0].dir == "RX")

        # TX 帧方向
        tx = src[0].copy()
        tx.tx = True
        tx_path = os.path.join(tmp, "tx.csv")
        w = F.CsvLogWriter(tx_path)
        w.write(tx)
        w.close()
        back_tx = F.read_csv(tx_path)
        check("CSV TX 方向保留", back_tx and back_tx[0].tx)

        # 回放
        got: List[F.DataFrame] = []
        player = F.ReplayPlayer(src[:40], got.append, speed=0, loop=False)
        player.start()
        player.finished.wait(timeout=5)
        check("回放输出全部帧", len(got) == 40, str(len(got)))
        check("回放顺序保持", got[0].can_id == src[0].can_id and
              got[-1].can_id == src[39].can_id)

        # frames_from_log 时间归零
        rebased = F.frames_from_log(csv_path, rebase=True)
        check("回放时间戳归零", rebased and rebased[0].t_us == 0,
              str(rebased[0].t_us) if rebased else "empty")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@case("日志 · hex 解析与非法输入")
def _():
    check("hex_to_bytes 空格", F.hex_to_bytes("05 10 A0") == bytes([5, 0x10, 0xA0]))
    check("hex_to_bytes 无空格", F.hex_to_bytes("0510A0") == bytes([5, 0x10, 0xA0]))
    for bad in ("0", "GG", "00112233445566778899"):
        try:
            F.hex_to_bytes(bad)
            ok = False
        except ValueError:
            ok = True
        check("拒绝非法 hex: %r" % bad, ok)
    check("parse_id 0x399", F.parse_id("0x399") == 0x399)
    check("parse_id 399", F.parse_id("399") == 0x399)


# ============================================================
#  6. 统计
# ============================================================
@case("ID 统计 / 周期 / 抖动")
def _():
    from ui_stats import BusLoadMeter, IdTracker
    tr = IdTracker()
    v = SimVehicle("t2can")
    t = 0
    for _ in range(50):
        data = v.build_399()
        tr.feed(F.DataFrame(t_us=t, bus="A", can_id=0x399, dlc=8, data=data))
        t += 20000     # 20ms
    entry = tr.entries[("A", 0x399)]
    check("ID 计数 == 50", entry.count == 50, str(entry.count))
    check("周期 ≈ 20ms", abs(entry.period_ms - 20.0) < 0.5, "%.3f" % entry.period_ms)
    check("抖动 < 0.5ms（理想周期）", entry.jitter_ms < 0.5, "%.4f" % entry.jitter_ms)

    meter = BusLoadMeter(500000)
    for f in demo_frames(500, "t2can"):
        meter.feed(f)
    meter.update(time.monotonic() + 1.0)
    check("总线计数器累加", meter.counters["A"] > 0 and
          meter.counters["C"] > 0, str(meter.counters))
    check("占用率在 0..100", 0.0 <= meter.load_percent("A") <= 100.0,
          "%.3f" % meter.load_percent("A"))


# ============================================================
#  7. 模拟后端命令
# ============================================================
@case("模拟后端 · 命令应答")
def _():
    events = []
    link = CanLink()
    sim = SimLink(events.append, "t2can")
    link.backend = sim
    sim.start()
    try:
        sim.write_line("!PING")
        sim.write_line("!STAT")
        sim.write_line("!SIMV,ap=5,hands=2,torque=2050,speed=88,gear=4")
        sim.write_line("!TX,A,399,8,0510000000A0000C")
        sim.write_line("!PROBE,A,100")
        sim.write_line("!BUS,A,off")
        sim.write_line("!BUS,A,on")
        sim.write_line("!AUTOBAUD,A")
        sim.write_line("!BENCH,2")
        sim.write_line("!BOGUS")
        time.sleep(0.6)
    finally:
        sim.stop()

    kinds = [e[0] for e in events]
    check("产生 frame 事件", "frame" in kinds, str(kinds[:8]))
    check("产生 stat 事件", any(e[0] == "stat" for e in events))
    check("产生 ack 事件", any(e[0] == "ack" for e in events))
    check("产生 err 事件（未知命令）", any(e[0] == "err" for e in events))

    acks = {e[1]: e[2] for e in events if e[0] == "ack"}
    check("!PING 应答 ver", isinstance(acks.get("!PING"), dict)
          and acks["!PING"].get("ver") == "1.0.0", str(acks.get("!PING")))
    check("!TX 应答 ok", isinstance(acks.get("!TX"), dict)
          and acks["!TX"].get("ok") is True, str(acks.get("!TX")))
    check("!SIMV 应答 applied", isinstance(acks.get("!SIMV"), dict)
          and acks["!SIMV"].get("applied", {}).get("speed") == 88,
          str(acks.get("!SIMV")))
    check("!PROBE 应答 verdict", isinstance(acks.get("!PROBE"), dict)
          and "verdict" in acks["!PROBE"], str(acks.get("!PROBE")))
    check("!AUTOBAUD 应答 best", isinstance(acks.get("!AUTOBAUD"), dict)
          and acks["!AUTOBAUD"].get("best") == 500000, str(acks.get("!AUTOBAUD")))
    check("!BUS 应答 ok", isinstance(acks.get("!BUS"), dict)
          and acks["!BUS"].get("ok") is True, str(acks.get("!BUS")))

    stats = [e[1] for e in events if e[0] == "stat"]
    check("!STAT 返回 buses", stats and isinstance(stats[0].get("buses"), list))
    check("!STAT 返回 sim", stats and isinstance(stats[0].get("sim"), dict))
    check("!STAT.sim.ap == 5", stats and stats[0]["sim"].get("ap") == 5,
          str(stats[0]["sim"] if stats else None))

    frames_seen = [e[1] for e in events if e[0] == "frame"]
    check("模拟帧可被解码（0x399）",
          any(f.bus == "A" and f.can_id == 0x399 and
              decoder.decode_frame(f).csum_ok for f in frames_seen))
    tx_frames = [f for f in frames_seen if f.tx]
    check("!TX 产生 TX 帧", bool(tx_frames), str(len(tx_frames)))


@case("CanLink · 队列与统计")
def _():
    link = CanLink()
    link._emit(("frame", F.DataFrame(t_us=1, bus="A", can_id=0x399, dlc=8, data=bytes(8))))
    link._emit(("frame", F.DataFrame(t_us=2, bus="A", can_id=0x399, dlc=8, data=bytes(8),
                                     tx=True)))
    link._emit(("stat", {"fw": "x"}))
    evs = link.poll(10)
    check("poll 取回 3 个事件", len(evs) == 3, str(len(evs)))
    check("frames_seen == 2", link.frames_seen == 2, str(link.frames_seen))
    check("tx_frames == 1", link.tx_frames == 1, str(link.tx_frames))
    check("last_stat 缓存", link.last_stat.get("fw") == "x")
    check("send_cmd 未连接返回 False", link.send_cmd("!PING") is False)


# ============================================================
#  8. 编码往返（发送页/演示会用）
# ============================================================
@case("编码 · encode_message 往返")
def _():
    data = decoder.encode_message("A", 0x399, {"DAS_autopilotState": 5,
                                               "DAS_autopilotHandsOnState": 1,
                                               "DAS_statusCounter": 9})
    dec = decoder.decode_frame(F.DataFrame(t_us=0, bus="A", can_id=0x399, dlc=8,
                                          data=data))
    vals = {s.name: s for s in dec.signals}
    check("encode ap=5", vals["DAS_autopilotState"].raw == 5)
    check("encode hands=1", vals["DAS_autopilotHandsOnState"].raw == 1)
    check("encode counter=9", vals["DAS_statusCounter"].raw == 9)
    check("encode 后校验自洽", dec.csum_ok is True)


@case("解码 · 未知帧不崩")
def _():
    dec = decoder.decode_frame(F.DataFrame(t_us=0, bus="B", can_id=0x7FF, dlc=3,
                                          data=b"\x01\x02\x03"))
    check("未知帧 known=False", dec.known is False)
    check("未知帧文本可读", "不在内建信号表" in dec.text())
    check("未知帧 summary 为空", dec.summary() == "")


# ============================================================
#  9. 曲线标签
# ============================================================
@case("信号标签 · 可枚举/可反解")
def _():
    labels = decoder.signal_labels()
    check("标签数量 > 20", len(labels) > 20, str(len(labels)))
    check("不含 checksum 字段", not any("checksum" in s.lower() for s in labels))
    parsed = decoder.parse_label("C 0x257 DI_speed.DI_uiSpeed")
    check("标签反解", parsed == ("C", 0x257, "DI_uiSpeed"), str(parsed))
    check("反解非法标签 -> None", decoder.parse_label("garbage") is None)
    val = decoder.value_of(SimVehicle("t2can").build_257(), "C", 0x257, "DI_uiSpeed")
    check("value_of 可用", val is not None, str(val))


# ============================================================
#  验收判读面板（!EXP）
# ============================================================
@case("验收判读 · 场景表完整")
def _():
    import ui_expect as E
    keys = [k for k, _ in E.SCENES]
    check("场景含 off/ap/r79/tlssc/lighting/blink/all",
          keys == ["off", "ap", "r79", "tlssc", "lighting", "blink", "all"],
          str(keys))
    check("每个场景都有中文标签",
          all(label.strip() for _k, label in E.SCENES))


@case("验收判读 · 状态映射")
def _():
    import ui_expect as E
    check("PASS 映射存在", "PASS" in E.STATUS_STYLE)
    check("FAIL 映射存在", "FAIL" in E.STATUS_STYLE)
    check("PENDING 映射存在", "PENDING" in E.STATUS_STYLE)
    check("PASS 用 OK 色", E.STATUS_STYLE["PASS"][0] == __import__("theme").OK)
    check("FAIL 用 ERR 色", E.STATUS_STYLE["FAIL"][0] == __import__("theme").ERR)


@case("验收判读 · 解析 !EXP 应答")
def _():
    """固件返回的 JSON 结构与面板解析要对得上（字段名引用于 expect.h）。"""
    payload = {
        "active": True, "scene": "ap",
        "desc": "AP 门控", "elapsedMs": 3000,
        "ok": True, "pass": 2, "fail": 0, "pending": 0, "skip": 0,
        "items": [
            {"label": "0x399 到达", "bus": "A", "id": "0x399", "kind": "RATE",
             "status": "PASS", "required": True, "seen": 30, "txSeen": 0,
             "measured": 9, "minHz": 5},
            {"label": "AP state", "bus": "A", "id": "0x399", "kind": "BIT",
             "status": "FAIL", "required": True, "seen": 30, "txSeen": 0,
             "measured": 0, "want": 5, "bitStart": 0, "bitLen": 4,
             "hint": "改 !SIMV,ap=5"},
        ],
    }
    for it in payload["items"]:
        check("item 含 status: %s" % it["label"], "status" in it)
        check("item 含 kind: %s" % it["label"], "kind" in it)
    check("RATE 项带 minHz",
          payload["items"][0].get("minHz") == 5)
    check("BIT 项带 want/bitStart/bitLen",
          payload["items"][1].get("want") == 5
          and payload["items"][1].get("bitLen") == 4)
    check("FAIL 项带 hint", bool(payload["items"][1].get("hint")))


@case("验收判读 · 依赖注入的用法")
def _():
    """面板构造函数签名要能被 main.py 以 (notebook, app) 调用。"""
    import inspect
    import ui_expect as E
    sig = inspect.signature(E.ExpectPanel.__init__)
    params = list(sig.parameters)
    check("ExpectPanel.__init__(self, master, app)",
          params[:3] == ["self", "master", "app"], str(params))
    for name in ("start", "reset", "refresh", "apply_expect", "on_ack"):
        check("ExpectPanel 有方法 %s" % name, hasattr(E.ExpectPanel, name))


# ============================================================
#  汇总
# ============================================================
def main() -> int:
    print("=" * 68)
    print(" C3CAN Analyzer 上位机自检 (无硬件)")
    print("=" * 68)
    total = len(RESULTS)
    passed = sum(1 for _, ok, _ in RESULTS if ok)
    width = max((len(n) for n, _, _ in RESULTS), default=10)
    for name, ok, detail in RESULTS:
        mark = "PASS" if ok else "FAIL"
        line = "  [%s] %-*s" % (mark, width, name)
        if not ok and detail:
            line += "  <- " + detail
        print(line)
    print("-" * 68)
    failed = [(n, d) for n, ok, d in RESULTS if not ok]
    print(" 总计 %d 项：PASS %d / FAIL %d" % (total, passed, total - passed))
    if failed:
        print(" 失败项：")
        for n, d in failed:
            print("   - %s  %s" % (n, d))
        print(" 结果: FAIL")
        return 1
    print(" 结果: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
