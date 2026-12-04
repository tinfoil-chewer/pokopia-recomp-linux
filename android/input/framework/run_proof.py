#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Owned x86_64 emulator only: Linux uinput -> Android framework -> production HID."""
import argparse
import ast
import json
from pathlib import Path
import re
import subprocess
import time

PACKAGE = "org.pokopia.inputproof"
ACTIVITY = PACKAGE + "/.ProbeActivity"
SOURCE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--adb-port", type=int, required=True)
    parser.add_argument("--apk", type=Path, default=SOURCE.parents[1] / "build/input-framework-x86_64/input-framework.apk")
    parser.add_argument("--output", type=Path, default=SOURCE.parents[1] / "build/input-framework-proof")
    args = parser.parse_args()
    if not re.fullmatch(r"emulator-[0-9]+", args.serial) or not 1024 <= args.adb_port <= 65535 or args.adb_port == 5037:
        parser.error("explicit local emulator and dedicated non-default ADB port required")
    adb = [str(args.sdk / "platform-tools/adb"), "-P", str(args.adb_port), "-s", args.serial]
    args.output.mkdir(parents=True, exist_ok=True)
    processes, files = [], []
    installed = False
    pid = ""
    latest = None

    def command(*parts):
        return subprocess.check_output(adb + list(parts), text=True, stderr=subprocess.STDOUT, timeout=15).strip()

    def logs():
        return command("logcat", "-d", "-v", "raw", "--pid=" + pid, "-s", "PokopiaInputProof:I")

    def state():
        nonlocal latest
        text = logs()
        (args.output / "framework.log").write_text(text)
        matches = re.findall(r"(\[[-0-9, ]+\]) keys=(\d+) motions=(\d+) devices=(\d+)", text)
        if matches:
            values, keys, motions, devices = matches[-1]
            latest = (ast.literal_eval(values), int(keys), int(motions), int(devices))
        return latest

    def wait(label, predicate):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            value = state()
            if value is not None and predicate(value):
                print("PASS:", label, value, flush=True)
                return value
            time.sleep(0.1)
        raise RuntimeError(f"{label}: last framework/HID snapshot {latest}")

    def send(process, value):
        if process.poll() is not None:
            raise RuntimeError("Android uinput exited before event delivery")
        process.stdin.write(json.dumps(value) + "\n")
        process.stdin.flush()

    def register(ids):
        output = (args.output / f"uinput-{ids[0]}.log").open("w")
        files.append(output)
        process = subprocess.Popen(adb + ["shell", "uinput", "-"], stdin=subprocess.PIPE,
                                   stdout=output, stderr=subprocess.STDOUT, text=True)
        processes.append(process)
        axes = [0, 1, 2, 5, 9, 10, 16, 17]
        for id_ in ids:
            ranges = []
            for axis in axes:
                minimum, maximum, flat = (-32767, 32767, 4096) if axis < 9 else (
                    (0, 255, 0) if axis < 16 else (-1, 1, 0))
                ranges.append({"code": axis, "info": {"value": 0, "minimum": minimum,
                    "maximum": maximum, "fuzz": 0, "flat": flat, "resolution": 0}})
            send(process, {"id": id_, "command": "register", "name": f"Pokopia owned fixture {id_}",
                "vid": 0x1209, "pid": 0x504b, "bus": "usb", "configuration": [
                    {"type": 100, "data": [1, 3]},
                    {"type": 101, "data": [304, 305, 307, 308, 310, 311, 312, 313, 314, 315, 317, 318]},
                    {"type": 103, "data": axes}], "abs_info": ranges})
        return process

    def inject(process, id_, events):
        send(process, {"id": id_, "command": "inject", "events": events + [0, 0, 0]})

    def remove(process):
        process.stdin.close()
        if process.wait(timeout=10):
            raise RuntimeError("Android uinput failed during device removal")

    try:
        if command("shell", "getprop", "ro.kernel.qemu") != "1" or command(
                "shell", "getprop", "ro.product.cpu.abi") != "x86_64":
            raise RuntimeError("refusing non-QEMU/non-x86_64 target")
        command("shell", "test", "-x", "/system/bin/uinput")
        command("install", "-r", str(args.apk.resolve()))
        installed = True
        command("shell", "am", "start", "-W", "-n", ACTIVITY)
        pid = command("shell", "pidof", PACKAGE)
        if not re.fullmatch(r"\d+", pid):
            raise RuntimeError("observer app has no unique process")
        wait("no phantom controller", lambda s: s[0][0] == 0 and s[0][7] == 0)
        pad = register([1])
        wait("framework hot-plug reaches real FullKey memory", lambda s: s[0][0] == 1 and s[0][7] == 1 and s[3] == 1)
        for linux, bit in ((304, 1), (305, 0), (307, 3), (308, 2),
                           (310, 6), (311, 7), (312, 8), (313, 9),
                           (314, 11), (315, 10), (317, 4), (318, 5)):
            before = latest[1]
            inject(pad, 1, [1, linux, 1])
            wait(f"framework key {linux} -> npad bit {bit}", lambda s: s[0][1] == 1 << bit and s[1] > before)
            inject(pad, 1, [1, linux, 0])
            wait("framework key release", lambda s: s[0][1] == 0 and s[1] > before + 1)
        expected = sum(1 << bit for bit in (8, 9, 12, 15, 16, 17, 22, 23))
        inject(pad, 1, [3, 0, -32767, 3, 1, -32767, 3, 2, 32767, 3, 5, 32767,
                        3, 9, 255, 3, 10, 255, 3, 16, -1, 3, 17, 1])
        wait("calibrated sticks, inverted Y, triggers, hat and HID direction bits",
             lambda s: s[0][1:6] == [expected, -32767, 32767, 32767, -32767] and s[2] > 0)
        inject(pad, 1, [part for axis in (0, 1, 2, 5, 9, 10, 16, 17) for part in (3, axis, 0)])
        wait("all axes released", lambda s: s[0][1:6] == [0] * 5)
        inject(pad, 1, [3, 0, 16384])
        wait("nonzero motion before dead-zone transition", lambda s: 0 < s[0][2] < 32767)
        before = latest[2]
        inject(pad, 1, [3, 0, 1024, 3, 1, -1024])
        wait("actual MotionRange dead zone", lambda s: s[0][1:6] == [0] * 5 and s[2] > before)
        inject(pad, 1, [1, 304, 1])
        wait("held button before pause", lambda s: s[0][1] == 2)
        command("shell", "input", "keyevent", "KEYCODE_HOME")
        wait("real Activity pause clears/disconnects HID", lambda s: s[0][0] == 0 and s[0][1] == 0)
        inject(pad, 1, [1, 304, 0, 3, 0, 0, 3, 1, 0])
        command("shell", "am", "start", "-W", "-n", ACTIVITY)
        if command("shell", "pidof", PACKAGE) != pid:
            raise RuntimeError("resume restarted process instead of preserving lifecycle")
        wait("same-process resume stays neutral", lambda s: s[0][0] == 1 and s[0][1:6] == [0] * 5)
        inject(pad, 1, [1, 305, 1])
        wait("held button before unplug", lambda s: s[0][1] == 1)
        remove(pad)
        wait("EOF hot-unplug clears held state", lambda s: s[0][0] == 0 and s[0][1] == 0 and s[3] == 0)
        first = register([1])
        wait("replug has no stale held state", lambda s: s[0][0] == 1 and s[0][1] == 0)
        rest = register(list(range(2, 9)))
        wait("eight framework devices fill eight npads", lambda s: s[3] == 8 and s[0][7] == 255)
        ninth = register([9])
        wait("nine framework devices, eight bounded npads", lambda s: s[3] == 9 and s[0][7] == 255)
        remove(first)
        wait("waiting ninth device fills freed slot", lambda s: s[3] == 8 and s[0][7] == 255)
        inject(ninth, 9, [1, 304, 1])
        wait("promoted controller delivers fresh input", lambda s: s[0][1] == 2 and s[0][7] == 255)
        remove(rest)
        remove(ninth)
        wait("all hot-unplugged npads disconnect", lambda s: s[3] == 0 and s[0][7] == 0)
        command("shell", "input", "keyevent", "KEYCODE_BACK")
        deadline = time.monotonic() + 5
        while "STOP:" not in logs() and time.monotonic() < deadline:
            time.sleep(0.1)
        if "STOP:" not in logs():
            raise RuntimeError("Activity destruction did not finish production teardown")
        print("PASS: real Android InputDevice/KeyEvent/MotionEvent and lifecycle -> production HID; synthetic uinput only")
    finally:
        for process in processes:
            if process.poll() is None:
                process.stdin.close()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.terminate()
                    process.wait(timeout=5)
        if pid:
            (args.output / "framework.log").write_text(logs())
        if installed:
            command("shell", "am", "force-stop", PACKAGE)
            command("uninstall", PACKAGE)
        for output in files:
            output.close()


if __name__ == "__main__":
    main()
