#!/usr/bin/env python3
"""Install a PSBBN update package on a running PS2 over the network, without taking the drive out
(`make update`, `make update-rollback`, `make update-probe`).

Usage: .venv/bin/python tools/update_ps2.py HOST PACKAGE [PACKAGE ...] [options]
       .venv/bin/python tools/update_ps2.py HOST --rollback [--no-reboot]
       .venv/bin/python tools/update_ps2.py HOST --probe
       .venv/bin/python tools/update_ps2.py --dry-run PACKAGE [PACKAGE ...]
       (on the host, from the repository root; `make venv` installs telnetlib3)

PACKAGE is a .tar.gz (or .tar, or a directory) laid out like the Definitive Patch archives
(psbbn-definitive-patch-vX.Y.Z.tar.gz, language-pak-<lang>-vX.Y.Z.tar.gz, channels-<lang>-...):
one top directory per APA partition (__linux.4/bn/bn, __system/p2lboot/vmlinux, ...). The PC
installer of the Definitive Project extracts them over the partitions of the drive connected to
the PC; this does the same on the console itself, over telnet. Packages are applied in the order
given (the installer's order is patch, then language pack, then channels).

Options:
  --no-reboot        do not restart the console at the end
  --user-data        also write __linux.7 (/opt1: shortcuts, settings) and __linux.8 (music), which
                     the Definitive installer leaves alone when it updates; skipped by default
  --map N=PATH       the mount point of __linux.N, when the console's own table is not to be used
  --dry-run          show what would be installed, without a console

What happens, per __linux.N partition of the packages:
1. its files are repacked under build/update/ and served over HTTP on the address this machine
   uses to reach the console;
2. on the console (one downloaded shell script, as the console's shell drops long typed lines):
   - the partition is found in /proc/mounts (__linux.N is /dev/hdaN on PSBBN's kernel), or
     mounted under /tmp if it is not; a partition that holds none of the package's top
     directories is taken for the wrong one, and nothing is written;
   - its free space is checked against the package and the backup;
   - the package is downloaded next to the files (PATH/.psbbn-update/) and checked with gzip -t
     before anything is replaced, so a broken download leaves the install as it was;
   - the files it replaces are saved in PATH/.psbbn-update/backup.tar.gz, and the files it adds
     listed in PATH/.psbbn-update/added.txt (one level of undo: each update replaces the last
     backup);
   - it is extracted. tar unlinks a file before writing it, so the running bn is not written to;
   - the screen size of the settings page (bn/script/utility/sysconf.xml) is kept as it was, as
     the Definitive installer does, and so are the lines of make deploy in bn/autostart.sh
     (usbpad.o, the SSH server); the X/O choice is in system.ini since the Definitive Patch 5.1.0;
   - the .orig files of `make deploy` for files the update replaced are removed, so that
     `make rollback` does not put back an older bn.
3. sync, and the console restarts.

Files for the PFS partitions (__system, __sysconf, __contents, __common: the kernel, OSDMenu,
...) cannot be written from PSBBN's Linux: they are listed and skipped. Copy those with
wLaunchELF, or with the PC installer.

--rollback extracts every partition's backup.tar.gz, removes the files of added.txt, deletes the
backup, and restarts. --probe prints the console's mounts and which __linux.N each one is.
"""
import asyncio
import functools
import http.server
import importlib.util
import io
import os
import re
import shutil
import socket
import sys
import tarfile
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


@functools.lru_cache()
def ps2():
    """tools/test_ps2.py by its path, for the telnet session (login, Session.run); not for --dry-run."""
    spec = importlib.util.spec_from_file_location('open_bn_test_ps2', os.path.join(ROOT, 'tools', 'test_ps2.py'))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod

OUT = 'build/update'
SCRIPT = 'run.sh'  # under OUT
STATE = '.psbbn-update'  # under each partition's mount point
STEP_TIMEOUT = 3600  # a language pack is a few hundred MB, the console's network is slow
USER_DATA = {7, 8}  # left alone by the Definitive installer on an update
LINUX = re.compile(r'^__linux\.(\d+)$')
# Files of __linux.4 that hold the user's choices, kept as they were (PSBBN-Installer.sh, MODE=update)
# Files of __linux.4 kept as they were. None since the Definitive Patch 5.1.0: the confirm button is the
# [pad] enter of system.ini, which bn reads, and the installer no longer swaps the button textures.
KEEP = []
SYSCONF = 'bn/script/utility/sysconf.xml'
DEPLOY_ORIG = {'bn/bn'}  # files of __linux.4 a deploy keeps as .orig, besides bn/modules/*.so

