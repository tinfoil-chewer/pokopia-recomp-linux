# Android gamepad input

This component connects Android `InputDevice`/`KeyEvent`/`MotionEvent` to the
upstream `nxrt::hid::InputSource`. The **production** HID service samples it at
200 Hz into its existing shared memory; there is no separate guest controller
implementation. Eight external gamepads occupy player slots 1–8, presenting
`FullKey` (Pro Controller), dual assignment, not a duplicate handheld pad.

## Mapping and lifecycle

- Face buttons map **by position**, not printed labels: Xbox A/B/X/Y become
  Switch B/A/Y/X. Bumpers, stick clicks, Start/Select and d-pad keys are mapped.
  Android Back and Home/Mode remain system keys.
- Left stick uses X/Y; right uses Z/RZ, falling back to RX/RY when absent.
  `MotionRange` supplies calibration, dead zones and asymmetric range scaling.
  Sticks are clamped to ±32767, with Y inverted to positive-up for Horizon.
  HID itself adds its existing stick-direction button bits.
- LTRIGGER/RTRIGGER and BRAKE/GAS aliases become digital ZL/ZR at >0.5.
  FullKey has digital triggers, not GameCube analog trigger states.
  Hat axes yield d-pad diagonals at ±0.5. Key and motion button state are
  independent, so releasing an alias does not erase the other source.
- Device removal, reconfiguration, MotionEvent cancellation, pause and lost
  focus clear held state. Pause/focus loss mark controllers disconnected;
  resumed/focused devices return neutral until new events arrive. Delayed
  events while inactive are discarded. Unknown/removed device events never
  reconnect devices. Devices retain their slots across focus/pause.
- All native source access is mutex-protected. Java bridge methods belong on
  the Activity/main looper. One bridge/runtime input owner per process.

## Explicit gaps

| Feature | Status |
|---|---|
| Standard Android/Xbox gamepad keys, sticks, triggers, d-pad; hotplug | Implemented; synthetic native/service and real Android-framework tests |
| Physical gamepad / Bluetooth / USB input | **Not device-tested** |
| Vibration configuration / values (200–206, 214), mounted query (211), active-list command 0 | Upstream retained state/readback and logical metadata; mounted follows sampled npad connection, activation creates no physical actuator |
| Physical rumble / HD rumble / trigger haptics | No output; FullKey-only sessions never forward to a vibration sink, even if one is installed |
| Gyro / accelerometer / sensor fusion | Explicit IPC failure, including acquisition/configuration/readings; six-axis rings have connected attribute **clear** |
| Touch / on-screen controls / mouse / keyboard / gesture / debug pad / Xpad | Explicit IPC failure; no samples supplied |
| Joy-Con assignment/split/merge, guest disconnect/clamp, home protection, handheld hardware/communication controls | Explicit IPC failure; native host disconnect remains implemented |
| Handheld activation-mode declaration/readback (128/129) | Retained upstream configuration only; no handheld producer or connected-style change |
| JCMS/Nmouse retained configuration (3111/3112/3131–3133/3136–3138) | Finalization, start counter, range/readback, button and merged-type declarations only; no pointer producer |
| JCMS/Nmouse transfer initialization and pointer/cursor controls | Refused; upstream initializer lists virtual mouse devices and connects transfer-memory rings to PC feed, not an Android retained-only model |
| Controller applet UI, NFC/IR, SL/SR | Unsupported |
| Battery/color and logical player LED pattern | Virtual npad ABI metadata only, not Android device telemetry or physical LED control |
| Vendor-specific nonstandard mappings, remapping UI | Not implemented |

`AndroidInputSource` selects `HidServicePolicy::FullKeyOnly`. The production
`IHidServer` dispatch permits only **0, 100, 101, 102, 103, 104, 106, 108, 109, 128, 129, 200–206, 211, 214, 3111, 3112, 3131–3133, 3136–3138**:
applet resource creation, npad style/ID filters, activation/deactivation,
style-change event, logical player LED metadata and handheld activation-mode
declaration/readback. Commands 128/129 use the unchanged upstream mutex-held
state (`int64` mode at argument offset 8; readback returns that value). HID
reset clears the declaration to zero. The declaration does not enter sampling
or install a handheld input source: only registered resumed/focused external
FullKey devices remain connected, including in handheld operation mode.
Applet-resource command
**0** returns the real shared-memory handle.

