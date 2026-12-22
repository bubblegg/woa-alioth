# Windows 11 on the Poco F3 (alioth, Snapdragon 870 / SM8250)

Sources, patches and build scripts for a complete Windows on ARM setup on the Xiaomi Poco F3 (`alioth`):
boot image, drivers, and a setup that ends with a usable tablet-like Windows, including the touch keyboard that
pops up when a text field is tapped.

**There are no ready binaries here.** Most drivers are Qualcomm's and the firmware is Xiaomi's, and we have no right to
redistribute either. This repository holds our own code plus small patches (`.f3d`). The build script combines them with files
you download or read from your own phone, and checks the results by SHA-256. You get a *kit*: boot image, signed drivers and
setup scripts.

> This is a hobby port and can go wrong. You need an unlocked bootloader, you can lose data, and Windows runs with test signing on,
> which weakens its protection against malicious drivers. **A fresh installation with this kit has not been tested yet**;
> the kit was only compared with the phone it was developed on. See [docs/STATUS.md](docs/STATUS.md).

| Folder | Content |
| --- | --- |
| `drivers/` | our drivers (battery, USB-C, touch, amplifier, microphone codec, Bluetooth, UART, PCIe, temperatures, watchdog) and the PEP (power management, based on [QualcommPEP](https://github.com/NikkaGames/QualcommPEP)) |
| `vendor/` | list of the third-party packages with their hashes, patches for them, and the firmware extractor |
| `uefi/` | builds the boot image from the public Mu-Silicium v4.2 image (ACPI table patches and the tools that made them) |
| `setup/` | runs on the phone: device settings, sensors, sound formats, touch keyboard |
| `build/` | compiler settings, patch tool, certificates, kit assembly |

1. [docs/BUILD.md](docs/BUILD.md): make the kit
2. [docs/INSTALL.md](docs/INSTALL.md): put it on the phone
3. [docs/STATUS.md](docs/STATUS.md): what works and what does not

Licences and credits: [NOTICE.md](NOTICE.md). Reports and changes: [CONTRIBUTING.md](CONTRIBUTING.md). Not affiliated with Xiaomi, Qualcomm or Microsoft.
