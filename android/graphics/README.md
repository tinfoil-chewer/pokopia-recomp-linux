# Asset-free Android NVN graphics slice

This target ports the existing runtime `gfx::Device`, `gfx::Renderer`,
`nvn::be::MaskClear` and `nvn::be::PresentPass` to an Android native window.
It performs actual production NVN utility rendering, swapchain presentation
and complete pixel readback, not a separate Vulkan triangle.

The default app links only that presentation slice. The `--guest-nvn` variant
additionally links the existing production NVN entrypoints, command replay,
texture/pool management, pipelines and POSIX shader-cache reader.
**Neither variant establishes game graphics boot.**
Neither a live swapchain nor these proofs may enable the GSV/graphics-boot bypass.
No game data, translated game shaders, firmware or keys are used or packaged.

## Build

Use an existing SDK with platform `android-35`, build-tools `35.0.1`, NDK r28b,
Java tools, CMake, Ninja and Python:

```sh
python android/graphics/build_apk.py \
  --sdk /path/to/Android/Sdk \
  --ndk /path/to/Android/Sdk/ndk/28.1.13356709 \
  --abi arm64-v8a
```

The output is
`android/build/graphics-apk-arm64-v8a/pokopia-graphics-arm64-v8a-debug.apk`.
Use `--abi x86_64` for an asset-free software emulator build.
The builder signs and checks the APK and its 16 KiB zip alignment; it never
contacts a device. Native libraries use 16 KiB ELF load alignment.
The package is `org.pokopia.graphics`, min API 26, target API 35, with Vulkan
1.3 declared as required. There are no requested permissions.

The app renders twice and checks every pixel: a partial R/B channel clear
inside a quadrant scissor, preserving G/A, presented in both vertical
orientations. Its status distinguishes successful GPU presentation from
**Guest NVN readiness: false**. Home/resume, the surface-recreation button
and the Activity-recreation button
exercise actual Activity/SurfaceView teardown and reconstruction while retaining
the production Device and Renderer. The status exposes Device/Renderer creation
counts separately from swapchain creations and successful presents.

For the full production backend build:

```sh
python android/graphics/build_apk.py \
  --sdk /path/to/Android/Sdk \
  --ndk /path/to/Android/Sdk/ndk/28.1.13356709 \
  --abi arm64-v8a --guest-nvn
```

Its separate output is
`android/build/graphics-guest-apk-arm64-v8a/pokopia-graphics-guest-arm64-v8a-debug.apk`.
It uses the same asset-free package. It exercises real NVN bootstrap/typed
AArch64 ABI entrypoints, repeated CPU-to-GPU buffer copies, GPU buffer clears
and CPU writeback, acquire/release event atomics, command replay, a full-screen
clear, actual swapchain presentation and exact full-image readback.
Only internal renderer utility SPIR-V is used. It configures its own private
asset-free shader/pipeline-cache directory; no game-cache search is needed.
The fixed-height status panel avoids status/surface resize feedback.

### Retained-lifecycle emulator check

After building `--abi x86_64 --guest-nvn`, explicitly select an owned software
emulator and its dedicated non-default ADB server:

```sh
python android/graphics/run_lifecycle_proof.py \
  --sdk /path/to/Android/Sdk --serial emulator-5580 --adb-port 5163 \
  --output android/build/retained-lifecycle-proof
```

The runner refuses phones/non-x86_64 targets, installs only this asset-free APK,
checks real Home/resume, nineteen actual SurfaceView replacements and
`Activity.recreate()`, then force-stops only `org.pokopia.graphics`.
Every stage requires fresh verified NVN pixels/presents with exactly one Device
and Renderer; logs and an emulator screenshot go into the selected output.
The presentation command buffer is reused and its completed handles finalized,
so repeated surface replacement cannot exhaust the fixture's bump-allocated
command pool. Activity resume queries actual window focus: Android can preserve
an already-focused window without delivering another focus-change callback.
This is component execution on a software x86_64 emulator, not ARM64 device
execution, translated game shaders, a game frame or gameplay.

Verified on the owned API 34 x86_64 SwiftShader emulator: Device/Renderer
creation counts stayed `1/1` while successful presents and swapchain creations
advanced from `1/1` to `39/39`. Both the slice and guest-NVN ARM64 APKs also
cross-linked and passed signing/16 KiB package-alignment checks. The host
software-Vulkan oracle separately verifies same-Device surface-loss recovery,
unchanged AM GPU-error event state and refusal to recover actual device loss.

## Native integration contract

Link `nxrt_android_graphics`; include `platform_window.h` and `nxrt/gfx.h`.
Its standalone build includes the Android core only if that target does not
already exist. `frame_events.cpp` owns the temporary POSIX frame tick/count/
listener provider; eventual full-core integration must link exactly one
provider. Frame ticks are heartbeats, not proof of successful presentation.
The same graphics adapter records progress heartbeats and real shader backlog,
stores real diagnostic report callbacks and produces
an on-demand registered-thread metadata/report dump; native stack capture and
the Windows freeze watchdog are not implemented or advertised.
On a render/control worker:

