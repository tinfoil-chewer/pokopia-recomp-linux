# Experimental external-input APK packager

This is **build machinery, not a working game launcher**. It accepts exactly four
explicit user-owned NSOs (`main`, `sdk`, `subsdk0`, `rtld`) and an explicitly
supplied Android embedding. There is no discovery, extraction, download, firmware,
key acquisition, default fake SDK adapter, APK installation or device access.
The [synthetic component APK](../app/README.md) remains separate and unchanged.

Do not publish the resulting APK, generated code, input manifest, symbols, logs
or debug key: they can contain proprietary code/data. Put private inputs outside
git; output defaults to ignored `android/build/private`, mode700. An in-repository
output path must be ignored. NSO snapshots are hash-checked through open source
descriptors and written mode600; the original inputs are never modified.
An existing build root must be owned by the current user and deny group/other
access. A shared/wider-permission directory is rejected before copying inputs;
the packager never silently changes permissions on an existing directory.

## Explicit inputs

Supply a version1 JSON document with only `version`, `modules`, `embedding`:

```json
{
  "version": 1,
  "modules": [
    {"name":"rtld","index":0,"base":"0x7100000000","entry":"0x7100000000","path":"/private/rtld.nso","sha256":"REPLACE_WITH_EXACT_LOWERCASE_SHA256"},
    {"name":"main","index":1,"base":"0x7200000000","entry":"0x7200000000","path":"/private/main.nso","sha256":"REPLACE_WITH_EXACT_LOWERCASE_SHA256"},
    {"name":"subsdk0","index":2,"base":"0x7300000000","entry":"0x7300000000","path":"/private/subsdk0.nso","sha256":"REPLACE_WITH_EXACT_LOWERCASE_SHA256"},
    {"name":"sdk","index":3,"base":"0x7400000000","entry":"0x7400000000","path":"/private/sdk.nso","sha256":"REPLACE_WITH_EXACT_LOWERCASE_SHA256"}
  ],
  "embedding": {
    "cmake":"/private/embedding.cmake",
    "manifest":"/private/AndroidManifest.xml",
    "java":["/private/MainActivity.java"]
  }
}
```

These are illustrative addresses/indices, **not an established game layout**.
Use the actual module arrangement and entry addresses from your own analysis.
Paths are relative to the JSON document or absolute; no recursive asset search
is performed. Indices must be unique12-bit values, bases16KiB
aligned, entries inside text, and complete mapped images nonoverlapping below
512GiB. The current loader helper supports images up to1GiB each. Unsupported
NSO headers/ranges and missing/mismatched hashes fail rather than substituting
test data. Decompression/MOD0/relocation validity is checked by the actual
lifter/loader, not inferred from the header check.
Each module may additionally name an explicit `sites` file consumed by the
public lifter. Those analysis inputs are private too.

The external CMake file must define an **OBJECT** target named
`nxrt_external_embedding`, link it to `nxrt_external_contract`, and supply
`extern "C" jint nxrt_external_jni_on_load(JavaVM*, void*)`, returning
`JNI_VERSION_1_6` only on genuine initialization success. It must not define
`JNI_OnLoad`: the public bridge owns that entry and first checks all four actual
generated ABI/lifecycle exports, descriptor name/index/base and lifted entries.
The final library is `libpokopia_external.so`; Java loads `pokopia_external`.
The manifest must specify minAPI29/targetAPI35, `allowBackup=false` and
`extractNativeLibs=false`. List individual Java files, not folders; the public
`org.pokopia.input.GamepadBridge` source is included automatically.

The embedding remains responsible for **real** startup, not success stubs:

1. Keep one guest worker and separate nonblocking host lifecycle/control path.
   Load the native library before constructing GamepadBridge on the main looper.
2. Obtain the real `AAssetManager` and call `nxrt::external::load_modules`.
   It uses the actual `module_load_nso_memory` decoder on bundled NSO bytes.
   Initialize managed memory/SVCs and genuine host-SDK overrides/providers, then
   call `link_and_register_modules`, which uses production linking,
   `nxmodule_register` and required generated lifecycle checkpoints.
3. Configure explicit app-private error-context and shader-cache directories;
   bind an explicitly authorized rooted read-only ROMFS directory. Register only
   real services. No writable-save provider or inert-success fallback is added.
4. Create the real native-window Device/Renderer, NVN backend, frame and GPU-error
   producers before entering the real rtld entry. Adopt the real main thread/TLS.
   Missing SDK adaptation, shaders, service semantics and GPU features are
   startup failures, not evidence that the game ran.
5. Forward input and resume/focus, deactivate audio before suspending guests and
   reactivate after resume. Revoke event providers before Device destruction;
   never tear down mappings under live guests. Use the existing own-process exit
   provider/watchdog, not Activity destruction as a quit request.

The two module helpers run only during a fresh single-worker bootstrap. Any
failure aborts bootstrap; the embedding performs full normal process cleanup.
The link helper does not promise rollback of partial registration. No guest
code may run between its registration steps. A caller-supplied embedding is
trusted native build input, **not sandboxed or automatically audited**.

## Retained native-window and telemetry seams

`embedding.h` exposes `WindowMailbox`/`SurfaceHandoff` from
[`window/window_handoff.h`](window/window_handoff.h). Their libraries and
`nxrt_android_telemetry` are linked by `nxrt_external_contract`; no default
Activity or private SDK hooks are supplied.

