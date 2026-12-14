# Updating PSBBN on the console

`make update` installs PSBBN update packages on a running PS2 over the network, so the drive
stays in the console. It does what the "Update PS2 System Software" option of the
[PSBBN Definitive Project](https://github.com/CosmicScale/PSBBN-Definitive-Project) installer does
to a drive connected to a PC (extract each package over the partitions), over telnet instead.

With the Definitive Patch v4.3.0 or later, PSBBN's own System Update already downloads the
official Definitive updates on the console. `make update` is for the rest: a package you build
yourself (a custom `bn`, modules, pages, textures), an older install, or an update you want to
apply from a file on your PC.

## What it needs

- The console on the network with PSBBN running and telnet open (the Definitive Patch opens it;
  `PS2_USER` and `PS2_PASSWORD` override the default login, as for `make test`).
- `make venv` once, for `telnetlib3`.
- Packages laid out like the Definitive archives at
  <https://archive.org/download/psbbn-definitive-patch-v5>: one top directory per partition,
  such as `__linux.4/bn/bn`. A directory with that layout works too.

## Use

```
make update-probe PS2=192.168.1.50          # once: which __linux.N is mounted where
.venv/bin/python tools/update_ps2.py --dry-run psbbn-definitive-patch-v5.0.0.tar.gz
make update PS2=192.168.1.50 PKG="psbbn-definitive-patch-v5.0.0.tar.gz language-pak-eng-v1.2.0.tar.gz"
make update-rollback PS2=192.168.1.50       # put back what the last update replaced
```

`PKG` lists the packages in the order to apply them: the patch, then the language pack, then the
channels, as the installer does. `ARGS` passes other
options of `tools/update_ps2.py`: `--user-data` also writes `__linux.7` (shortcuts, settings) and
`__linux.8` (music), which an update leaves alone by default, as the installer does; `--map
4=/opt0` names a mount point by hand.

## With your own build

An official package replaces `/opt0/bn/bn` and the modules with CosmicScale's. To run this
repository's build on top of the new version, deploy it again afterwards:

```
make update PS2=<ip> PKG="..."      # CosmicScale's update
make build && make deploy PS2=<ip>  # then your build over it
```

`make deploy` alone does not install an official update: it only copies what `make build` made.

## What it does and keeps

For each `__linux.N` partition in the packages, on the console:

1. finds its mount point (`/dev/hdaN` in `/proc/mounts`), or mounts it under `/tmp`, and stops if
   none of the package's top directories is already there, which would mean the wrong partition;
2. checks the free space, downloads the package next to the files and checks it with `gzip -t`,
   so a broken download changes nothing;
3. saves the files it is about to replace in `.psbbn-update/backup.tar.gz` at the root of the
   partition and lists the files it adds in `.psbbn-update/added.txt` (one level of undo);
4. extracts it, keeping the screen size of the settings page and the
   lines `make deploy` added to `/opt0/bn/autostart.sh` (the USB pad module, the SSH server), and forgets the `.orig` files of `make deploy` for the files it replaced, so that
   `make rollback` does not bring back an older `bn`;
5. syncs the disk; restart the console from the PSBBN menu (a reboot from the shell hangs it).

## Limits

- Since the Definitive Patch 5.1.0 the confirm button (X or O) is a System Setting of PSBBN, kept
  as `[pad] enter` in `__sysconf/conf/system.ini`, a PFS partition that this tool cannot write. The
  PC installer adds it (cross for every language but Japanese) when it is missing; after an update
  through this tool, set it once in the System Settings instead. Without the Controller group in
  the System Settings (an older language pack), write `2` in `/opt0/bn/sysconf/padswap`: cross
  confirms on the pads (`1` the same without the exception for the 8BitDo receiver's white mode,
  `0` circle); the file wins over the setting for the pads only, since such a language pack already
  names cross as the confirm button on screen.

- Files for the PFS partitions (`__system`, `__sysconf`, `__contents`, `__common`), such as the
  kernel in `__system/p2lboot/vmlinux` or OSDMenu, cannot be written from PSBBN's Linux. They
  are listed and skipped; copy them with wLaunchELF or run the PC installer for them.
- The Definitive version number lives on the exFAT partition, which PSBBN does not mount, so the
  PC installer may still offer an update you already installed this way.
- Not yet tried on a real console. `make update-probe` first, and `--dry-run` to see what a
  package will write, are the safe way to start.
