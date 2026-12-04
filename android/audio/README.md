# POSIX/Android audio component

This target compiles the existing `audio.cpp` (`audren:u`, `aud:u`), `audio_out.cpp`,
sink/paced/WAV implementations, and the actual 135-file scalar audren server/DSP
tree. It does not replace the renderer with a tone generator. Windows device
enumeration and XAudio2 remain Windows-only and are not linked here.

Android `auto` selects AAudio (NDK, API 26+, no additional dependency). PCM16,
sample rate and channel count must negotiate exactly; otherwise `open` and service
Start fail. An unavailable device never becomes a successful null sink. Explicit
`null` and `paced` are available for offline tests.

The callback only consumes a preallocated 120 ms SPSC PCM ring, writes silence on
starvation, and updates lock-free counters. Producer/control operations are
serialized; callbacks never allocate, log, lock, open/close devices, or call
services. Low-latency shared output is requested, with a two-burst device buffer
when the platform permits it. The device's actual queue/counters and monotonic
timestamp are exposed in `SinkStats` and the existing periodic stats report.
Software starvation episodes and OS xruns are reported separately.

Pause uses AAudio's asynchronous request plus a bounded state wait outside the
callback. Failure closes the stream rather than leaving playback running.
Disconnect callbacks only mark the device unavailable. Reopen or a subsequent
active lifecycle notification recovers on the control thread, with a new queue
generation. Audout replays unreleased guest buffers after recovery instead of
claiming lost PCM played. A recovery may repeat part of an unreleased buffer.

## Runtime integration

The common core/app owner must:

1. Add this directory with `add_subdirectory`; set `NXRT_AUDIO_TESTS=OFF` for APK
   builds. Link the final JNI/executable target with both libraries, resolving
   their existing service/IPC static references, for example:

   ```cmake
   target_link_libraries(your_final_target PRIVATE
     "$<LINK_GROUP:RESCAN,nxrt_android_audio,nxrt_android_core>")
   ```

   The audio target exports runtime/recompiler includes, threads and Android
   `aaudio`. Its source list is in this directory's CMakeLists; no Windows audio
   sources belong in the Android core list.
2. Call `nxrt::services::register_audio()` alongside production service
   registration. It also registers `audout:u`/`audin:u` and `aud:u` command 2's
   renderer-manager path. Registration/reset hooks are public in `nxrt/services.h`.
3. Before guest entry, set `nxrt::audio::set_host_active(false)`. Forward host
   resume/pause/focus policy using `set_host_active(resumed && focused)` alongside
   `services::amctl::set_host_state`. Audio need not depend on surface presence.
   The existing renderer worker and audout clocks freeze while inactive; they do
   not advance guest playback, release buffers, or synthesize frame events.
   No device callback invokes these lifecycle hooks.
4. On teardown, stop guest callers/close their service sessions, call
   `services::audio_reset()` (explicitly disposes the manager and joins workers),
   then `audio::shutdown()` to deactivate and close output. Reinitialize lifecycle
   state explicitly before another guest run.

## Explicit limits

- One active output producer on POSIX/Android. Concurrent renderer/audout streams
  fail Start until a proper multi-stream host mixer exists; PCM is not silently
  interleaved as if mixed. AAudio also rejects incompatible simultaneous formats.
- Audio capture has no backend/Android permission flow: OpenAudioIn returns
  module 153 / description 513 (NotImplemented), not fabricated captured silence.
  All three input-device enumeration commands return an empty list.
- Device system/input/output event queries (IAudioDevice 4/11/12) return real
  read-only kernel event handles, initially unsignaled, matching the PC contract.
  Repeated queries share each event's state through independent handles. No
  virtual-device change has occurred, and there is no Android route-event
  producer or fabricated signal. Allocation failure returns an error, never a
  zero handle. Notification commands 15–17 remain NotImplemented. Real
  renderer-frame and audout-release events are unchanged.
- Manual-execution opens, and CPU/manual configurations passed to ordinary
  opens or work-buffer queries, fail at the manager IPC boundary before renderer
  allocations/asserts.
- Virtual-device gain is fixed at unity: valid-device gain queries return 1.0,
  unity setters succeed, and other gain changes return NotImplemented. Unknown
  or unoffered device names return DeviceNotFound. Audout stream gain is actually
  applied to subsequent bounded PCM submissions; only finite gains in [0,1] are
  accepted. Already queued PCM retains its previous gain.
