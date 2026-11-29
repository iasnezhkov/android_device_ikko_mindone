---
name: Problem report
about: Something does not build, flash, or work
---

**Device**
- [ ] iKKO MindOne
- [ ] another MT6789 / MT8781 device (which one?)

**Build and environment**
- LineageOS build (`getprop ro.lineage.version`):
- Active slot (`getprop ro.boot.slot_suffix`):
- Kernel (`uname -r`):
- Stock firmware version prior to installation (e.g. V13 / V14):
- Install method (WebUSB installer / `mindone-install.py` / manual `fastboot`+`sideload` / Updater OTA):
- Sideloaded `copy-partitions-mindone.zip` on first install (yes / no / N/A):
- GApps installed (none / MindTheGapps 17.0.0 / other, exact filename):

**Steps to reproduce**
```
(exact commands or UI steps)
```

**What happened**
```
(actual output; attach `adb bugreport`, or for boot issues `dmesg` and `logcat -b all -d`)
```

**What you expected**
