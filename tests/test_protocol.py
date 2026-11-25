#!/usr/bin/env python3
"""协议契约测试：验证固件与上位机共同遵守 docs/PROTOCOL.md。

不依赖硬件，也不依赖 pc/ 里的 GUI 代码，纯文本/正则/JSON 校验。
运行: python tests/test_protocol.py
"""
from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FW = ROOT / "firmware" / "C3CANAnalyzer"
PC = ROOT / "pc"
DOC = ROOT / "docs" / "PROTOCOL.md"

CAN_LINE = re.compile(
    r"^@CAN,(\d+),(\d+),(\d+),([ABC]),(\d+),([0-9A-F]{1,8}),(\d+),([0-9A-F]*)$"
)


def read(p: Path) -> str:
    return p.read_text(encoding="utf-8", errors="replace")


class TestFrameLine(unittest.TestCase):
    """@CAN 行格式必须与 T2CAN 固件的 can_usb_logger 完全一致。"""

    def test_basic(self):
        line = "@CAN,3,10241,182349922,A,0,399,8,0510000000A000C5"
        m = CAN_LINE.match(line)
        self.assertIsNotNone(m, line)
        self.assertEqual(m.group(4), "A")
        self.assertEqual(int(m.group(6), 16), 0x399)
        self.assertEqual(int(m.group(7)), 8)
        self.assertEqual(len(m.group(8)), 16)

    def test_ext_flag(self):
        m = CAN_LINE.match("@CAN,1,1,1,C,1,1ABCDEF,8,0011223344556677")
        self.assertIsNotNone(m)
        self.assertEqual(int(m.group(5)), 1)

    def test_rtr_empty_data(self):
        m = CAN_LINE.match("@CAN,1,2,2,B,2,123,0,")
        self.assertIsNotNone(m, "RTR 帧数据段应为空")

    def test_reject_bad_bus(self):
        self.assertIsNone(CAN_LINE.match("@CAN,1,1,1,D,0,123,8,00"))

    def test_firmware_matches_format(self):
        src = read(FW / "app.cpp")
        self.assertIn('"@CAN,%lu,%lu,%llu,%c,%u,%lX,%u,%s"', src)

    def test_reference_impl_matches(self):
        ref = Path(r"C:\Users\foam\Desktop\T2CAN-MCP-Main\can_usb_logger_pure.h")
        if not ref.exists():
            self.skipTest("参考工程不在本机")
        self.assertIn("@CAN,%lu,%llu,%llu,%c,%u,%lX,%u,%s", read(ref))


class TestCommands(unittest.TestCase):
    def setUp(self):
        self.cmd_src = read(FW / "cmd.cpp")
        self.doc = read(DOC)

    def test_all_documented(self):
        found = set(re.findall(r'cmd\s*==\s*"(![A-Z0-9]+)"', self.cmd_src))
        self.assertTrue(found, "未从 cmd.cpp 解析到任何命令")
        for c in sorted(found):
            self.assertIn(c, self.doc, c + " 未写入 PROTOCOL.md")

    def test_ack_and_err_shape(self):
        src = read(FW / "app.cpp")
        self.assertIn('"@ACK,"', src)
        self.assertIn('"@ERR,"', src)


class TestJsonContract(unittest.TestCase):
    def test_status_keys(self):
        src = read(FW / "app.cpp")
        for key in ("fw", "ver", "uptime_ms", "session", "seq", "free_heap",
                    "buses", "sim", "gw", "cyclic", "stream"):
            self.assertIn('doc["' + key + '"]', src, "status 缺字段 " + key)

    def test_bus_keys(self):
        src = read(FW / "app.cpp")
        for key in ("bus", "drv", "ok", "bitrate", "mode", "rx", "tx", "txFail",
                    "rxRate", "txRate", "tec", "rec", "eflg", "busOff", "load"):
            self.assertIn('o["' + key + '"]', src, "bus 对象缺字段 " + key)

    def test_frame_keys(self):
        src = read(FW / "app.cpp")
        for key in ("seq", "t", "bus", "id", "dlc", "data", "ext", "rtr", "tx"):
            self.assertIn('o["' + key + '"]', src, "frame 对象缺字段 " + key)

    def test_http_routes_match_doc(self):
        src = read(FW / "web.cpp")
        routes = set(re.findall(r'server\.on\("(/api/[a-z]+)"', src))
        self.assertTrue(routes)
        doc = read(DOC)
        for r in sorted(routes):
            self.assertIn(r, doc, "路由 " + r + " 未写入 PROTOCOL.md")


