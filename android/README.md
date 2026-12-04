# Native Android component experiment

This directory contains an asset-free **runtime component proof** and a
[combined installable synthetic APK](app/README.md), not an Android game port.
The [NDK kernel worker proof](kernel_threads/README.md) separately exercises the real thread/wait/signal/join APIs.
The component probe compiles the existing `runtime/src/ipc/hipc.cpp` unchanged: the Horizon
IPC wire encoder/decoder used by the runtime. It does not use Wine, proprietary
assets, generated game code, or a substitute hello-world implementation.
The memory target implements the real `nxrt::mem` API using Android/Linux virtual memory.

The separate [external-input packager](private/README.md) can build an experimental
ARM64 APK from explicitly supplied user-owned NSOs and a genuine external
embedding. It supplies no default game launcher or game data, and packaging is
not evidence of game startup.

The [production NVN/Vulkan target](graphics/README.md) also builds the real
guest entrypoints, command replay, pipelines and native-window presentation.
Its asset-free proof exercises actual clear/readback, buffer shadow-copy
writeback, event atomics and presentation; it is not a game-startup proof.
Device queries are capped to measured, enabled capabilities and implemented
replay limits. Missing POSIX entrypoints fail closed, but registration alone
does not prove every operation in a registered function is supported.

The opt-in production core also exposes the existing parental-control factory
aliases with process-local initialization, not accepted-and-ignored policy
controls. `register_time_user_service()` registers only read-only `time:u`,
backed by actual host UTC and monotonic clocks. This port explicitly supports
UTC calendar rules only; a different configured zone fails registration rather
than silently substituting UTC. No firmware timezone database is accessed.

POSIX `register_aoc_service(AddOnContentInventory::Empty)` explicitly selects an
empty, never-mounted add-on inventory as **port/user policy**, not recovered
Horizon semantics or discovered game metadata. Under that policy only, AOC50
answers no known mounted-content error and count/list queries return zero
without writing an output array. Default `Unknown` refuses those queries.
The selection is scoped to each registration; it can be replaced without
silently changing existing sessions. Add-on prepare/mount/unmount operations
remain refused, and no content opening, purchase, ownership or save support is
enabled. Windows retains its existing behavior. An embedding must make and
document the explicit choice rather than infer it from missing host features.

The initialized POSIX account client can retain the existing configured virtual
launch user through command101 and read its profile through command5/GetBase1.
Only that UID is admitted; absent/unknown users and uninitialized clients fail.
It reuses the deliberate upstream offline model: UID/nickname and fixed profile
timestamp are virtual port metadata, not imported Nintendo identity. Manager
availability is local; its account ID is the upstream UID-XOR offline identifier,
not an authenticated Nintendo ID. Token loads report
`NetworkServiceAccountRegistrationRequired`; token/license async contexts are
really complete with an offline failure, and no online license is returned.
Profile images are empty; Get's virtual UserData output uses checked owned-page
copies. User lists, account writes and saves remain refused. See upstream
`runtime/docs/IPC_ANSWERS.md` and `runtime/src/services/acc.cpp`; these are selected
documented answers, not blanket unknown-command success.

POSIX service shared memory uses owned memfd backing with coherent, independently
unmapped guest views (`MapSharedMemory`/`UnmapSharedMemory`), a stable server
primary, and actual host page protections. Clock views are read-only; invalid
permissions, ownership, size and occupied destinations fail explicitly. Backing
is retained until memory-backend shutdown, bounded by `kKernelSize` in aggregate.
The portable permission SVCs also enforce module-data permission locks and report
their exact subranges through QueryMemory. Unsupported cache-attribute policies
remain explicit errors. Windows retains its existing shared-view behavior.

POSIX applet `SetTerminateResult` retains the full Result as process-owned
state, exposed by `amctl::termination_result()` for guest-termination reporting.
It is a configured result, not an immediate exit request or evidence of failure.
Unset and ResultSuccess are distinct; closing the IPC session does not erase it.
This setting does not itself implement process exit or publish/upload diagnostics.

POSIX `SetRestartMessageEnabled` controls the real resume notification
subscription, not process relaunch. Only an enabled subscription queues
`AppletMessage_Resume` (16) when cooperative suspension ends; disabling it
does not prevent the actual resume, and a fresh process resets the flag.

POSIX exit control requires an embedding-installed own-process termination
provider. Without it, AM `Exit`/`LockExit`/`UnlockExit` are unsupported and
`ExitProcess` is not registered. Explicit guest AM `Exit` and SVC `ExitProcess`
terminate voluntarily, bypassing host-exit deferral. An explicit host quit while
locked queues `AppletMessage_ExitRequest` (4) once and starts one monotonic
15-second deadline. Unlocking ends the grace period; repeated requests or
relocking cannot extend it. Locking alone never requests termination. The
controller uses a lock setting, not an invented nesting counter.

The Android embedding installs a real `_Exit` provider and an explicit Quit
action. Its watchdog is independent of guest suspension/waits; best-effort
Activity finish runs separately and cannot delay process termination. Guest
cleanup belongs in the exit-message grace period: the controller does not join
guest threads or promise a final Java callback before forced termination.
Ordinary Activity recreation/destruction is not treated as an exit request.
Android force-stop and low-memory kills remain non-interceptable.