1. Call `nxrt::android_gfx::attach_window(live_window, &error)`. It acquires its
   own `ANativeWindow` reference. Null or zero-sized windows fail explicitly.
2. Create the production `gfx::Device` with `headless = 0`, then
   `gfx::Renderer`. Require `swapchain_ready()` and check real present results.
3. Quiesce guest GPU callers and finish their queue. With no acquired renderer
   frame, call `renderer.suspend_surface(&error)`, then `detach_window`. Only WSI
   targets/swapchain/surface are released; the Device, Renderer, frame slots,
   guest GPU resources and Device-scoped error source survive. Attach a new
   drawable native window and call `renderer.resume_surface(&error)` to verify
   retained-queue presentation support and build its fresh swapchain.
   Alternatively, fully destroy Renderer, then Device, then detach. Detachment
   with live Vulkan surfaces is rejected. One Renderer owns a windowed Device.

   For the production frontend/replay, link `nxrt_android_nvn`, then call
   `nvn::install_backend(BackendDesc{...})` with the live Device and Renderer.
   `nvn::backend_can_present()` additionally requires the actual swapchain and
   initialized production present pass. Call it only while owning backend
   lifetime and honoring the surface generation; it is not game readiness.
   Before destroying Renderer/Device, quiesce guest GPU callers, finish their
   queue, finalize guest-owned NVN resources, then call `nvn::shutdown_backend()`.
   Do not link a competing write-watch or texture-codec provider: this target owns
   the unavailable write-watch adapter and the portable texture-codec provider.

Surface/lifecycle callbacks in the example JNI controller only publish
retained references and generations; they do not wait for GPU work.
Transitions revoke readiness immediately and stale worker results are ignored.
The worker now suspends/rebinds presentation instead of destroying the graphics
context on pause/focus/surface changes. The guest variant retains its NVN
window/textures/queue and replays/captures a fresh real clear after restoration.
Full buffer/event component checks run once, rather than consuming new fixture
pool storage on every focus change. Device/Renderer creation counts must remain
one while swapchain/present counts advance.

Suspension revokes drawable readiness and never converts a windowed Device to
headless success. `begin_frame()` skips until an explicit successful restoration.
Pending captures are canceled with a warning and without producing pixels or a
file, so stale surface requests do not retain caller-owned output pointers.
Call these APIs on the render/control worker with guest GPU work quiesced;
they are not UI-thread operations. Surface loss can recover on the same Device;
actual device loss or failed submission stays fatal and requires full teardown.
No guest shader/gameplay continuation is established by the owned clear fixture.

### Explicit host VI integration

`nxrt_android_nvn` also provides `host_vi.h`, an opt-in checked adaptation of
the upstream `core/switch2.cpp` host-NVN display/layer/window hooks. Nothing
installs it automatically. Before module linking, an embedding may call
`install_host_vi_adapter({controller_ready}, error)` once. The callback must
be a bounded, thread-safe readiness query for the current retained controller
and surface generation; it must not reenter this adapter. Each presentation
operation also requires the production `nvn::backend_can_present()`.
Void `Initialize`/`Finalize`/`SetDisplayVrrCapability` failures trap rather than returning an ignored
`nn::Result`; result-bearing calls log and return VI `OperationFailed`.

The adapter exposes one opaque host display/layer/window, checks object
lifetimes and copies outputs only into managed writable guest memory.
These tokens do not implement console driver objects or GSV/NVDRV services;
NVN continues to use its actual host window. `SetDisplayVrrCapability` records
the guest's virtual-display refresh-capability declaration (the pinned SDK
masks bool bit 0), matching the upstream host replacement. This does not query
or enable physical VRR, modify advertised Vulkan features or change present
mode. A live validated host display is still required.
Quiesce guest callers and call `revoke_host_vi_adapter()` before tearing down
Device/memory or destroying the callback's owner. Retained HLE thunks then
refuse calls without retaining that owner.

For the upstream no-guest GameShare compatibility route, the embedding may
add `HostViOptions::idle_individual_displays_allowed(int32_t count)`. It must
be a bounded thread-safe query of the explicitly selected idle policy and its
accepted count, not a streaming producer or inference that capacity means
connected guests. Like `controller_ready`, it must not reenter this adapter.
Only supplying this callback installs the outer
`nn::streamplay::CreateIndividualDisplays(int)` replacement. A call requires
that policy to accept the count, initialized host VI, current retained
controller readiness and real `backend_can_present()`. It records/logs only
an idle host-NVN declaration, creating no console resource manager, driver
object, guest display, stream or media/input producer. Unsupported calls trap;
no ignored Result is used to enforce the gate.

The same opt-in installs `streamplay::GetNativeWindowHandle(GuestId)`, restricted
to selector zero. After an accepted idle declaration, it borrows the **same**
opaque logical token returned by checked `vi::GetNativeWindow`; no new token,
display, `ANativeWindow` or console object is allocated. It additionally requires
the current host display/layer, initialized VI, live idle policy and retained
backend readiness. This token is non-owning and only for the established host
NVN opaque native-window path: NVN builders/windows copy its bits and do not
dereference or own it. It is not a general console native-window object.
Layer creation/destruction, display close, VI initialize/finalize and adapter
revocation invalidate the idle declaration; recreating a layer requires a new
declaration even though the static token storage is reused.

