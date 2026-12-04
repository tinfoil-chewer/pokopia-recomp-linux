#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Experimental, offline ARM64 APK packaging from explicit user-owned NSOs and embedding."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile

SOURCE = Path(__file__).resolve().parent
ROOT = SOURCE.parent.parent
NAMES = {"main", "sdk", "subsdk0", "rtld"}
ANDROID = "{http://schemas.android.com/apk/res/android}"
GFX_DEPENDENCIES = ("vulkan_headers", "volk", "vma", "zstd", "android_astcenc", "android_bcdec")


def run(*args, **kwargs):
    return subprocess.run([str(arg) for arg in args], check=True, **kwargs)


def integer(value, label):
    if isinstance(value, bool) or not isinstance(value, (str, int)):
        raise ValueError(f"{label} must be an integer or hexadecimal string")
    try:
        return int(value, 0) if isinstance(value, str) else value
    except ValueError as error:
        raise ValueError(f"{label} is not an integer") from error


def local_file(root, value):
    if not isinstance(value, str) or not value:
        raise ValueError("input paths must be explicit nonempty strings")
    path = (root / value).resolve(strict=True)
    if not path.is_file() or any(char in str(path) for char in ';\n\r"\\$'):
        raise ValueError(f"unsupported input file path: {path}")
    return path


def exact_fields(value, required, optional=()):
    if not isinstance(value, dict) or set(value) - set(required) - set(optional) or set(required) - set(value):
        raise ValueError(f"expected fields {sorted(required)}; optional {sorted(optional)}")


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON field: {key}")
        result[key] = value
    return result


def read_manifest(path):
    data = json.loads(path.read_text(), object_pairs_hook=unique_object)
    exact_fields(data, {"version", "modules", "embedding"})
    if type(data["version"]) is not int or data["version"] != 1:
        raise ValueError("unsupported manifest version")
    if not isinstance(data["modules"], list) or len(data["modules"]) != 4:
        raise ValueError("exactly four explicit NSOs are required")
    names, indices = set(), set()
    modules = []
    for record in data["modules"]:
        exact_fields(record, {"name", "index", "base", "entry", "path", "sha256"}, {"sites"})
        name = record["name"]
        if not isinstance(name, str) or name not in NAMES or name in names:
            raise ValueError("modules must name main, sdk, subsdk0 and rtld exactly once")
        index = integer(record["index"], "index")
        base, entry = (integer(record[key], key) for key in ("base", "entry"))
        if not 0 <= index < 4096 or index in indices:
            raise ValueError("module import indices must be unique and fit 12 bits")
        if base <= 0 or base % 16384 or not base <= entry < 1 << 39 or entry % 4:
            raise ValueError("module bases must be 16KiB-aligned; entries must be aligned guest addresses")
        sha = record["sha256"]
        if not isinstance(sha, str) or not re.fullmatch("[0-9a-f]{64}", sha):
            raise ValueError("each NSO requires an explicit lowercase SHA-256")
        module = dict(record, index=index, base=base, entry=entry,
                      path=local_file(path.parent, record["path"]))
        for key in ("sites",):
            if key in record:
                module[key] = local_file(path.parent, record[key])
        modules.append(module)
        names.add(name)
        indices.add(index)
    embedding = data["embedding"]
    exact_fields(embedding, {"cmake", "manifest", "java"})
    if not isinstance(embedding["java"], list) or not embedding["java"]:
        raise ValueError("explicit embedding Java sources are required; there is no default launcher")
    embedding = {
        "cmake": local_file(path.parent, embedding["cmake"]),
        "manifest": local_file(path.parent, embedding["manifest"]),
        "java": [local_file(path.parent, item) for item in embedding["java"]],
    }
    if any(item.suffix != ".java" for item in embedding["java"]):
        raise ValueError("embedding.java must list only individual Java source files")
    if len(set(embedding["java"])) != len(embedding["java"]):
        raise ValueError("duplicate embedding Java input")
    if ROOT / "android/input/GamepadBridge.java" in embedding["java"]:
        raise ValueError("GamepadBridge.java is already supplied by the packager")
    tree = ET.parse(embedding["manifest"]).getroot()
    app, sdk = tree.find("application"), tree.find("uses-sdk")
    if (app is None or sdk is None or sdk.get(ANDROID + "minSdkVersion") != "29"
            or sdk.get(ANDROID + "targetSdkVersion") != "35"
            or app.get(ANDROID + "allowBackup") != "false"
            or app.get(ANDROID + "extractNativeLibs") != "false"):
        raise ValueError("manifest must target API35/min29, disable backup and use unextracted native libraries")
    return modules, embedding


