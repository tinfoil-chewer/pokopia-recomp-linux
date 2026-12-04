# SPDX-License-Identifier: GPL-3.0-or-later
import copy
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

import build_apk


class ExternalInputs(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        image = bytearray(256 + 48)
        image[:4] = b"NSO0"
        for i in range(3):
            struct.pack_into("<III", image, 0x10 + i * 16, 256 + i * 16, i * 0x10000, 16)
        (self.root / "owned.nso").write_bytes(image)
        (self.root / "embed.cmake").write_text("# explicit test input\n")
        (self.root / "Main.java").write_text("class Main {}\n")
        (self.root / "AndroidManifest.xml").write_text(
            '<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="test.owned">'
            '<uses-sdk android:minSdkVersion="29" android:targetSdkVersion="35"/>'
            '<application android:allowBackup="false" android:extractNativeLibs="false"/></manifest>')
        self.data = {
            "version": 1,
            "modules": [
                {"name": name, "index": i, "base": hex(0x7100000000 + i * 0x10000000),
                 "entry": hex(0x7100000000 + i * 0x10000000), "path": "owned.nso",
                 "sha256": hashlib.sha256(image).hexdigest()}
                for i, name in enumerate(("rtld", "main", "subsdk0", "sdk"))
            ],
            "embedding": {"cmake": "embed.cmake", "manifest": "AndroidManifest.xml", "java": ["Main.java"]},
        }

    def read(self, data=None):
        path = self.root / "inputs.json"
        path.write_text(json.dumps(self.data if data is None else data))
        return build_apk.read_manifest(path)

    def test_explicit_snapshots_and_generation(self):
        modules, embedding = self.read()
        output = self.root / "build"
        output.mkdir()
        snapshots = build_apk.snapshot(modules, output / "nso")
        build_apk.generate(snapshots, embedding, output)
        self.assertEqual(len(snapshots), 4)
        self.assertEqual(snapshots[0]["path"].stat().st_mode & 0o777, 0o600)
        (self.root / "owned.nso").write_bytes(b"changed input")
        self.assertEqual(snapshots[0]["path"].read_bytes()[:4], b"NSO0")
        self.assertEqual((output / "modules.cmake").read_text().count("GUEST_CHECKPOINTS"), 4)
        self.assertIn("nxmod_rtld_lifecycle", (output / "modules.cpp").read_text())

    def test_missing_duplicate_and_ambiguous_modules_rejected(self):
        variants = []
        missing = copy.deepcopy(self.data)
        missing["modules"].pop()
        variants.append(missing)
        for key in ("name", "index", "base"):
            duplicate = copy.deepcopy(self.data)
            duplicate["modules"][1][key] = duplicate["modules"][0][key]
            variants.append(duplicate)
        overlap = copy.deepcopy(self.data)
        overlap["modules"][1]["base"] = overlap["modules"][1]["entry"] = hex(0x7100004000)
        variants.append(overlap)
        unknown = copy.deepcopy(self.data)
        unknown["modules"][0]["romfs"] = "not-allowed"
        variants.append(unknown)
        for data in variants:
            with self.subTest(data=data), self.assertRaises(ValueError):
                modules, _ = self.read(data)
                build_apk.snapshot(modules, self.root / "rejected")

    def test_mismatch_and_changed_source_never_become_packaged_assets(self):
        modules, _ = self.read()
        (self.root / "owned.nso").write_bytes(b"not the approved bytes")
        destination = self.root / "rejected"
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            build_apk.snapshot(modules, destination)
        self.assertEqual(list(destination.iterdir()), [])

    def test_invalid_nso_ranges_and_entry_rejected(self):
        for kind in ("truncated", "outside", "overlap", "entry"):
            with self.subTest(kind=kind):
                image = bytearray((self.root / "owned.nso").read_bytes())
                entry = 0x7100000000
                if kind == "truncated":
                    image = image[:128]
                elif kind == "outside":
                    struct.pack_into("<I", image, 0x10, len(image) + 1)
                elif kind == "overlap":
                    struct.pack_into("<I", image, 0x24, 0)
                else:
                    entry += 64
                path = self.root / "bad.nso"
                path.write_bytes(image)
                with self.assertRaises(ValueError):
                    build_apk.nso_extent(path, 0x7100000000, entry)

    def test_embedding_is_required_and_no_directory_scan(self):
        data = copy.deepcopy(self.data)
        data["embedding"]["java"] = ["."]
        with self.assertRaises(ValueError):
            self.read(data)
        data["embedding"]["java"] = []
        with self.assertRaises(ValueError):
            self.read(data)

    def test_duplicate_json_and_cmake_metacharacters_fail_explicitly(self):
        path = self.root / "ambiguous.json"
        path.write_text('{"version":1,"version":2}')
        with self.assertRaisesRegex(ValueError, "duplicate JSON"):
            build_apk.read_manifest(path)
        with self.assertRaisesRegex(ValueError, "CMake"):
            build_apk.cmake_string('/tmp/ambiguous;path')

    def test_existing_shared_output_is_refused_without_changing_permissions(self):
        private = self.root / "private-output"
        build_apk.prepare_build_directory(private)
        self.assertEqual(private.stat().st_mode & 0o777, 0o700)
        shared = self.root / "shared-output"
        shared.mkdir()
        shared.chmod(0o755)
        with self.assertRaisesRegex(ValueError, "no group/other access"):
            build_apk.prepare_build_directory(shared)
        self.assertEqual(shared.stat().st_mode & 0o777, 0o755)
        self.assertEqual(list(shared.iterdir()), [])

    def test_portable_codec_sources_are_required_and_forwarded_offline(self):
        self.read()
        deps = self.root / "sources"
        deps.mkdir()
        for name in ("vulkan_headers", "volk", "vma", "zstd"):
            (deps / (name + "-src")).mkdir()
        output = self.root / "output"
        arguments = [
            "build_apk.py", "--manifest", str(self.root / "inputs.json"),
            "--sdk", str(self.root / "sdk"), "--ndk", str(self.root / "ndk"),
            "--lifter-python", str(self.root / "python"),
            "--gfx-sources", str(deps), "--build-dir", str(output),
        ]
        with mock.patch("sys.argv", arguments), mock.patch.object(
                build_apk, "run", side_effect=RuntimeError("configure captured")) as configure:
            for name in ("android_astcenc", "android_bcdec"):
                with self.subTest(missing=name), self.assertRaisesRegex(ValueError, name):
                    build_apk.main()
                configure.assert_not_called()
                self.assertFalse((output / "assets").exists())
                (deps / (name + "-src")).mkdir()
            with self.assertRaisesRegex(RuntimeError, "configure captured"):
                build_apk.main()
        configure.assert_called_once()
        command = configure.call_args.args
        self.assertIn("-DFETCHCONTENT_FULLY_DISCONNECTED=ON", command)
        for name in ("android_astcenc", "android_bcdec"):
            self.assertIn(f"-DFETCHCONTENT_SOURCE_DIR_{name.upper()}={deps / (name + '-src')}", command)


if __name__ == "__main__":
    unittest.main()
