# Installable synthetic Android runtime-core proof

This asset-free debug APK runs a real `nxrecomp`-generated module from its Activity, through JNI, against the unchanged
upstream HIPC decoder and the experimental `nxrt_android_core` target. It is not a game port, service-manager implementation or graphics demo. It needs no permissions,
game data, keys, firmware, network access or external storage.

The handwritten AArch64 guest enters at NSO offset zero with x0 = 0 and x1 = its real main-thread handle,
acquires its heap through actual `svc #1` (SetHeapSize),
and uses `svc #0x29` (GetInfo) and `svc #6` (QueryMemory) to validate selected regions and VM bounds.
QueryMemory at the 39-bit end succeeds with the terminal inaccessible block (base=end,
size=0-end, state=`0x10`, permissions zero); invalid/unwritable output pointers still reject.
The host does not create/commit the heap or pass its pointer to the guest. The guest then builds the
existing independent `tipc_request` fixture in guest-visible memory:
type 17, two raw words, service name `set:sys`. The **production NSO decoder** decompresses the built-in handwritten
fixture's three LZ4 segments, reads MOD0/dynamic metadata and feeds the actual ELF loader at `0x7100000000`.
The same generated NSO is lifted, embedded and loaded; no external image is a build input. The real NxModule registry
registers its four lifted functions. `main_thread_adopt` borrows the calling app-owned Java background thread;
it does not create a replacement pthread. The original caller enters the dispatcher with its actual context/handle.
The guest saves its frame on the main stack allocated from the selected kernel region (the existing Windows contract)
and calls a named synthetic HLE callback through production
`call_indirect`/HLE dispatch. That callback checks the real diagnostic registry, blocks in `wait_for_address`, wakes
via `signal_to_address`, and calls unchanged `nxrt::hipc::parse`. It is not an OS service implementation.

The resumed **guest code** checks type/name, verifies zeroed TLS, initializes its own test field and computes 42 before
returning `0x600d`. The same adopted caller then runs the generated persistent error-context sequence and
lifecycle loop described below.
NSO does not supply an ELF PT_TLS template; SDK-owned TLS initialization is not implemented here.
The separate kernel regression still covers real ELF PT_TLS initialization for owned workers.
A host controller signals the actual address wait and observes `wait_synchronization` and borrowed-thread completion.
The adopting caller releases its own context/diagnostics before joining that controller, then continues alive.
The driver checks exact fixture bytes and result 42 through a coherent **memfd-backed shared heap alias**.
Module/function registries, handles and memory mappings are cleaned up afterward.
The host test rejects truncated/corrupt LZ4 NSOs, then repeats the boot in one process. No local dispatcher, TLS pool, fake module template,
diagnostic registry or logger is used. The former synthetic SVC bridge is removed from this app.

## Build

Use existing Clang/LLD, CMake/Ninja, Java (tested with OpenJDK 27), Android SDK build-tools **35.0.1**, platform **android-35**
and an Android NDK (tested with r28b). Run the script with host Python containing `recomp/requirements.txt`, for example
the worktree-local venv used by the generator portability check:

```sh
recomp/build/portable-venv/bin/python android/app/build_apk.py \
  --sdk /path/to/Android/Sdk --ndk /path/to/Android/Sdk/ndk/28.1.13356709 \
  --lifter-python "$PWD/recomp/build/portable-venv/bin/python"
```

The script uses SDK tools directly, without Gradle or dependency downloads. All output, including a locally generated
**debug-only signing key**, stays under ignored `android/build/apk/` unless `--build-dir` is supplied.
Do not distribute the keystore. The installable output is `pokopia-synthetic-arm64-debug.apk`.
It contains only the manifest/resources, dex entry point and `lib/arm64-v8a/libpokopia_lifted.so`.
Minimum Android is API 26; target is API 35. Native ELF load segments and uncompressed APK library offsets are 16 KiB
aligned. `apksigner verify` and `zipalign` checks run as part of the build.

The Activity installs the production own-process exit provider before guest
execution. Its Quit button requests a host exit off the UI thread, respecting
the applet's exit lock and fixed 15-second grace period. Guest AM Exit and
ExitProcess terminate voluntarily without deferral. Native termination never
waits for Java or guest teardown; Activity finish is best effort on an independent
worker. Recreation and ordinary lifecycle destruction do not request exit.