This reuses upstream's **outer** replacement and existing host-window alias
instead of bypassing `nv::InitCheck` into console `vi2` initialization. Generic
`nv::InitCheck` is not overridden and no dummy driver pointer is written.
Unsupported selectors or stale/inactive getters trap rather than returning a
null or success-shaped pointer. The embedding must quiesce consumers before
teardown; a cached borrowed token is not ownership or a stale-access API.
Other streaming controls remain the embedding/service policy's responsibility
and are not enabled here. Quiesced revocation removes both readiness callbacks;
retained thunks refuse, including after a subsequent install without idle policy.

`GetDisplayVsyncEvent` deliberately refuses SDK event attachment until its
actual SDK layout and attachment ABI are verified; the adapter never guesses
that layout or offers a configuration bypass. The shared upstream managed
60 Hz service event has a real timer,
readable handles and reset isolation, but is not physical display-vblank or
game-frame evidence. `pokopia_host_vi_tests` covers the gates, checked token
outputs and bounded managed-event waits; its real retained-backend case requires
an explicit software Vulkan ICD and owned empty shader cache.

### Translated shader subgroup admission

The existing production cache path remains `[nvn] shader_cache` /
`NXRT_NVN_SHADER_CACHE`: `results.tsv` and `<hash>.spv` files, optionally with
the sibling `<cache>.preload.pack`. A separately specialized shader cache must
carry `<cache>/subgroup_size.txt` containing ASCII `32` or `64` and whitespace.
This declares the translator's target width, not validation, translation
correctness, pack completeness or game-execution certification. Keep32/64
outputs and their packs in separate directories; never relabel an old cache.
Specialized caches reject `shader_override` so replacement words cannot
silently inherit a different directory's width declaration.

On Android, subgroup-dependent shader modules refuse absent/invalid metadata,
unsupported subgroup operations/stages or a width the stage cannot select.
Dependency is detected from subgroup instructions/builtins, not blanket
capability declarations. Declared capabilities must still be supported by
Vulkan. Subgroup-independent shaders need no width marker. A declared width is pinned
through Vulkan required-subgroup-size state when that feature/stage supports
it; otherwise the native width must match. Graphics, compute and GPL builders
share this selection. Unsupported legacy/partitioned subgroup extensions
refuse explicitly rather than assuming ordinary ballot support.
The unmarked PC renderer retains its upstream best-effort32 policy.

`[nvn] emulator_diagnostic_unlinked_shaders` defaults to `false`. An explicit
opt-in is honored only on Android with `ro.kernel.qemu=1`, never on a host or
phone. Hardware subgroup/interlock admission refusals then log once per key
as **EMULATOR DIAGNOSTIC**, leave the program unlinked and use the existing
unlinked draw/dispatch skip path. `BackendStats.device_refused_shaders` counts
these unique keys separately from missing-cache lookups; skipped operations
still contribute to the existing skip counters. No refused module is created,
no shader substituted and no width/feature declaration changed. Invalid
instructions, missing provenance and other runtime errors retain strict
handling. This mode is for finding later startup boundaries, not visual or
correctness evidence; strict mode is required for phone/correctness claims.
Hardware-refused programs expose no usable stage, including when stage masks
combine separately bound programs. `dispatches_skipped` now counts the
upstream no-compute-stage return; it cannot reconstruct older uncounted runs.

The loader and admission tests use owned instruction fixtures and temporary
empty caches, not game shaders:

```sh
flock -w 900 /tmp/pokopia-light.lock cmake --build android/build/graphics-host \
  --target pokopia_nvn_subgroup_tests -j2
ctest --test-dir android/build/graphics-host \
  -R '^android_nvn_subgroup_admission$' --output-on-failure
```

The actual game's graphics gate remains closed until the embedding has an
explicitly provisioned, validated compatible cache and reaches real shader
operations. This admission check alone does not establish a first game frame
or upper-half execution of the translator's wave64 lowering.

`RendererStats::presents_succeeded` counts only `VK_SUCCESS` or
`VK_SUBOPTIMAL_KHR`, not attempted presents. `last_result` exposes the most
recent acquire/submit/present outcome. Failed submission never proceeds to
presentation or waits on its unsignalled fence on a later frame.
The NVN queue also latches native submission/recording/wait failures:
`nvnQueueGetError` reports `GPU_ERROR_UNKNOWN` without inventing console fault
payloads, and incomplete guest sync waits return `FAILED`. A rejected submit
never host-signals the GPU timeline, publishes successful completion or permits
new presentation/readback. Bounded native wait slices let already-waiting guests
observe the failure. Teardown drains real earlier work before freeing resources.
Allocation failure does not masquerade as a physical device-loss event.

