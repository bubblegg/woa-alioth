# Windows 11 on the Poco F3 (alioth, Snapdragon 870 / SM8250)

Sources, patches and build scripts for a complete Windows on ARM (WoA) setup on the Xiaomi Poco F3 (`alioth`):
boot image, drivers and phone setup.

**There are no ready binaries here.** Most drivers are Qualcomm's and the firmware is Xiaomi's, and we have no right to
redistribute either. This repository holds our own code plus small patches (`.f3d`). The build script combines them with files
you download or read from your own phone, and checks the results by SHA-256. You get a *kit*: boot image, signed drivers and
setup scripts.

> This is a hobby port and can go wrong. You need an unlocked bootloader, you can lose data, and Windows runs with test signing on,
> which weakens its protection against malicious drivers. **All of this was only tried on one phone**, and the partition steps
> of the guide are untested. See [docs/STATUS.md](docs/STATUS.md).

## What works
The main points; the full table with every feature is in [docs/STATUS.md](docs/STATUS.md).

- Display, GPU (Direct3D 11 and 12, as a real Adreno 650) and hardware H.264 video
- Touch screen, automatic rotation, and a touch keyboard that pops up when you tap a text field
- Speakers, earpiece and microphone
- Wi-Fi, Bluetooth, and USB-C including hubs
- Battery, charging and Modern Standby
- Starting without a PC, once the boot image is installed

Hibernation crashes, a heavy 3D game can still hang the GPU, and cameras and mobile network are not supported.

## What is in here
| Folder | Content |
| --- | --- |
| `drivers/` | our drivers (battery, USB-C, touch, amplifier, microphone codec, Bluetooth, UART, PCIe, temperatures, watchdog, a file filter for old games) and the PEP (power management, based on [QualcommPEP](https://github.com/NikkaGames/QualcommPEP)) |
| `vendor/` | list of the third-party packages with their hashes, patches for them, and the firmware extractor |
| `uefi/` | builds the boot image from the public Mu-Silicium v4.2 image (ACPI table patches and the tools that made them); `slotmark`, a helper for starting without a PC |
| `setup/` | prepares Windows on the PC; on the phone: certificate, touch keyboard, sound formats, check and repair |
| `build/` | compiler settings, patch tool, certificates, kit assembly |

## Getting started
1. [docs/BUILD.md](docs/BUILD.md): make the kit
2. [docs/INSTALL.md](docs/INSTALL.md): put it on the phone
3. [docs/STATUS.md](docs/STATUS.md): what works and what does not

Licences and credits: [NOTICE.md](NOTICE.md). Reports and changes: [CONTRIBUTING.md](CONTRIBUTING.md). Not affiliated with Xiaomi, Qualcomm or Microsoft.
