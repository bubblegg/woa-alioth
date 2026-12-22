# Licences and credits

| Part | Licence |
| --- | --- |
| `drivers/pep` | MIT, see [drivers/pep/LICENSE](drivers/pep/LICENSE): [QualcommPEP](https://github.com/NikkaGames/QualcommPEP), branch `sm8845`, with our SM8250 port and changes |
| everything else written for this project | GPL-2.0-only, see [LICENSE](LICENSE). Several drivers follow the register sequences of the Linux kernel drivers for the same hardware. |
| `vendor/patches/*.f3d` | differences to files of Qualcomm. They hold our changes, are useless without the original files, and give no rights to those files. |
| `uefi/*.f3d` | differences to the ACPI tables inside the Mu-Silicium image. The graphics section (`GPU0`) is adapted from the alioth DSDT published by the Renegade Project, which itself follows Qualcomm's firmware layout. |

Not included, and not covered by these licences: Qualcomm drivers, Xiaomi firmware, Microsoft files. Everybody has to get those from
the sources named in [docs/BUILD.md](docs/BUILD.md), under the terms given there.

## Built on
- [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) (Project Silicium): the UEFI firmware
- [windows_silicon_qcom_kona](https://github.com/WOA-Project/windows_silicon_qcom_kona) (WOA Project): the Snapdragon 865 driver pack
- [QualcommPEP](https://github.com/NikkaGames/QualcommPEP) by Nika Okromtchedlishvili: the power management driver
- Renegade Project: ACPI tables for alioth
- Linux kernel and its Qualcomm, Cirrus Logic and FocalTech drivers: hardware documentation in the form of code

If you own something in here and object to it, please open an issue.