POSIX AM and opt-in `register_power_service()` share requested performance
state. AM and APM CPU boost accept Normal/FastLoad/Type2 (0/1/2). The current
SDK's OE mode1 translates to application boost2, unlike the older libnx
AM0/1-only note; rejecting2 caused a genuine SDK abort. FastLoad selects virtual docked/handheld configurations
`0x92220009`/`0x9222000a`, Type2 selects `0x9222000b`/`0x9222000c`, and cancel
restores the retained per-mode base profiles. AM current-configuration and
APM per-mode/current getters use the same effective state. Mode, profile and
overclock-request setters validate and retain their inputs; these are virtual
requested settings, **not Android clock changes or measured performance**.
There is no Android PerformanceHint integration or battery/PSM provider.
The [public libnx APM declarations](https://github.com/switchbrew/libnx/blob/master/nx/include/switch/services/apm.h)
and [performance configuration table](https://switchbrew.org/wiki/APM_services)
describe the boost values and profiles; the effective-profile override is this
backend's explicit virtual policy, not hardware telemetry.

Operation/performance-mode subscriptions emit messages 30/31 only on actual
transitions; repeated docking does not duplicate them. The default-resolution
event signals when that virtual resolution changes. Startup-logo message 95
is queued once after subscription (there is no host startup logo), and
`NotifyRunning` retains the application-running state.
ApplicationFunctions210 now returns a readable manual
operation-mode cache refresh event, driven by actual virtual dock/handheld
transitions independently of the separate message30 subscription. The SDK
initializes its cache with the real mode, then polls/clears this event before
refreshing; the descriptive command name is not an official SDK export.
Old event generations do not subscribe to a new applet state after reset.
Other missing producers
remain named failures: enabling configuration-change notifications, APM
performance events, host sleep/button arbitration, capture/VI/VR, save
extension, identity and external notification events are not simulated with
inert handles or success-only setters. Disabling an unavailable subscription
or capture control can succeed when it is already disabled. Configuration
notification delivery is not assigned a guessed message ID: 32 is CEC standby,
not performance configuration. Switch 2 `IPerformanceFunctions` implements the
two established Boolean overclock-request methods: command 0 has no input and
returns one byte; command 1 takes one Boolean byte and has no output payload.
They share the same process-owned request flag as APM, not a second per-session
copy or physical Android clock control. Unknown methods still fail explicitly.
This is a bounded applet/performance implementation, not exhaustive SDK
interface coverage.

Five evidenced Switch 2 self-controller capture/sharing controls accept only
an idempotent Boolean disable: recording, sharing and copyright layers, RTC
screen-sharing audio and stream-play mirroring audio. None of those producers
exists in this backend. Enabling or malformed input fails by name; command2402
remains unsupported because its two-Boolean wire shape does not establish
its meaning. The initial capture/sharing queries remain disabled consistently.

Graphics-scale notification command1050 retains a validated Boolean
subscription. The embedding's `amctl::set_graphics_scale(10/20/30)` changes
the virtual quality policy, updates the shared command10 getter and queues
the evidenced applet message300 only on an actual subscribed transition.
The response contains the client's 12-byte parameter shape; the two legacy
trailing zero words are retained, not newly assigned undocumented meanings.
This does not resize Android surfaces or claim physical GPU scaling control.

The embedding can bind AM `GetGpuErrorDetectedSystemEvent` to the real Vulkan
Device-loss producer using `android/graphics/gpu_error_events.h`. Acquisitions
without an active source fail explicitly; healthy Devices produce unsignaled
readable manual-clear events and actual device loss latches them. Surface
loss and unsupported operations do not stand in for GPU faults. GPU-abort
delay control and `OpenMyGpuErrorHandler` remain unavailable.

`register_language_settings_service()` opts into only the read-only `set`
language/region commands 0–6, using the configured virtual application profile.
Language-code output is capped to 15/18 entries and copied while holding the
POSIX memory lock after validating owned, committed writable pages. Invalid
arguments or output mappings fail rather than touching host memory. No
`set:sys` registration, fabricated firmware or device identity is included.

`GetGraphicsSupervisor` remains explicitly unavailable on POSIX. The native
NVN renderer does not implement the console GraphicsSupervisor protocol.
A host-SDK adapter must preserve allocator callbacks and establish its actual
driver consumers; a ready swapchain alone is not guest graphics readiness.
The legacy Windows fake session, driver object and initialized-flag stand-ins
must not be enabled to bypass this boundary.
More generally, POSIX service acquisition refuses missing or placeholder
providers instead of returning successful dummy sessions. Failed factories
report a resource error. `ipc.stub_result=0` cannot turn unsupported commands
into successful replies; that legacy diagnostic override remains Windows-only.
The portable `csrng` service uses actual host-kernel randomness on POSIX,
including Android API26, and reports invalid output memory or entropy-source
failures rather than substituting a seeded or zero stream. Windows retains
its existing BCrypt/test-replay path.
The portable event SVC group supports genuine paired-event creation, writable
signaling, clearing, atomic readable reset and synchronization cancellation.
Allocation failures do not strand the handle-table lock or leak a half-pair.
The system-tick query uses the existing production clock. Wait deadlines saturate
instead of overflowing. The current-processor query lacks a POSIX scheduler
provider. POSIX `ArbitrateLock`/`ArbitrateUnlock` use short atomic accesses
under the owned-page lock, with fresh permission checks after parking.
Waiters retain real owner/thread objects and transfer to the selected owner,
even when the handover write fails. A lost-race word comparison precedes owner
validation; tags are stored verbatim and pseudo owner handles are rejected.
Owner exit wakes its queued waiters with `InvalidState` without rewriting
the word. Late arrivals against an already-exited owner are explicitly refused
with `InvalidState` (the hardware behavior for that exceptional race remains
unconfirmed). Effective guest priorities inherit transitively for handover
ordering and `GetThreadPriority`; native POSIX scheduling is unchanged.
Equal-priority waiters currently use FIFO, pending firmer protocol evidence.
Checked process-key1C/1D share the retained-owner mutex queues. Release,
key publication and enqueue are serialized; signaling atomically reacquires
the mutex or transfers the waiter to its real owner with priority donation.
Timeouts remove either kind of wait without reacquiring; the SDK relocks.
Keys are aligned down, nonpositive signal counts broadcast, and the optional
userspace hint writes deliberately tolerate inaccessible keys, with a warning,
as the kernel protocol specifies. Zero timeout still publishes/releases;
positive sub-tick timeouts follow the console's saturated-deadline behavior.
CV release wakes an existing mutex waiter successfully even if its later
release write fails, unlike ArbitrateUnlock's fault result for both callers.
Address-arbitration34/35 remain unavailable: the legacy algorithms lack
permission-checked atomic access. Stable-memory tests do not justify enabling them.

`register_account_service()` separately opts into process-client initialization
on `acc:u0` (100/140/160), requiring its PID descriptor and placeholder.
Sessions share initialized state within that registration; re-registration
creates a fresh generation. This does not register `acc:u1`, manufacture
users/network IDs, discard thumbnails successfully, or open any saves.
After initialization, GetUserExistence1 takes one checked16-byte Uid and
answers upstream's bool: true only for the configured launch user, false
for null or any other Uid (no InvalidUserId/UserNotExist error, unlike5/101).
PID, buffers, handles or interfaces are refused; other queries stay unavailable.
Account-switch-lock150 uses only the optional explicit policy passed to
registration, after initialization. The default is unknown and explicitly
refused, not the inherited Windows hard-coded false. An embedding may supply
authoritative application metadata or a documented, explicitly selected
port/user setting; it must distinguish those sources. A local backend's
inability to switch users does not establish the application's policy.

The private startup proof is configured to pass `false` (unlocked) at the
user's explicit choice. This is **port/user configuration, not game metadata**;
no `control.nacp` was supplied or read. Its build setting
`PKP_PORT_ACCOUNT_SWITCH_LOCK` accepts `unknown` (fresh-build default),
`unlocked` and `locked`; the selected proof build explicitly uses `unlocked`.
An authoritative input can later replace that configured value through the
same optional registration argument. Leaving it unconfigured still refuses150.
This setting does not enable account, profile, network or save operations.

`register_romfs_service(absolute_directory)` opts into read-only `fsp-srv`.
It reuses the production virtual RomFS tables and reads source files on demand,
without copying a full image or writing into the source. The SDK can use its
own `MountRom` parser through `OpenDataStorageByCurrentProcess` and actual
`IStorage` size/read operations. `SetCurrentProcess` validates the zero inline
placeholder and the send-PID descriptor, binding that service instance to the
single emulated process. Domain objects and cloned sessions retain that state;
zero in the PID slot alone is not evidence that the descriptor is absent.
POSIX reads use rooted descriptors, reject symlinks/special files and report
truncation/I/O failures. Linux/Android ancestor traversal uses search-only
handles; the source itself must remain readable, but app-private roots do not
require listing protected parents such as Android's `/data`.
Access-log queries report the real disabled policy;
setting mode zero is idempotent, while enabled destinations fail explicitly.
Both require the initialized process session. By default, saves, writable
filesystems, indexed/other-program mounts and `OperateRange` remain explicitly
unsupported; the Windows service registrations are unchanged. Registration scans the named
tree, so callers must obtain access authorization before invoking it with real
assets. No ROMFS is bundled in either APK or automatically loaded on a phone.

Save access is a separate opt-in. The default `register_am()` and
`register_romfs_service(dir)` keep no save access: AM EnsureSaveData20 is
NotImplemented and `fsp-srv`51 stays unregistered. An embedding may call
`open_save_namespace(absolute_root, mode, &error)` and pass the same returned
handle to `register_am(saves)` and `register_romfs_service(dir, saves)`.
Only the caller names the root. There is no environment, desktop or user-directory
discovery, and no import. The namespace binds the already-configured
`services::profile()` title (save owner or program id), launch UID and
`account_save_size`/journal; it never changes that identity.
- `CreateNew` atomically `mkdir`s a fresh0700 root, rejecting any existing
  path; its parent must already exist without symlinks. It takes an exclusive
  `flock` lock file and durably publishes exact identity metadata. The account
  bundle itself is only created by EnsureSaveData.
- `ReopenSelected` opens only that same root. It requires the same lock to be
  free and metadata that regenerates byte-for-byte. Any other title/UID,
  malformed or unfinished state, unknown entries, symlinks, non-private modes or
  a size outside1..256MiB fail closed. A mid-creation failure is not rolled back;
  it leaves the root unopenable, never silently adopted.
- The handle owns the lock for its lifetime, together with any live filesystem.

With a namespace, EnsureSaveData20 (16B UID, no PID/buffers/handles/objects)
creates or checks the configured user's durable empty account bundle. It then
returns upstream's required size `u64 0`; real I/O errors propagate. A null or
other UID is InvalidArgument, a deviation from upstream, which creates a save
for any UID. While a save is mounted, Ensure succeeds only if the live store has
no indeterminate commit, its root passes the same safety inspection as reopen
(no leftover pending bundle or unknown entries) and the committed bundle is
still present. Uncommitted live changes remain valid. `fsp-srv`51 (initialized
session, ≥0x48B, no descriptors) mounts only the source-established selector:
space1 (user), type1 (account), appid0 or the current program, the configured
UID, system id0, rank0 (primary) and index0.
- SD-card spaces2/4 return upstream's SdCardNoDevice. Every other space
  (system, temporary, proper-system, safe-mode, unknown) is NotImplemented.
  Upstream's key ignores the space, but the namespace does not alias other
  spaces to the user save.
- Other types return NotImplemented; upstream auto-creates device saves.
- Other users or programs, or a nonzero system id, rank or index, return
  TargetNotFound. Upstream's `account/<uid>` key ignores those three fields and
  would alias them to the same save; the port treats them as distinct, absent
  saves instead.
- Mount never auto-creates, a deviation from upstream PC open-time creation that
  the observed Ensure→mount order makes unnecessary.
Concurrent mounts share one live store, like upstream's weak volume. Writes
become durable only on IFileSystem Commit (an atomic pending→bundle rename plus
fsync). Dropping the last mount discards uncommitted changes. The store reuses
the hardened synthetic bundle engine, which keeps the whole bundle in memory
and rewrites it per commit. Journal size is recorded, not enforced, as
upstream. Its entry limit is4096. CreateFile rejects nonzero options.
IFileSystem commands beyond13, IFile5/6 and every other `fsp-srv` save command
remain refused because none is source-established after this mount.
These rules are only exercised by owned synthetic fixtures. Real guest save
creation and reopen in a selected namespace are an integration milestone, not
established by these tests.

The probe checks every existing independent fixture in
`runtime/tests/data/hipc_vectors.h`: decoded fields, byte-for-byte encoding,
every truncated input prefix, undersized output, and a descriptor address outside
the guest wire format's range. Descriptor addresses are treated as numbers, never
dereferenced. The Windows-only runtime build is deliberately not enabled or
silently stubbed out.

## Build and run

Use an existing Android NDK installation. No system configuration changes,
SDK licence acceptance, downloads, device installation, or device access are
performed automatically. Build output stays in ignored `build/` directories.

```sh
cmake -S android -B android/build/arm64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 \
  -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release
cmake --build android/build/arm64 --target pokopia_hipc_probe
file android/build/arm64/pokopia_hipc_probe
```

Only after explicitly selecting an authorized device, substitute its serial below.
This pushes one executable to a dedicated scratch directory; it does not touch
game installations or saves. A successful cross-build is **not** device execution.

```sh
adb -s SERIAL shell mkdir -p /data/local/tmp/pokopia-component
adb -s SERIAL push android/build/arm64/pokopia_hipc_probe /data/local/tmp/pokopia-component/
adb -s SERIAL shell chmod 700 /data/local/tmp/pokopia-component/pokopia_hipc_probe
adb -s SERIAL shell /data/local/tmp/pokopia-component/pokopia_hipc_probe
```

The same source can be checked on the Linux development host:

```sh
cmake -S android -B android/build/host -G Ninja \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build android/build/host
ctest --test-dir android/build/host --output-on-failure
```

For an asset-free CPU execution check without a phone, build a second executable
against the NDK's static Bionic libraries and run it using an existing QEMU:

```sh
cmake -S android -B android/build/arm64-static -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 \
  -DANDROID_STL=c++_static -DCMAKE_EXE_LINKER_FLAGS=-static \
  -DCMAKE_BUILD_TYPE=Release
cmake --build android/build/arm64-static
qemu-aarch64-static android/build/arm64-static/pokopia_hipc_probe
```

This is **Linux user-mode CPU/syscall emulation**, not an Android OS, emulator,
Activity or phone. It cannot validate Android lifecycle, SELinux, system linker,
GPU drivers or app sandbox behavior. Keep the normal dynamically linked Android
build as the device deployment candidate.

Verified on 2026-12-01: host Clang 23 build and CTest passed; NDK r28b
(28.1.13356709) built both Android ARM64 variants; the static Android executable
passed all 19 fixtures under QEMU user mode. The normal executable requests
`/system/bin/linker64`, depends on Android `libc.so`, `libm.so` and `libdl.so`,
and has 16 KiB-aligned ELF load segments. No device was selected or accessed.

## Guest virtual-memory backend

`nxrt_posix_memory` compiles `runtime/src/mem/memory_posix.cpp`, an alternative
implementation of `runtime/include/nxrt/memory.h`. Windows continues to use its
`memory.cpp` with its existing fixed defaults; the new implementation is empty when compiled on Windows.
The full runtime's Windows-only build guard has **not** been removed. The probe
links a standalone stderr adapter for the runtime's logging API, not the Windows
logger, configuration, gauges or write-watch implementation.

```sh
cmake --build android/build/host --target pokopia_memory_probe
ctest --test-dir android/build/host -R android_guest_memory --output-on-failure
cmake --build android/build/arm64 --target pokopia_memory_probe
cmake --build android/build/arm64-static --target pokopia_memory_probe
qemu-aarch64-static android/build/arm64-static/pokopia_memory_probe
```

Use the configuration commands above first. The static variant remains a QEMU
user-mode check, not an Android OS test. No memory probe is installed or run on a
device automatically. Its fault checks use forked children and signal handlers;
the executable's test harness is not an Android Activity/JNI entrypoint.

The backend uses:

- Non-replacing `mmap` fixed reservations with returned-address verification,
  including on older kernels that ignore `MAP_FIXED_NOREPLACE`. It never uses
  destructive `MAP_FIXED` or substitutes a different application-requested guest address.
- One `mem::layout()` for OS-managed heap/alias/remote/stack/kernel bases. POSIX keeps defaults when available,
  otherwise chooses full capacities in own-process holes inside guest VA below the fixed image/HLE band. Selection retries racing
  collisions non-destructively, rolls back partial failures and publishes only a completed layout.
  Caller-requested exact mappings do not relocate, and cannot release an internal reservation.
  The selected layout is stable until shutdown; Windows retains its defaults.
- Full heap/alias capacity is owned even before backing/view creation. View mapping splits an owned capacity span,
  releases just that slice and reacquires it with exact non-replacing mmap; failure/unmap restores/coalesces the
  reservation. A foreign winner is never overwritten or unmapped: restoration failure poisons the backend for shutdown.
- `mprotect` for commitment/protection, and `MADV_DONTNEED` for anonymous
  decommit (recommit reads zeros). Range validation precedes changes; failures
  trigger protection rollback. A failed rollback poisons the backend until
  shutdown rather than reporting usable mappings.
- A sparse `memfd_create`/`ftruncate` backing object and `MAP_SHARED` views for the
  heap, aliases and GPU-private views. First commitment is visible across views;
  heap decommit hides the primary view but preserves alias contents, matching the
  existing Windows backend. Logical heap-commit accounting is not physical RSS.
- Checked guest-4-KiB span rounding, followed by host-page alignment checks.
  **Independent 4 KiB protection/commit/decommit on a 16 KiB host is unsupported
  and rejected**, never silently widened. Kernel bump allocations use whole host
  pages. Guest VM metadata still describes guest-sized ranges, not new OS mappings.

Verified on 2026-12-01: ten memory test groups pass on the 4 KiB Linux host; nine compile with the NDK
(the mmap fault wrapper is host-only). Seven groups ran under QEMU before the selected-layout redesign;
the redesign has not been rerun under QEMU. The current suite covers all-five-default
collisions, full-capacity/coherent end offsets, fragment coalescing, exhaustion/partial rollback and deterministic map-failure/foreign-race checks.
The latter uses host-only link wrapping; the runtime library/APK contain no fault hooks. Tests use actual
read/write faults, reject overlapping/foreign mappings without clobbering them,
check anonymous discard, heap/alias/private-view coherence and cleanup, init
rollback, range overflow, alignment, and kernel allocation. Main/SDK/remote,
full 4 GiB stack/kernel regions and a sparse **12 GiB heap** coexist at the real
guest addresses, with first/last heap pages and an end-of-heap alias exercised.
The 16 KiB span policy is modeled in focused tests; no real 16 KiB kernel/device
has been tested.

Deliberate limitations: mutations must lie inside one owned mapping; `is_mapped`
only recognizes mappings this backend owns, not arbitrary host allocations or
external `mprotect` changes. Automatic alias allocation avoids known owned ranges
but fails on its first foreign collision instead of scanning the whole region;
an explicit free target may be supplied. A zero `Config::heap_reserve` selects
the Pokopia/Switch-2 maximum (12 GiB), not an INI setting. Shutdown requires the
guest's users of these mappings to have stopped.

Android kernel/SELinux/seccomp permission to create memfds, map these fixed
addresses and use requested executable protections remains device-dependent.
Returned syscall errors are logged; a device's seccomp policy may instead
terminate a forbidden syscall. There is no anonymous-copy alias fallback.
Linux overcommit/sparse mappings do not guarantee that a phone can physically
back or keep resident the game's allocations. The current module loader's
4 KiB segment changes and the Windows page write tracker cannot simply be used
on a 16 KiB phone. These are host-memory milestones, not game compatibility.

## Cooperative guest lifecycle

The POSIX core tracks adopted callers and native guest workers through
Running, SuspendRequested and Suspended generations. Suspension is acknowledged
only after every participant has parked or entered an audited, lock-free kernel
wait. Resumption gates a completed wait before it reacquires kernel locks or
returns to guest code, preserving its actual result. Service events are atomic,
and wake generations prevent a notification between unlocking and sleeping from
being lost.

Generated modules must use `GUEST_CHECKPOINTS` / `--guest-checkpoints` and register
their linked version-one `_lifecycle` marker before AM enables suspension policy.
Entry/resume points, branch targets and bounded instruction intervals poll without
changing Ctx or exclusive-monitor state; a blocking poll preserves the host FP
environment. Uninstrumented modules cannot be added once this policy is required.
See [generator documentation](../recomp/README.md).

SVC, IPC, HLE and hook boundaries defer parking while native work is protected.
Reentrant guest polls cannot park a callback holding a host lock. Declare a
`lifecycle::Boundary` before subsystem locals so its exit checkpoint runs only
after their locks and replies drain. Only the audited outer SVC wait may become
quiescent. Guest EH explicitly restores lifecycle bookkeeping and rejects an
unwind across protected host frames rather than silently abandoning their locks.
An undrained callback leaves suspension pending, never falsely acknowledged.

AM records command 13's supported flag combinations and command 16's independent
out-of-focus policy. Actual Activity resume, window-focus and surface state
distinguish Home/Sleep from a transient focus loss. UI callbacks enqueue immutable
snapshots on a dedicated control executor; neither AM locks nor suspension
acknowledgements block the UI. The asset-free app exercises an instrumented
no-SVC indirect loop through real Activity background/resume. Resume snapshots
`hasWindowFocus()` because Activity recreation can preserve a focused window
without another focus-change callback. This is not Android
graphics/audio lifecycle support or evidence of gameplay.

## Remaining boundaries

`core/CMakeLists.txt` now consolidates the implemented subset as `nxrt_android_core` and `nxrt_posix_memory`.
The [existing synthetic APK](app/README.md) uses real compressed NSO/ELF loading, module/function registration, caller-thread adoption,
diagnostic context, fixed guest mappings and a memfd-backed coherent heap alias in an actual Android app process.
Its guest obtains that heap through the production SetHeapSize SVC and checks GetInfo/QueryMemory
through production dispatch. The POSIX subset also includes production IPC,
thread ID/priority queries, creation/start/exit, handle closure, core-mask application and synchronization waits;
remaining calls return explicit unsupported results. Console scheduling priorities
remain unsupported. The host no longer supplies a heap pointer or directly creates the guest heap.
QueryMemory reports Horizon's terminal inaccessible region for addresses outside
the guest VA: its base is the VA end and its unsigned size wraps back to zero.
This is metadata, not permission to map or dereference a high host address;
invalid or unwritable output pointers still fail. The contract follows
[Atmosphere's QueryInfo](https://github.com/Atmosphere-NX/Atmosphere/blob/master/libraries/libmesosphere/source/kern_k_page_table_base.cpp).

The initial capture/recording and RTC-sharing queries report disabled on POSIX:
there is no capture/sharing producer, and enabling controls remain unsupported.
The production add-on service is shared with Windows through `services/aoc.cpp`.
Its isolated inventory contains no mounted add-on content or purchases; real
count/list and event handles work, but POSIX preparation/mount controls return
explicit unsupported errors rather than pretending to mount content. It does
not inspect another installation or acquire DLC.

The portable error-context writer is opt-in through
`services::register_error_context_service(absolute_app_private_directory)`;
initialization failure must stop the embedding, not select the old drop-only
provider in `misc.cpp`. The APK supplies `getFilesDir()/error-context` and
disables Android backups. There is no upload or shared/external-storage path.

This is an **Android-port retention policy, not recovered Horizon expiry or
removal semantics**. Complete retains its original Result and serialized
payload independently of its registrar and caller buffer. Commit retains
ordered incremental payloads and the verified three-u32 metadata
(descriptor, initial-original Result, current Result). References to any
original/current Result already retained for that descriptor are accepted,
matching on the SDK's lower22 Result bits while preserving all32 submitted
bits. Historical references are not expired; an unknown descriptor/Result
pair fails. Reader/removal operations and other unknown commands remain
unsupported.

Descriptors1..511 are never recycled, and committed records have a64MiB
aggregate budget. Exhaustion, allocation or I/O failure returns an explicit
nonzero Result; data is never truncated or silently dropped. These are port
resource limits/errors, not a claim about exact Horizon failure codes.
Records have a versioned little-endian envelope, ordered length-prefixed
submissions and a corruption checksum; guest payload bytes remain opaque.
The owner-private directory is locked against concurrent writers. Updates
write and fsync a private staging file, atomically publish it, then fsync the
directory before returning success. Fresh processes reload committed records.
Generic runtime resets do not erase them; unknown/corrupt formats or records
fail closed rather than becoming an empty registry. Unpublished crash staging
files are retained separately, not treated as committed descriptors.

Focused host and Android ARM64/Bionic IPC checks cover wire errors, retained
payloads, registrar closure, reopen, failed publication, corruption/version
rejection and slot exhaustion. Actual Android force-stop/relaunch checks
allocated descriptors1,2 then3,4, verified prior record bytes unchanged, and
independently checked initial plus ordered Commit payloads/metadata. The same
asset-free process still passes the generated no-SVC loop pause/resume check.
This does not establish a system reader, reporting UI, game entry or gameplay.
The [kernel regression fixture](kernel_threads/README.md) reuses the same core instead of its former memory/TLS,
dispatch, diagnostics and logging stand-ins. This is a runtime-core boot milestone, not game boot.
V0.7 starts a handcrafted NSO at offset zero with x0=0/x1=the real adopted handle on a Java-owned background thread.
Same-thread release clears context/diagnostics without terminating that caller; the UI is not blocked by JNI work.
This fixture is still host-linked and does not implement a commercial rtld's dynamic relocation/SDK startup.

The historical v0.4 native physical-phone check was **blocked**, despite the earlier emulator result. On SM-S947U / Android 17,
v0.3 found the default stack colliding with Scudo. V0.4's full mandatory fixed-window preflight finds the
12 GiB heap `[0x7800000000,0x7b00000000)` occupied by ART LinearAlloc/shadow and native-library mappings,
consistently across repeated processes and Activity recreation. The real synthetic ELF maps at its required address,
but selected stack/kernel initialization, memfd heap, linking and guest work are not reached.
Selected stack/kernel regions alone could not resolve that fixed heap contract. This was a VA collision, not a physical-RAM
budget or SELinux denial. V0.5 subsequently makes OS-managed heap/alias/remote addresses selectable as documented
in the app README; **there has been no native-phone validation after that redesign**.

Those are historical v0.4 results. The v0.5 development phase treats OS-provided heap/alias/remote bases as selected
runtime conventions, migrates reporting/range/offset consumers and keeps fixed image/HLE addresses unchanged.
It preserves every full capacity and uses actual lifted accesses through a nondefault heap pointer. The phone is
not accessed in this phase; no native-phone validation is claimed after the redesign. See the app README for
owned-capacity transitions, the full sparse heap's small committed footprint and source-only Windows/graphics limits.

| Area | Source evidence and required work |
|---|---|
| Runtime host | `runtime/CMakeLists.txt` still rejects non-Windows builds. `android/core` is an explicit portable production subset, not the full runtime, loader/OS startup or game boot. |
| Guest memory | Experimental `memory_posix.cpp` now implements the API with exact mappings and coherent aliases. Real Android policy/address-space compatibility and independent 4 KiB pages on 16 KiB hosts remain blockers; Windows write-watch is not ported. |
| Threads and diagnostics | Owned pthread workers and borrowed caller adoption, kernel queues, TLS, diagnostic metadata and the cooperative gate run in the app core. Borrowed-thread join waits for logical release only. Console scheduling and crash capture/profiling remain unported. |
| Graphics | Production Vulkan 1.3/dynamic-rendering/synchronization2 is available through the separate [Android graphics component](graphics/README.md). Owned software-emulator surface replacement/pause/recreation retains Device/Renderer and guest NVN resources, rebuilding only WSI. This synthetic core APK does not link graphics; real mobile drivers, game shaders and private guest lifecycle integration remain unverified. |
| Input | Existing SDL3 platform/input logic needs Android Activity/window focus, suspend/resume, controller and touchscreen integration; touch mappings are not established. |
| Audio/media | `runtime/src/services/audio_xaudio2.cpp` uses XAudio2/COM, while media paths include Windows Media Foundation. Android sinks/decoders are not implemented. |
| Packaging | The existing Activity/JNI APK now boots the synthetic runtime core, but has no game-data import, full runtime lifecycle or game packaging. |
| Generator | The app loads/lifts a handcrafted LZ4 NSO/MOD0 and registers its instrumented module through production dispatch. Hook/EH regression paths run in the core; complete commercial import/runtime coverage and gameplay remain unverified. |

Milestones remain separate: toolchain cross-build; Android app boot; graphics
initialization; real saved-world gameplay. None follows merely from a HIPC
component result. Device model/SoC, Android version, RAM and driver information
are needed before planning graphics/device validation or making performance claims.

## Upstream offline service coverage

The core also compiles the production `misc`, `pl`, `album` and `swkbd_prompt`
translation units. Embeddings opt in with `register_misc()`, `register_pl()`
and the already-portable `register_network()`; no blanket `register_all()`
or zero-result stub mode is enabled. Misc registration on POSIX deliberately
does not replace the separately configured CSPRNG, add-on inventory or durable
error-context writer.

The PC-proven answers in [IPC_ANSWERS.md](../runtime/docs/IPC_ANSWERS.md) are
preserved: GameShare work buffers and zeroed guest-input shared memory permit
the offline setup path, while actual streaming still fails. Mii/friends/album
lists are empty, NFC/NFP have no devices, and online backup settings are
process-local metadata, not a cloud connection. These are explicit upstream
answers, not evidence that the underlying online/device features exist.

`register_hwopus_service()` selectively exposes only the upstream `hwopus`
manager, without other misc providers. Work-buffer queries 1/3/5/7/8/9 retain
the upstream parameter-independent `u32 0x8000` virtual compatibility
reservation. This is not a measured decoder requirement or validation of codec
parameters. Supplied A/X input spans must be owned readable guest memory;
no parameter pointer is borrowed and output descriptors are untouched.
All POSIX decoder opens (0/2/4/6) explicitly fail with NotSupported, including
the single-stream routes that return silent decoders on Windows. The same
restriction applies through broad misc registration. No libopus dependency,
successful decoding, PCM silence substitute or Android hardware codec is
provided. Windows keeps its baseline. This is incremental manager discovery,
not completed Opus support.

`register_socket_service()` selectively exposes only `bsd:s` client
initialization: Cmd36 (send-PID, u32 config word, u64 0) returns upstream's
`u32 0`, and StartMonitoring (send-PID, u64 0) is accepted. Both reject
missing PID, short bodies and handles. One client per process may register.
StartMonitoring requires that registration, which is released when the
client's last session or domain reference closes. Actual native-bridge startup
acquired two `bsd:s` sessions and passed commands 36/1 with PID descriptors,
16/12 raw input bytes (the latter includes wire padding), no buffers/handles,
and 4/0 output bytes. The command-36 config word was `0x1000a`, retained
uninterpreted. No legacy RegisterClient 0/33 or socket command was reached.
Later cleanup released the registration. No socket,
resolver, DNS or host network is behind them. RegisterClient 0/33 and every
other BSD command remain kStubService, and no other network service is
registered. This is local initialization discovery, not working networking.

`register_bcat_service()` selectively exposes the `bcat:u` root and creator0,
which returns one local `IBcatService`. Creation requires a PID descriptor and
an 8-byte opaque placeholder, with no buffers, handles or input interfaces.
Neither wire PID nor placeholder is treated as authenticated host identity.
Real `KSession`/`DomainState` ownership retains root/child interfaces across
domain/session clones and releases them on the last close.
The retained-obs2 native-bridge run passes creator0: eight raw input bytes,
success, no raw output and one returned object. Acceptance establishes the
checked PID/no-buffer/no-handle shape, not the PID or placeholder values;
the source-predicted zero is not authenticated host identity. No BCAT child
method is reached. Startup next refuses `stpl:u` acquisition and the SDK
aborts with retained/raw Result1; earlier SSL/NIFM refusals remain nonfatal.
The prior root-only run instead stopped on the creator0 refusal before any
guest Break. Creator1/2 and every child method remain `kStubService`.
No upstream virtual empty-cache/completed-sync policy,
content files, background delivery, downloads or networking are enabled.
Other BCAT aliases, SSL/NIFM/DNS and broad network registration are untouched.

`register_streamplay_service()` explicitly selects idle virtual GameShare:
no session and no guest inputs. Only the `stpl:u` factory0 and child300/1 are
available. Child300 reuses upstream's fresh owned zeroed `0x84000` guest-input
region per query, default mapping permissions3, and `{size, offset0}` plus one
copy handle. This is not a ready media buffer or hardware input. Child1 reuses
the upstream page-sized compatibility reservation, including its guest cap3,
ignored mode and type/zero-guest behavior; it is not measured streaming memory.
Requests check logical minimum sizes and reject PID/buffer/handle/interface
descriptors. Allocation/publication failures are explicit. Retained-obs2
native-bridge startup passes factory0 -> child300 -> child1 twice, with
12/8/16 raw input bytes including wire padding, one child/copy handle as
appropriate and virtual reservations16384/4096. The SDK maps the returned
`0x84000` memory read-only. The earlier run next stopped at the private driver's
explicit `nv::InitCheck` refusal from `streamplay::CreateIndividualDisplays`.
The checked outer host-VI adapter now accepts the explicit idle capacity1
declaration and selector0 getter, borrowing the exact existing live VI/NVN
window token. It requires current policy, initialized VI, retained-controller
and real backend readiness; the getter also requires a live display/layer
and prior declaration. Lifecycle changes invalidate that declaration. No
console driver, guest window, allocation or ownership transfer is invented;
generic `nv::InitCheck` remains refused.
The combined retained-obs2 run actually passes both calls at201.018s, then
stops on unsupported `acc:u0` command1 at201.885s: raw16, no PID, buffers,
handles or input interfaces. The first-unsupported harness does not resume
the guest; no guest Result/Break is observed. The selective account registrar
now answers that command1 (see `register_account_service()` above). Its next
retained-obs2 run consumes command1 at195.731s: raw16, success, one output
byte and no handles/objects; the byte/UID values are not logged. The next
boundary is the explicit POSIX `am` EnsureSaveData refusal at195.733s,
before guest resume, not a guest abort or permission to access saves.
The exact new account case passes1/1 independently; ARM64 packaging passes.
That refusal is the earlier default-policy boundary, not the latest opted-in
result. With explicit user selection of a fresh app-private emulator-only save,
the scoped namespace now creates successfully; AM20 passes at227.390s
(raw16/out8B) and FSP51 at227.396s (raw72/one filesystem). The three focused
namespace cases pass independently. An initial pre-entry attempt safely
refused a missing configured title before any root I/O: data-only game Info
has no `title_defaults` callback. The private integration binds `[title]`
program_id from the already-registered public Pokopia2.0.1 Info before the
first cached profile load, and explicitly selects64MiB quota/journal as
emulator test policy, not recovered game save sizes. Full pkp_core is not
registered; the existing virtual UID, languages, firmware and default
no-save behavior remain unchanged. No existing PC/phone save is accessed.
That run next reaches HID128/raw20: FullKey-only policy returns `0x4201`,
which the guest retains as its termination/Break result. The coherent repair
permits only128/129 through unchanged upstream declaration/readback/reset
handlers, without adding handheld hardware, sampling or connectivity.
The corrected focused input probe passes1/1; it opens the handheld style/ID
filters and reloads the cached operation-mode profile before asserting no
duplicate handheld samples, unlike the original masked assertion.

A later bounded run actually reopens the same selected namespace at6.361s,
then AM20/FSP51 again pass229.644/229.652s and HID128 passes232.193s
(raw20/out0B/no handles or objects). One intervening pre-entry run safely
stopped on the unchanged native-window initialization deadline; that guard
is not reproduced in the instrumented retry, but its cause is not attributed.
No readiness/deadline relaxation or save reset/reseed occurred.
The explicitly selected shader delta covers79 of292 new keys:212 absent
from the existing authorized corpus and1 control-divergent key stay withheld.
Only the79 SPVs plus replacement results/width marker are transferred;
the retained baseline is independently hash-checked, app-privately copied,
overlaid and verified as an exact3817-key/3819-file successor before switching.
Rollback baseline bytes are preserved. That run's missing lookups are213,
with zero provisioned keys missing. Four partial compute modules are expected
subgroup refusals on measured emulator profiles; no such admission rejection
is reached here, and cache lookup is not shader execution proof.
Next actual failure is FullKey-only HID203/raw8 returning `0x4201`, followed
by retained guest termination/Break, independently of the shader gaps.
No filesystem/file/directory command or game Commit/write is observed.
No new assets, capture or successful present is claimed.

Subsequent coherent logical-vibration/Switch2 HID imports retain upstream
200-206/214 state and a real203 active-list object, with no physical sink
output under the persistent FullKey policy. Focused real-HIPC checks and
ARM64 packaging pass. Actual200/203/child0 and repeated214 calls succeed;
211 and the newly admitted pure Jcms/Nmouse methods remain fixture-only
evidence, not observed consumer calls. Pointer initialization/device lists
remain refused.

The next **strict** same-root/cache run reaches the first successful Vulkan
WSI presentation (observed counter at least1):3pipelines,2recorded draws,
1dispatch,17submits and4backend present attempts. At237.429s a translated
compute module is refused before creation because the measured emulator
cannot select its declared subgroup width64. The shader owner confirms it
is one of the four expected partial-cache profile refusals; this is not a
guest Abort, HID failure or regression. Missing keys increase to1791,
with0provisioned keys missing; the newly observed1578 are selected separately
against the existing authorized corpus. One save-filesystem GetEntryType
query returns PathNotFound; no game write/Commit is observed. No capture,
visible-game imagery, gameplay or phone execution is established.

The explicitly selected emulator diagnostic then runs on that same root/cache
until the unchanged300s bootstrap deadline, with no new runtime/IPC/guest
error attributed:31unique hardware-refused shaders,1791missing keys,
0provisioned missing,8pipelines,874recorded draws,1dispatch,3185submits,
290backend attempts and289observed WSI successes. No capture or visual
correctness claim follows from skipped programs. Graphics skips are0;
compute skips are unmeasured in that run because upstream's no-compute-stage
return did not count them. The coupled `dispatches_skipped` counter and
masked-stage refusal guards now pass focused real asset-free NVN replay,
with exactly one refused draw/dispatch skipped and no work submitted for
either. Strict host module admission still creates zero refused modules.
No second guest run was used to repeat this count proof.

The separately selected1578-key obs4-r2 delta is now independently provisioned
while the app is stopped, without guest entry or save opening. It transfers
only1580payload files/149,785,980bytes, replaces metadata, verifies the exact
5395-module/5397-file successor and preserves the obs3 rollback baseline.
Prior212absent/1control-divergent keys remain unresolved. Corrected immutable
metadata reports50new subgroup-dependent modules and59overlapping known
SwiftShader device-contract cases;367formatless-image modules are binding-
conditional, not declaration refusals under Vulkan1.3/format_feature_flags2.
This is provisioning/static evidence only, not new GPU execution.

### Earlier retained streamplay observation

Independent retained-LVP
host-VI checks pass3/3 with zero skips, but the validation layer is unavailable.
The full ARM64 private target compiles/links and packages successfully.
There are zero missing/new shader keys and no observed successful present.
Initialization, connection events/state, work-buffer setters,
streaming and every other child method remain refused. No input producer,
controller/audio work, capture, codec, network or other service is activated.
One same-run foreground-owned emulator screenshot after the existing
pipeline summary shows wrapper UI and black content, not visible game
imagery or successful-WSI proof. It remains private; no extra run or GPU
readback was used.

Shared fonts use the exact tracked `runtime/assets/fonts/DejaVuSans.ttf` in
every slot. Package it with `LICENSE-DejaVu.txt`, extract both app-privately,
and set `[pl] font_dir` to that directory. POSIX does not load console BFTTF
dumps or search host system fonts. Missing fonts are logged empty slots;
missing CJK and console-symbol glyphs match the PC fallback's limitations.
The existing Windows dump decoder/search is unchanged.

Screenshot IPC uses zlib (the host/NDK library) instead of WIC to write real
24-bit RGB PNGs, dropping alpha as upstream does. Set `[album] dir` to an
absolute writable app-private directory; POSIX relative paths use the working
directory, not Android's `app_process` executable location. Upstream's logged
zero-entry response on missing image data or host write failure is preserved.
POSIX snapshots the required RGBA bytes from owned readable guest pages before
filesystem/compression work. Null nonempty or inaccessible image buffers return
`kInvalidAddress` without creating an album directory or photo.

PL's three priority arrays are validated together before any is written, under
the memory backend's protection/unmap lock. Misc empty lists use checked
zeroing. Unowned, protected or cross-boundary accessed spans fail explicitly
without partial output. This does not serialize ordinary guest CPU stores.
Windows and the legacy `services.h` buffer helpers are unchanged; this is a
bounded service port, not a claim that every legacy service buffer is checked.

The keyboard question/answer broker is portable and remains default-off.
An actual host UI must enable it, poll `swkbdui::pending`, and submit text or
cancellation with `answer`; compiling the broker creates no Android UI.
POSIX `CreateLibraryApplet` and `CreateLibraryAppletEx` now admit only mode 0
for the documented noninteractive error, shop, friend invitation, data erase,
network connection and GameShare matchmaking applets. Their existing accessor
state, input-storage copies and real completion events are reused. Error data
is logged and returns success; the other five end with `LibraryAppletCanceled`
(128-22), without output or host UI. Neither path changes host focus or lifecycle.
Storage reads/writes and transfer snapshots use checked owned-page copies.
Creation requires both input words; truncated requests fail without an object.
Accessor event-handle allocation failures return `kOutOfHandles`, not handle 0.
Unknown, keyboard, player-selection and controller applets, and other modes,
remain refused with the SDK's graceful launch-failure result 128-712, without
an accessor. Configured keyboard text alone does not lift that gate. This is
not a keyboard UI, account/authentication, controller or save-management backend.

Focused, public-source checks use the production sm:/HIPC dispatch and handles,
the tracked open font, and a generated RGBA image (no game or console data):

```sh
flock -w 120 /tmp/pokopia-light.lock timeout 600 sh -c '
  cmake -S android/core/tests -B android/build/services-host -G Ninja &&
  cmake --build android/build/services-host --target nxrt_posix_service_tests -j2 &&
  ctest --test-dir android/build/services-host -R "^(services|applets)$" --output-on-failure'
```

The same target cross-builds with the NDK toolchain, `ANDROID_PLATFORM=android-26`
and either `ANDROID_ABI=x86_64` or `arm64-v8a`, with `-Werror`. These checks do
not demonstrate Android gameplay, rendered text, a host keyboard UI or phone
storage integration; those remain the embedding's integration work.
## POSIX SleepThread

The shared `svc_thread_sleep.cpp` registers SVC `0x0B` on both platforms.
Positive signed nanoseconds sleep; zero and negative values yield as upstream
does. This is a void SVC: it does not replace `x0` with a result code. Windows
retains its existing timer, short-sleep and scheduler behavior. POSIX uses native
host sleep/yield through the existing `sleep_ns` / `yield_host` APIs, not a new
console scheduler or priority provider.

A positive POSIX sleep is an audited quiescent wait only at an outer SVC
boundary. Its expiry must pass the lifecycle resume gate before returning.
Calls nested in a protected host callback remain active until that callback
drains. As with other audited waits, callers must not retain subsystem locks or
borrowed guest pointers. Long sleeps on the registered blocked-hook thread use
the upstream 10 ms slices, with each hook run active after the resume gate;
hook execution itself is never reported as quiescent. Time spent suspended
counts toward the host sleep duration.

The `svc_sleep` CTest group in `nxrt_posix_core_tests` drives a real guest
worker through the observed 1 ms request, an 80 us poll and the three yield
variants, then checks sleep expiry, blocked hooks and nested/protected calls
across suspension. This public-source fixture does not establish a new private
Android boot or device milestone.

## Checked POSIX address arbitration

The existing sync group now registers SVC `0x34` (WaitForAddress) and `0x35`
(SignalToAddress) through checked POSIX adapters in `kernel_sync.cpp`.
Windows keeps its original handlers. Wait types retain upstream numbering:
0 is less-than, 1 is atomic decrement-and-less-than, and 2 is equality.
Predicates use signed 32-bit values; mutations wrap as unsigned 32-bit words.
The SDK-observed type2/value1/timeout-1 request therefore waits for a real
signal, without decrementing the word or manufacturing success.

The adapters reuse the process-local address queue, kernel lock, priority/FIFO
wake order and lifecycle-aware wait primitive. Each blocked caller retains its
actual guest thread even if its public handle closes. Queue removal and timeout
cleanup happen under the same kernel lock; no mapping borrow crosses a wait.
Readable pages suffice for non-mutating waits. Decrement and modifying signals
use permission-checked CAS and recheck access on every operation. A failed
signal leaves waiters queued and reports the error.

Plain signal type0 only matches an address token, as upstream does; it can wake
a waiter after that word is decommitted, without reading or writing it.
Signal types1/2 require a writable word and the expected value. Nonpositive
counts wake all; positive counts cap the wake count, including the upstream
type2 count-dependent word update. No console scheduler or blanket success
handler is added.

The existing `svc_sync` tests now drive these address cases through real SVC
dispatch instead of directly calling the unchecked legacy helpers. They cover
predicates, wraparound, permission changes while parked, timeout cleanup,
count/priority/FIFO signaling and suspension before guest continuation.
