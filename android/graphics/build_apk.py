#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Package only the asset-free production-renderer proof, using existing SDK/NDK tools."""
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
    parser.add_argument("--abi", choices=("arm64-v8a", "x86_64"), default="arm64-v8a")
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--guest-nvn", action="store_true", help="Exercise actual production NVN entrypoints and replay")
    parser.add_argument("--jobs", type=int, choices=range(1, 5), default=2)
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    variant = "graphics-guest" if args.guest_nvn else "graphics"
    build = (args.build_dir or source.parent / "build" / f"{variant}-apk-{args.abi}").resolve()
    tools = args.sdk.resolve() / "build-tools" / "35.0.1"
    android_jar = args.sdk.resolve() / "platforms" / "android-35" / "android.jar"
    build.mkdir(parents=True, exist_ok=True)
    native = build / "native"
    run("cmake", "-S", source, "-B", native, "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={args.ndk.resolve()}/build/cmake/android.toolchain.cmake",
        f"-DANDROID_ABI={args.abi}", "-DANDROID_PLATFORM=android-26",
        "-DANDROID_STL=c++_static", "-DCMAKE_BUILD_TYPE=Release",
        f"-DNXRT_ANDROID_GUEST_PROBE={'ON' if args.guest_nvn else 'OFF'}")
    run("cmake", "--build", native, "--target", "pokopia_graphics", "-j", args.jobs)
    classes, dex = build / "classes", build / "dex"
    classes.mkdir(exist_ok=True)
    dex.mkdir(exist_ok=True)
    run("javac", "--release", "8", "-classpath", android_jar, "-d", classes, source / "MainActivity.java")
    run(tools / "d8", "--min-api", "26", "--lib", android_jar, "--output", dex,
        *sorted(classes.rglob("*.class")))
    unsigned = build / "unsigned.apk"
    run(tools / "aapt2", "link", "-o", unsigned, "--manifest", source / "AndroidManifest.xml", "-I", android_jar)
    with zipfile.ZipFile(unsigned, "a") as apk:
        apk.write(dex / "classes.dex", "classes.dex")
        apk.write(native / "libpokopia_graphics.so", f"lib/{args.abi}/libpokopia_graphics.so")
    aligned = build / "aligned.apk"
    run(tools / "zipalign", "-f", "-P", "16", "4", unsigned, aligned)
    key = build / "debug.keystore"
    if not key.exists():
        run("keytool", "-genkeypair", "-keystore", key, "-storepass", "android", "-keypass", "android",
            "-alias", "androiddebugkey", "-dname", "CN=Android Debug", "-keyalg", "RSA", "-keysize", "2048",
            "-validity", "3650")
    output = build / f"pokopia-{variant}-{args.abi}-debug.apk"
    run(tools / "apksigner", "sign", "--ks", key, "--ks-pass", "pass:android",
        "--key-pass", "pass:android", "--out", output, aligned)
    run(tools / "apksigner", "verify", "--verbose", output)
    run(tools / "zipalign", "-c", "-P", "16", "4", output)
    print(output)


if __name__ == "__main__":
    main()
