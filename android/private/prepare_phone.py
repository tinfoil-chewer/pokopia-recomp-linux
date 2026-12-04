#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare an explicit private APK handoff offline. Never discover, contact or install on a device."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import zipfile


def manifest_policy(badging, tree):
    def field(pattern, name):
        values = re.findall(pattern, badging, re.MULTILINE)
        if len(values) != 1:
            raise ValueError(f"APK requires one explicit {name}")
        return values[0]

    package = field(r"^package: name='([A-Za-z0-9_.]+)'", "package")
    activity = field(r"^launchable-activity: name='([A-Za-z0-9_.$]+)'", "launcher")
    minimum = int(field(r"^(?:minSdkVersion|sdkVersion):'(\d+)'$", "minimum SDK"))
    target = int(field(r"^targetSdkVersion:'(\d+)'$", "target SDK"))
    if not 29 <= minimum <= 35 or target != 35:
        raise ValueError("APK must use minimum API29..35 and target API35")
    if field(r"^native-code: (.+)$", "native ABI") != "'arm64-v8a'":
        raise ValueError("APK must contain only arm64-v8a native code")
    if "application-debuggable" not in badging.splitlines():
        raise ValueError("private proof requires a debuggable APK for explicitly authorized diagnostics")
    for attribute in ("allowBackup", "extractNativeLibs"):
        values = re.findall(rf"android:{attribute}\(0x[0-9a-fA-F]+\)=(\S+)", tree)
        if values != ["false"]:
            raise ValueError(f"APK must explicitly set {attribute}=false")
    if re.search(r"^\s*E: uses-permission\b", tree, re.MULTILINE):
        raise ValueError("first-frame proof must not request manifest permissions")
    return {"package": package, "activity": activity, "min_sdk": minimum, "target_sdk": target,
            "abi": "arm64-v8a"}


def private_file(path, data):
    with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())


def native_library_policy(names, library):
    if not re.fullmatch(r"lib[A-Za-z0-9_]+\.so", library):
        raise ValueError("native library must be one explicit libNAME.so basename")
    native = [name for name in names if name.startswith("lib/") and not name.endswith("/")]
    if native != [f"lib/arm64-v8a/{library}"]:
        raise ValueError("APK must contain exactly the explicitly selected ARM64 runtime library")


def prepare(apk, sdk, output, native_library="libpokopia_external.so"):
    output = output.parent.resolve(strict=True) / output.name
    repository = Path(__file__).resolve().parents[2]
    if output.is_relative_to(repository):
        ignored = subprocess.run(["git", "-C", str(repository), "check-ignore", "-q", "--",
                                  str(output / "private-output")], check=False)
        if ignored.returncode == 1:
            raise ValueError("in-repository phone handoffs must be ignored")
        ignored.check_returncode()
    output.mkdir(mode=0o700)  # A fresh explicit leaf only; never overwrite another handoff.
    target = output / "test.apk"
    digest = hashlib.sha256()
    with os.fdopen(os.open(apk, os.O_RDONLY | os.O_NOFOLLOW), "rb") as source:
        before = os.fstat(source.fileno())
        if not stat.S_ISREG(before.st_mode) or before.st_uid != os.getuid() or before.st_nlink != 1:
            raise ValueError("explicit APK must be an owned, single-link regular file")
        if not 0 < before.st_size <= 8 * 1024**3:
            raise ValueError("APK size must be within the bounded 8GiB preparation limit")
        with os.fdopen(os.open(target, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as copy:
            remaining = before.st_size
            while remaining:
                block = source.read(min(1024 * 1024, remaining))
                if not block:
                    raise ValueError("APK changed/truncated during snapshot")
                digest.update(block)
                copy.write(block)
                remaining -= len(block)
            copy.flush()
            os.fsync(copy.fileno())
        after = os.fstat(source.fileno())
        if (before.st_size, before.st_mtime_ns, before.st_ctime_ns) != (
                after.st_size, after.st_mtime_ns, after.st_ctime_ns):
            raise ValueError("APK changed during snapshot")
    with zipfile.ZipFile(target) as archive:
        names = archive.namelist()
        if len(names) > 256 or len(names) != len(set(names)):
            raise ValueError("APK has excessive or duplicate entries")
        if any(name.startswith("/") or ".." in name.split("/") for name in names):
            raise ValueError("APK contains an unsafe entry path")
        native_library_policy(names, native_library)
    tools = sdk / "build-tools/35.0.1"

    def tool(name, *arguments):
        return subprocess.check_output([str(tools / name), *map(str, arguments)],
                                       text=True, stderr=subprocess.PIPE, timeout=120)

    certificate = tool("apksigner", "verify", "--print-certs", target)
    certificates = re.findall(r"^Signer #\d+ certificate SHA-256 digest: ([0-9a-f]{64})$",
                              certificate, re.MULTILINE)
    if len(certificates) != 1:
        raise ValueError("APK requires one verified signing certificate")
    tool("zipalign", "-c", "-P", "16", "4", target)
    policy = manifest_policy(tool("aapt2", "dump", "badging", target),
                             tool("aapt2", "dump", "xmltree", "--file", "AndroidManifest.xml", target))
    metadata = dict(policy, version=1, apk="test.apk", native_library=native_library, apk_bytes=before.st_size,
                    apk_sha256=digest.hexdigest(), certificate_sha256=certificates[0],
                    execution_allowed=False, phone_contacted=False,
                    phone_install_authorized=False, phone_game_data_authorized=False,
                    isolated_save_copy_authorized=False, real_save_support_enabled=False,
                    game_frame_verified=False)
    private_file(output / "PHONE_TEST.md", Path(__file__).with_name("PHONE_TEST.md").read_bytes())
    private_file(output / "preparation.json", (json.dumps(metadata, indent=2) + "\n").encode())
    return metadata


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--native-library", default="libpokopia_external.so",
                        help="explicit expected ARM64 libNAME.so basename; no discovery or ABI relaxation")
    parser.add_argument("--output", type=Path, required=True,
                        help="absent private directory whose parent already exists")
    args = parser.parse_args()
    try:
        metadata = prepare(args.apk.absolute(), args.sdk.resolve(strict=True), args.output.absolute(),
                           args.native_library)
    except (OSError, ValueError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        raise SystemExit(f"Phone preparation failed; no execution permitted: {error}") from error
    print(f"PREPARED ONLY: {metadata['apk_sha256']}; no phone contacted or authorized")


if __name__ == "__main__":
    main()
