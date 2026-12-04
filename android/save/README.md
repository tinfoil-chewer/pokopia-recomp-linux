# Isolated synthetic save storage proof

This opt-in component exercises production Horizon `IFileSystem`/`IFile`
contracts against a bounded app-private synthetic backing store. It is not
a Nintendo save importer or a game-save compatibility claim.

The explicit test service is **`fs-test`**, never `fsp-srv`. Neither the
normal read-only ROMFS service nor the real application's save bindings are
enabled or replaced. No default save path, PC installation, original account
or existing game save is discovered, read or imported.

## Build

Use the existing SDK/NDK and packaging tools:

```sh
python android/save/build_apk.py \
  --sdk /path/to/Android/Sdk \
  --ndk /path/to/Android/Sdk/ndk/28.1.13356709 \
  --abi x86_64
```

Use `--abi arm64-v8a` for cross-building. The builder produces
`android/build/synthetic-save-<abi>/synthetic-save.apk`, checks its signature
and 16 KiB package alignment, and does not discover or contact devices.
The package is `org.pokopia.saveproof`, min API 29, target API 35,
with no permissions or backup enabled.

The Activity resolves Android's framework-owned files-directory alias before
appending `synthetic-save-proof` (or `synthetic-save-self-test` for the
destructive synthetic self-test), then passes that fixed path to native code on
a background worker. The proof root itself is not canonicalized: a symlink there
still fails native validation. Intents may select a proof stage, not a path or
save source. The root must remain owner-private; existing permissive or
non-synthetic state is an explicit error, not silently repaired or imported.

## Owned-emulator process-restart check

After explicitly starting an owned x86_64 software emulator and dedicated
non-default ADB server:

```sh
python android/save/run_proof.py \
  --sdk /path/to/Android/Sdk --serial emulator-5580 --adb-port 5163 \
  --output android/build/synthetic-save-proof
```

The runner refuses phones/non-x86_64 targets. It installs only this proof APK,
then verifies four fresh process IDs:

1. `self-test`: malformed guest buffers and wire contracts in its separate root.
2. `seed`: write and commit deterministic synthetic data through real IPC.
3. `uncommitted`: reopen the committed data, modify without committing, and
   keep the staged state alive until the runner actually terminates the process.
4. `verify`: reopen in a new process and require the original committed data,
   not the terminated process's staged changes.

It saves per-stage logs and force-stops only `org.pokopia.saveproof` afterward.
Use `--self-test-only` for just the first stage without touching the persistence
fixture. Self-test rejects unowned, inaccessible, decommitted, read-only output
and cross-page buffers through actual IPC. Failed accesses must not resize or
change files, write an accessible prefix, or advance directory cursors;
read-only readable input remains valid.
This tests component persistence and transaction boundaries, not real save
import, actual guest save use, game boot or gameplay.

## Verified scope and limits

The earlier owned API 34 x86_64 emulator run passed the three persistence stages in distinct processes
(`2139`, `2420`, `2701`): committed data survived actual process termination,
and the uncommitted process's changes did not. The checked-buffer follow-up
separately passed the actual Android self-test in PID `2427`, using its new
isolated root. The native host suite separately
passed real SIGKILL/restart, exclusive locking, failed-commit preservation,
wire/open-mode/size/tree cases and unsafe/corrupt-state rejection. Expected
negative cases emit explicit failures rather than success-shaped defaults.

The prototype has a **1 MiB / 128-entry** bound. It supports IFileSystem commands
0–13, IFile 0–4 and IDirectory 0–1; see [STORAGE.md](STORAGE.md) for precise
contracts and backing format. Publication-crash residue fails closed instead
of being repaired automatically. It is not a general game-save implementation.
Both x86_64 and ARM64 APKs cross-link/sign/16 KiB-align; only x86_64 was executed.
