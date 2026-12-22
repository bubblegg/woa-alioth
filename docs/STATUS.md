# Status

As used on one Poco F3 with Xiaomi firmware `V14.0.8.0.TKHCNXM` (MIUI 14, Android 13, China release) and Windows 11 22H2 (22621), December 2026.

| Part | State |
| --- | --- |
| Display, brightness, 60 Hz, lower landscape resolutions | works |
| GPU (Adreno 650): D3D11 and D3D12, ARM64, x86 and ARM32 apps | works |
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
  partition and `bcdboot` steps of the guide were not part of that test.
- **Never tried:** this version of the kit with 22H2 as a fresh installation, the partition steps of the guide, and any second phone.

## Safety notes
- `f3wdt` arms the watchdog in the power chip: if Windows hangs, the phone resets itself.
- `f3typec` sets the charging current from what the charger advertises. An error there affects real hardware, so change it with care.
- Do not read physical addresses by guesswork on this chip: some registers hang the whole phone.