# Shell functions of the console side: short lines, plain sh.
PRELUDE = r'''set -e
fail() { echo "error: $*"; exit 1; }
# mp N: the mount point of /dev/hdaN, mounted under /tmp when it is not
mp() {
  P=$(awk -v d=/dev/hda$1 '$1 == d { print $2; exit }' /proc/mounts)
  if [ -z "$P" ]; then
    P=/tmp/psbbn-update.$1
    mkdir -p $P
    mount -t ext2 /dev/hda$1 $P || fail "__linux.$1 (/dev/hda$1) is not mounted and cannot be"
    echo "mount      __linux.$1 on $P"
  fi
}
'''

PARTITION = r'''# __linux.{n}
{where}
D=$P/{state}
cd $P
F=0
for t in {tops}; do if [ -e "$t" ]; then F=1; fi; done
[ $F = 1 ] || fail "$P does not look like __linux.{n}: none of {tops} is there (use --map {n}=PATH)"
A=$(df -k $P | awk 'NR > 1 {{ a = $(NF - 2) }} END {{ print a }}')
[ "$A" -ge {need} ] || fail "__linux.{n} ($P): {need} KB needed, $A KB free"
mkdir -p $D
rm -f $D/new.tar.gz
wget -q -O $D/new.tar.gz "$U/{pkg}"
wget -q -O $D/files.txt "$U/{files}"
gzip -t $D/new.tar.gz || fail "the download of {pkg} is broken"
rm -f $D/backup.tar.gz $D/added.txt $D/have.txt
touch $D/added.txt $D/have.txt
while read f; do
  if [ -e "$f" ] || [ -L "$f" ]; then echo "$f" >> $D/have.txt
  else echo "$f" >> $D/added.txt; fi
done < $D/files.txt
if [ -s $D/have.txt ]; then tar czf $D/backup.tar.gz -T $D/have.txt; fi
{keep_before}
tar xzf $D/new.tar.gz
{keep_after}
rm -f $D/new.tar.gz $D/have.txt $D/files.txt
echo "update     __linux.{n} ($P): {count} files, backup in $D"
cd /
'''

# Run in __linux.4 around the extraction: the X/O textures as they were, and the screen size of the
# settings page put back into the new sysconf.xml (the installer does the same with sed).
KEEP_BEFORE = r'''if [ -e bn/autostart.sh ]; then
  grep -e usbpad.o -e /opt0/ssh/sshd.sh bn/autostart.sh > $D/autostart.keep || true
fi
{keep_save}
V=
if [ -e {sysconf} ] && command -v perl >/dev/null; then
  V=$(perl -0ne 'print $1 if /<menu id="sysconf_value_2_0">.*?<item value="([^"]*)"/s' {sysconf})
fi'''
KEEP_AFTER = r'''{keep_restore}
if [ -n "$V" ]; then
  export V
  perl -0pi -e 's{{(<menu id="sysconf_value_2_0">.*?<item value=")[^"]*}}{{$1$ENV{{V}}}}s' {sysconf}
  echo "keep       screen size $V"
fi
for f in {orig}; do
  if [ -e "$f.orig" ]; then rm -f "$f.orig"; echo "forget     $P/$f.orig (make deploy's original)"; fi
  if [ -e bn/deploy-added.txt ]; then
    grep -vx "$P/$f" bn/deploy-added.txt > $D/da.txt || true
    mv $D/da.txt bn/deploy-added.txt
  fi
done
if [ -s $D/autostart.keep ]; then
  while read -r l; do
    if ! grep -qxF "$l" bn/autostart.sh 2>/dev/null; then
      echo "$l" >> bn/autostart.sh; echo "keep       autostart.sh: $l"
    fi
  done < $D/autostart.keep
fi
rm -f $D/autostart.keep
{xml}'''
XML_ORIG = 'rm -f bn/script-xml.orig.tar.gz'

ROLLBACK = r'''# __linux.{n}
if {where}; then
  D=$P/{state}
  if [ -e $D/added.txt ]; then
    cd $P
    while read f; do rm -f "$f"; done < $D/added.txt
    if [ -e $D/backup.tar.gz ]; then tar xzf $D/backup.tar.gz; fi
    rm -f $D/backup.tar.gz $D/added.txt
    echo "rollback   __linux.{n} ($P)"
    cd /
  fi
fi
'''
# mp, for a rollback: a partition that cannot be mounted has nothing to put back
MP_TRY = r'''mp_try() {
  P=$(awk -v d=/dev/hda$1 '$1 == d { print $2; exit }' /proc/mounts)
  if [ -z "$P" ]; then
    P=/tmp/psbbn-update.$1
    mkdir -p $P
    mount -t ext2 /dev/hda$1 $P 2>/dev/null
  fi
}
'''