The same integration is available as a host test:

```sh
cmake -S android/app -B android/build/lifted-host -G Ninja \
  -DCMAKE_CXX_COMPILER=clang++ -DNX_PYTHON="$PWD/recomp/build/portable-venv/bin/python"
cmake --build android/build/lifted-host -j 2
ctest --test-dir android/build/lifted-host --output-on-failure
```

## Generated CPU-only lifecycle fixture (v0.8)

The existing module now additionally exports `lifecycle_spin`: an AArch64 counter loop with an internal
`BR x2`, an `LDAR` of a stop word and **no SVC, HLE or other host callback**. The app alone opts into the
generator's `GUEST_CHECKPOINTS` build option. Generated `nxmod_ipc_lifecycle` must equal
`NXRECOMP_LIFECYCLE_VERSION` (1); its actual exported value is passed as the fourth argument of
`nxmodule_register`. Neither a build define nor an uninstrumented archive can silently enable this proof.
The original NSO decoder, selected memory layout, loader, real adopted main thread, heap/SVC/TLS/IPC,
foreign-mapping preservation and cleanup checks remain in the same fixture.

Java enqueues immutable snapshots of real `onResume`, `onPause`, `onStop`, window-focus and
`SurfaceHolder` creation/destruction state to a dedicated single-thread `PokopiaControl` executor,
which calls production `amctl::set_host_state`. UI callbacks never enter the AM mutex or wait for
executor work. Only the bootstrap background thread awaits initial queued publication (bounded to
5 seconds), before guest setup; it holds no Java lifecycle monitor. The small visible `SurfaceView` exists to exercise
real surface availability, not to claim rendering. Java never waits for guest acknowledgement; a UI
heartbeat updates every 250 ms. Activity recreation reconnects to the one process-owned proof rather
than starting another runtime. The fixture explicitly requests supported production AM policy `(0,0,1)`
and cmd16-equivalent `true`, **after** module registration and initial host-state submission, checking
both result codes. Real game policy must instead arrive through genuine guest IPC.

An independent native controller requires a matching-generation `wait_suspended` acknowledgement,
exactly one participant actually parked (not merely waiting in a host callback), and no critical host
frame. Only then does it read the non-atomic guest counter twice, 250 ms apart. Each short read is
serialized with host-state submissions and rechecks the acknowledged generation; it never reads the
counter while Running. After genuine resume, it waits 250 ms and release-stores the stop word using
`__atomic_store_n` (matching the generated acquire load; NDK r28 libc++ lacks `std::atomic_ref`).
After guest return/release/join, a final safe read must exceed the preserved pause counter.

Status/log sequence: `READY:` -> `PAUSED:` (generation and preserved count) -> final `PASS:` containing
`LIFECYCLE PASS:` and the larger resumed/stopped count. Anything else, including stale acknowledgement,
missing capability, rejected policy, insufficient pause, no advancement or timeout, is not a pass.
Foreground/acknowledgement deadlines are 5 seconds; pause and resume each allow 60 seconds. Both success
and failure cleanup atomically stop the guest and disable both AM suspension policies (`(1,1,0)` and
cmd16-equivalent `false`), checking their results before waiting for completion. This opens the gate
and prevents queued Activity pause snapshots from re-closing it during teardown.
The host test drives the **same production AM callbacks** automatically for one lifecycle cycle in
addition to the existing loader/repeated-boot checks; it is not an Android Activity lifecycle test.

### Scoped existing-emulator check (coordinator only)

Build without device access, preserving an existing installation's debug signing identity:

```sh
recomp/build/portable-venv/bin/python android/app/build_apk.py \
  --sdk /home/r/Android/Sdk --ndk /home/r/Android/Sdk/ndk/28.1.13356709 \
  --lifter-python "$PWD/recomp/build/portable-venv/bin/python" \
  --build-dir android/build/lifecycle-apk \
  --keystore android/build/apk/debug.keystore
```

Output: `android/build/lifecycle-apk/pokopia-synthetic-arm64-debug.apk`.
Omit `--keystore` only for a new build/installation; an explicitly supplied key must already exist.
On the coordinator's already-isolated emulator/server, use its known `PORT` and `SERIAL` (do not
enumerate devices or create another emulator):