`Device::on_device_lost(callback)` returns an opaque `DeviceLossSubscription`.
Retain it while observing that Device; `device_lost()` exposes the sticky loss
snapshot. A late subscriber is notified immediately. Only an observed
`VK_ERROR_DEVICE_LOST` signals listeners, never surface loss, timeout, allocation
failure or unsupported-operation diagnostics. Submission/presentation, frame
fences, NVN timeline waits and Device resource/one-shot/idle paths feed this
source. Callbacks run outside the subscription lock; submission/presentation
also releases the queue lock first. Callbacks must not block, throw or call
Vulkan. Capture owned event state: a callback already in
flight may finish after token reset. Tokens can outlive their Device, but an
embedding must revoke acquisitions and deactivate its adapter before Device
destruction. This source has no guest-kernel dependency; the embedding owns
guest event delivery and process/reset isolation.

An embedding using AM may include `gpu_error_events.h` and construct
`android_gfx::GpuErrorEvents` after its Device. It installs the process-wide
AM application-functions 130 source: fresh readable manual-clear kernel events,
initially unsignaled, latched on that Device's actual loss. Destroy the adapter
before the Device. Revoked sources refuse new handles; old handles and
in-flight callbacks cannot signal a replacement Device's events. AM reset
unbinds the source, so a new application must explicitly bind its live Device.
This does not implement GPU-abort delays or `OpenMyGpuErrorHandler`.

## Capability boundary

Device creation requires Vulkan 1.3, dynamic rendering, synchronization2,
`VK_KHR_swapchain` and a graphics+compute queue that supports the actual
Android surface. Production format/usage selection still applies.
Windows display/HDR capture, Streamline/DLSS, FFX, SDL and ImGui are not linked
into this target; forced HDR fails explicitly. PNG helpers are explicitly
unavailable, but raw pixel readback works. POSIX frame pacing and real frame
tracing replace their Windows-only counterparts; Windows stall-stack
sampling is explicitly unavailable.
The POSIX soak/hitch monitor records actual frame times and registered gauges.
Unavailable Windows process/handle/GUI counters are omitted, not synthesized.

These are not full game requirements. The shader-pack reader/writer now uses
real POSIX descriptors, concurrent `pread`, `fsync`, atomic replacement and
zstd on Android. There is no implicit Android shader-cache directory: callers
must set `[nvn] shader_cache` / `NXRT_NVN_SHADER_CACHE`.
Windows guard-page write-watch is explicitly unavailable. Existing untracked
shadow pools copy on every use and write GPU changes back to guest memory;
the full probe checks repeated CPU modifications and real GPU writeback.
Each shadow page retains the previous writeback dependency when another
submission records a write to that page. Copying fresh CPU data waits for and
retires the older GPU result first; retiring it must not clear the newer write.
The probe also chains partial writes and copies on one page across submissions.
The shadow completion worker restarts after backend teardown/reconstruction.
Unsafe asynchronous texture preparation and texture-edit fault probing remain
unavailable; synchronous preparation is retained.
The portable texture provider described below replaces the native-only adapter.
The Windows CPU BC7 encoder is not ported; ASTC-to-BC7 encoding still rejects
explicitly. Unsupported sampled BCn/ASTC textures instead use complete portable
decoders and uncompressed Vulkan images, subject to real format support checks.
Game shader translation is an existing offline pipeline; this proof uses
only the renderer's committed internal utility SPIR-V, not a game shader cache.
Shader int64, geometry, fragment interlock, BC/ASTC and external-host-memory
support must be assessed against the actual game operations. Optional
feature bits or a successful device creation alone are not game readiness.

`nvnDeviceGetInteger` preserves guest ABI/layout values (including 64 KiB pool
pages and 256-byte guest uniform alignment), but clamps hardware limits to
the initialized backend and replay implementation. Queries work before a
guest `NVNdevice` exists, provided the host backend has already initialized.
Without that backend hardware capabilities are zero, not console defaults.
NVN2 version/compiler constants remain NVN2 values. Vertex replay, integer-input
shader variants, monolithic/GPL pipeline keys and input descriptions support
all 32 NVN2 slots; queries remain capped to the actual physical device limits.
Draws needing unavailable native locations/bindings are explicitly rejected.
Old prewarm records have a different recorded key size and are rejected/rebuilt.

The separate host `pokopia_vertex32_nvn_probe` uses `glslangValidator` on PATH
(required only when building that target) to compile two owned GLSL
fixtures. Its real NVN draw verifies distinct marker values in streams0..30,
with geometry only in binding31, then checks magenta triangle and black
background readback. The fragment fixture also consumes the real driver c0
buffer (its point-size value and zero tail) and a bound64KiB uniform with distinct
nonzero first/last words. Reflection must select the actual driver/uniform replay
paths; green instead of magenta exposes missing/misbound/truncated constants.
The oracle disables asynchronous shader deferral so a
not-yet-compiled pipeline cannot masquerade as a vertex-data failure.
It requires a software ICD exposing32 native inputs and a full64KiB uniform range.
Both backend generations passed actual uniform reads and pixel checks on the
SDK software ICD. Synthetic SPIR-V is
installed only into the test program object: this does not prove Maxwell
translation, game shader-cache ingestion or a rendered game frame.
The ordinary `pokopia_guest_nvn_probe` retains its smaller-device/SwiftShader
coverage without the GLSL compiler or a 32-native-input requirement.
It also runs on the SDK SwiftShader ICD: its headless surface fixes the actual
output to1280x720 despite a64x48 guest texture, so capture checks use the real
renderer extent rather than pretending the guest requested size is the surface
size. Both software drivers pass real replay/presentation/readback across two
backend lifetimes.