Vibration commands reuse the upstream contract: **200** decodes logical handle
type/position and retains `InvalidNpadId` / `InvalidDeviceIndex` errors;
**201/202** store/read back four floats per handle; **203** returns a real
`IActiveVibrationDeviceList` session whose **0** accepts activation without
activating hardware; **204/205** retain/read permission; **206** retains arrays
from two guest buffers, bounded by both buffer lengths and the upstream
16-entry limit. **214** uses the same two-buffer bounded retained contract
(the documented Switch 2 form adds a u16 value 2); it shares the no-sink guard.
**211** reports the upstream sampled npad connected flag, false for invalid
IDs, not physical actuator presence. Permission remains upstream configuration, not an Android
output gate or telemetry. Reset clears values and restores permission to true.
The returned type/position is logical compatibility metadata, not proof of an
actuator, and "actual" values are last retained guest values, not physical
measurements. No Android haptics or controller rumble is driven: forwarding is
disabled by the same per-session FullKey policy latch, including after source
removal/replacement. Newly created legacy-policy sessions retain PC forwarding.

Every other IHidServer command returns **`kernel::kNotImplemented` (0x4201)**,
with a warning naming the service and command, before running a legacy handler.
This includes sensor commands **60–83**, remaining vibration **207–210/212**, device activation
**1/11/21/31/40/51/55/56/58/59/91**, assignment/disconnect/clamp/home/handheld
controls **107/120–127/130–134**, console sensors **300–310**, USB capability **400**,
communication/touch/firmware placeholders **1000–1004**, and all Nmouse/Jcms
commands other than the retained subset above. Unknown command IDs fail the same way. Failures supply no handles,
child objects or fake output readings; there are no success-shaped unsupported
IHidServer exceptions. Installing an unrelated vibration sink does not relax
this policy.

The policy latches per HID session, preventing temporary input-source removal
from restoring legacy fake hardware or physical vibration forwarding.
Vibration-list activation is upstream's output-free compatibility operation
under either policy; unknown child commands still fail. Other input sources
retain their previous service behavior and stationary six-axis default; Windows
compatibility is not globally restricted.

Retained Nmouse ranges use upstream signed width/height arguments at offsets
0/4, with nonpositive values preserving the previous range; reset restores
1920x1080. Button declarations store eight bytes at argument offset8; merged
types store the u32 at0. Finalization drops retained transfer addresses;
StartJcms increments only the existing request counter and creates no source.
Initialization **3110/3130/3139** remains refused: upstream's transfer-memory
model is attached to `sample_nmouse`, and Nmouse initialization lists a merged
mouse plus Joy-Con(R) unless a mutable global mode is Off. This port does not
rely on that mode to justify a producer-free ABI. **3135/3141** need initialized
cursor/handle bytes, and **3140** merely logs that the PC pointer is not moved;
none supplies an established retained Android pointer contract. They remain
refused along with3113/3134/3142/3143. Source/documented layouts, not observed
request raw size, determine the permitted fixture arguments.

## Parent-owned app integration

No shared app/core source or APK script is edited by this track.

1. Include `runtime/src/services/hid.cpp` and `input_source.cpp` in
   `nxrt_android_core`. `android/input/CMakeLists.txt` adds them to that target
   if absent, so the standalone probe already compiles the production code.
2. `add_subdirectory(../input input)` after creating `nxrt_android_core`;
   link the app library to `nxrt_android_input` and
   `target_sources(app PRIVATE $<TARGET_OBJECTS:nxrt_android_input_jni>)`.
   The JNI object target avoids static-archive dead stripping of exports.
3. Compile `android/input/GamepadBridge.java` into the app. Its package is
   `org.pokopia.input`, independent of the Activity's package. It does not
   load a particular native library: the Activity must load its app library
   before `new org.pokopia.input.GamepadBridge(this)`.
4. Forward `dispatchKeyEvent` and `onGenericMotionEvent` to the bridge first,
   falling back to `super` when it returns false. Forward Activity `onResume`,
   `onPause` and `onWindowFocusChanged` to the same bridge. Call `close()` on
   Activity destruction, before runtime/library teardown.
5. Register `nxrt::services::register_hid()` before guest service discovery.
   Call `hid_reset()` while the runtime memory/kernel still exist during
   teardown/restart, so its sampling thread is joined **before** memory reset.
   These have embedding declarations in `nxrt/services.h`; they are not
   registered automatically by this component. Do not clear the input source
   while a live Activity still owns it; install it before guest execution,
   including any guest restart path that replaces the source.

