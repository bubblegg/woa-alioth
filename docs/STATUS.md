# Status

As used on one Poco F3 with Xiaomi firmware `V14.0.8.0.TKHCNXM` (MIUI 14, Android 13, China release) and Windows 11 26H2 (26300), December 2026.

✅ works, ⚠️ works partly, ❌ does not work, ❔ unknown

| Feature | Description | State |
| --- | --- | :---: |
| CPU | 8 cores, full speed range, idle states, memory speed | ✅ |
| Starting without a PC | after installing the boot image, see [INSTALL.md](INSTALL.md#starting-without-a-pc-optional). Restarts tested, starting after a complete power-off not | ✅ |
| Internal storage |  | ✅ |
| Display | 120 Hz (fixed, no choice of 60 Hz in Windows), brightness, lower landscape resolutions | ✅ |
| Touchscreen | the touch keyboard pops up when a text field is tapped | ✅ |
| GPU | Adreno 650: Direct3D 11 and 12 for ARM64, x64 and x86 programs. Needs Windows 11 24H2 or newer, see [Graphics drivers](#graphics-drivers) | ✅ |
| Heavy Direct3D 12 games | **can hang the GPU**: one tested game locks it up after seconds to minutes of 3D, Windows resets the GPU and the game closes. Cause unknown | ⚠️ |
| Old games that load for ever | 32-bit games from the time of 512-byte disks read files in steps this storage refuses. `f3sector` makes such reads work: test reads that failed before pass now. The game it was made for, Just Cause 2, was not tried on this phone | ⚠️ |
| OpenGL | not in the driver, needs Microsoft's "OpenCL, OpenGL, and Vulkan Compatibility Pack" from the Store. One game tested (Stormworks): intro, menu and loading ran, then it crashed in the game. Cause unknown | ⚠️ |
| Video | H.264 decoding in hardware works. HEVC gives wrong pictures above 256 pixels width, no VP9 (missing in the phone's firmware), encoding untested | ⚠️ |
| Speakers and earpiece | with the protection program Android uses (coil temperature, cone movement), set to the factory calibration of the phone | ✅ |
| Microphone |  | ✅ |
| Analog USB-C headphones | no driver for the audio switch | ❌ |
| WLAN | QCA6390 | ✅ |
| Bluetooth | acting as a Bluetooth LE peripheral is untested | ✅ |
| Side buttons | power and volume | ✅ |
| Battery | level and state | ✅ |
| Charging | 5 V up to 3 A, no fast charging | ✅ |
| USB host mode | also through a hub that charges at the same time | ✅ |
| USB device mode | the port switches, but the kit has no function for it: a PC sees no drive and no phone | ⚠️ |
| USB Power Delivery | 5 V only, with role and data swap for hubs | ⚠️ |
| Accelerometer | with automatic screen rotation | ✅ |
| Gyroscope |  | ✅ |
| Compass |  | ✅ |
| Light sensor | Windows does not see it, no automatic brightness | ❌ |
| Proximity sensor | not checked | ❔ |
| Temperature sensors | chip and board, used to limit the CPU speed | ✅ |
| Fingerprint sensor |  | ❌ |
| NFC |  | ❌ |
| GPS |  | ❌ |
| Mobile network | no calls, SMS or mobile data | ❌ |
| Cameras |  | ❌ |
| Vibration, flashlight, infrared | no drivers | ❌ |
| Modern Standby | wakes up. Not yet tested with the newest battery, USB-C and watchdog drivers | ⚠️ |
| Hibernation | switches off completely and comes back with everything open; plugged in, the phone starts again at once | ✅ |
| Fast Startup | never tested, the setup turns it off | ❔ |

## What was checked
- `boot.img` from this repository is byte for byte the image in daily use.
- Third-party packages: the files are identical to the ones on the phone, apart from signatures and four INF files. Those now contain
  values the phone has in its registry (firmware addresses, DSP restart behaviour) and install the audio DSP firmware by themselves.
- Our drivers were compiled from this source and compared with the ones in use. The code is identical for most; `f3tsens`, `f3vts`,
  `ft3658spi` and the PEP differ by a few bytes, explained by embedded paths and log texts. These builds have not run on a phone.
- Settings are part of the driver packages. Compared with the values of the working phone: no difference (firmware addresses, USB role
  and all 1576 sound values).
- A fresh Windows 11 26H2 (26300) set up with this kit started without any correction by hand: every setting right, all drivers chosen by
  Windows itself, GPU, Wi-Fi, Bluetooth, sound and sensor devices present. It ran from a virtual disk with an existing boot entry, so the
  partition and `bcdboot` steps of the guide were not part of that test. That was before the graphics drivers changed (see below); this
  Windows was later moved to its own partition and is the one in use.
- The graphics package was installed over the older one on that Windows: 78 test pictures (Direct3D 11 and 12, 13 sizes, ARM64, x64 and
  x86) agree with Microsoft's software renderer, and 13 ways of using data written by a compute shader give the right data.
- **Memory speed at rest:** the PEP now drops the memory speed the boot firmware asked for, a minute after the start, once the CPU and the screen
  have made their own requests. Memory, disk and GPU speed did not change noticeably; how much battery it saves is **not measured**, and a long standby
  with it is not tested. To turn it off, set `IcbHandOver` to 0 in the PEP service's `Parameters` key and restart.
- `f3sector` and this PEP run on the phone since 28 December 2026. The kit with both of them was built, but not installed from scratch.
- **Speaker protection:** recorded with the phone's microphone, the protected path is about 6.5 dB louder than the unprotected one before it, and a 1 kHz tone
  stays clean. The program accepts the calibration and its temperature reading rises while sound plays. How it limits at full volume is not measured. If the
  files are missing, the speakers use the old, unprotected path.
- **Signals of the audio and sensor processors** now arrive through their real interrupt (`f3ipcc`) and leave through the right register (`qcglink8250`).
  Before, a thread in the PEP polled and signalled blindly, about 125 times per second. Sensors and sound work with it on the phone since 29 December 2026.
- **Fixed on 29 December 2026: `qcglink8250` signalled nobody.** The kit before this change wrote its signal to the audio and sensor processors to the
  wrong register, so requests to stop them never arrived. The INF now names the right one (`IPC_REGISTER_PA`). Please update.
- **Hibernation** works on the phone since 29 December 2026. The same Windows session came back in every round, also twice in a row and started by the phone
  itself, about a minute after it was sent off: touch, sound, microphone, graphics, Bluetooth, sensors, USB and Wi-Fi work afterwards (`f3pcie` brings the
  link up again before Windows touches the bus, `f3pciflt` puts it there). It needs the FACS table in this kit's start image **and** the drivers of this kit.
  Windows gives apps a silent microphone until the phone is unlocked after hibernation. On battery Windows hibernates by itself when standby has
  used 5 %; the power key starts the phone. Not tested: hours in hibernation, a second phone.
- **A second Poco F3** runs this kit with Windows 26300. Its owner reports display, GPU, touch, sound, Wi-Fi, buttons, charging and USB-C working. The setup
  scripts had not run there, which caused blue screens (sensor processor) and USB-C trouble; adding the skipped steps made the sensors start
  and USB-C work. Whether the blue screens are gone is not confirmed yet. See [INSTALL.md](INSTALL.md#blue-screens-or-missing-parts).
- **Never tried:** a complete installation by the guide with the present graphics drivers, these drivers on 22H2 or 23H2, the partition steps of the guide,
  and `repair.bat` on a phone.

## Graphics drivers
The Kona driver package does not know the Adreno 650. Earlier versions of this kit made it pass as an Adreno 680; now every part sees the
real chip. The patches in `vendor/patches/gpu__*` contain:

| Change | Why |
| --- | --- |
| Adreno 650 entries in the driver tables (chip number, colour cache, tile memory and tile sizes) | without them: empty shaders, wrong colours or a hanging GPU |
| Direct3D 12: a copy waits for the shader that wrote the data, on every barrier route | Qualcomm bug: after "shader write, shader read, copy source" the copy ran first and got old data |
| Direct3D 12: shader model 6.2 | the hardware and compiler can do it, the driver only offered 6.1 |
| Shader compiler: tries again without its instruction scheduler when it fails with an internal error | works around a compiler bug |
| Clock gating values as in Linux (`a650_hwcg`) | four values belonged to another chip |
| Full-screen stretch | the driver always kept the aspect ratio, whatever Windows asked for |

The kernel driver and the Direct3D files belong together: do not mix them with files of an earlier kit.

**32-bit ARM programs and the plain x86 driver files** were not converted and still expect the Adreno 680. Windows 11 24H2 and newer has no
32-bit ARM programs and uses the converted files for x86, so this does not matter there. On older versions expect such programs to fail or
to hang the GPU; use the kit version before this change (commit `de72962`) for those.

## Safety notes
- `f3wdt` arms the watchdog in the power chip: if Windows hangs, the phone resets itself. It can also make the next restart end in fastboot or the
  recovery, without holding a key (IOCTL `NEXT_BOOT`, see the head of `f3wdt.c`).
- `cs35l41amp` drives the speakers. Its protection needs the tuning and calibration that belong to this phone model; do not give it files of another one.
- `f3typec` sets the charging current from what the charger advertises. An error there affects real hardware, so change it with care.
- Do not read physical addresses by guesswork on this chip: some registers hang the whole phone.
