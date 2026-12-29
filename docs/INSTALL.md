# Installing

**Not tested as a whole yet** (see [STATUS.md](STATUS.md)). Read everything first. Back up your data and, from a recovery, at least
the partitions `persist`, `modemst1`, `modemst2`, `fsg` and `fsc`: they hold your phone's own calibration and radio data, and nobody
can give you a copy. Keep those backups private. Never relock the bootloader with changed partitions.

You need: a Poco F3 with unlocked bootloader and stock MIUI 14 firmware (tested: `V14.0.8.0.TKHCNXM`, others are untested), the kit from [BUILD.md](BUILD.md), `fastboot`, and a **Windows 11 26H2 ARM64 image, build
26300** (`install.wim`). `prepare_windows.ps1` warns about other builds. 24H2 and 25H2 are untested; older ones do not fit the graphics drivers, see [STATUS.md](STATUS.md#graphics-drivers).

1. **Partitions.** Make room in the phone's storage for an EFI partition (FAT32, about 500 MB) and a Windows partition (NTFS, 64 GB or
   more). This usually means shrinking `userdata`, which erases Android's data. The exact commands depend on your partition table, so
   follow a current guide for alioth and check each number twice; a mistake here can brick the phone.
2. **Connect the storage to the PC** (mass storage mode) and give both partitions drive letters, here `W:` (Windows) and `S:` (EFI).
3. **Apply Windows**, in an administrator terminal:

   ```
   dism /Apply-Image /ImageFile:install.wim /Index:<edition> /ApplyDir:W:\
   ```
