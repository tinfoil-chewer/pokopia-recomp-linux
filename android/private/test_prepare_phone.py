# SPDX-License-Identifier: GPL-3.0-or-later
import unittest
from prepare_phone import manifest_policy, native_library_policy

BADGING = """package: name='org.pokopia.fixture'
minSdkVersion:'29'
targetSdkVersion:'35'
application-debuggable
launchable-activity: name='org.pokopia.fixture.MainActivity'
native-code: 'arm64-v8a'
"""
TREE = """A: android:allowBackup(0x01010280)=false
A: android:extractNativeLibs(0x010104ea)=false
"""


class PhonePolicy(unittest.TestCase):
    def test_native_library_is_an_exact_explicit_single_abi_allowlist(self):
        native_library_policy(["classes.dex", "lib/arm64-v8a/libowned.so"], "libowned.so")
        for names, library in (
            (["lib/arm64-v8a/libowned.so"], "../libowned.so"),
            (["lib/arm64-v8a/libowned.so"], "libother.so"),
            (["lib/x86_64/libowned.so"], "libowned.so"),
            (["lib/arm64-v8a/libowned.so", "lib/arm64-v8a/libother.so"], "libowned.so"),
        ):
            with self.subTest(names=names, library=library), self.assertRaises(ValueError):
                native_library_policy(names, library)

    def test_explicit_debug_policy(self):
        self.assertEqual(manifest_policy(BADGING, TREE)["min_sdk"], 29)

    def test_unsafe_or_ambiguous_policy_is_refused(self):
        for badging, tree in (
            (BADGING.replace("'arm64-v8a'", "'arm64-v8a' 'x86_64'"), TREE),
            (BADGING.replace("minSdkVersion:'29'", "minSdkVersion:'28'"), TREE),
            (BADGING.replace("targetSdkVersion:'35'", "targetSdkVersion:'34'"), TREE),
            (BADGING.replace("application-debuggable\n", ""), TREE),
            (BADGING + "launchable-activity: name='other.Activity'\n", TREE),
            (BADGING, TREE.replace("allowBackup(0x01010280)=false", "allowBackup(0x01010280)=true")),
            (BADGING, TREE.replace("extractNativeLibs(0x010104ea)=false", "")),
            (BADGING, TREE + " E: uses-permission (line=2)\n"),
            (BADGING, TREE + " E: uses-permission-sdk-23 (line=2)\n"),
        ):
            with self.subTest(badging=badging, tree=tree), self.assertRaises(ValueError):
                manifest_policy(badging, tree)


if __name__ == "__main__":
    unittest.main()
