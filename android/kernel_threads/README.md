# NDK kernel worker and synchronization backend

This asset-free regression fixture links the shared experimental `nxrt_android_core`, including the **actual**
memory backend, ELF loader, function dispatcher, diagnostic registry, `thread.cpp`, `handles.cpp` and `kernel_sync.cpp`.
Linux/Android use pthread workers, mutexes and condition variables; Windows retains CreateThread, SRW locks and
Windows condition variables. The guest wait-queue algorithms, result codes, handle ownership, CPU context and TLS
initialization are shared. This is not a standalone `std::thread` demonstration or a full runtime port.

The test starts real `kernel::KThread` objects via `thread_create`/`thread_start`. One runs a handwritten AArch64 fixture
lifted by `nxrecomp`: it enters the real `wait_for_address`, wakes via `signal_to_address`, computes 42, then signals its
thread waitable by returning. The driver uses `wait_synchronization` and `thread_join` to observe completion.

Other focused cases check poll/repeated join, closing a guest handle while a worker is alive, reset/reaping of that
closed-handle worker, monotonic timeout, a blocked hook that signals without holding the kernel lock, pending and blocked
`cancel_synchronization`, and a second lifted entry whose `thread_exit` must not return to its next instruction.
Synthetic SVC adapter assertions verify current-context/diagnostic TLS, initialized static TLS, zero TLS BSS and the TPIDR link.
The real loader reads this fixture's PT_TLS and the real function registry enters its lifted functions. A final case
forces a segment-protection failure and requires linking to reject it without publishing linked state or a TLS template.
Existing Windows tests and oracles are retained.
Caller-adoption cases check original host identity, real TLS/context/diagnostics, pseudo-handle ownership, nested/invalid
adoption refusal, wrong-caller release, reset refusal while active, same-thread release/repeated join, and closing an
adopted handle before native TLS teardown. An abandoned adoption must log misuse and clear its registry/context.

## Build and run

Use the host Python environment from the generator proof (`recomp/requirements.txt`):

```sh
cmake -S android/kernel_threads -B android/build/threads-host -G Ninja \
  -DCMAKE_CXX_COMPILER=clang++ -DNX_PYTHON="$PWD/recomp/build/portable-venv/bin/python"
cmake --build android/build/threads-host -j 2
ctest --test-dir android/build/threads-host --output-on-failure

cmake -S android/kernel_threads -B android/build/threads-arm64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DANDROID_STL=c++_static \
  -DNX_PYTHON="$PWD/recomp/build/portable-venv/bin/python"
cmake --build android/build/threads-arm64 -j 2
```

For CPU/syscall emulation only, configure another Android directory with the same flags plus
`-DCMAKE_EXE_LINKER_FLAGS=-static`, build, then run:

```sh
timeout 30 qemu-aarch64-static -cpu cortex-a53 <static-build>/pokopia_kernel_threads
```

The migrated host CTest passes with Clang 23. The same common runtime core also builds with NDK r28b/API26 and runs
inside the [synthetic APK](../app/README.md) on an isolated Android 14 emulator. This kernel fixture itself is not an APK.
The earlier pool-backed fixture's ASan/QEMU results are historical; they are not claimed for this changed memory layout.

## Deliberate boundaries

- The former bump pool, fixed module template, local dispatcher, diagnostic-context TLS and logging/gauge stand-ins
  are removed. Only the two synthetic SVC adapters and a native cancellation test entry remain test-only.
  The APK uses production ABI glue/dispatch for its three memory-bootstrap SVCs and rejects other calls;
  these worker-test adapters do not extend that registered set.
  The common core uses real diagnostics metadata and gauges, not Windows crash/stack-capture or frame profiling.
- `main_thread_adopt` borrows the calling host thread, allocates its guest stack/TLS and retains current ownership even
  if its guest handle closes. It creates no pthread and never joins/detaches the caller. Release must occur on that
  same caller; wrong-caller release and nested adoption are rejected with diagnostics. The app's JNI caller is a
  Java-owned background thread, not Android's UI thread. Console affinity and priority changes log errors and
  return false. Workers/adoption warn that host scheduling is unchanged. Priority ordering **within the existing
  kernel wait queues** remains intact, but host CPU scheduling/boosting is not emulated.
- The POSIX join timeout bounds guest dispatch work. After completion, native `pthread_join` must drain native TLS and
  destructor cleanup without a deadline: Bionic has no timed pthread join. Concurrent join callers can likewise wait for
  that native drain. Arbitrarily blocking host TLS destructors are therefore outside the timeout guarantee.
  Adopted threads instead wait only for guest release. The app, not the kernel, owns native thread joins/lifetime.
- `thread_exit` unregisters diagnostics, marks the kernel thread exited, releases its keepalive and calls `pthread_exit`.
  Glibc may use forced unwinding; Bionic has different native exit cleanup. Do not rely on Windows SEH/APCs, portable
  unwinding of arbitrary host RAII frames, or catching all exceptions around this exit. The lifted explicit-exit fixture
  passes on both tested libc paths; general guest C++ exception/catch-resume integration is not covered.
- `cancel_synchronization` cancels a current/next `wait_synchronization`, **not** pthread execution or address/mutex waits.
  No asynchronous cancellation, thread suspension, APC injection or forced thread termination is introduced.
- Reset requires a quiescent caller and no external host waiters. It joins threads by their objects, even when their guest
  handles were closed; it refuses to clear kernel state if a guest fails to finish/release. Reset from an active guest caller is
  rejected. Like the existing Windows code, created-but-unstarted threads are allowed to be forgotten.
- Non-Windows waits use `steady_clock`, not the Windows deterministic virtual-tick tooling. Owned worker stack size follows
  `[threads] host_stack_mb`; adoption preserves the caller's existing native stack. The pre-existing unused
  `ThreadParams::host_stack_bytes` override is not added here.
- The full `runtime/CMakeLists.txt` still deliberately rejects non-Windows targets. Use this isolated build seam;
  Complete Android lifecycle, crash diagnostics, service dispatch and scheduling remain.

Windows OS operations stay on the original conditional paths, with only lock/CV calls routed through thin host wrappers.
The configured Windows SDK cache was unavailable, so no Windows compile/run check was performed; Windows runtime
behavior is not re-proven by the NDK fixture.
