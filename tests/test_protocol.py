#!/usr/bin/env python3
"""协议契约测试：验证固件与上位机共同遵守 docs/PROTOCOL.md。

不依赖硬件，也不依赖 pc/ 里的 GUI 代码，纯文本/正则/JSON 校验。
运行: python tests/test_protocol.py
"""
from __future__ import annotations

import re
import sys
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


class TestThreeCan(unittest.TestCase):
    """3CAN 契约：三路拓扑、专属 ID 一致性、新命令、新路由、新 JSON 字段。"""

    def setUp(self):
        self.cmd = read(FW / "cmd.cpp")
        self.bus = read(FW / "bus_core.cpp")
        self.mcp = read(FW / "bus_mcp.cpp")
        self.app = read(FW / "app.cpp")
        self.web = read(FW / "web.cpp")
        self.cfg = read(FW / "cfg.h")
        self.doc = read(DOC)
        self.app_h = read(FW / "app.h")
        self.canlink = read(PC / "canlink.py")

    # ---- 编译期拓扑 ----
    def test_mcp_count_is_two(self):
        self.assertRegex(self.cfg, r"#define\s+MCP_COUNT\s+2",
                         "3CAN 要求 MCP_COUNT=2（板载 + 新购模块）")

    def test_per_chip_crystal(self):
        self.assertIn("MCP_FOSC_A", self.cfg)
        self.assertIn("MCP_FOSC_B", self.cfg)
        self.assertIn("MCP_FOSC_B 8000000UL", self.cfg)
        # 两片实例必须各自带上自己的晶振
        self.assertIn("McpBus sBusA(PIN_CS_A, PIN_INT_A, 0, MCP_FOSC_A)", self.mcp)
        self.assertIn("McpBus sBusB(PIN_CS_B, PIN_INT_B, 1, MCP_FOSC_B)", self.mcp)
        # 位时序必须按本片晶振算，不能写死 8MHz
        self.assertIn("timingFor(uint32_t br", self.mcp)
        self.assertIn("(double)fosc", self.mcp)
        self.assertNotIn("(double)MCP_FOSC /", self.mcp)

    def test_sixteen_mhz_table(self):
        """16MHz 模块的 500k 必须落在 8 分频/87.5% 采样，写错就跑半速。"""
        self.assertIn("case 500000:  c1=0x00; c2=0xF0; c3=0x86; q=8;  s=87;", self.mcp)

    def test_bringup_all_three(self):
        self.assertIn("void busBringUpAll(uint32_t bitrate)", self.bus)
        self.assertIn("busBringUpAll(DEF_BITRATE)", read(FW / "app_tx.cpp"))
        self.assertIn("busCountActive()", self.bus)

    # ---- 三路专属 ID 一致性 ----
    def test_bench_own_id_matches_host(self):
        for hexid, bus in (("0x6A1", "A"), ("0x6A2", "B"), ("0x6A3", "C")):
            self.assertIn(hexid, self.cmd, "固件 BENCH_OWN_ID 缺 " + hexid)
            self.assertIn(hexid, self.canlink, "上位机 BENCH_OWN_ID 缺 " + hexid)
        self.assertIn("BENCH_OWN_ID[3] = {0x6A1, 0x6A2, 0x6A3}", self.cmd)
        self.assertIn('BENCH_OWN_ID = {"A": 0x6A1, "B": 0x6A2, "C": 0x6A3}', self.canlink)

    def test_bench_three_stage(self):
        """自检必须是三段式：回环、隔离、流量 —— 少一段就测不出新装的坏路。"""
        self.assertIn("benchLoopback", self.cmd)
        self.assertIn("benchIsolation", self.cmd)
        self.assertIn("benchRun3", self.cmd)
        self.assertIn("crosstalk", self.cmd)
        self.assertIn("triple_pass", self.cmd)

    def test_bench_json_has_per_bus(self):
        for key in ('o["loopback"]', 'o["own_id"]', 'o["crosstalk"]', 'o["ack"]',
                    'o["ref_hz"]', 'o["pass"]'):
            self.assertIn(key, self.cmd, "bench 每路对象缺字段 " + key)
        for key in ('doc["active_buses"]', 'doc["triple_pass"]',
                    'doc["crosstalk"]', 'doc["peer_frames"]'):
            self.assertIn(key, self.cmd, "bench 顶层缺字段 " + key)

    # ---- 命令 ----
    def test_new_commands_documented(self):
        for c in ("!BUSINFO", "!BUSUP", "!LOOP", "!XTAL", "!BENCH"):
            self.assertIn(c, self.cmd, c + " 未实现")
            self.assertIn(c, self.doc, c + " 未写入 PROTOCOL.md")

    def test_loop_command(self):
        self.assertIn('if (cmd == "!LOOP")', self.cmd)
        self.assertIn("String loopbackTest(uint8_t bus, String *detail = nullptr)",
                      self.app_h)

    def test_sim_3can_profile(self):
        self.assertIn("SIM_3CAN", read(FW / "sim.h"))
        self.assertIn('case SIM_3CAN:  return "3can";', read(FW / "sim.cpp"))
        self.assertIn("3can", self.cmd)
        self.assertIn("3can", self.canlink)

    # ---- 状态字段 ----
    def test_status_three_can_fields(self):
        for key in ('doc["triple_ready"]', 'doc["can_mode"]', 'doc["present_buses"]'):
            self.assertIn(key, self.app, "status 缺字段 " + key)
        for key in ('o["ref_hz"]', 'o["one_shot"]'):
            self.assertIn(key, self.app, "bus 对象缺字段 " + key)

    def test_http_routes_3can(self):
        for route in ("/api/businfo", "/api/loop", "/api/xtal", "/api/busup"):
            self.assertIn(route, self.web, "路由 " + route + " 未注册")
            self.assertIn(route, self.doc, "路由 " + route + " 未写入 PROTOCOL.md")