The Vulkan1.3 Device enables `VK_KHR_maintenance5` and its feature only when
available. Its A1B5G5R5/A8 format enums are otherwise excluded before native
capability queries, image creation and image/buffer-view creation (including
the raw sparse-image path). Returning zero capabilities is explicit
unavailability, not a substitute texture conversion. The SwiftShader oracle
checks the absent-feature branch and zero native image-query count; the other
software ICD exercises the enabled-feature branch. This removes the prior
`VUID-vkGetPhysicalDeviceFormatProperties-format-parameter` errors without
claiming unsupported formats work.

Descriptor limits conservatively budget five graphics stages and three
internal uniform buffers. Each shader still needs per-program validation.

Min/max filtering, DrawTexture, conservative/advanced/coverage raster modes,
viewport swizzle, passthrough geometry, programmable sample locations and
the NVN debug layer report unsupported. Generic sparse-packaged-texture and
zero-from-unmapped-page guarantees also remain unavailable: the existing
per-format sparse path does not establish those blanket guarantees.
Unobservable console L2 capacity is not invented. ASTC support requires native
ASTC or an initialized CPU provider; Android now has a complete LDR decoder
whose RGBA8 output does not require BC support. Vulkan compression feature bits
remain hardware-only. Stencil8 requires sampled/attachment format support.
The translated driver-constant path still requires a fixed64KiB uniform range;
a smaller Vulkan uniform range emits an explicit shader-path error, even
though a clear/present proof can pass. None of these corrections opens the
game graphics-boot gate. The owned host shader check does not establish phone
execution, Maxwell translation or compatibility of actual game shaders.
The host controls FIFO/Immediate presentation; the guest present-interval
setter currently only stores metadata, so its maximum interval reports zero.

On POSIX both NVN lookup routes return null, with diagnostics, for known but
unimplemented entrypoints as well as unknown names. Legacy `unknown=stub`
cannot enable logging-success placeholders. Direct calls to preinstalled
unimplemented HLE thunks trap. Registered implementations, including NVN2-only
extra names, remain callable. This checks registration availability, not
every operation inside a registered function: unsupported replay still needs
the caller's existing failure sink. Nonempty separate texture/sampler binds
now use that same unsupported-operation counter/report immediately, including
single zero-handle binds; zero-count bulk binds remain genuine no-ops.
Windows retains its legacy shell lookup policy.

## Software-only host check

```sh
cmake -S android/graphics -B android/build/graphics-host -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=Release
cmake --build android/build/graphics-host \
  --target pokopia_graphics_probe pokopia_nvn_device_caps_tests -j 2
VK_DRIVER_FILES=/explicit/path/to/software/lvp_icd.json \
  ctest --test-dir android/build/graphics-host --output-on-failure
```

Use the software driver's matching library/layer paths if needed.
The probe requires an explicitly selected ICD and uses
`VK_EXT_headless_surface` for a real WSI swapchain, not an offscreen-only
renderer. It checks full-image results, successful presentation, native
surface ownership and teardown/recreation, plus injected submission failure
and surface loss. Enable the available Khronos validation layer through
`VK_LAYER_PATH`. `NXRT_PROF_TRACE=/path/to/frame-trace.txt` records the real
production frame trace. No desktop display or hardware GPU is required.

The actual NVN replay check additionally requires an explicitly isolated
asset-free cache directory:

```sh
cmake --build android/build/graphics-host --target pokopia_guest_nvn_probe -j 2
mkdir -p android/build/graphics-host/empty-shader-cache
cd android/build/graphics-host
VK_DRIVER_FILES=/explicit/path/to/software/lvp_icd.json \
NXRT_NVN_SHADER_CACHE="$PWD/empty-shader-cache" NXRT_NVN_POOL_IMPORT=off \
  ./pokopia_guest_nvn_probe
```

It repeats full backend initialization/teardown twice, with validation.
It reuses the upstream NVN application fixture; asynchronous capture pointers
remain alive until queue completion, and fixture-owned command handles,
command buffers, windows, textures, pools and synchronization objects are
finalized before graphics teardown. It never calls its game-corpus helpers.
NVN2-specific guest ABI coverage, actual game shaders, phone/Adreno behavior,
private-app integration and first game frame remain unverified.

## Portable compressed textures (owned component milestone)

`texture_codec_deps.cmake` pins SHA-256-verified source archives entirely in the
worktree build/dependency cache:

* Arm astc-encoder 5.7.0, commit
  `baff485b0ff36d2f95d28961605106502c653966`, Apache-2.0:
  complete scalar decompressor-only static library on host and Android ARM64.
