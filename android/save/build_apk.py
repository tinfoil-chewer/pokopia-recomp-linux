#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Package only the isolated synthetic save proof; never deploy or discover devices."""
import argparse
from pathlib import Path
import subprocess
import zipfile


def run(*arguments):
    subprocess.run([str(value) for value in arguments], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--abi", choices=("x86_64", "arm64-v8a"), default="x86_64")
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    build = source.parent / "build" / f"synthetic-save-{args.abi}"
    build.mkdir(parents=True, exist_ok=True)
    native, classes, dex = (build / name for name in ("native", "classes", "dex"))
    tools = args.sdk.resolve() / "build-tools/35.0.1"
    jar = args.sdk.resolve() / "platforms/android-35/android.jar"
    run("cmake", "-S", source, "-B", native, "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={args.ndk.resolve()}/build/cmake/android.toolchain.cmake",
        f"-DANDROID_ABI={args.abi}", "-DANDROID_PLATFORM=android-29", "-DANDROID_STL=c++_static",
        "-DCMAKE_BUILD_TYPE=Release")
    run("cmake", "--build", native, "--target", "pokopia_synthetic_save", "-j2")
    classes.mkdir(exist_ok=True)
    dex.mkdir(exist_ok=True)
    run("javac", "--release", "8", "-Xlint:all,-options", "-Werror", "-cp", jar, "-d", classes,
        source / "ProbeActivity.java")
    run(tools / "d8", "--min-api", "29", "--lib", jar, "--output", dex, *sorted(classes.rglob("*.class")))
    unsigned = build / "unsigned.apk"
    run(tools / "aapt2", "link", "-o", unsigned, "--manifest", source / "AndroidManifest.xml", "-I", jar)
    with zipfile.ZipFile(unsigned, "a") as apk:
        apk.write(dex / "classes.dex", "classes.dex")
        apk.write(native / "libpokopia_synthetic_save.so", f"lib/{args.abi}/libpokopia_synthetic_save.so")
    aligned, key = build / "aligned.apk", build / "debug.keystore"
    run(tools / "zipalign", "-f", "-P", "16", "4", unsigned, aligned)
    if not key.exists():
        run("keytool", "-genkeypair", "-keystore", key, "-storepass", "android", "-keypass", "android",
            "-alias", "androiddebugkey", "-dname", "CN=Owned Synthetic Save Proof", "-keyalg", "RSA",
            "-keysize", "2048", "-validity", "3650")
    output = build / "synthetic-save.apk"
    run(tools / "apksigner", "sign", "--ks", key, "--ks-pass", "pass:android",
        "--key-pass", "pass:android", "--out", output, aligned)
    run(tools / "apksigner", "verify", "--verbose", output)
    run(tools / "zipalign", "-c", "-P", "16", "4", output)
    print(output)


if __name__ == "__main__":
    main()