```sh
adb -P "$PORT" -s "$SERIAL" install -r android/build/lifecycle-apk/pokopia-synthetic-arm64-debug.apk
adb -P "$PORT" -s "$SERIAL" shell am start -n org.pokopia.synthetic/.MainActivity
# Wait for this app process's READY log/status, then:
adb -P "$PORT" -s "$SERIAL" shell input keyevent KEYCODE_HOME
# Wait for PAUSED; hold background >=1 second, then resume within 60 seconds:
adb -P "$PORT" -s "$SERIAL" shell am start -n org.pokopia.synthetic/.MainActivity
# Inspect this app process's PokopiaSynthetic logs and final visible PASS/FAIL.
```

No uninstall, data clear, log clear, global force-stop or device discovery is needed. A signature
mismatch is a stop condition: supply the existing signing key, never uninstall to work around it.
This fixture is one-shot per process; an explicit package-scoped force-stop/relaunch may be used for
a coordinator-approved repeat, not as the pause/resume test.

Current validation: Linux host integration passes; ARM64 NDK APK builds and passes APK signature and
16 KiB alignment verification. No emulator/device commands were executed for this implementation.
An x86-64 emulator with ARM64 native bridge validates Android callbacks plus translated native code,
**not native ARM64 phone execution**, real graphics, power management, game pause semantics or
console scheduling. No new native-phone validation is claimed; all historical phone reports below
remain unchanged.

## App-private persistent error-context wire proof (v0.9)

The bootstrap worker obtains `new File(getFilesDir(), "error-context").getAbsolutePath()` and passes
that exact app-private directory through JNI. Before any guest entry, native setup calls production
`nxrt::services::register_error_context_service(directory)` and fails explicitly if initialization
fails. No shared/external/global path or storage permission is used. The Activity UI never performs
the native registration or durable file operations.

The existing generated NSO's fourth function, `error_context_proof`, builds real CMIF/HIPC words in its
actual adopted-thread TLS buffer. Guest SVCs connect `sm:`, obtain `ectx:aw`, create a registrar,
and call Complete with one 16-byte MapAlias/A buffer and raw u32 Result. It requires a returned
descriptor in `1..511`. The guest overwrites that same caller buffer with `0xee`, sends the real HIPC
Release and CloseHandle sequence, creates another registrar, and requires a distinct descriptor.
Both registrars are closed before two ordered Commit calls on the writer, each with raw
`{u32 descriptor, u32 initial-original Result, u32 current Result}` and one A buffer, without output.
The same buffer is overwritten immediately after each successful submission and remains `0xee` at
completion. Writer and service-manager sessions also close through guest SVCs. No service handler,
reply, descriptor or persistence backend is replaced in the fixture.

Expected log tag remains `PokopiaSynthetic`. Before lifecycle `READY:`, require:

```text
ECTX WIRE PASS: descriptors=D1,D2; Complete=2 Commit=2 registrar_closed=2 buffer_reused=4
ECTX RESULTS: first.original=0x11223344 currents=0x55667788,0x99aabbcc; second.original=0x10203040
```

Known non-game payloads, all exactly 16 bytes with no NUL terminator:

| Record/frame | ASCII | Hex |
|---|---|---|
| D1 Complete | `ABCDEFGHIJKLMNOP` | `4142434445464748494a4b4c4d4e4f50` |
| D2 Complete | `PONMLKJIHGFEDCBA` | `504f4e4d4c4b4a494847464544434241` |
| D1 Commit 1 | `abcdefghijklmnop` | `6162636465666768696a6b6c6d6e6f70` |
| D1 Commit 2 | `0123456789ABCDEF` | `30313233343536373839414243444546` |

`ECTX PAYLOADS:` reports these bytes, and `ECTX STORE:` reports the exact app-private directory.
The backend's versioned `format` and `<descriptor>.ctx` files remain after normal runtime cleanup,
registrar closure and process death; descriptors are never recycled by the fixture. The app exposes
no reader/removal/reset API and never reads back or edits those records. A successful wire submission
is evidence of the backend's durable-success contract, **not an independent byte-level disk check**.
The coordinator must compare the old records' immutable bytes across an explicitly package-scoped
force-stop/relaunch on its owned emulator, and require fresh D1/D2 values rather than reuse. Do not
clear app data, uninstall, remove records or weaken initialization failures to make a repeat pass.
The registry has 511 non-recycled slots and a 64 MiB retained-record budget; each run allocates two
slots, and eventual exhaustion must fail explicitly.