* bcdec 0.985, commit `80859ed3b7afb1c527a2a99d70c61457bea72d0c`,
  used under MIT: complete BC1–BC7 decoder, precise signed BC4/BC5 enabled.
  See `runtime/THIRD_PARTY_NOTICES.md` and the fetched sources' license texts.

`codec_portable.cpp` implements the existing `astc2bc7.h` decode/passthrough ABI,
not the Windows DLL loader or ISPC encoder. Its contract:

| Input when native sampling/image support is unavailable | Fallback |
| --- | --- |
| ASTC LDR, all 14 standard 2D footprints, UNORM/sRGB | RGBA8 UNORM/sRGB |
| BC1 RGB/RGBA, BC2, BC3, BC7, UNORM/sRGB | RGBA8 UNORM/sRGB |
| BC4/BC5 UNORM or SNORM | RGBA32F, missing channels zero, alpha one |
| BC6H unsigned or signed HDR | RGBA32F, alpha one; HDR/negative values retained |

Native formats still pass through unchanged when the **enabled Vulkan feature**
and actual image-format query allow them. No Vulkan feature bit is synthesized.
The NVN ASTC support query additionally recognizes the initialized portable
decoder, as the desktop query already recognizes its CPU codec. Decoded images
must themselves support sampled images and linear filtering, then pass the
normal type/usage/extent queries; otherwise creation fails explicitly. This is
particularly relevant to optional RGBA32F filtering on a device.

The existing production untile, mip/layer/z-slice preparation and synchronous
upload path is reused. Views naming the source compressed format resolve to
the decoded image and preserve its UNORM/sRGB interpretation. No desktop BC7
cache, lossy stand-in, background encoder or fake-success codec output is used.
The PC codec build/provider is unchanged.

Limits: ASTC HDR and 3D block footprints are not supported (3D textures made
of standard 2D blocks use the existing per-z-slice path). CPU BC7 encoding
remains unsupported. Sparse-resident decoded textures and recompression are
not implemented. Raw buffer-to-texture and texture-to-buffer commands on a
decoded compressed texture explicitly report unsupported before issuing an
invalid Vulkan copy; they must not treat compressed guest blocks as pixels.
CPU-backed texture upload/dirty refresh is supported, not this raw-transfer
conversion. Decoded-image-to-compressed guest readback is not implemented. Decoding can
increase image memory substantially (32 times for BC4 RGBA32F; 36 times for
ASTC 12x12 RGBA8 before edge rounding), and this
milestone does not establish phone performance, Adreno behavior, shader
compatibility, game graphics boot or gameplay.

### Owned codec checks

```sh
flock /tmp/pokopia-heavy.lock cmake --build android/build/graphics-host \
  --target pokopia_texture_codec_tests pokopia_texture_fallback_probe -j2
ctest --test-dir android/build/graphics-host -R '^android_texture_codec$' \
  --output-on-failure
```

The small known-answer set is owned source in `fixtures/texture_blocks.h`:
hand-packed RGB565/alpha blocks, signed normalized endpoints, unsigned/signed
HDR BC6 mode 11, and nonconstant BC7 mode 6. ASTC checks all footprints/profiles,
odd extents, bounds and rejected inputs, plus frozen **nonconstant** 4x4 LDR
and sRGB ramp answers in `fixtures/texture_astc_gradient.h`. Those ramp answers
were generated with the pinned full scalar astcenc library at medium quality;
the production library is decoder-only. The ramp source formula is recorded
with the answers. These fixtures do not establish exhaustive conformance;
the full upstream decoders, not fixture-specific decoding, implement support.

For production upload/readback, explicitly select software Vulkan and isolated
empty directories (from the repository root):

```sh
mkdir -p android/build/graphics-host/codec-empty-shader-cache \
  android/build/graphics-host/codec-empty-corpus
VULKAN=/home/r/Android/Sdk/emulator/lib64/vulkan
for mode in native fallback; do
  (
    unset DISPLAY WAYLAND_DISPLAY
    export VK_DRIVER_FILES="$VULKAN/lvp_icd.json" LD_LIBRARY_PATH="$VULKAN"
    export VK_LAYER_PATH="$VULKAN/layers" VK_LOADER_LAYERS_DISABLE='~implicit~'
    export LP_NUM_THREADS=2 NXRT_NVN_POOL_IMPORT=off NXRT_NVN_BC7_CACHE=
    export NXRT_NVN_SHADER_CACHE="$PWD/android/build/graphics-host/codec-empty-shader-cache"
    export NXRT_NVN_CORPUS="$PWD/android/build/graphics-host/codec-empty-corpus"
    if [ "$mode" = fallback ]; then
      flock /tmp/pokopia-heavy.lock \
        android/build/graphics-host/pokopia_texture_fallback_probe --reject-compressed
    else
      flock /tmp/pokopia-heavy.lock \
        android/build/graphics-host/pokopia_texture_fallback_probe
    fi
  )
done
```