- Output names and channel counts are the configured **virtual Switch model**,
  not Android routing/device telemetry. Revision-aware device opens validate the
  HIPC revision at byte 0 (aruid at byte 8), accepting only supported REV/REv
  revisions 1–15; malformed or unsupported revisions fail without an object.
- Renderer revisions 1–15 retain the existing DSP/layout support. REV16/native
  voice-layout extensions are **not implemented** and return UnsupportedRevision.
- This is offline/build evidence, not proof of audible output on hardware or of
  game compatibility. No device discovery, ADB, emulator or private assets are
  needed by these checks.

## Protocol provenance

Only public source was consulted, through GitHub APIs at
[`0x2593/Eden-NS2@f3f422e349b236ccf84577eb8218d33ff1f36003`](https://github.com/0x2593/Eden-NS2/tree/f3f422e349b236ccf84577eb8218d33ff1f36003):

- `src/core/hle/service/audio/audio.cpp`: `aud:u` HIPC commands 0/1/2 return
  input/output/renderer managers.
- `src/audio_core/common/feature_support.h` and
  `src/audio_core/renderer/behavior/{behavior_info,info_updater}.cpp`: the native
  update tag is `REv?` (bit 21), whereas initialization may use `REV?`. Match
  validated revision **numbers**, not whole magics.
- `src/core/hle/service/audio/audio_device.cpp`: device-service context, not an
  implementation source for this target.
- `src/core/hle/service/audio/audio_renderer_manager.cpp`: revision-aware device
  opening takes revision first, followed by the aligned applet-resource user ID.

These are protocol observations only. No Eden implementation, structure or
comments were copied. The existing runtime's Ryujinx-derived renderer retains
its existing provenance. New POSIX lifecycle and AAudio code is independent.

The fail-explicit device/control restrictions, corrected device-open argument
layout and applied audout gain are POSIX-only. Windows retains its existing
device/control defaults and legacy capture model. Device event queries now share
its implementation across platforms, with checked allocation failure; no Windows
audio backend was rewritten or device-tested here.

## Asset-free verification

```sh
cmake -S android/audio -B android/build/audio-host -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++
cmake --build android/build/audio-host -j4
ctest --test-dir android/build/audio-host --output-on-failure

cmake -S android/audio -B android/build/audio-arm64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/home/r/Android/Sdk/ndk/28.1.13356709/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DCMAKE_BUILD_TYPE=Release
cmake --build android/build/audio-arm64 -j4
```

The host suite runs existing decode/mix/effect/update tests, the real threaded
renderer (including pause/resume and teardown while paused), real service handlers,
and bounded audout partial submission/recovery/release checks. A separate
test-only AAudio C-API boundary exercises the **production sink implementation**
with controlled format negotiation, callback delivery, xruns, timestamps,
disconnect, pause failure and callbacks during close. It is not a real-device
test and is never linked into Android.

The `android_audio` group also exercises IAudioDevice event queries through real
HIPC, including the eight-byte input form. It checks initially unsignaled/read-only
handles, shared state and independent handle lifetimes, explicit handle-table
exhaustion/recovery, and a real guest wait canceled across lifecycle suspension
without signaling the event. The previous POSIX event-refusal assertions were
replaced; notification/gain refusals remain covered. These checks do not open an
AAudio stream or prove Android route-change delivery.

The offline replay executes actual PCM16 source, volume, mix and device-sink
commands through `HostAudioDevice` and the WAV tee, comparing all 96,000 output
samples against independently constructed expected PCM. It writes one second of
48 kHz stereo to the build directory's `synthetic-audren.wav`:

- PCM FNV-1a-64: `cfff818ae4ecc67d`
- Full WAV SHA-256: `6d35aab9b27b0b8318e6c33f7de391f8d3d371a8e4fbba0833d3b28bf4d44903`

All generated binaries, WAV and build logs stay under ignored `android/build/audio-*`.

## Real Android AAudio probe (opt-in)

`nxrt_aaudio_probe` is an Android-only executable, not an APK or another backend.
It links the actual production AAudio sink and `auto` selection, with **no fake
C API** and no null/paced fallback. No app/core integration changes are needed.
Build both architectures with the NDK, at most two compile jobs at a time:

```sh
for abi in arm64-v8a x86_64; do
  cmake -S android/audio -B "android/build/audio-probe-$abi" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=/home/r/Android/Sdk/ndk/28.1.13356709/build/cmake/android.toolchain.cmake \
    -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-29 -DCMAKE_BUILD_TYPE=Release \
    -DNXRT_AUDIO_TESTS=OFF -DNXRT_AUDIO_PROBE=ON || exit 1
  cmake --build "android/build/audio-probe-$abi" --target nxrt_aaudio_probe -j2 || exit 1
done
```

Binary paths are `android/build/audio-probe-{arm64-v8a,x86_64}/nxrt_aaudio_probe`.
On a separately authorized, isolated Android runner of the matching ABI, run
`./nxrt_aaudio_probe` from the directory containing the copied executable. The
NDK defaults here statically link libc++; the system supplies `libaaudio.so`.
There is deliberately no device discovery, deployment, emulator launch, or
automatic CTest execution of this executable. An owned emulator may use
`-no-audio`: the probe needs the Android framework output stream and clock, not
host speaker playback. There is no capture, microphone permission, or asset.

The probe overrides audio settings only in its own process, opens exact PCM16
48-kHz stereo while initially inactive, and submits two finite 100-ms synthetic
intervals. **It deliberately mutes the production sink to digital silence**, so
even a runner with host audio enabled does not receive a test tone. For each
interval it requires an observed production callback starvation episode after
consuming queued PCM, plus at least 4,800 consumed device frames of progress.
Intentional finite-input starvation is expected, not a zero-underrun benchmark.
It exercises `set_host_active(false/true)` between intervals, allows 100 ms for
platform tail settling, requires a stable 150-ms paused device-frame/starvation
window, and verifies that a paused write is rejected. That deliberate 240-frame
write is included in the dropped-frame total. Any disconnect, changed generation,
short submission, missing progress, failed pause, or failed close is nonzero.
An independent six-second watchdog exits 124 for hung platform calls; forced
watchdog termination cannot certify normal cleanup. Ordinary failures return 1
after attempting production shutdown; success returns 0 after explicit shutdown.

Printed snapshots include sink, negotiated rate/channels, PCM16 (validated by
production `open`), accepted/dropped frames, software starvation, device xruns,
consumed device frames, queue/latency estimate, timestamps, generation and
disconnects. Callback execution is **inferred from the production ring-starvation
counter**, not a new callback counter. Timestamp availability/progress is reported
but is not mandatory: consumed AAudio frame-counter progress is mandatory.
Unsupported/negative platform xrun/frame queries are clamped to zero by the
existing sink; unavailable device frames therefore cannot pass the progress
check, while printed zero xruns do not prove xrun-query support. Latency is the
sink's software-plus-device-queue estimate, not physical/acoustic latency.

This checks one stream and one pause/resume cycle, not disconnect recovery,
route changes, sustained low latency, guest HIPC/DSP integration, audible sound,
or physical hardware. Cross-compilation alone is not Android runtime evidence;
only an actual successful run supplies the bounded framework-output proof.

### Verified emulator execution

The native x86_64 executable passed on the isolated API34 emulator with host
speaker output disabled. Both muted intervals were consumed: 9,600 frames
accepted, 240 inactive frames deliberately rejected, a stable 150-ms paused
window, genuine device-clock progress after resume and normal shutdown.
The two finite-input starvation episodes are expected, not a performance result.
This is actual Bionic/AAudio execution, not ARM64 phone or audible-output evidence.

After building this probe and `android/input` for x86_64, the combined runner is:

```sh
python android/run_emulator_io_proof.py \
  --serial emulator-5580 --adb-port 5163 --sdk /path/to/Android/Sdk
```

Supply an already-running, explicitly owned emulator and dedicated ADB server;
the runner refuses physical serials, default port5037 and non-QEMU/non-x86_64
targets. It runs only the two asset-free executables in a unique writable
temporary directory, stops at failure, saves local logs under ignored
`android/build/platform-io-proof`, and removes its named remote files.
It does not install an APK, grant permissions or access game data.
Keep the emulator lifetime under `flock /tmp/pokopia-heavy.lock`; its owner must
stop it after the bounded run and confirm the exact owned ports/lock are released.