class TestHostThreeCan(unittest.TestCase):
    """上位机侧：3CAN 页、串线监视、命令封装。"""

    def setUp(self):
        sys.path.insert(0, str(PC))

    def test_files_exist(self):
        self.assertTrue((PC / "ui_3can.py").is_file())
        self.assertTrue((PC / "main.py").is_file())

    def test_benchl_own_id_single_source(self):
        import importlib
        canlink = importlib.import_module("canlink")
        self.assertEqual(canlink.BENCH_OWN_ID, {"A": 0x6A1, "B": 0x6A2, "C": 0x6A3})

    def test_crosstalk_monitor(self):
        import importlib
        canlink = importlib.import_module("canlink")
        frames = importlib.import_module("frames")
        link = canlink.CanLink()
        link._emit(("frame", frames.DataFrame(t_us=1, bus="A", can_id=0x6A1,
                                              dlc=8, data=bytes(8))))
        self.assertEqual(link.crosstalk_count, 0, "本路自己的专属 ID 不算串线")
        link._emit(("frame", frames.DataFrame(t_us=2, bus="C", can_id=0x6A1,
                                              dlc=8, data=bytes(8))))
        self.assertEqual(link.crosstalk_count, 1)
        self.assertEqual(link.crosstalk[0], ("A", "C", 0x6A1))

    def test_sim_vehicle_three_buses(self):
        import importlib
        canlink = importlib.import_module("canlink")
        veh = canlink.SimVehicle("3can")
        buses = set()
        ids = set()
        for _ in range(30):
            for bus, cid, _data in veh.tick_frames():
                buses.add(bus)
                ids.add(cid)
        self.assertEqual(buses, {"A", "B", "C"}, "3can 档案必须三路都有帧")
        self.assertTrue({0x399, 0x370, 0x118} <= ids)

    def test_can_mode_helper(self):
        import importlib
        canlink = importlib.import_module("canlink")
        link = canlink.CanLink()
        self.assertEqual(link.can_mode(), "-")
        link.last_stat = {"buses": [
            {"bus": "A", "ok": True, "present": True, "enabled": True},
            {"bus": "B", "ok": True, "present": True, "enabled": True},
            {"bus": "C", "ok": True, "present": True, "enabled": True}]}
        self.assertEqual(link.can_mode(), "3can")
        self.assertEqual(link.bus_online(), ["A", "B", "C"])

    def test_command_helpers(self):
        import importlib
        canlink = importlib.import_module("canlink")
        link = canlink.CanLink()
        sent: list = []
        link.backend = type("B", (), {
            "name": "stub", "write_line": lambda self, s: sent.append(s.strip()),
            "stop": lambda self: None})()
        link.send_loop("b")
        link.send_xtal("B", 16000000)
        link.send_busup()
        link.send_bench3(20, "3can")
        self.assertIn("!LOOP,B", sent)
        self.assertIn("!XTAL,B,16000000", sent)
        self.assertIn("!BUSUP", sent)
        self.assertIn("!BENCH,20,3can", sent)


class TestSelfTestHonesty(unittest.TestCase):
    """自检不能撒谎：拿不到结果的项必须标成不适用，不能报 FAIL。"""

    def setUp(self):
        self.cmd = read(FW / "cmd.cpp")
        self.app_h = read(FW / "app.h")

    def test_loop_applicable_flag(self):
        self.assertIn("loopApplicable", self.app_h)
        self.assertIn("loopApplicable", self.cmd)
        self.assertIn('o["loop_applicable"]', self.cmd)

    def test_twai_no_selftest_is_not_failure(self):
        # TWAI 在本板取不到自环帧：必须走 "no selftest" 分支，ok 仍为 true
        self.assertIn('return "no selftest"', self.cmd)
        self.assertIn('verdict != "no selftest"', self.cmd)

    def test_pass_ignores_inapplicable(self):
        self.assertIn("(b.loopApplicable ? b.loopEcho : true)", self.cmd)

    def test_ack_tristate(self):
        self.assertIn("ackUnknown", self.app_h)
        self.assertIn('o["ack_unknown"]', self.cmd)
        self.assertIn("空台架", self.cmd)

    def test_bench_feeds_simulator(self):
        # 自检期间主循环被占，必须自己喂 simTick，否则流量阶段恒 0 帧
        self.assertIn("simTick(millis(), simEmit)", self.cmd)

    def test_mcp_loopback_verified(self):
        # 切 loopback 要校验 CANSTAT，否则上电首次会误报不通
        self.assertIn("((rd(R_CANSTAT) & 0xE0) >> 5) == 2", read(FW / "bus_mcp.cpp"))