Claim a mailbox owner token for each Activity instance. Publish a complete
window/resumed/focused snapshot through that token; use `take_native_window`
to consume the reference from `ANativeWindow_fromSurface`. The mailbox retains
the requested window, and worker snapshots retain their own reference. Late
publications/destruction from an old Activity cannot revoke its replacement.
Each publication revokes readiness immediately; UI publication never waits
for Vulkan or guest acknowledgement. Release obsolete worker snapshots.

The existing **single non-guest control executor** remains the only lifecycle
authority. Publish inactive/deactivate audio, request guest suspension and
successfully `wait_suspended` off the UI thread, then drain every independent
render/present producer. A lifecycle acknowledgement cannot account for
unregistered embedding-owned threads. Read the latest request and call
`SurfaceHandoff::apply(request, renderer, error)`. With the production NVN
backend installed, invoke it inside `nvn::backend_surface_control`: that API
drains earlier render-queue/GPU work and executes the transition on the real
render worker, rather than racing that worker from the controller. It refuses an unacknowledged
gate, suspends WSI, explicitly transfers the window, resumes the same Renderer,
and acknowledges only a successful current generation. `Superseded` is not
permission to resume: process the newer request while still suspended. Failure
is explicit and leaves readiness revoked.

For initial bootstrap only, pass a null Renderer to attach the initial window.
`Attached` is **not readiness**: create the real Device/Renderer and then call
`acknowledge_initial`. Pause/surface destruction returns `Suspended`, not quit.
Only the existing controller restores host/audio state after a current `Ready`
result. Combine mailbox active/current-ack readiness with production
`backend_can_present`; the mailbox alone does not establish a game frame.
Never destroy a Device or guest mappings under running producers.

Include `nxrt/memory_telemetry.h` and own a `telemetry::MemorySampler` in the
embedding. At explicit milestones call
`sampler.sample("first-frame", device, gfx::decoded_texture_memory_stats(), true)`
and format with `telemetry::format_memory_snapshot`. Ordinary calls are
rate-limited; forced milestone calls are deliberate. Keep the Device alive
during sampling. Missing PSS/driver data remains unavailable; driver and
estimated GPU budgets are labeled separately. Decoded logical sizes and CPU
working peaks are not complete process/GPU residency. On UMA these figures
overlap RSS/PSS and **must not be added as independent RAM totals**.

For build-only private phone handoffs and still-required permissions, see
[`PHONE_TEST.md`](PHONE_TEST.md). Preparation never authorizes or contacts a phone.

Verification used four explicitly named copies of the repository's own
handcrafted IPC NSO and a non-running test embedding, not game executables:
ARM64 compilation/link, retained production NVN/HID symbols, required generated
exports, exact approved NSO bytes in the APK, ELF/ZIP16KiB alignment and signature
verification passed. No APK installation, guest execution or game frame is
claimed. Input rejection tests run with:
`python -m unittest discover -s android/private -p test_build_apk.py`.

## Offline build

Use an existing SDK/NDK, Python with `recomp/requirements.txt`, and an explicitly
supplied directory containing the already-populated `vulkan_headers-src`,
`volk-src`, `vma-src`, `zstd-src`, `android_astcenc-src` and `android_bcdec-src`
trees corresponding to the public graphics/texture pins. Both portable decoder
sources are required before NSO snapshotting; all six receive explicit CMake
source overrides so a fresh disconnected build does not depend on a prior cache.
No dependency source is discovered or fetched; caller-supplied source overrides
must be trusted/verified separately.

```sh
flock /tmp/pokopia-heavy.lock python android/private/build_apk.py \
  --manifest /private/inputs.json \
  --sdk /path/to/Android/Sdk --ndk /path/to/ndk \
  --lifter-python /path/to/venv/bin/python \
  --gfx-sources /path/to/previous-graphics-build/_deps --jobs 2
```

All four modules use public `nxrecomp_add_module(KIND nso GUEST_CHECKPOINTS)`,
one lifter process per build job. The final JNI library retains module objects
with WHOLE_ARCHIVE, retains input JNI objects and the NVN/graphics/input archives
(even if an embedding does not reference them), keeps the audio/core RESCAN
group, and requires `--no-undefined`. Final exported module
descriptors/version symbols are checked. Fresh Java/dex/package temporary
directories prevent stale classes/assets leaking into a new APK. Only the four
explicit executable NSOs, native library and Java bytecode are packaged.
`aapt2`, `javac`, `d8`, `zipalign -P16` and `apksigner` build/verify the debug APK.
An existing debug key can be selected with `--keystore`; never use a release key
with this experimental flow. Successful packaging proves neither boot nor a
game frame. A failed rebuild does not replace the previous verified output.

## ROMFS/save import design only

No importer, game-data transfer or writable save support is enabled here.
A future separately authorized flow can accept an explicitly selected SAF tree
or a specifically authorized adb-pushed private staging directory. It must copy
into an app-private temporary tree, reject symlinks/special files and path
escapes, verify a complete per-file manifest (size/hash), enforce a storage
budget and cancellation, then atomically publish a complete immutable version.
An interrupted import never replaces the active version. Bind only the selected
completed root to the read-only ROMFS provider; keep caches/error contexts
outside it. Backups/shared-storage access remain disabled. Retain the old
version until all open provider descriptors are closed.

Saves need separate explicit authorization and an independent writable backend,
schema/title/version validation, isolated copies and recovery/rollback design.
Never point at the active PC save. Nothing in this packager authorizes importing
data, using a phone, enabling on-device audio/input tests or claiming gameplay.
