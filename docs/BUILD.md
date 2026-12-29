# Building the kit

Needed: Windows 10/11 x64 PC, Python 3.10+, several GB of free space.

## 1. Compiler and tools
- Visual Studio (Community is enough) with *MSVC ARM64 build tools*. It is found automatically; `WOA_MSVC` overrides the version.
- These NuGet packages, version 10.0.28000.x, each unpacked (they are zip files) into a folder with its lower-case name below `sdk`
  (or anywhere else, with the environment variable `WOA_SDK` pointing there): `microsoft.windows.sdk.cpp`,
  `microsoft.windows.sdk.cpp.arm64`, `microsoft.windows.sdk.cpp.x64`, `microsoft.windows.sdk.buildtools`,
  `microsoft.windows.wdk.arm64`, `microsoft.windows.wdk.x64`

## 2. Third-party files (not included)
| What | Where |
| --- | --- |
| Driver pack | `git clone -c core.autocrlf=false https://github.com/WOA-Project/windows_silicon_qcom_kona` (or its ZIP, unpacked), commit `22221a09e02cb7054792427af60299b1c34d3c3e`. Read its `LICENSE.md` |
| `Mu-alioth-0.img` | [Mu-Silicium release v4.2](https://github.com/Project-Silicium/Mu-Silicium/releases/tag/v4.2) |
| Wi-Fi driver | Microsoft Update Catalog, Qualcomm QCA639x driver 1.0.1760.20 for ARM64 (contains `qcwlan6800sc8180.inf`), unpacked with `expand -F:*` |
| Firmware | your phone or the official fastboot ROM, see below |

The build stops if the pack or the image is another version than the one this was made with.

### Firmware
**Tested version: `V14.0.8.0.TKHCNXM`** (MIUI 14, Android 13, the China release for alioth). Global, European, Indian and other releases
have a different ending and are **untested**. Look yours up in Android under *Settings > About phone*.

Put these files into one folder:

| File | From the phone (recovery with root `adb`, vendor mounted) | From the official fastboot ROM |
| --- | --- | --- |
| `modem.img` | `adb pull /dev/block/by-name/modem_a modem.img` | `images\NON-HLOS.bin` |
| `bluetooth.img` | `adb pull /dev/block/by-name/bluetooth_a bluetooth.img` | `images\BTFM.bin` |
| `vendor\firmware\a650_zap.*` | `adb pull /vendor/firmware`, keep only `a650_zap.*` | inside `super.img`, partition `vendor` |
| `vendor\firmware\cs35l41-dsp1-spk-prot*revb2*` | from the same folder: 3 files, speaker protection | inside `super.img`, partition `vendor` |
| `vendor\etc\sensors\config\*.json` | `adb pull /vendor/etc/sensors/config` | inside `super.img`, partition `vendor` |

Use the slot (`_a` or `_b`) that holds your stock firmware. Then:

```
python -I vendor\get_firmware.py <that folder> fw
```

The script takes everything the drivers need out of these files (audio DSP, sensor DSP, video, GPU, Bluetooth, sensor settings) and says for
each one whether it is `same as tested`. If one differs, you get a note and everything continues: it may well work, it just has not been tried. Please report the result. You can instead give the script the files
of the tested ROM. That needs no flashing, but is untested on phones with another release. **Do not flash another region's ROM for this**, and never
lock the bootloader on one: that can brick the phone.

## 3. Certificates (once)
Windows only loads these drivers if they are signed by a certificate the phone trusts. This makes your own:

```
powershell -ExecutionPolicy Bypass -File build\make_certs.ps1
```

Private keys stay in your Windows certificate store. Never share them: whoever has them can sign drivers your phone trusts.

## 4. Kit

```
python -I build\assemble.py --pack <windows_silicon_qcom_kona> --mu <Mu-alioth-0.img> --firmware fw --wifi <wifi folder> --out <new folder>
```

It compiles our drivers, builds `boot.img` (and reports whether it is identical to the tested image), patches and checks the
packages, and signs everything. **Do not publish the kit**: it contains Qualcomm, Xiaomi and Microsoft files.

## Changing things
- One driver: `python -I build\build_drivers.py out f3batt`
- A patched vendor file: `python -I build\f3delta.py make <original> <changed> <patch>`, then update its SHA-256 in `vendor\packages.json`
- ACPI tables: `uefi\dsdt-tools` holds the scripts the DSDT changes were made with; `uefi\transplant_acpi.py` puts tables into an image
