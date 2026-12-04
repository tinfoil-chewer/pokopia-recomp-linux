# First-frame phone test: prepared, not authorized or run

The handoff is a private debug APK, not a proven game port. Keep the APK,
executable assets, debug key, generated code, shaders, logs and any game/save
data out of Git and public uploads. Preparation does not grant permission to
contact a phone. An owned emulator result is not phone execution or gameplay.

## Preparation without a device

Build the external-input APK using the explicit validated four-module manifest
and genuine embedding described in the repository's `android/private/README.md`. The embedding must
consume the retained-window handoff and memory telemetry interfaces, retain the
same Device/error source, and keep real save binding/import disabled. No fake
SDK/service/shader success handlers may stand in for missing functionality.
Until actual startup reaches a frame, this is a startup investigation package,
not a ready first-frame claim.

Snapshot an explicitly selected built APK:

```sh
python android/private/prepare_phone.py \
  --apk /explicit/private/experimental-private-arm64-debug.apk \
  --sdk /explicit/Android/Sdk --output /existing/private/parent/new-phone-handoff
```

This tool has no adb/device/install path. It copies one descriptor-pinned APK,
and by default requires the public builder's `libpokopia_external.so`.
For a separately built embedding, explicitly select its one expected basename
with `--native-library libNAME.so`; the snapshot records that name and still
rejects extra native libraries, other ABIs and path-like names.
It verifies its signature, ARM64-only external runtime, API29..35/target35,
debuggable/no-backup/no-manifest-permission policy and 16 KiB package alignment,
then writes a SHA-256/certificate manifest and this procedure. The output is a
fresh 0700 directory with 0600 files; an existing output is never reused.
An interrupted/failed preparation without `preparation.json` is not a handoff.
The source APK is not modified. These checks do not prove ELF alignment, startup,
phone Vulkan features, sufficient RAM or gameplay; the normal packager separately
checks the generated ELF and required exports. Do not copy the debug signing key.

## Required authorizations: distinct decisions

| Decision still required | Exact scope to approve before that action |
|---|---|
| Phone connection and inventory | Identify the particular phone/ADB serial, model/SoC, Android version and RAM. Approve connecting only to it and read-only capability/storage/Vulkan queries. The user must accept USB debugging trust; do not alter global ADB or desktop configuration. |
| Debug APK installation | Approve the exact APK SHA-256, package/activity and signing-certificate digest in `preparation.json`; approve its app-private storage footprint and installation/update on the selected phone. Do not uninstall, clear, overwrite or reuse another installation/data directory. A conflicting package/signature is a blocker, not permission to erase it. |
| Game data on the phone | Separately approve the explicit user-owned executable/ROMFS sources, their per-file size/SHA-256 manifest, maximum transfer/storage budget and destination inside this test app's private staging root. Approve copying those specific isolated bytes to that phone. Prior host/emulator data access does not authorize this transfer. No extraction/download of keys, firmware or games is included. |
| Run and evidence collection | Approve one bounded launch, rendering/GPU use, control inputs and audio policy, plus scoped app/process logs, RSS/PSS/GPU telemetry and any screenshot/frame readback. Specify duration, stop/cancel control and whether private screenshots/logs may be retained or shared. No other applications/processes are controlled or sampled. |
| Optional isolated save copy | **Not included above.** Separately approve the exact inactive source copy and hashes, a distinct app-private destination, write/rollback limits and retention/deletion policy. Never use the active PC save. Approval alone does not implement compatible real saves: a reviewed real-save backend/schema/routing remains a prerequisite. Synthetic `fs-test` is not such a backend. |
| Cleanup | Separately approve removing this exact test package/staged files after evidence is saved; never infer permission to clear or uninstall from test permission. |

No operation above is currently approved by this procedure. `execution_allowed`
and all authorization fields deliberately remain false. A future executor must
obtain decisions from the user/coordinator; do not edit the manifest to pretend
they were granted.

## Execution plan after explicit approval only

1. Recheck the approved APK/certificate and available private storage. Stage
   only approved game data into a fresh incomplete directory using the reviewed
   descriptor-rooted, per-file verified flow. Atomically publish only a complete
   immutable version; cancellation never replaces an existing version.
2. Leave all real saves disabled unless their separate authorization **and**
   compatible reviewed backend exist. Keep shader cache/error context outside
   the read-only ROMFS root. No importer is supplied by this preparation tool.
3. Use one guest worker and one serialized host controller. Revoke readiness,
   deactivate audio, wait for acknowledged guest suspension and drain non-guest
   producers before rebinding a window. With the production NVN backend, call
   `SurfaceHandoff::apply` inside `nvn::backend_surface_control` to drain prior
   queue/GPU work and transition on the render worker. Acknowledge a new surface
   generation only after real swapchain resume, then restore host/audio state.
   Activity recreation is not quit; a timeout/lost Device is not successful
   recovery.
4. Sample memory at bootstrap, graphics initialization, first successful
   game-frame present, steady state and surface replacement. Record RSS/PSS
   availability, VMA live allocations/blocks, per-heap driver/estimated budgets
   and decoded logical source/output/CPU working peaks. These overlap on UMA:
   **do not sum them into a RAM total**. One frame or a tiny fixture cannot
   establish the phone's steady-state headroom.
5. Require actual guest-origin frame/present evidence, no fatal Vulkan/lifecycle
   errors, and a fresh generation after an approved surface/resume cycle.
   Record unsupported dependencies honestly. An APK install, native library
   load, synthetic image or successful swapchain alone is not a game frame.
6. Stop on deadline, cancellation, sustained allocation/budget pressure,
   thermal trouble or an explicit runtime failure. Stop only the authorized
   app; retain scoped evidence privately and perform only approved cleanup.

No phone command or data transfer has been run as part of this preparation.