def nso_extent(path, base, entry):
    with path.open("rb") as stream:
        header = stream.read(256)
        size = os.fstat(stream.fileno()).st_size
    if len(header) != 256 or header[:4] != b"NSO0":
        raise ValueError("input is not a complete NSO0")
    flags = struct.unpack_from("<I", header, 12)[0]
    if flags & ~63 or struct.unpack_from("<I", header, 4)[0] != 0:
        raise ValueError("unsupported NSO flags/version")
    segments, files = [], []
    for i in range(3):
        offset, address, length = struct.unpack_from("<III", header, 0x10 + 16 * i)
        stored = struct.unpack_from("<I", header, 0x60 + 4 * i)[0] if flags & (1 << i) else length
        if not length or not stored or offset < 256 or offset + stored > size:
            raise ValueError("NSO segment is absent or outside its file")
        if any(address < end and start < address + length for start, end in segments):
            raise ValueError("overlapping NSO memory segments")
        if any(offset < end and start < offset + stored for start, end in files):
            raise ValueError("overlapping NSO file segments")
        segments.append((address, address + length))
        files.append((offset, offset + stored))
    if segments[0][0] != 0 or not base <= entry < base + segments[0][1]:
        raise ValueError("entry must lie in the NSO's base-zero text segment")
    end = max(end for _, end in segments)
    end = max(end, segments[2][1] + struct.unpack_from("<I", header, 0x3c)[0])
    if end > 0x40000000 or base + end > 1 << 39:
        raise ValueError("NSO exceeds the loader's 1GiB image or supported guest address space")
    return (base, (base + end + 16383) & ~16383)


def snapshot(modules, directory):
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    ranges = []
    result = []
    for module in modules:
        with tempfile.NamedTemporaryFile(dir=directory, delete=False) as output:
            temporary = Path(output.name)
            try:
                digest = hashlib.sha256()
                with module["path"].open("rb") as source:
                    while block := source.read(1024 * 1024):
                        digest.update(block)
                        output.write(block)
                output.flush()
                if digest.hexdigest() != module["sha256"]:
                    raise ValueError(f"{module['name']}: explicit NSO SHA-256 does not match")
                region = nso_extent(temporary, module["base"], module["entry"])
                if any(region[0] < end and start < region[1] for start, end in ranges):
                    raise ValueError("module images overlap after 16KiB rounding")
                target = directory / (module["name"] + ".nso")
                os.replace(temporary, target)
                ranges.append(region)
                result.append(dict(module, path=target))
            finally:
                temporary.unlink(missing_ok=True)
    return result


def cmake_string(value):
    if any(char in str(value) for char in ';\n\r"\\$'):
        raise ValueError("unsupported CMake input/output path")
    return '"' + str(value) + '"'


def prepare_build_directory(build):
    if build.is_relative_to(ROOT):
        run("git", "-C", ROOT, "check-ignore", "-q", "--", build / "private-output")
    build.mkdir(mode=0o700, parents=True, exist_ok=True)
    info = build.stat()
    if info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise ValueError("build directory must be owned by this user with no group/other access; choose a private output root")


