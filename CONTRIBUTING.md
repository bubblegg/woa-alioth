# Contributing

Reports from other Poco F3 phones are the most useful thing right now, above all from a fresh installation.

**Never post or commit**
- Qualcomm, Xiaomi or Microsoft files, also not patched ones, and no finished kit. Patches (`.f3d`) only.
- backups of `persist`, `modemst1`, `modemst2`, `fsg` or `fsc`: they identify your phone.
- certificates' private keys, memory dumps, or full logs without looking at them first. Logs can contain your user name, Wi-Fi names,
  serial number, and network and Bluetooth addresses.

**Changes**
- Keep to one topic per pull request, and say what you tested, on which phone and with which Windows build.
- Fix the cause. No keep-alive tricks, timers or disabled checks that only hide a problem.
- After changing a patched vendor file, make a new patch with `build/f3delta.py` and look at its size: it must hold your change, not a copy
  of the file.