4. **Add the kit** (this checks that the two drives are not this PC and that Windows is ARM64):

   ```
   powershell -ExecutionPolicy Bypass -File <kit>\setup\prepare_windows.ps1 -Windows W: -Esp S:
   ```
   **Do not skip this script or add the drivers by hand instead.** It also puts the sensor files and the phone part of the setup in
   place. Without them Windows starts and looks fine, but crashes after about 20 minutes, see
   [below](#blue-screens-or-missing-parts).
5. Eject both drives, put the phone into fastboot (hold Volume Down while it starts) and run `fastboot boot boot.img`.
   This starts Windows once and leaves the installed Android boot image alone, so repeat it for every start. Later you can make the
   phone start Windows [without a PC](#starting-without-a-pc-optional).
6. The first start takes long and restarts; use step 5 again whenever the phone does not come back to Windows by itself. Windows sets
   the devices up from the driver packages. `machine_setup.ps1` runs once on the way: it trusts the kit's certificate and then adds the
   packages in `drivers_phone`, which would lose against Windows' own drivers before that. Then the account **User without a password**
   is created and signed in, and `first_boot.ps1` sets the sound formats.
   It is done when `C:\woa-alioth\setup\first_boot.log` says `finished`.
7. Set a password, language, keyboard and time zone in Settings. Turn off automatic driver updates, so that Windows Update does not
   replace these drivers.

## Starting without a PC (optional)
Only do this when Windows runs well with `fastboot boot boot.img`. It replaces Android's boot image, so **Android no longer starts**.
Done on one phone, on 28 December 2026: restarts from fastboot and from Windows came back to Windows by themselves. Starting after a
complete power-off was not tried. A script did these steps there; the commands below do the same, but were not run in exactly this form.

The bootloader gives up on a slot after 7 starts unless the slot is marked *successful*. Android sets that mark, Windows does not, and
only the running slot can be marked. That is why the recovery has to run once from the slot that Windows will use. The steps use slot `a`
for Windows and slot `b` for the recovery. You need a recovery for alioth with root `adb` that works from `boot_b` (used here: OrangeFox
R11.1), and `slotmark`, which you build from [`uefi/slotmark`](../uefi/slotmark/slotmark.c), because that recovery has no `bootctl`.

1. Start the recovery from slot b. Save `boot_a`, `boot_b`, `vendor_boot_a` and `vendor_boot_b` to the PC, for example
   `adb pull /dev/block/by-name/boot_a boot_a.img`. `boot_a.img` is your way back to Android.
2. Copy the recovery to slot a and compare the two checksums, they must be equal:

   ```
   adb shell "dd if=/dev/block/by-name/boot_b of=/dev/block/by-name/boot_a bs=1M; sync"
   adb shell "sha256sum /dev/block/by-name/boot_a /dev/block/by-name/boot_b"
   ```
3. Start it from slot a. The last command must answer `_a`:

   ```
   adb reboot bootloader
   fastboot --set-active=a
   fastboot reboot recovery
   adb shell getprop ro.boot.slot_suffix
   ```
4. Write the kit's `boot.img` and read it back. The last two checksums must be equal:

   ```
   adb push boot.img slotmark /tmp/
   adb shell "dd if=/tmp/boot.img of=/dev/block/by-name/boot_a bs=2048 conv=notrunc; sync; sha256sum /tmp/boot.img"
   adb shell "head -c $(stat -c %s /tmp/boot.img) /dev/block/by-name/boot_a | sha256sum"
   ```
   In PowerShell put the last command in single quotes, otherwise the PC evaluates the `$(...)`.
5. Mark the slot. It must end with `slot 0 _a: bootable 1, successful 1`:

   ```
   adb shell "chmod 755 /tmp/slotmark; /tmp/slotmark mark; sync"
   adb reboot
   ```

Afterwards:
- Fastboot: hold Volume Down while the phone restarts.
- `fastboot --set-active` removes the mark. If you use it (the recovery is in slot b), repeat steps 2 to 5 to go back.
- Do not start the recovery with `fastboot boot` while slot a is active: here the phone hung and needed Power + Volume Down.

## Touch keyboard
Windows hides the touch keyboard when it sees a physical keyboard, and the phone's volume and power buttons announce themselves as one.
The package `f3btnkbd` takes the driver off that part of the buttons (they keep working), and the setup makes the keyboard appear
whenever a text field is tapped. Change it in *Settings > Time & language > Typing > Touch keyboard*.

## Checking an installation
Double-click `C:\woa-alioth\setup\check.bat` on the phone. It changes nothing, says for each step of the setup whether it is in order
and writes a report `check_<date>.txt` next to it.

These devices always show a problem and can be ignored: `ACPI\` `QCOM2513`, `QCOM252A`, `QCOM2556`, `QCOM25B0`, `QCOM25C2`, `QCOM25E5`,
`FSA04480`, `SSDE`, the camera (`QCOM_AVSTREAM_8250`), and one each of `QCOM250A` (BAM), `QCOM2516` (UART) and `DEV_2510` (Slimbus),
of which others work.

## Blue screens or missing parts
Signs that steps of the setup were skipped:

| Sign | Missing |
| --- | --- |
| Blue screen `0x14B` about 20 minutes after each start, perhaps also `0xD1` in `qcglink8250.sys` | the files for the sensor processor |
| USB-C works only with extra power or not at all, or the graphics driver had to be chosen by hand | the drivers in `drivers_phone`, or their certificate was not trusted yet when they were added |
| The touch keyboard does not appear by itself | the button driver, as above |
| No file `C:\woa-alioth\setup\machine_setup.log` | the automatic setup never ran |

If `C:\woa-alioth` is not there, copy the whole kit to it. Unplug everything from USB-C, double-click `C:\woa-alioth\setup\repair.bat`
and restart. The screen can go black for a moment if the graphics driver is replaced. Then run `check.bat`. It must be the kit this
Windows was set up with: the script compares the packages and stops if they are of another version. `repair.bat` itself has not run on a
phone yet; the same repair by hand (sensor files, USB-C) worked on a second Poco F3.

## Avoid
- Fast Startup: never tested on this phone, the setup turns it off.
- Hibernation with a `boot.img` from before 29 December 2026: it crashes the phone. When you update an older installation, replace the start image **and**
  all drivers first; `setup\repair.bat` turns hibernation on only if the start image supports it.
