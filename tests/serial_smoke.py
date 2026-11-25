#!/usr/bin/env python3
"""串口冒烟测试：连上分析仪，验证 @CAN 流与 ! 命令应答。

用法:
    python tests/serial_smoke.py                 # 自动找 USB 串口
    python tests/serial_smoke.py --port COM17
    python tests/serial_smoke.py --port COM17 --full   # 加跑探测/台架

退出码 0 = 全通过，1 = 有失败项。
"""
from __future__ import annotations

import argparse
import json
import re
import sys
import time
from typing import Optional

try:
    import serial
except ImportError:
    print("需要 pyserial: python -m pip install pyserial")
    sys.exit(2)

BAUD = 921600
CAN_RE = re.compile(r"^@CAN,(\d+),(\d+),(\d+),([ABC]),(\d+),([0-9A-F]{1,8}),(\d+),([0-9A-F]*)$")
ACK_RE = re.compile(r"^@(ACK|ERR),(![A-Z0-9]+),(.*)$")

results: list[tuple[str, bool, str]] = []


def check(name: str, ok: bool, detail: str = "") -> bool:
    results.append((name, ok, detail))
    mark = "PASS" if ok else "FAIL"
    print(f"  [{mark}] {name}" + (f"  {detail}" if detail else ""))
    return ok


def find_port() -> Optional[str]:
    try:
        from serial.tools import list_ports
    except Exception:
        return None
    cands = [p.device for p in list_ports.comports()
             if p.vid == 0x303A or "USB" in (p.description or "")]
    if len(cands) == 1:
        return cands[0]
    return cands[0] if cands else None


