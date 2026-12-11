# usbpad

A kernel module for the PSBBN kernel (PS2 Linux 2.4.17_mvl21) that lets `bn` read USB game pads.

The HID driver built into that kernel reads at most 32 bytes per report, so the reports of a
DualShock 3 (49 bytes), DualShock 4 and DualSense (64 bytes) are dropped, and joydev crashes the
kernel when it meets a pad. `bn` reads the pads itself through usbdevfs (`src/input/usbpad.cpp`);
this module only keeps HID away from them (see the top of `usbpad.c`). Xbox 360 pads are not HID
and work without it.

Build it with `make kmod` (after `make bootstrap`): `build/kmod/usbpad.o`. Put `cat /proc/ksyms`
of the console in `orig/ksyms.txt` first, so that it carries the kernel's symbol versions.

Try it on the console by hand before anything loads it at boot:

```sh
insmod /tmp/usbpad.o        # -f if insmod complains about the kernel version
dmesg | tail                # "usbpad: holding 054c:0268 interface 0 for bn" for each pad
rmmod usbpad                # the pads go back to HID
```