def generate(modules, embedding, directory):
    lines, declarations, records = [], [], []
    for module in modules:
        name = module["name"]
        options = " ".join(f"{key.upper()} {cmake_string(module[key])}"
                           for key in ("sites",) if key in module)
        lines += [
            f"nxrecomp_add_module(private_{name} INPUT {cmake_string(module['path'])} "
            f"NAME {name} INDEX {module['index']} BASE {hex(module['base'])} "
            f"KIND nso SHARDS 16 JOBS 1 GUEST_CHECKPOINTS {options})",
            f"set_target_properties(private_{name} PROPERTIES POSITION_INDEPENDENT_CODE ON)",
        ]
        declarations.append(f'extern "C" const NxModule nxmod_{name};\n'
                            f'extern "C" const uint32_t nxmod_{name}_abi, nxmod_{name}_lifecycle;')
        records.append('    {&nxmod_%s, &nxmod_%s_abi, &nxmod_%s_lifecycle, "%s", %d, %s, %s, "nso/%s.nso"},'
                       % (name, name, name, name, module["index"],
                          hex(module["base"]), hex(module["entry"]), name))
    lines.append(f"include({cmake_string(embedding['cmake'])})")
    (directory / "modules.cmake").write_text("\n".join(lines) + "\n")
    (directory / "modules.cpp").write_text(
        '#include "embedding.h"\n' + "\n".join(declarations)
        + "\nnamespace nxrt::external {\nstatic const ModuleSpec table[] = {\n"
        + "\n".join(records) + "\n};\nstd::span<const ModuleSpec> modules() { return table; }\n}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("manifest", "sdk", "ndk", "lifter-python", "gfx-sources"):
        parser.add_argument("--" + flag, type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "android/build/private")
    parser.add_argument("--jobs", type=int, choices=range(1, 5), default=2)
    parser.add_argument("--keystore", type=Path, help="Existing Android debug key (androiddebugkey/android)")
    args = parser.parse_args()
    modules, embedding = read_manifest(args.manifest.resolve(strict=True))
    build = args.build_dir.resolve()
    prepare_build_directory(build)
    deps = args.gfx_sources.resolve(strict=True)
    for dependency in GFX_DEPENDENCIES:
        if not (deps / (dependency + "-src")).is_dir():
            raise ValueError(f"missing explicit offline dependency source: {dependency}")
    modules = snapshot(modules, build / "assets/nso")
    generate(modules, embedding, build)
    native = build / "native"
    run("cmake", "-S", SOURCE, "-B", native, "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={args.ndk.resolve()}/build/cmake/android.toolchain.cmake",
        "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-29", "-DANDROID_STL=c++_static",
        "-DCMAKE_BUILD_TYPE=Release", f"-DNX_PYTHON={args.lifter_python.absolute()}",
        f"-DNXRT_EXTERNAL_CONFIG={build}", "-DNXRT_AUDIO_TESTS=OFF",
        "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
        *(f"-DFETCHCONTENT_SOURCE_DIR_{name.upper()}={deps / (name + '-src')}"
          for name in GFX_DEPENDENCIES))
    run("cmake", "--build", native, "--target", "pokopia_external", "-j", args.jobs)
    nm = args.ndk.resolve() / "toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm"
    symbols = run(nm, "-D", "--defined-only", native / "libpokopia_external.so",
                  capture_output=True, text=True).stdout
    exported = {line.split()[-1] for line in symbols.splitlines() if line.split()}
    required = {"JNI_OnLoad", "nxrt_external_jni_on_load"}
    required.update(f"nxmod_{name}{suffix}" for name in NAMES for suffix in ("", "_abi", "_lifecycle"))
    if required - exported:
        raise ValueError(f"final library is missing required exports: {sorted(required - exported)}")
    tools = args.sdk.resolve() / "build-tools/35.0.1"
    android_jar = args.sdk.resolve() / "platforms/android-35/android.jar"
    keystore = args.keystore.resolve(strict=True) if args.keystore else build / "debug.keystore"
    if not keystore.exists():
        run("keytool", "-genkeypair", "-keystore", keystore, "-storepass", "android", "-keypass", "android",
            "-alias", "androiddebugkey", "-dname", "CN=Experimental Private Debug",
            "-keyalg", "RSA", "-keysize", "2048", "-validity", "3650")
    with tempfile.TemporaryDirectory(prefix="package-", dir=build) as temporary:
        temporary = Path(temporary)
        classes, dex = temporary / "classes", temporary / "dex"
        classes.mkdir()
        dex.mkdir()
        run("javac", "--release", "8", "-classpath", android_jar, "-d", classes,
            *embedding["java"], ROOT / "android/input/GamepadBridge.java")
        run(tools / "d8", "--min-api", "29", "--lib", android_jar, "--output", dex,
            *sorted(classes.rglob("*.class")))
        unsigned, aligned = temporary / "unsigned.apk", temporary / "aligned.apk"
        run(tools / "aapt2", "link", "-o", unsigned, "--manifest", embedding["manifest"], "-I", android_jar)
        with zipfile.ZipFile(unsigned, "a", allowZip64=False) as apk:
            apk.write(dex / "classes.dex", "classes.dex")
            apk.write(native / "libpokopia_external.so", "lib/arm64-v8a/libpokopia_external.so")
            for module in modules:
                apk.write(module["path"], "assets/nso/" + module["name"] + ".nso")
        run(tools / "zipalign", "-f", "-P", "16", "4", unsigned, aligned)
        output = temporary / "signed.apk"
        run(tools / "apksigner", "sign", "--ks", keystore, "--ks-pass", "pass:android",
            "--key-pass", "pass:android", "--out", output, aligned)
        run(tools / "apksigner", "verify", "--verbose", output)
        run(tools / "zipalign", "-c", "-P", "16", "4", output)
        destination = build / "experimental-private-arm64-debug.apk"
        shutil.copyfile(output, destination)
    print(f"PACKAGED ONLY; game startup is not established: {destination}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, ET.ParseError, subprocess.CalledProcessError) as error:
        sys.exit(f"external APK build failed: {error}")