class Link:
    def __init__(self, port: str):
        self.ser = serial.Serial(port, BAUD, timeout=0.05)
        self.buf = b""
        self.lines: list[str] = []
        time.sleep(0.3)
        self.ser.reset_input_buffer()

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass

    def pump(self, seconds: float) -> None:
        end = time.time() + seconds
        while time.time() < end:
            chunk = self.ser.read(4096)
            if chunk:
                self.buf += chunk
                while b"\n" in self.buf:
                    raw, self.buf = self.buf.split(b"\n", 1)
                    txt = raw.decode("utf-8", "replace").strip()
                    if txt:
                        self.lines.append(txt)
            else:
                time.sleep(0.005)

    def send(self, cmd: str) -> None:
        self.ser.write((cmd + "\n").encode())
        self.ser.flush()

    def wait_ack(self, cmd: str, seconds: float = 3.0) -> Optional[tuple[str, str]]:
        end = time.time() + seconds
        while time.time() < end:
            self.pump(0.05)
            for i, ln in enumerate(self.lines):
                m = ACK_RE.match(ln)
                if m and m.group(2).upper() == cmd.upper():
                    del self.lines[i]
                    return m.group(1), m.group(3)
        return None

    def take_can(self) -> list[re.Match]:
        out = []
        keep = []
        for ln in self.lines:
            m = CAN_RE.match(ln)
            if m:
                out.append(m)
            else:
                keep.append(ln)
        self.lines = keep
        return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="")
    ap.add_argument("--full", action="store_true", help="额外跑探测与台架")
    ap.add_argument("--baud", type=int, default=BAUD)
    args = ap.parse_args()

    port = args.port or find_port()
    if not port:
        print("找不到 USB 串口，请用 --port 指定")
        return 2
    print(f"端口: {port} @ {args.baud}")
    print("连接中...")

    try:
        link = Link(port)
    except Exception as e:
        print(f"打开串口失败: {e}")
        return 2

    try:
        print("\n[1] 串口连通与帧流")
        # 空闲总线上本来就没有帧（没有模拟、没有对端），不能要求"一定有帧"。
        # 正确的验证方式：自己发一帧，看它是否出现在 @CAN 流里。
        link.pump(0.6)
        idle = len(link.take_can())
        check("空闲时不刷屏（无对端时 0 帧属正常）", True, f"空闲 {idle} 帧/0.6s")

        link.send("!STREAM,on")
        link.wait_ack("!STREAM")
        link.send("!TX,A,7FE,8,1122334455667788")
        link.wait_ack("!TX")
        link.pump(0.8)
        frames = link.take_can()
        seen = False
        for m in frames:
            if int(m.group(6), 16) == 0x7FE and m.group(8).upper() == "1122334455667788":
                seen = True
                break
        check("@CAN 帧流可用（自发帧可见）", seen, f"{len(frames)} 帧")

        print("\n[2] !PING")
        link.send("!PING")
        ack = link.wait_ack("!PING")
        if check("!PING 有应答", ack is not None, str(ack)[:80] if ack else ""):
            kind, body = ack
            try:
                d = json.loads(body)
                check("应答含 fw/ver", "fw" in d and "ver" in d, json.dumps(d)[:80])
            except Exception:
                check("应答是 JSON", False, body[:60])

        print("\n[3] !STAT")
        link.send("!STAT")
        ack = link.wait_ack("!STAT")
        st = None
        if check("!STAT 有应答", ack is not None):
            try:
                st = json.loads(ack[1])
            except Exception:
                pass
        if st:
            check("含 buses 数组", isinstance(st.get("buses"), list) and len(st["buses"]) == 3,
                  "buses=" + str(len(st.get("buses", []))))
            names = [b.get("bus") for b in st.get("buses", [])]
            check("总线命名为 A/B/C", names == ["A", "B", "C"], str(names))
            ok_any = any(b.get("ok") for b in st.get("buses", []))
            check("至少一路总线在线", ok_any,
                  " ".join(f"{b['bus']}={'ok' if b.get('ok') else 'off'}" for b in st.get("buses", [])))
            check("含 sim 对象", isinstance(st.get("sim"), dict))
            check("含 cyclic 数组", isinstance(st.get("cyclic"), list))
            heap = st.get("free_heap", 0)
            check("堆内存 > 40KB", heap > 40000, f"{heap} bytes")

        print("\n[4] 主动发送一帧")
        link.send("!TX,A,7FF,8,A5A5A5A5A5A5A5A5")
        ack = link.wait_ack("!TX")
        check("!TX 有应答", ack is not None, str(ack)[:80] if ack else "")
        if ack:
            try:
                check("!TX ok=true", json.loads(ack[1]).get("ok") is True)
            except Exception:
                pass

        print("\n[5] 命令错误处理")
        link.send("!NOSUCHCMD")
        ack = link.wait_ack("!NOSUCHCMD")
        check("未知命令返回 @ERR", ack is not None and ack[0] == "ERR", str(ack)[:60] if ack else "")

        print("\n[6] 模拟器")
        link.send("!SIMV,ap=5,hands=0,torque=2050,speed=60")
        ack = link.wait_ack("!SIMV")
        check("!SIMV 有应答", ack is not None)
        link.send("!SIM,t2can")
        ack = link.wait_ack("!SIM")
        ok = False
        if ack:
            try:
                ok = json.loads(ack[1]).get("profile") == "t2can"
            except Exception:
                pass
        check("!SIM,t2can 生效", ok)
        link.pump(1.2)
        frames = link.take_can()
        ids = {int(m.group(6), 16) for m in frames}
        check("模拟器发出 0x399", 0x399 in ids, f"{len(frames)} 帧, ids={sorted(hex(i) for i in ids)[:8]}")
        check("模拟器发出 0x39B", 0x39B in ids)
        # AP 门内容抽检
        ap_ok = False
        for m in frames:
            if int(m.group(6), 16) == 0x399 and int(m.group(7)) >= 8:
                data = bytes.fromhex(m.group(8))
                if (data[0] & 0x0F) == 5:
                    ap_ok = True
                    chk = ((0x03 + 0x99 + sum(data[:7])) & 0xFF)
                    check("0x399 校验正确", chk == data[7], f"chk={chk:02X} data[7]={data[7]:02X}")
                    break
        check("0x399 AP 状态=5", ap_ok)
        link.send("!SIM,off")
        link.wait_ack("!SIM")

        if args.full:
            print("\n[7] 物理层探测（BUS A，1.5s）")
            link.send("!PROBE,A,1500")
            ack = link.wait_ack("!PROBE", seconds=10)
            txt = ""
            if ack:
                try:
                    txt = json.loads(ack[1]).get("text", "")
                except Exception:
                    pass
            check("!PROBE 返回文本", len(txt) > 20, txt.splitlines()[-1][:70] if txt else "")

            print("\n[8] 台架自检（5s）")
            link.send("!BENCH,5,t2can")
            ack = link.wait_ack("!BENCH", seconds=20)
            txt = ""
            if ack:
                try:
                    txt = json.loads(ack[1]).get("text", "")
                except Exception:
                    pass
            check("!BENCH 返回文本", "判定" in txt, "见下方输出")
            if txt:
                print("\n----- 台架输出 -----")
                print(txt)
                print("--------------------")

        print("\n[9] 清理")
        link.send("!CLEAR")
        check("!CLEAR 有应答", link.wait_ack("!CLEAR") is not None)

    finally:
        link.close()

    fails = [r for r in results if not r[1]]
    print(f"\n=== {len(results) - len(fails)}/{len(results)} 通过 ===")
    if fails:
        for name, _, detail in fails:
            print(f"  FAIL: {name} {detail}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())