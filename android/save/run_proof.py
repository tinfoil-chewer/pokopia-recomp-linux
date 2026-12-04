#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify synthetic app-private commits across real, owned emulator process restarts."""
import argparse
from pathlib import Path
import re
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--sdk", type=Path, required=True)
parser.add_argument("--serial", required=True)
parser.add_argument("--adb-port", type=int, required=True)
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--self-test-only", action="store_true",
                    help="run only owned-buffer/wire checks in the separate fixed self-test root")
args = parser.parse_args()
if not re.fullmatch(r"emulator-\d+", args.serial) or not 1 <= args.adb_port <= 65535 or args.adb_port == 5037:
    raise SystemExit("explicit emulator and dedicated non-default ADB port required")
adb = [str(args.sdk / "platform-tools/adb"), "-P", str(args.adb_port), "-s", args.serial]
package = "org.pokopia.saveproof"
activity = package + "/.ProbeActivity"
args.output.mkdir(parents=True, exist_ok=True)


def command(*parts):
    return subprocess.check_output(adb + list(parts), text=True, stderr=subprocess.STDOUT, timeout=20).strip()


if command("shell", "getprop", "ro.kernel.qemu") != "1" or command(
        "shell", "getprop", "ro.product.cpu.abi") != "x86_64":
    raise SystemExit("refusing non-emulator/non-x86_64 target")


def pid():
    result = subprocess.run(adb + ["shell", "pidof", package], text=True, capture_output=True, timeout=10)
    if result.returncode == 1 and not result.stdout.strip() and not result.stderr.strip():
        return None
    result.check_returncode()
    value = result.stdout.strip()
    if not re.fullmatch(r"\d+", value):
        raise RuntimeError("no unique owned synthetic save process: " + value)
    return value


def stop():
    command("shell", "am", "force-stop", package)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if pid() is None:
            return
        time.sleep(0.1)
    raise RuntimeError("owned synthetic save process did not stop")


stop()
apk = Path(__file__).resolve().parents[2] / "android/build/synthetic-save-x86_64/synthetic-save.apk"
command("install", "-r", str(apk))
previous = None
try:
    stages = ("self-test",) if args.self_test_only else ("self-test", "seed", "uncommitted", "verify")
    for stage in stages:
        stop()
        command("shell", "am", "start", "-W", "-n", activity, "--es", "stage", stage)
        current = pid()
        if current is None or current == previous:
            raise RuntimeError("stage did not start in a fresh process")
        previous = current
        deadline = time.monotonic() + 30
        text = ""
        while time.monotonic() < deadline:
            text = command("logcat", "-d", "-v", "raw", "--pid=" + current, "-s", "PokopiaSaveProof:I")
            (args.output / f"stage-{stage}.log").write_text(text)
            if "FAIL:" in text:
                raise RuntimeError(text)
            if "PASS: stage=" + stage in text:
                break
            if pid() != current:
                raise RuntimeError("synthetic save process exited before proof completed")
            time.sleep(0.1)
        else:
            raise RuntimeError("no successful synthetic save proof for " + stage + ": " + text)
        print(f"PASS: synthetic {stage} in fresh PID {current}", flush=True)
    if args.self_test_only:
        print("PASS: owned-buffer/wire checks in isolated synthetic self-test root; real saves remain disabled", flush=True)
    else:
        print("PASS: owned-buffer/wire checks; committed synthetic data survives process death and staged changes do not; "
              "real saves remain disabled", flush=True)
finally:
    stop()