The existing host CTest supplies `<build-dir>/error-context` and runs this same generated wire sequence
plus the automatic lifecycle cycle. For a direct host run, pass an explicit persistent absolute path:

```sh
android/build/lifecycle-host/pokopia_lifted_probe "$PWD/android/build/lifecycle-host/error-context"
```

Use the existing APK build/install commands above. No emulator, ADB or phone commands are run by the
builder. This extends the asset-free synthetic proof, not game context recovery, a user-facing error
reader, a console retention/removal policy or new native-phone validation.

## Historical initial runtime-core verification

On 2026-12-01, the integrated host check and migrated kernel regression cases passed. The signed **ARM64-only APK**
installed and launched successfully in a newly isolated Android 14/API 34
Google APIs **x86-64 system emulator**, using its existing `libndk_translation.so` ARM64 native bridge. Activity logs and
visible text both reported real module/stack/TLS mappings, memfd/shared aliases, wait/signal/join, TLS result 42 and guest
`0x600d`. Native app identity was UID 10192 in the `untrusted_app` SELinux domain with 4 KiB pages.
This is Android OS/app execution
through ARM translation, **not native ARM64 hardware or a physical-device test**.

The check used the existing SDK system image, a new worktree-local AVD and app data, a private ADB server/explicit
emulator serial, software graphics and no snapshots. No physical device, existing AVD, PC game setup or GPU process was
used. Build scripts do not create emulators, access devices or install anything automatically.

## Remaining boundaries

The common core compiles actual memory, production SVC dispatch/memory bootstrap, NSO/ELF loaders, NxModule registry, dispatch/ABI glue, kernel threads/wait queues,
HIPC, configuration, logger, diagnostic thread registry and gauge registry. Windows retains its existing host behavior.
Generic gauges are extracted from the Windows frame/soak sampler rather than replaced with no-op registrations.
Segment-protection errors now propagate out of loader linking instead of publishing a usable module; the host regression
forces an actual protection failure to cover this path.

POSIX registers SetHeapSize, QueryMemory, GetInfo and GetThreadPriority. The shared production priority query
resolves actual KThread metadata, including the adopted caller's pseudo handle; it does not claim console host
scheduling or priority changes. Other SVCs log/count an unknown call and return
`kNotImplemented`, not success. GetInfo title-profile and CPU-accounting dependencies explicitly return
`kNotImplemented`; Windows profiling/test-tool hooks are not ported. Unmodeled system-register accesses,
unresolved HLE imports and guest traps still fail explicitly.
No Windows SEH/APCs, guest EH/catch resume, console scheduling, native stack capture, frame/stall
profiler or full production lifecycle are claimed by this synthetic fixture. The fixture has no dynamic imports/relocations, constructors
or unwind tables, so a commercial rtld's relocations, SDK imports and startup behavior are not established by this NSO.
Adoption preserves the caller's native stack and scheduling; it does not enlarge a Java thread's stack. Guest release
must occur on that same caller. Kernel join observes logical release only and never joins/detaches the borrowed host.
Closing a guest handle cannot invalidate current context. An abandoned adoption logs an error and releases its
logical ownership at native TLS teardown; that is misuse recovery, not an asynchronous cancellation mechanism.

The current app owns full selected heap/alias/remote/stack/kernel capacities and uses a guest-created sparse memfd heap.
This does not establish a phone's address-space/SELinux/seccomp compatibility, physical-memory budget, a real 16 KiB
host, executable-memory policy elsewhere or a multi-gigabyte game heap. Independent 4 KiB changes on 16 KiB hosts
still explicitly fail. ELF/APK 16 KiB alignment is not 16 KiB guest-memory compatibility.

No full-game startup, saved-world gameplay, native ARM64 hardware runtime-core boot, GPU rendering, audio or input is established.
The full runtime CMake remains Windows-only; `android/core` is the explicit experimental subset. The prior pool-backed
fixture's ASan result is not claimed for this real fixed-address layout. Stop at this runtime-core app boot milestone.