The normal process reports real support queries for every NVN BCn/ASTC format,
then exercises available native sampling formats and actual ASTC fallback when
the software device lacks ASTC. The separate rejection process injects only
`VK_ERROR_FORMAT_NOT_SUPPORTED` for compressed **image queries**, never pixels
or success: the real software Vulkan device creates and uploads decoded images.
Both processes check three mips, odd dimensions, source-format guest views,
upload counters, full-image GPU readback and validation messages. No emulator,
display server, hardware GPU or game corpus is needed. The old negative check
for ASTC-to-BC7 remains, now accurately labeled as unavailable **BC7 encoding**,
not unavailable ASTC decoding; no unsupported-codec guard was removed.

This milestone was verified with the SDK's explicitly selected Lavapipe ICD
(`llvmpipe`, native BC enabled, native ASTC disabled): normal and injected
rejection upload/readback runs, zero Vulkan validation warnings/errors, the
targeted codec/device-capability tests and the existing guest NVN regression.
The adapter/BC decoder fixture suite also passed ASan/UBSan (the pinned static
ASTC library in that check was the normal Release build). The complete
`pokopia_graphics` guest/NVN shared library cross-linked for Android 28,
ARM64-v8a with NDK `28.1.13356709`; this is a build result, not a phone run.

### Conservative fragment ordering (opt-in local-read path)

The production Device queries/enables EXT rasterization-order attachment access,
or its ARM alias, when advertised. It exposes color attachment ordering separately
from native pixel, sample and shading-rate interlock. Attachment access does **not**
raise `NVN_DEVICE_INFO_SUPPORTS_FRAGMENT_SHADER_INTERLOCK`.

`nxrt/fragment_ordering.h` provides a bounded ordered-color pipeline admission
helper. Its input is an **already-lowered** fragment shader reading one
single-sample input attachment and writing that same unblended color attachment.
It checks the shader/resource/state shape before setting both the subpass and
color-blend raster-order flags. The only descriptor is a direct, non-array
subpass input at set0/binding0/input-index0; its bound view must name the same
attachment. Built-ins, other image types, samplers, UBOs/SSBOs, native interlocks,
multisampling, depth/stencil and resolve attachments are not admitted. Refusal
leaves both state objects unchanged. This is not a full SPIR-V validator.

Raster order makes supported color read/modify/write operations deterministic
across overlapping primitives **within a draw**, as well as across draws. There
is no shader spinlock, interlock-instruction stripping or assumption that a draw
barrier serializes primitives. All production NVN shader-module variants now
preflight declared native interlock capabilities and execution modes against the
corresponding enabled device features. A native storage-image/SSBO interlock
request is explicitly refused before module creation when unavailable; color
attachment ordering cannot substitute for it.

Production NVN replay admits this framebuffer-only route only with explicit
`[nvn] ordered_color = true` / `NXRT_NVN_ORDERED_COLOR=1` and enabled
`VK_KHR_dynamic_rendering_local_read`. It binds the actual attachment view as
the input descriptor in GENERAL layout, preserves exact numeric format for
this route, and keeps ordinary translated-shader format aliases unchanged.
Ordered programs bypass incompatible GPL prebuilds. Normal shaders retain
upstream behavior; upstream `579ee5b` disables interlock during translation,
explicitly accepting lost ordering for rare shaders. Zero emitted native
interlock declarations therefore do not establish zero guest requirements.

This is **not automatic guest interlock lowering**. Without dynamic local read,
NVN explicitly refuses the ordered draw. A bounded classic-render-pass
integration experiment produced all-zero SwiftShader pixels despite clean
validation and was removed; the standalone classic helper remains available,
but is not proof of correct NVN classic replay. General storage emulation,
guest lowering, multisample/depth specializations, Adreno ordered execution,
game frames and performance remain unproved.

Build and run the owned fixture from the repository root, selecting software
ICDs explicitly (SDK paths below are local examples):

```sh
flock -w 900 /tmp/pokopia-light.lock cmake --build android/build/graphics-host \
  --target pokopia_fragment_ordering_probe pokopia_ordered_nvn_probe pokopia_nvn_device_caps_tests -j2
ctest --test-dir android/build/graphics-host \
  -R '^android_nvn_device_capabilities$' --output-on-failure
VULKAN=/home/r/Android/Sdk/emulator/lib64/vulkan
for driver in lvp vk_swiftshader; do
  env -u DISPLAY -u WAYLAND_DISPLAY \
    VK_DRIVER_FILES="$VULKAN/${driver}_icd.json" LD_LIBRARY_PATH="$VULKAN" \
    VK_LAYER_PATH="$VULKAN/layers" VK_LOADER_LAYERS_DISABLE='~implicit~' \
    LP_NUM_THREADS=2 flock -w 900 /tmp/pokopia-light.lock \
    android/build/graphics-host/pokopia_fragment_ordering_probe
done
```

Each supported route checks 24 exact 32x16 uint readbacks: four primitive orders,
two noncommutative RMW families and eight overlapping fullscreen primitives
partitioned into one/two/eight draws. Forward/reverse answers must differ; no
commutative counter or successful pipeline creation stands in for ordering.
The fixture also checks pixel/sample/shading-rate admission independently,
unsupported storage, malformed modules, missing features and rejected attachment
states. LVP passed attachment ordering and native ordered pixel-interlock/SSBO
readback. SwiftShader passed attachment ordering and explicitly refused native
storage interlock. Both had zero Vulkan validation warnings/errors.

