# Installing

**Not tested as a whole yet** (see [STATUS.md](STATUS.md)). Read everything first. Back up your data and, from a recovery, at least
the partitions `persist`, `modemst1`, `modemst2`, `fsg` and `fsc`: they hold your phone's own calibration and radio data, and nobody
can give you a copy. Keep those backups private. Never relock the bootloader with changed partitions.

You need: a Poco F3 with unlocked bootloader and stock MIUI 14 firmware (tested: `V14.0.8.0.TKHCNXM`, others are untested), the kit from [BUILD.md](BUILD.md), `fastboot`, and a **Windows 11 22H2 ARM64 image, build
22621** (`install.wim`). Other builds are untested, and `prepare_windows.ps1` refuses them.

1. **Partitions.** Make room in the phone's storage for an EFI partition (FAT32, about 500 MB) and a Windows partition (NTFS, 64 GB or
   more). This usually means shrinking `userdata`, which erases Android's data. The exact commands depend on your partition table, so
   follow a current guide for alioth and check each number twice; a mistake here can brick the phone.
2. **Connect the storage to the PC** (mass storage mode) and give both partitions drive letters, here `W:` (Windows) and `S:` (EFI).
3. **Apply Windows**, in an administrator terminal:

   ```
   dism /Apply-Image /ImageFile:install.wim /Index:<edition> /ApplyDir:W:\
   ```
4. **Add the kit** (this checks that the two drives are not this PC, that Windows is ARM64 and that the build fits):

   ```
   powershell -ExecutionPolicy Bypass -File <kit>\setup\prepare_windows.ps1 -Windows W: -Esp S:
   ```
5. Eject both drives, put the phone into fastboot (hold Volume Down while it starts) and run `fastboot boot boot.img`.
   This starts Windows once and leaves the installed Android boot image alone, so repeat it for every start.
6. The first start takes long. It creates the account **User without a password** and signs in. `first_boot.ps1` then finishes the
   devices and restarts a few times; use step 5 again whenever the phone does not come back to Windows by itself.
   It is done when `C:\woa-alioth\setup\first_boot.log` says `finished`.
7. Set a password, language, keyboard and time zone in Settings. Turn off automatic driver updates, so that Windows Update does not
   replace these drivers.

## Touch keyboard
Windows hides the touch keyboard when it sees a physical keyboard, and the phone's volume and power buttons announce themselves as one.
The setup takes the driver off that part of the buttons (they keep working) and sets the keyboard to appear whenever a text field is
tapped. Change it in *Settings > Time & language > Typing > Touch keyboard*.

## Checking an installation
As administrator, this lists every setting that differs and changes nothing:

```
powershell -ExecutionPolicy Bypass -File C:\woa-alioth\setup\first_boot.ps1 -Check
```

## Avoid
Hibernation and Fast Startup, which uses it: hibernation crashes on this phone. The setup turns both off.
