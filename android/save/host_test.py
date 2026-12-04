#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Owned synthetic host process/rejection proof. No Android/device interaction."""
import argparse
import os
from pathlib import Path
import resource
import selectors
import signal
import subprocess


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    args = parser.parse_args()
    probe, root = args.probe.resolve(strict=True), args.root.absolute()
    root.mkdir(mode=0o700)  # Refuse reuse, including unrelated existing content.

    def command(directory, stage):
        return [str(probe), "--root", str(directory), "--stage", stage]

    def run(directory, stage, ok=True, preexec_fn=None, contains=None):
        result = subprocess.run(command(directory, stage), capture_output=True,
                                text=True, timeout=30, preexec_fn=preexec_fn)
        output = result.stdout + result.stderr
        assert (result.returncode == 0) == ok, output
        assert ("PASS" if ok else "FAIL") in output, output
        if contains:
            assert contains in output, output
        print(output.strip())

    state = root / "restart"
    run(state, "seed")
    before = (state / "synthetic-v1.bundle").read_bytes()
    process = subprocess.Popen(command(state, "uncommitted") + ["--hold"],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        with selectors.DefaultSelector() as selector:
            selector.register(process.stdout, selectors.EVENT_READ)
            assert selector.select(30), "uncommitted child did not become ready"
        line = process.stdout.readline()
        assert "PASS" in line, line + process.stderr.read() if process.poll() is not None else line
        print(line.strip())
        run(state, "verify", False, contains="exclusive process lock")
        process.kill()
        process.wait(timeout=10)
        assert process.returncode == -signal.SIGKILL
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=10)
        process.stdout.close()
        process.stderr.close()
    assert (state / "synthetic-v1.bundle").read_bytes() == before
    run(state, "verify")
    run(root / "core", "self-test")

    def no_file_writes():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))

    failed = root / "failed-commit"
    run(failed, "seed", False, preexec_fn=no_file_writes, contains="command 10")
    assert not (failed / "synthetic-v1.bundle").exists()
    assert not (failed / "synthetic-v1.pending").exists()
    run(failed, "seed")
    run(failed, "verify")
    committed = (failed / "synthetic-v1.bundle").read_bytes()
    run(failed, "self-test", False, preexec_fn=no_file_writes, contains="command 10")
    assert (failed / "synthetic-v1.bundle").read_bytes() == committed
    run(failed, "verify")

    permissive = root / "permissive"
    permissive.mkdir(mode=0o755)
    permissive.chmod(0o755)
    run(permissive, "seed", False, contains="root is no longer private")
    assert permissive.stat().st_mode & 0o777 == 0o755
    unknown = root / "unknown"
    unknown.mkdir(mode=0o700)
    (unknown / "unrelated").write_bytes(b"synthetic test sentinel")
    run(unknown, "seed", False, contains="unknown, unsafe")
    symlink = root / "symlink"
    symlink.symlink_to(state, target_is_directory=True)
    run(symlink, "verify", False, contains="without symlinks (errno=")
    unsafe = root / "unsafe-file"
    unsafe.mkdir(mode=0o700)
    (unsafe / "synthetic-v1.bundle").symlink_to(state / "synthetic-v1.bundle")
    run(unsafe, "verify", False, contains="unknown, unsafe")
    (state / "synthetic-v1.bundle").chmod(0o644)
    run(state, "verify", False, contains="unknown, unsafe")
    (state / "synthetic-v1.bundle").chmod(0o600)
    nonsynthetic = bytearray(before)
    nonsynthetic[0] = 0
    (state / "synthetic-v1.bundle").write_bytes(nonsynthetic)
    run(state, "verify", False, contains="not a synthetic v1 bundle")
    corrupt = bytearray(before)
    corrupt[-1] ^= 0x80
    (state / "synthetic-v1.bundle").write_bytes(corrupt)
    run(state, "verify", False, contains="checksum mismatch")
    (state / "synthetic-v1.bundle").write_bytes(before)
    (state / "synthetic-v1.pending").write_bytes(b"unfinished synthetic publication")
    (state / "synthetic-v1.pending").chmod(0o600)
    run(state, "verify", False, contains="unfinished state")
    print("PASS host synthetic save: real SIGKILL/restart, exclusive lock, core wire cases, "
          "failed write publication, private roots/files, symlinks, unknown content, corruption")


if __name__ == "__main__":
    main()