class TestTeslaChecksum(unittest.TestCase):
    def test_formula(self):
        def chk(can_id: int, data: bytes) -> int:
            return ((can_id >> 8) + (can_id & 0xFF) + sum(data[:7])) & 0xFF

        self.assertEqual(chk(0x399, bytes(8)), 0x03 + 0x99)
        src = read(FW / "sim.cpp")
        self.assertIn("uint16_t s = (uint16_t)(canId >> 8) + (uint16_t)(canId & 0xFFu);", src)
        self.assertIn("for (uint8_t i = 0; i < 7; i++) s += d[i];", src)

    def test_matches_reference_impl(self):
        ref = Path(r"C:\Users\foam\Desktop\T2CAN-MCP-Main\tesla_can_fields_pure.h")
        if not ref.exists():
            self.skipTest("参考工程不在本机")
        txt = read(ref)
        self.assertIn("uint16_t sum = (uint16_t)(canId >> 8) + (uint16_t)(canId & 0xFFu);", txt)


class TestSignalLayout(unittest.TestCase):
    def setUp(self):
        self.sim = read(FW / "sim.cpp")

    def test_0x399(self):
        self.assertIn("setBitsLE(d, 0, 4, gSim.ap", self.sim)
        self.assertIn("setBitsLE(d, 42, 4, gSim.hands", self.sim)
        self.assertIn("setBitsLE(d, 52, 4, gSim.counter399", self.sim)
        self.assertIn("d[7] = teslaChecksum(0x399, d);", self.sim)

    def test_0x370(self):
        self.assertIn("setBitsLE(d, 38, 2, gSim.handsOnLevel", self.sim)
        self.assertIn("d[2] = (uint8_t)((d[2] & 0xF0) | ((raw >> 8) & 0x0F));", self.sim)

    def test_0x257(self):
        self.assertIn("setBitsLE(d, 8, 4, gSim.counter257", self.sim)
        self.assertIn("setBitsLE(d, 24, 9, gSim.speedRaw", self.sim)
        self.assertIn("d[0] = teslaChecksum(0x257, d);", self.sim)

    def test_0x118(self):
        self.assertIn("setBitsLE(d, 21, 3, gSim.gear", self.sim)
        self.assertIn("d[0] = teslaChecksum(0x118, d);", self.sim)


class TestBitHelpers(unittest.TestCase):
    @staticmethod
    def set_le(buf, start, length, value):
        for i in range(length):
            bit = start + i
            mask = 1 << (bit & 7)
            if (value >> i) & 1:
                buf[bit >> 3] |= mask
            else:
                buf[bit >> 3] &= (~mask) & 0xFF

    @staticmethod
    def get_le(buf, start, length):
        v = 0
        for i in range(length):
            bit = start + i
            if (buf[bit >> 3] >> (bit & 7)) & 1:
                v |= 1 << i
        return v

    def test_roundtrip(self):
        for start in (0, 4, 8, 19, 38, 42, 52, 56):
            for length in (2, 3, 4, 8, 12):
                if start + length > 64:
                    continue
                for value in sorted({0, 1, min(5, (1 << length) - 1), (1 << length) - 1}):
                    if value >= (1 << length):
                        continue
                    b = bytearray(8)
                    self.set_le(b, start, length, value)
                    self.assertEqual(self.get_le(bytes(b), start, length), value,
                                     "start=%d len=%d v=%d" % (start, length, value))

    def test_no_overlap_0x399(self):
        b = bytearray(8)
        self.set_le(b, 0, 4, 0xF)
        self.set_le(b, 42, 4, 0xF)
        self.set_le(b, 52, 4, 0xF)
        self.assertEqual(self.get_le(bytes(b), 0, 4), 0xF)
        self.assertEqual(self.get_le(bytes(b), 42, 4), 0xF)
        self.assertEqual(self.get_le(bytes(b), 52, 4), 0xF)


if __name__ == "__main__":
    unittest.main(verbosity=2)