`pokopia_ordered_nvn_probe` additionally exercises the actual NVN program,
descriptor/pipeline/texture/replay and copy-to-guest-buffer path. Set explicit
software ICD and owned empty `NXRT_NVN_SHADER_CACHE` / `NXRT_NVN_CORPUS`
directories, `NXRT_NVN_POOL_IMPORT=off`, `NXRT_NVN_GPL_ASYNC=0`,
`NXRT_NVN_PASS_BARRIERS=tracked`, and empty pipeline-cache/key paths.
It enables the opt-in only for its owned shaders. LVP checks 24 exact images
per backend lifetime, fresh initialization, ordinary/ordered transitions and
two-target refusal across two lifetimes. SwiftShader checks explicit refusal
before drawing; it does not claim ordered NVN pixels. `--disabled` checks that
the closed opt-in actually rejects an owned draw. Both routes require zero
Vulkan validation warnings/errors and observe the actual rendering calls.

### Explicit memory milestones

The reusable `nxrt_android_telemetry` CMake target exports
`nxrt/memory_telemetry.h`. Native embedding can own a `MemorySampler` and call:

```cpp
auto snapshot = sampler.sample("first-frame", device,
    nxrt::gfx::decoded_texture_memory_stats(), true);
auto text = nxrt::telemetry::format_memory_snapshot(snapshot);
```

`device` is a borrowed `nxrt::gfx::Device*`; synchronize its lifetime with the
call. Link `nxrt_android_nvn` for the decoded-texture snapshot function.
Pass `nullptr`/omit decoded statistics when those components are unavailable.
`force=true` requests an explicit milestone, including before/after graphics
startup; ordinary calls reuse the entire previous snapshot for one second,
retaining its original milestone/timestamp and setting `cached=true`.
No watcher, background thread, automatic frame-loop sampling, guest memory
read, ADB, or external-process collection is introduced.

The bounded reader opens only `/proc/self/status` and
`/proc/self/smaps_rollup` (64 KiB maximum each). RSS uses `VmRSS`, falling back
to rollup `Rss`; PSS requires rollup `Pss`. Invalid units, missing/duplicate
fields, overflow, denied reads and missing procfs remain **unavailable**.
The kernel cost of constructing rollup still depends on the process's mappings;
prefer explicit milestones, not polling.

`Device::memory_stats()` now uses O(heap-count) VMA budget statistics rather
than walking all allocations. Counts/allocated bytes/block bytes are VMA
allocator evidence, not residency or all driver allocations. Each heap carries
VMA **estimated** usage/budget plus separate **unmodified driver** usage/budget
when `VK_EXT_memory_budget` is supported and enabled. The VMA extension flag is
enabled only with that device extension. A missing/zero driver budget is
unavailable; VMA's heuristic budget is never relabeled as a driver measurement.
The raw driver fields are not clamped to heap size. Device-local and
host-visible labels describe heaps, not an assertion that memory is dedicated.
Sparse raw Vulkan allocations/imported pools and unrelated driver memory are
not additional VMA allocations.

Decoded accounting is synchronized, process-cumulative, and counts one backing
`TexGpu` per shared image, not one guest texture/view. Only successfully created
BCn/ASTC-to-uncompressed images contribute live tight source/output logical
bytes and output high water. The amplification ratio is output/source; it is
unavailable with no live decoded source. These are **logical size estimates**,
not VMA allocation sizes, tiled image requirements, resident bytes, or another
RAM total. They balance at final-reference destruction/backend shutdown;
native compressed images and failed creations contribute nothing.
CPU decode working-output live/high-water/cumulative bytes cover output
buffers while preparation is executing (including attempts that later fail).
They deliberately exclude retained prepared results, untiled source buffers,
cache reads, codec scratch, staging and GPU allocations. Consequently that
high water is **not** peak CPU texture residency.

**Never add RSS/PSS, decoded logical bytes and GPU/VMA bytes as independent
RAM totals.** UMA CPU/GPU memory overlaps; driver budgets are not phone-fit or
performance evidence. This telemetry does not establish a real game frame.

Focused validation:

```sh
flock /tmp/pokopia-heavy.lock cmake --build android/build/graphics-host \
  --target pokopia_memory_telemetry_tests pokopia_texture_fallback_probe -j2
flock /tmp/pokopia-heavy.lock ctest --test-dir android/build/graphics-host \
  -R '^android_memory_telemetry$' --output-on-failure -j2
```

The memory test prints a real own-process RSS/PSS sample (restricted hosts may
report PSS unavailable). The production Lavapipe commands above additionally
exercise native/forced-decoded allocations, shared-image counting,
final-reference destruction, rejected creation, backend shutdown, CPU decode
output evidence and allocator/budget milestone formatting alongside the
existing full-image readback oracle.