class TestAckSemantics(unittest.TestCase):
    """ACK 判读方向必须正确：TEC 不涨 = 对端活着；TEC 涨 = 空台架。反了就是灾难。"""

    def setUp(self):
        self.cmd = read(FW / "cmd.cpp")
        self.app_h = read(FW / "app.h")
        self.mcp = read(FW / "bus_mcp.cpp")

    def test_tec_cleared_in_config_mode(self):
        # TEC/REC 只在 CONFIG 可写；在 normal 下清零会被丢弃 -> 卡在 128 -> 误判"有 ACK"
        self.assertIn("if (setModeRaw(4)) {", self.mcp)
        i = self.mcp.index("if (setModeRaw(4)) {")
        seg = self.mcp[i:i + 300]
        self.assertIn("wr(R_TEC, 0)", seg)
        self.assertIn("wr(R_REC, 0)", seg)

    def test_ack_means_peer_alive(self):
        # ACK 判读必须同时排除"发送没完成"这种情况（txStuck 时 TEC 不动是必然的）
        self.assertIn("bi.bus[i].ackSeen = sent && !stuck && !tecMoved;", self.cmd)

    def test_peer_silent_is_not_failure(self):
        self.assertIn("peerSilent", self.app_h)
        self.assertIn("peer_silent", self.cmd)

    def test_triple_pass_accepts_ack(self):
        self.assertIn("(bi.totalRx > 0 || anyAck)", self.cmd)

    def test_probe_verdict_not_misleading(self):
        # 有 ACK 却收不到帧时，结论必须是"对端不发帧"，不能说"接收路径有问题"
        self.assertIn("对端活着但不注入", self.cmd)
        self.assertNotIn("接收路径有问题", self.cmd)


class TestCounterReset(unittest.TestCase):
    """错误计数器必须先清零：残留 128 会把"空台架"读成"有 ACK"。"""

    def setUp(self):
        self.mcp = read(FW / "bus_mcp.cpp")
        self.twai = read(FW / "bus_twai.cpp")

    def test_twai_clears_before_probe(self):
        self.assertIn("tx_error_counter || si.rx_error_counter", self.twai)
        i = self.twai.index("void ackProbe")
        seg = self.twai[i:i + 1600]
        self.assertIn("twai_stop();", seg)
        self.assertIn("twai_start();", seg)
        # 清零必须发生在「真正读数」之前（开头那句是参数归零，不算读数）
        read_at = seg.index("tecBefore = (uint8_t)(si.tx_error_counter")
        self.assertLess(seg.index("twai_start();"), read_at,
                        "清零必须在读取 tecBefore 之前")


class TestTxStuck(unittest.TestCase):
    """发送没完成时，绝不能说"有 ACK" —— 实测换成悬空 RX 也一样 TEC 不动。"""

    def setUp(self):
        self.cmd = read(FW / "cmd.cpp")
        self.app_h = read(FW / "app.h")
        self.twai = read(FW / "bus_twai.cpp")
        self.bus = read(FW / "bus.h")

    def test_twai_uses_queue_drain(self):
        self.assertIn("msgs_to_tx", self.twai)
        self.assertIn("drained", self.twai)
        self.assertIn("sent = queued && drained", self.twai)

    def test_txstuck_flag_plumbed(self):
        for s in ("txStuck", "tx_stuck"):
            self.assertIn(s, self.cmd)
        self.assertIn("txStuck", self.app_h)
        self.assertIn("txStuck", self.bus)

    def test_txstuck_precedes_send_failure(self):
        # 分支顺序：txStuck 必须排在 !sent 之前，否则会报成"发送缓冲提交失败"
        i_stuck = self.cmd.index("} else if (txStuck) {")
        i_sent = self.cmd.index("} else if (!sent) {")
        self.assertLess(i_stuck, i_sent, "txStuck 分支必须早于 !sent")

    def test_ack_requires_not_stuck(self):
        self.assertIn("sent && !stuck && !tecMoved", self.cmd)

    def test_pinset_runtime_remap(self):
        self.assertIn('if (cmd == "!PINSET")', self.cmd)
        self.assertIn("bool setPins(uint8_t tx, uint8_t rx)", self.bus)


if __name__ == "__main__":
    unittest.main(verbosity=2)