## Historical physical-phone startup diagnosis (v0.3/v0.4)

Native USB checks use Samsung SM-S947U / QTI SM8850, Android 17/API37, 4 KiB app pages and enforcing SELinux
(`untrusted_app_34`). The v0.3 APK established that the default 4 GiB stack at `0x7c00000000` intersects Scudo.
The v0.4 APK checks the mandatory fixed windows first, instead of treating a tiny heap as full-layout compatibility.
It maps the real synthetic module at `0x7100000000` through the production loader, then tries to hold the full
12 GiB heap and 8 GiB alias VA windows, the remote region and a 64 KiB SDK-base reservation alongside the complete
selected stack/kernel regions. Those capacity reservations are uncommitted VA, not that much physical RAM.
After a successful check, the heap/alias capacity reservations are released and the actual memfd probe heap is
still only **64 KiB**. Replacement mappings remain exact/non-clobbering: a race fails explicitly.

**The mandatory heap window fails on the phone**, before selection: `[0x7800000000,0x7b00000000)` overlaps ART's
`[anon:dalvik-linear-alloc shadow map]` / `[anon:dalvik-LinearAlloc]` at `0x7a40000000..0x7ac0000000`, plus the
app's native-library mappings. Three distinct app processes and Activity recreation all return `EEXIST`.
Alias capacity, selected stack/kernel, loader linking, memfd creation and guest work are not reached on the phone.
Native JNI execution and initial ELF mapping succeed; this is neither guest boot nor a RAM/SELinux denial.

Failure logs now include the requested address/length and at most 16 relevant own-process overlapping VMAs
(range, permissions, offset, basename/anonymous label only), never memory bytes or a general maps dump.
App page size/domain are collected before initialization so failures preserve that evidence; per-app UID/category
identifiers are omitted. The Activity uses explicit black-on-white, scrollable text so diagnostics remain visible
under the phone's theme. It removes the action bar and applies system-bar/cutout insets explicitly: the phone user
confirmed the earlier report was partly hidden under the header, and the final foreground screenshot shows the failure
and app page/domain text. No phone display settings or hardware-rendering policy is changed.

`mem::layout()` is the single published stack/kernel layout. POSIX first tries the defaults, otherwise reserves
complete 4 GiB regions in actual own-process holes inside the supported guest VA, below the fixed windows.
Non-replacing mmap arbitrates snapshot races, with bounded retries; partial initialization rolls back without
publishing a layout. Internal reservations are distinct from application-requested exact mappings.
Allocator bounds, SVC stack reporting/validation, map exclusions and pointer consumers use the selected layout.
It remains stable until shutdown; Windows retains its defaults and Ctx ABI is unchanged.

Forced-collision selection, exhaustion/rollback, exact-map refusal and cleanup/reinitialization pass on the host,
as does the integrated guest boot. **Selected-layout execution is not phone-validated**, because the mandatory heap
preflight fails first. Windows-only SVC/game consumers are migrated but not part of the Android core build.
Changing only internal regions could not repair an occupied fixed heap window. V0.4 stopped at this architecture limit:
no heap relocation, smaller required capacities, address translation, ASLR/Scudo changes or destructive fixed mappings.

## Selected OS-managed layout (v0.5; no redesigned phone validation)

The preceding physical-phone results are historical v0.3/v0.4 evidence. V0.5 extends the shared layout to heap,
alias and remote VA as well as stack/kernel. Heap and region addresses originate in SetHeapSize/GetInfo; the
generated-module ABI fixes image/code addresses, not a heap base. The lifter preserves literal immediates, so
this source trace and synthetic test do **not** prove that arbitrary game code contains no baked-in data addresses.
Main/SDK/lifter and HLE addresses are unchanged; guest pointers remain identity-mapped, with no translation layer.

Initialization owns full 12 GiB heap, 8 GiB alias, 4 GiB remote and 4 GiB stack/kernel capacities simultaneously.
Heap/alias free capacity remains reserved between uses. Installing a memfd view releases only its owned slice,
then uses non-replacing exact mmap; a failure restores that reservation or explicitly poisons the backend when a
foreign winner prevents restoration. Alias unmap reacquires/coalesces capacity the same way. No released hole is
assumed to stay free. Initialization rollback/shutdown only unmaps tracked owned pieces, never a foreign winner.

