#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise only the asset-free graphics APK on an explicitly selected emulator."""
import argparse
from pathlib import Path
import re
import subprocess
import time
import xml.etree.ElementTree as ET

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--sdk", type=Path, required=True)
parser.add_argument("--serial", required=True)
parser.add_argument("--adb-port", type=int, required=True)
parser.add_argument("--output", type=Path, required=True)
args = parser.parse_args()
if not re.fullmatch(r"emulator-\d+", args.serial) or not 1 <= args.adb_port <= 65535 or args.adb_port == 5037:
    raise SystemExit("explicit emulator and dedicated non-default ADB port required")
adb = [str(args.sdk / "platform-tools/adb"), "-P", str(args.adb_port), "-s", args.serial]
package = "org.pokopia.graphics"
activity = package + "/.MainActivity"
args.output.mkdir(parents=True, exist_ok=True)


def command(*parts):
    return subprocess.check_output(adb + list(parts), text=True, stderr=subprocess.STDOUT, timeout=15).strip()


if command("shell", "getprop", "ro.kernel.qemu") != "1" or command(
        "shell", "getprop", "ro.product.cpu.abi") != "x86_64":
    raise SystemExit("refusing non-emulator/non-x86_64 target")
apk = Path(__file__).resolve().parents[2] / "android/build/graphics-guest-apk-x86_64/pokopia-graphics-guest-x86_64-debug.apk"
command("shell", "am", "force-stop", package)
command("install", "-r", str(apk))
command("shell", "am", "start", "-W", "-n", activity)
pid = command("shell", "pidof", package)
if not re.fullmatch(r"\d+", pid):
    raise RuntimeError("no unique owned graphics process")


def log():
    text = command("logcat", "-d", "-v", "raw", "--pid=" + pid, "-s", "PokopiaGraphics:I")
    (args.output / "lifecycle.log").write_text(text)
    if "FAIL:" in text:
        raise RuntimeError(text)
    return text


def wait_pass(label, previous=(0, 0, 0, 0, 0)):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        reports = re.findall(r"PASS: ANDROID_GUEST_NVN_REPLAY generation=(\d+).*?successful_presents=(\d+)"
                             r".*?Device_creates=(\d+) Renderer_creates=(\d+) Swapchain_creates=(\d+)", log(), re.S)
        if reports:
            current = tuple(map(int, reports[-1]))
            if current[2:4] != (1, 1):
                raise RuntimeError(f"lost retained Device/Renderer: {current}")
            if current[0] > previous[0] and current[1] > previous[1] and current[4] > previous[4]:
                if command("shell", "pidof", package) != pid:
                    raise RuntimeError("graphics process restarted")
                print("PASS:", label, "generation,presents,devices,renderers,swapchains=", current, flush=True)
                return current
        time.sleep(0.2)
    raise RuntimeError("no fresh verified native frame: " + log())


def click(text):
    path = "/data/local/tmp/pokopia-owned-surface.xml"
    command("shell", "uiautomator", "dump", path)
    xml = command("shell", "cat", path)
    command("shell", "rm", "-f", path)
    for node in ET.fromstring(xml).iter("node"):
        if node.attrib.get("text") == text:
            x1, y1, x2, y2 = map(int, re.findall(r"\d+", node.attrib["bounds"]))
            command("shell", "input", "tap", str((x1 + x2) // 2), str((y1 + y2) // 2))
            return
    raise RuntimeError("owned lifecycle button missing: " + xml)


try:
    first = wait_pass("initial real guest clear/present/readback")
    paused_before = log().count("PAUSED: presentation suspended")
    command("shell", "input", "keyevent", "KEYCODE_HOME")
    deadline = time.monotonic() + 10
    while log().count("PAUSED: presentation suspended") <= paused_before and time.monotonic() < deadline:
        time.sleep(0.1)
    if log().count("PAUSED: presentation suspended") <= paused_before:
        raise RuntimeError("renderer was not suspended by real Activity pause")
    command("shell", "am", "start", "-W", "-n", activity)
    restored = wait_pass("same-device/renderer pause and resume", first)
    for iteration in range(19):
        click("Recreate native surface")
        restored = wait_pass(f"retained command-pool reuse surface cycle {iteration + 1}", restored)
    click("Recreate Activity")
    wait_pass("actual Activity destruction/recreation", restored)
    screenshot = subprocess.check_output(adb + ["exec-out", "screencap", "-p"], timeout=15)
    (args.output / "retained-native-surface.png").write_bytes(screenshot)
    print("PASS: real Android lifecycle preserves Device/Renderer and NVN resources; fresh exact pixels after each WSI rebuild", flush=True)
finally:
    (args.output / "app.log").write_text(command("logcat", "-d", "-v", "threadtime", "--pid=" + pid))
    command("shell", "am", "force-stop", package)