PROBE = r'''for d in $(awk '$1 ~ /^\/dev\/hda[0-9]+$/ { print $1 }' /proc/mounts); do
  echo "__linux.${d#/dev/hda}  $(awk -v d=$d '$1 == d { print $2, $3 }' /proc/mounts)"
done
echo
df -k
'''


class Package:
    """The members of one package, by top directory."""

    def __init__(self, path):
        self.path = path
        self.parts = {}  # top -> [(name under top, TarInfo, data or None)]
        if os.path.isdir(path):
            buf = io.BytesIO()
            with tarfile.open(fileobj=buf, mode='w') as t:
                t.add(path, arcname='.')
            buf.seek(0)
            tar = tarfile.open(fileobj=buf, mode='r')
        else:
            tar = tarfile.open(path, 'r:*')
        with tar:
            for m in tar.getmembers():
                name = os.path.normpath(m.name).lstrip('/')
                if name.startswith('..'):
                    sys.exit(f'error: {path}: {m.name} is outside the package')
                top, _, rest = name.partition('/')
                if not rest or top == '.':
                    continue
                data = tar.extractfile(m).read() if m.isfile() else None
                self.parts.setdefault(top, []).append((rest, m, data))


def write_partition(members, pkg, files):
    """Repacks `members` under the partition's root into OUT/pkg; returns (files, bytes)."""
    names, size = [], 0
    with tarfile.open(f'{OUT}/{pkg}', 'w:gz', format=tarfile.GNU_FORMAT) as t:
        for rest, m, data in members:
            info = tarfile.TarInfo(rest)
            for a in ('mode', 'mtime', 'type', 'linkname', 'uid', 'gid', 'uname', 'gname'):
                setattr(info, a, getattr(m, a))
            if m.islnk():  # a hard link names its target from the archive's root
                info.linkname = os.path.normpath(m.linkname).lstrip('/').partition('/')[2]
            info.size = len(data) if data is not None else 0
            t.addfile(info, io.BytesIO(data) if data is not None else None)
            if not m.isdir():
                names.append(rest)
                size += info.size
    with open(f'{OUT}/{files}', 'w', newline='\n') as f:
        f.write(''.join(n + '\n' for n in names))
    return names, size


def where(n, maps):
    return f'P={maps[n]}' if n in maps else f'mp {n}'


def plan(packages, user_data):
    """[(n, pkg file, file list, members)], and the skipped tops with their file counts."""
    steps, skipped = [], {}
    for i, p in enumerate(packages):
        for top in sorted(p.parts, key=lambda t: (not LINUX.match(t), t)):
            members = p.parts[top]
            files = [r for r, m, _ in members if not m.isdir()]
            m = LINUX.match(top)
            if not m or (int(m.group(1)) in USER_DATA and not user_data):
                why = 'PFS partition, not reachable from Linux' if not m else 'user data, see --user-data'
                skipped.setdefault((os.path.basename(p.path), top, why), []).extend(files)
                continue
            steps.append((int(m.group(1)), i, top, members))
    return steps, skipped


def build(packages, user_data, maps):
    """Writes OUT; returns (deploy script, summary lines)."""
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(OUT)
    steps, skipped = plan(packages, user_data)
    lines, summary = ['U=$1', PRELUDE], []
    for n, i, top, members in steps:
        pkg, files = f'{i}-linux{n}.tar.gz', f'{i}-linux{n}.txt'
        names, size = write_partition(members, pkg, files)
        tops = ' '.join(sorted({r.split('/')[0] for r in names} | {r for r, m, _ in members if m.isdir() and '/' not in r}))
        # the download, the backup (at most the size of the files) and the new files, in KB, plus 1 MB
        need = (os.path.getsize(f'{OUT}/{pkg}') + 2 * size) // 1024 + 1024
        before = after = ''
        if n == 4:
            save = ''.join(f'if [ -e {k} ]; then cp -p {k} $D/{k.replace("/", "_")}.keep; fi\n' for k in KEEP)
            restore = ''.join(f'if [ -e $D/{k.replace("/", "_")}.keep ]; then mv $D/{k.replace("/", "_")}.keep {k}; fi\n'
                              for k in KEEP)
            orig = sorted(r for r in names if r in DEPLOY_ORIG or re.match(r'bn/modules/[^/]+\.so$', r))
            xml = XML_ORIG if any(re.match(r'bn/script/.*\.xml$', r) for r in names) else ''
            before = KEEP_BEFORE.format(keep_save=save, sysconf=SYSCONF)
            after = KEEP_AFTER.format(keep_restore=restore, sysconf=SYSCONF, orig=' '.join(orig) or '""', xml=xml)
        lines.append(PARTITION.format(n=n, where=where(n, maps), state=STATE, tops=tops, need=need,
                                      pkg=pkg, files=files, count=len(names), keep_before=before,
                                      keep_after=after))
        summary.append(f'install    {os.path.basename(packages[i].path)}: {top}, {len(names)} files, '
                       f'{size // 1024} KB')
    for (pkg, top, why), files in skipped.items():
        summary.append(f'skip       {pkg}: {top}, {len(files)} files ({why})')
        summary += [f'             {f}' for f in files[:8]] + ([f'             ...'] if len(files) > 8 else [])
    if not steps:
        sys.exit('\n'.join(summary + ['error: nothing in these packages can be installed from the console']))
    with open(f'{OUT}/{SCRIPT}', 'w', newline='\n') as f:
        f.write('\n'.join(lines) + 'echo "update     done"\n')
    return summary