The app intentionally occupies the old heap base through the real exact-mapping API, or retains an existing host
occupant when that exact reservation reports EEXIST. The host integration also exercises and preserves such an occupant.
Lifted guest stores/loads,
the runtime wait queue, TLS and HIPC use the different selected heap address passed in x0. It creates a full
**12 GiB sparse memfd heap**, committing only **64 KiB plus one host page**, and checks an alias/private view of
the end of that heap. VA capacity and sparse file size are not physical RAM consumption or a game memory budget.
The host test forces all five old bases occupied and checks disjoint full capacities, offsets, fragmentation,
cleanup and reinitialization. Host-only mmap link wrapping injects view-map failure and a real foreign winner to
verify exact restoration/poison/shutdown behavior; this instrumentation is not in the APK or runtime library.

Windows retains defaults. SVC reporting/validation, Windows write-watch and NVN pool/texture offset consumers
are source-migrated but Windows/graphics are not built or exercised by this APK; POSIX SVC dispatch, GPU import
drivers, game boot, EH and main adoption remain unported. No physical device is queried, installed or tested in
this phase. Any Android emulator execution is ARM64 through its x86-64 native bridge, not native-phone execution.

V0.5 passed two independent process starts and one same-process Activity recreation in the isolated Android 14 /
API 34 emulator: three checked boots, TLS 42 and guest result `0x600d`. The old heap was occupied and the selected
heap was `0x5d00000000`; all full managed capacities were owned together and end-of-heap views were coherent.
The installed package was ARM64 (`arm64-v8a`) executing through `libndk_translation.so` on the x86-64 emulator,
with 4096-byte app pages and `untrusted_app` SELinux domain. This is Android app-process evidence, not native
ARM64 hardware, a real 16 KiB host, graphics/GPU import or game execution. **No native-phone validation has
occurred after this redesign.** The previous phone report/APK remain unchanged historical artifacts.

## Production memory-SVC bootstrap (v0.6)

The shared core now builds the actual `svc.cpp`, `svc_memory.cpp` and `svc_info.cpp`. Generated `guest_svc`
enters that dispatcher on POSIX as on Windows; no local dispatch table or replacement memory-service handler is used.
The experimental POSIX registration is deliberately limited to SetHeapSize (`0x01`), QueryMemory (`0x06`) and
GetInfo (`0x29`). Windows retains its full groups, defaults, result/register behavior and profiling hooks.

The guest checks 22 dispatched calls: invalid heap granularity, grow to 4 MiB, shrink to 2 MiB, oversized rejection;
selected heap/alias/stack/remote bases and full capacities, disjoint bounds inside 39-bit VA; active heap,
newly freed tail and stack VM records; invalid/read-only query outputs and out-of-domain addresses; invalid GetInfo
subtype, unavailable title-profile information, and an unregistered MapPhysicalMemory call. It checks zero-extended
result registers, outputs/retained arguments and QueryMemory's 0x28-byte metadata/PageInfo. The driver cross-checks
reported regions through a shared heap alias and the real SVC counters, then retains the IPC/TLS/wait/join checks.

SetHeapSize creates full sparse 12 GiB backing, with 2 MiB logically committed at completion. This is not RSS or a
phone/game memory budget. The old heap remains occupied and must not be returned. The old host-only heap bootstrap
and APK end-of-12-GiB private-view probe are replaced, not retained as another bootstrap path; full-capacity/tail-view
regressions remain in the existing memory probe.

Unregistered calls explicitly log/count and return `0x4201`. GetInfo's title-profile/program-id and host CPU-time
dependencies return `0x4201` on POSIX instead of fabricated metadata. Other existing pure GetInfo cases retain
their documented runtime choices. POSIX QueryMemory requires a mapped guest output with writable VM metadata and
a queried address inside the supported guest domain; invalid cases return `0xCC01`. Windows paths are unchanged
but not built or run here. This is a core memory/bootstrap slice, not thread/IPC SVCs, permission/attribute or
shared/physical-memory services, OS IPC routing, game boot, graphics, audio or guest EH.

