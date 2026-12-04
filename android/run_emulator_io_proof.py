#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run asset-free production HID and AAudio probes on an explicitly owned emulator."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True, help="Explicit emulator serial; physical devices are refused")
    parser.add_argument("--adb-port", type=int, required=True, help="Dedicated ADB server port, not shared 5037")
    parser.add_argument("--sdk", type=Path, default=Path(os.environ.get(
        "ANDROID_SDK_ROOT", os.environ.get("ANDROID_HOME", str(Path.home() / "Android/Sdk")))))
    parser.add_argument("--input-probe", type=Path, default=ROOT / "android/build/input-x86_64/pokopia_input_probe")
    parser.add_argument("--audio-probe", type=Path, default=ROOT / "android/build/audio-probe-x86_64/nxrt_aaudio_probe")
    parser.add_argument("--output", type=Path, default=ROOT / "android/build/platform-io-proof")
    args = parser.parse_args()
    if not re.fullmatch(r"(?:emulator-[0-9]+|127\.0\.0\.1:[0-9]+)", args.serial):
        parser.error("only an explicitly addressed local emulator is permitted")
    if not 1024 <= args.adb_port <= 65535 or args.adb_port == 5037:
        parser.error("a dedicated, non-default ADB port is required")
    for binary in (args.input_probe, args.audio_probe):
        if not binary.is_file():
            parser.error(f"build the native probe first: {binary}")

    adb = [str(args.sdk / "platform-tools/adb"), "-P", str(args.adb_port), "-s", args.serial]
    remote = None
    status = 0

    def command(*parts, timeout=15):
        result = subprocess.run(adb + list(parts), capture_output=True, text=True, timeout=timeout)
        if result.returncode:
            raise RuntimeError(f"ADB command failed ({result.returncode}): {result.stdout}{result.stderr}")
        return result.stdout

    try:
        if command("shell", "getprop", "ro.kernel.qemu").strip() != "1":
            raise RuntimeError("target does not identify itself as an Android emulator")
        if command("shell", "getprop", "ro.product.cpu.abi").strip() != "x86_64":
            raise RuntimeError("this runner requires native x86_64 probes, not an ARM translation bridge")
        candidate = command("shell", "mktemp", "-d", "/data/local/tmp/pokopia-io-XXXXXX").strip()
        if not re.fullmatch(r"/data/local/tmp/pokopia-io-[A-Za-z0-9]+", candidate):
            raise RuntimeError("emulator returned an unexpected temporary-directory path")
        remote = candidate
        args.output.mkdir(parents=True, exist_ok=True)
        for binary, name in ((args.input_probe, "hid"), (args.audio_probe, "aaudio")):
            target = f"{remote}/{name}"
            command("push", str(binary.resolve()), target)
            command("shell", "chmod", "700", target)
            result = subprocess.run(
                adb + ["shell", f"cd {remote} && /system/bin/timeout 10 ./{name}"],
                capture_output=True, text=True, timeout=15)
            output = result.stdout + result.stderr
            (args.output / f"{name}.log").write_text(output)
            print(output, end="")
            if result.returncode:
                raise RuntimeError(f"{name} probe failed ({result.returncode}); stopped without running further probes")
        print("PASS: native Bionic HID IPC/shared memory and muted real AAudio lifecycle; no physical input or audible-output claim")
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        status = 1
    finally:
        if remote:
            try:
                command("shell", "rm", "-f", f"{remote}/hid", f"{remote}/aaudio",
                        f"{remote}/nxrt.log", f"{remote}/nxrt.log.prev", timeout=5)
                command("shell", "rmdir", remote, timeout=5)
            except (OSError, RuntimeError, subprocess.SubprocessError) as error:
                print(f"FAIL: emulator probe cleanup: {error}", file=sys.stderr)
                status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