def rollback_script(maps):
    parts = [ROLLBACK.format(n=n, where=f'P={maps[n]}' if n in maps else f'mp_try {n}', state=STATE)
             for n in range(1, 10) if n != 2]  # __linux.2 is the swap
    return 'set -e\n' + MP_TRY + ''.join(parts) + 'echo "rollback   done"\n'


def serve(host):
    """Serves OUT on the address that routes to `host`; returns the server's URL."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((host, 23))
        ip = s.getsockname()[0]
    server = http.server.ThreadingHTTPServer((ip, 0), functools.partial(ps2().Quiet, directory=OUT))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return f'http://{ip}:{server.server_address[1]}'


async def main_async(host, mode, reboot):
    url = serve(host)
    s = await ps2().login(host)
    try:
        rc, out = await s.run(f'wget -q -O /tmp/psbbn-update.sh {url}/{SCRIPT}')
        if rc:
            sys.exit(f'error: the console could not download {url}/{SCRIPT} ({rc}): {out.strip()}'
                     ' (a firewall on this machine?)')
        rc, out = await s.run(f'sh /tmp/psbbn-update.sh {url} 2>&1; R=$?; rm -f /tmp/psbbn-update.sh; (exit $R)',
                              STEP_TIMEOUT, echo=ps2().Echo())
        if rc:
            sys.exit(f'error: {mode} stopped on the console ({rc}). A partition already updated keeps '
                     'its backup: make update-rollback puts it back')
        if mode == 'probe':
            return 0
        await s.run('sync')
        # No reboot from here: /sbin/reboot from a shell leaves the PS2 on a black screen. PSBBN
        # restarts by loading a program through /dev/akmem first and then calling /sbin/reboot
        # (bn_do_reboot, src/app/bnexec.cpp), which its menu does.
        await s.run('sync')
        print('restart    not done: restart the console from the PSBBN menu, or power it off and on')
        print('           (a reboot from the shell leaves PSBBN on a black screen)')
    finally:
        try:
            s.writer.write(b'exit\r\n')
            s.writer.close()
        except OSError:
            pass
    return 0


def main():
    argv = sys.argv[1:]
    maps = {}
    while '--map' in argv:
        i = argv.index('--map')
        n, _, path = argv[i + 1].partition('=')
        maps[int(n)] = path
        del argv[i:i + 2]
    flags = {a for a in argv if a.startswith('--')}
    args = [a for a in argv if not a.startswith('--')]
    dry = '--dry-run' in flags
    mode = 'rollback' if '--rollback' in flags else 'probe' if '--probe' in flags else 'update'
    if (mode == 'update' and len(args) < (1 if dry else 2)) or (mode != 'update' and len(args) != 1):
        sys.exit(__doc__.split('\n\n')[1])
    os.chdir(ROOT)
    host, pkgs = (None, args) if dry else (args[0], args[1:])
    if mode == 'update':
        missing = [p for p in pkgs if not os.path.exists(p)]
        if missing:
            sys.exit(f'error: no such package: {", ".join(missing)}')
        print('\n'.join(build([Package(p) for p in pkgs], '--user-data' in flags, maps)), flush=True)
        if dry:
            print(f'dry run    the console script is {OUT}/{SCRIPT}')
            return 0
    else:
        shutil.rmtree(OUT, ignore_errors=True)
        os.makedirs(OUT)
        with open(f'{OUT}/{SCRIPT}', 'w', newline='\n') as f:
            f.write(PROBE if mode == 'probe' else rollback_script(maps))
    try:
        return asyncio.run(main_async(host, mode, False))
    except (OSError, asyncio.IncompleteReadError) + ps2().TIMEOUTS as e:
        sys.exit(f'error: {host}: {e}')


if __name__ == '__main__':
    sys.exit(main())