Native deterministic injection uses `nxrt::android::input_source()` with
`connect`, `lifecycle`, `key`, `motion`, `disconnect` and `clear`, exactly the
methods invoked by JNI. Coordinates in `GamepadMotion` have already had
Android range/dead-zone normalization applied. This is a synthetic test seam,
**not** a claim of physical input or Java framework execution.

## Focused verification

```sh
cmake -S android/input -B android/build/input-host -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build android/build/input-host -j4
ctest --test-dir android/build/input-host --output-on-failure

cmake -S android/input -B android/build/input-arm64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/home/r/Android/Sdk/ndk/28.1.13356709/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 -DCMAKE_BUILD_TYPE=Release
cmake --build android/build/input-arm64 -j4

mkdir -p android/build/input-java
javac -Xlint:all -Werror \
  -cp /home/r/Android/Sdk/platforms/android-35/android.jar \
  -d android/build/input-java android/input/GamepadBridge.java
```

The host probe sends real HIPC/CMIF messages through production HID sessions,
obtains its real shared-memory handle, maps a read-only guest alias, and checks
independent byte offsets: style/assignment, all mapped buttons, sticks and
pseudo-buttons, triggers/hats, SystemExt mirroring, wraparound/sample sequence,
inactive/disconnect clearing, slot bounds, guest style filtering, unavailable
six-axis and preservation of the legacy source behavior. Negative HIPC requests
verify that formerly successful sensor acquisition/configuration/readings,
remaining vibration hardware commands, touch/keyboard/gesture, assignment/disconnect/clamp
and newer mouse paths now fail without fake handles or payloads. Positive
HIPC cases verify style readback, ID-filter changes, a real style event handle,
deactivation/revision activation and sampling. Handheld declaration cases
roundtrip modes 0/1/2 through real HIPC without handles, preserve FullKey
connectivity and no handheld duplication in handheld operation mode, and
verify reset returns the declaration to zero. These are owned wire fixtures,
not captured private-game serializer/PID evidence. Vibration fixtures exercise
list creation/activation, type/position metadata and both handle errors,
single and descriptor-array value readback (including unequal buffer lengths),
permission/reset and zero calls to an installed sink across source replacement.
A fresh legacy session still invokes that sink. Switch 2 cases verify214's
16-entry cap and unequal-buffer bounds,211's inactive/focus/pause/reset
connectivity, and pointer range readback/nonpositive/reset semantics without
initializing transfer memory or a pointer. Refused producer-bound operations
remain negative HIPC cases. The NDK build compiles
and links ARM64 HID/input and compiles JNI. Neither command launches an emulator,
discovers devices, reads private game data or proves physical gamepad I/O.

The same production HIPC/shared-memory probe has also passed as a **native
x86_64 Bionic executable on the isolated API34 emulator**, using synthetic
events. This does not establish Java event delivery, physical controllers,
touch, ARM64 execution or gameplay. Build with the NDK command above using
`-DANDROID_ABI=x86_64 -DANDROID_PLATFORM=android-29` and build directory
`android/build/input-x86_64`. The bounded combined runner and transport
requirements are documented in [the audio component](../audio/README.md#verified-emulator-execution).

The separate opt-in [framework proof](framework/README.md) drives Android's
built-in uinput tool through actual InputDevice discovery, Activity event
delivery, the production Java/JNI bridge and production HID shared memory.
It is not a native injection shortcut or a physical-controller claim.

## Public ABI references

- [libnx hid.h](https://github.com/switchbrew/libnx/blob/master/nx/include/switch/services/hid.h):
  `HidNpadButton`, `HidNpadStyleTag`, `HidNpadJoyAssignmentMode`,
  `HidNpadCommonState`, `HidNpadCommonStateAtomicStorage`, `HidNpadCommonLifo`,
  `HidNpadInternalState`, `HidNpadSharedMemoryEntry`, `HidSharedMemory`.
  The checked layout is npads at 0x9A00, entry stride 0x5000, FullKey LIFO
  at 0x28, 0x20 header, 17 storage entries of 0x30 bytes, common state 0x28.
- [Switchbrew HID services](https://switchbrew.org/wiki/HID_services):
  NpadButton, NpadStyleTag, NpadAttribute and HID service command semantics.
- [Android controller input](https://developer.android.com/develop/ui/views/touch-and-input/game-controllers/controller-input):
  public KeyEvent/MotionEvent axis conventions and MotionRange dead zones.

Implementation is an independent Android adapter to the existing upstream
runtime. No emulator code or layout comments were imported into this component.