The final v0.6 APK passed two cold process starts and one same-process Activity recreation in the isolated
Android 14/API 34 emulator, with 22 checked SVCs per boot, TLS 42 and guest result `0x600d`. It is an ARM64 package
using `libndk_translation.so` on x86-64, with 4096-byte app pages and `untrusted_app` domain, not native ARM64 hardware.
The one unknown call per run is the intentional unsupported MapPhysicalMemory check, not an unexplained boot failure.
**No native-phone validation after the layout redesign or memory-SVC integration.** Historical phone evidence is preserved separately.

## Production NSO loader and adopted guest main (v0.7)

The APK now builds, lifts and embeds the same handcrafted **NSO0**, with three LZ4-compressed segments, MOD0,
dynamic symbols and a branch at module offset zero. The production NSO decoder feeds the production ELF loader;
the generated NxModule registers two functions / 330 lifted instructions with no reported untranslated operations.
The former APK static-ELF/PT_TLS/created-worker bootstrap is replaced, not retained as a second path.

JNI runs on a Java-owned background thread. That exact caller is adopted, receives its kernel handle/TLS/context,
enters with x0=0/x1=the handle and releases its own guest ownership on return. No replacement pthread is created by
adoption. A separate host controller exercises the existing address wait/signal and logical thread-completion wait.
The released caller stays alive to join that controller and return through JNI; the Activity renders the result on
the UI thread and ignores callbacks for destroyed instances. This is a bounded proof lifecycle, not full game lifecycle.

The final v0.7 APK passes two independent cold app-process starts and one same-process CLEAR_TOP Activity recreation
in the isolated Android 14/API34 x86-64 emulator using `libndk_translation.so`. App-only logs confirm the adopted
caller is not Android's UI/process-main thread. Every run retains all 22 memory-SVC checks, TLS42, shared heap/IPC
checks and guest result `0x600d`. App pages are 4096 bytes in the `untrusted_app` SELinux domain. The host fixture
also rejects truncated/corrupt-compressed NSOs and repeats initialization; kernel regressions cover ownership,
release, closed handles, borrowed poll joins and native worker TLS cleanup. Windows code paths are unchanged but
not built here. No physical device or private real-game input was accessed for this milestone.

This NSO has **no dynamic imports/relocations or SDK initialization**. Guest code initializes its own synthetic TLS
test field; there is no invented NSO PT_TLS template. It does not execute commercial rtld relocation/callbacks,
SDK TLS startup, guest EH, OS IPC routing or additional SVCs. The separate real-game offline inventory/archive is
not an input to this APK and must never be embedded or published.

## Shared-core hook and guest-EH support

The shared Android core now includes the real hook registry and complete existing guest unwind/typeinfo/catch-call
providers. POSIX termination flushes diagnostics and exits immediately with status 134; the Windows termination
path is unchanged. Diagnostic string lifetimes finish before catch-frame longjmp. This does not turn the synthetic
NSO above into an EH/SDK or game-bootstrap fixture.

The existing asset-free hook/EH tests can be run directly against this core, without discovering project/game paths:

```sh
cmake -S android/core/tests -B android/build/core-eh-host -G Ninja
cmake --build android/build/core-eh-host -j 2
ctest --test-dir android/build/core-eh-host --output-on-failure
```

For Android ARM64, configure the same source with the existing NDK toolchain, `ANDROID_ABI=arm64-v8a`,
`ANDROID_PLATFORM=android-26` and `CMAKE_EXE_LINKER_FLAGS=-static`, then run
`qemu-aarch64-static android/build/core-eh-ndk/nxrt_posix_core_tests --all`.
All 52 cases pass on host and Android Bionic/QEMU: real guest catch/cleanup/register restoration, ABI3 imported
types/specifications, hook chains/concurrency, thread-local catch frames, dispatch bookkeeping and POSIX exit status.
Header autodetection/what() fixtures use actual guest-owned memory rather than arbitrary host allocations.
QEMU is not Android app/SELinux or native-phone EH evidence. Forced unwind/thread cancellation remains unsupported;
guest longjmp must not skip nontrivial host C++ automatic-object lifetimes in HLE callbacks.
