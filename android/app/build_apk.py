#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build an asset-free debug APK with existing SDK/NDK tools; no downloads or device access."""
import argparse
from pathlib import Path
import subprocess
import sys
import zipfile


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--lifter-python", type=Path, default=Path(sys.executable),
                        help="Python environment containing the nxrecomp requirements")
    parser.add_argument("--build-dir", type=Path, default=Path(__file__).resolve().parent.parent / "build" / "apk")
    parser.add_argument("--keystore", type=Path,
                        help="Existing Android debug key to preserve scoped install -r identity")
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    build = args.build_dir.resolve()
    tools = args.sdk.resolve() / "build-tools" / "35.0.1"
    android_jar = args.sdk.resolve() / "platforms" / "android-35" / "android.jar"
    build.mkdir(parents=True, exist_ok=True)
    native = build / "native"
    run("cmake", "-S", source, "-B", native, "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={args.ndk.resolve()}/build/cmake/android.toolchain.cmake",
        "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-26", "-DANDROID_STL=c++_static",
        "-DCMAKE_BUILD_TYPE=Debug", f"-DNX_PYTHON={args.lifter_python.absolute()}")
    run("cmake", "--build", native, "--target", "pokopia_lifted", "-j", "2")
    classes = build / "classes"
    dex = build / "dex"
    classes.mkdir(exist_ok=True)
    dex.mkdir(exist_ok=True)
    run("javac", "--release", "8", "-classpath", android_jar, "-d", classes, source / "MainActivity.java")
    run(tools / "d8", "--min-api", "26", "--lib", android_jar, "--output", dex,
        *sorted(classes.rglob("*.class")))
    unsigned = build / "unsigned.apk"
    run(tools / "aapt2", "link", "-o", unsigned, "--manifest", source / "AndroidManifest.xml",
        "-I", android_jar)
    with zipfile.ZipFile(unsigned, "a") as apk:
        apk.write(dex / "classes.dex", "classes.dex")
        apk.write(native / "libpokopia_lifted.so", "lib/arm64-v8a/libpokopia_lifted.so")
    aligned = build / "aligned.apk"
    run(tools / "zipalign", "-f", "-P", "16", "4", unsigned, aligned)
    keystore = args.keystore.resolve() if args.keystore else build / "debug.keystore"
    if args.keystore and not keystore.is_file():
        parser.error("--keystore must name an existing debug keystore")
    if not keystore.exists():
        run("keytool", "-genkeypair", "-keystore", keystore, "-storepass", "android", "-keypass", "android",
            "-alias", "androiddebugkey", "-dname", "CN=Android Debug", "-keyalg", "RSA", "-keysize", "2048",
            "-validity", "3650")
    output = build / "pokopia-synthetic-arm64-debug.apk"
    run(tools / "apksigner", "sign", "--ks", keystore, "--ks-pass", "pass:android",
        "--key-pass", "pass:android", "--out", output, aligned)
    run(tools / "apksigner", "verify", "--verbose", output)
    run(tools / "zipalign", "-c", "-P", "16", "4", output)
    print(output)


if __name__ == "__main__":
    main()
