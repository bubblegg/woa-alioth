# Status

As used on one Poco F3 with Xiaomi firmware `V14.0.8.0.TKHCNXM` (MIUI 14, Android 13, China release) and Windows 11 26H2 (26300), December 2026.

| Part | State |
| --- | --- |
| Display, brightness, 60 Hz, lower landscape resolutions | works |
| GPU (Adreno 650): D3D11 and D3D12, for ARM64, x64 and x86 programs | works on Windows 11 24H2 and newer (tested: 26300), see [Graphics drivers](#graphics-drivers) |
| Heavy Direct3D 12 games | **can hang the GPU**: one tested game locks it up after seconds to minutes of 3D, Windows resets the GPU and the game closes. Cause unknown |
| Touch, touch keyboard on tap, automatic rotation | works |
| Speakers, earpiece, microphone | works |
| Wi-Fi (QCA6390) | works |
| Bluetooth | works; acting as a Bluetooth LE peripheral is untested |
| Battery level, charging, USB-C host and device mode, hubs that also charge | works; adding the charger to a hub later drops USB for about 2.5 s |
| CPU speed and idle states, memory speed, temperatures | works |
| Modern Standby | wakes up; not yet tested with the newest battery, USB-C and watchdog drivers |
| Video | H.264 decoding in hardware works; HEVC gives wrong pictures above 256 pixels width; no VP9 (missing in the phone's firmware); encoding untested |
| Hibernation, Fast Startup | hibernation **crashes**, both turned off by the setup |
| Cameras, mobile network, fingerprint reader | not part of this kit |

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
- `f3wdt` arms the watchdog in the power chip: if Windows hangs, the phone resets itself.
- `f3typec` sets the charging current from what the charger advertises. An error there affects real hardware, so change it with care.
- Do not read physical addresses by guesswork on this chip: some registers hang the whole phone.
