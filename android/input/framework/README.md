# Android framework → production HID proof

This opt-in, asset-free APK observes the real production HID shared-memory
handle obtained through HIPC. Its Activity forwards real Android framework
`KeyEvent`/`MotionEvent` and lifecycle callbacks through the production
`GamepadBridge` and JNI. The observer never calls native input injection methods.
The normal runtime/app does not link this proof library.

The runner uses Android's built-in [`uinput` command](https://android.googlesource.com/platform/frameworks/base/+/refs/tags/android-14.0.0_r1/cmds/uinput/README.md)
to register owned synthetic USB-bus gamepads. Events pass through the kernel,
InputReader/InputDispatcher and the Activity. These records exercise the normal
`InputDevice` source/range checks, without weakening the bridge's virtual-device
filter or adding a fake framework device provider. No physical/Bluetooth/USB
controller, touch input, phone, game code, audio or save is involved.

## Run only on an explicitly owned emulator

Build using existing SDK/NDK tools (no downloads or device access):

```sh
flock /tmp/pokopia-heavy.lock python android/input/framework/build_apk.py \
  --sdk /path/to/Android/Sdk --ndk /path/to/Android/Sdk/ndk/28.1.13356709 \
  --abi x86_64
```

The builder uses `-j2`, retains production JNI objects, requires an undefined-
symbol-free native link, and signs/checks 16 KiB APK alignment. `arm64-v8a` can
also be cross-built; that alone does not establish ARM64 execution.

Supply an already-running isolated API34 x86_64 emulator and dedicated ADB
server. Hold the shared heavy lock for the **entire emulator lifetime**, not just
the runner. Use two emulator CPUs and disable host audio. The runner refuses
physical serials, default ADB port5037 and non-QEMU/non-x86_64 targets:

```sh
python android/input/framework/run_proof.py \
  --sdk /path/to/Android/Sdk --serial emulator-5580 --adb-port 5163
```

It installs/uninstalls only `org.pokopia.inputproof`, creates gamepads named
`Pokopia owned fixture N`, closes its own uinput streams and force-stops its
observer on exit. EOF removes each synthetic controller. It does not launch or
stop an emulator/ADB server, clear system logs, change input configuration,
require root, discover phones, or copy/read any game data.

Checks cover spatial face-button mapping, bumpers/triggers/stick clicks/menu
keys, calibrated stick extrema and positive-up inversion, trigger/hat aliases,
HID-generated stick direction bits, motion-to-dead-zone transition, real
pause/resume in the same process, held-state clearing on unplug, neutral replug,
eight-player capacity, promotion of a waiting ninth device after a slot frees,
and normal production HID/memory teardown on Activity destruction.

Android may suppress an unchanged/dead-zone motion before Java delivery. The
test therefore enters the dead zone **from nonzero motion**, rather than falsely
requiring a new Java event for an already-neutral axis. Logs remain under ignored
`android/build/input-framework-proof/`. This complements the existing narrow
native mapping/IPC tests; it does not replace them or claim gameplay.

## Verified execution

The owned API34/x86_64 emulator run passed the complete sequence, including all
12 key mappings, exact stick extrema/hat/trigger/direction bits, a nonzero-to-
dead-zone transition, same-process pause/resume, held-state unplug and neutral
replug. Nine real framework `InputDevice` records remained bounded to eight
npads; removing the first promoted the waiting controller, whose fresh key
reached player one's actual HID memory. Activity destruction completed normal
production HID/memory teardown. The existing production Java/JNI/input logic
needed no change.

Both x86_64 and ARM64 APKs cross-linked with `--no-undefined`, passed signature
verification and 16 KiB package alignment. Only x86_64 was executed. No phone,
physical controller, touch, game module or gameplay was tested. The owned
emulator, dedicated ADB server and synthetic controller helpers were stopped;
the observer package was uninstalled.
