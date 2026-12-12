#!/usr/bin/env python3
"""Build the kernel module in kernel/usbpad/ into build/kmod/usbpad.o (`make kmod`).

Usage: python3 tools/build_kmod.py --fetch   (on the host: needs the network)
       python3 tools/build_kmod.py           (in the open-bn-env container, from the repository root)

The module is built against the headers of the PS2 kernel 2.4.17_mvl21, the kernel of PSBBN:
--fetch downloads its source (the kernelloader project on SourceForge, 21 MB, into build/dl/)
and unpacks include/ into build/kmod/linux/, with the configuration bits a module needs
(include/linux/autoconf.h, version.h, the asm link). The compiler is the Sony gcc 2.95.2 of bn.

When orig/ksyms.txt exists (`cat /proc/ksyms` on the console), and its symbols carry the
_R<crc> suffixes of CONFIG_MODVERSIONS, the module is built with them, so that insmod accepts
it without -f.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
URL = ('https://sourceforge.net/projects/kernelloader/files/Linux%202.4/'
       'Linux%202.4.17%20Kernel%20Source/linux-2.4.17_ps2.tar.bz2/download')
TAR = 'build/dl/linux-2.4.17_ps2.tar.bz2'
TAR_SHA1 = '18b4e3ceeb0808d52a00337d0c7658a8b1aa14ae'
TOP = 'linux-2.4.17_ps2'
OUT = 'build/kmod'
INC = f'{OUT}/linux/include'
KSYMS = 'orig/ksyms.txt'
SRC = 'kernel/usbpad/usbpad.c'

TOOL = f'{ROOT}/docker/toolchain/sony'
AS = f'{ROOT}/docker/toolchain/sonybinutils/mipsEEel-linux-as'
GINCLUDE = f'{ROOT}/docker/toolchain/include/ginclude'  # gcc's own headers (stdarg.h), make headers

# What the PSBBN kernel has that the headers of a module look at.
AUTOCONF = '''#define CONFIG_MIPS 1
#define CONFIG_CPU_R5900 1
#define CONFIG_PS2 1
#define CONFIG_CPU_LITTLE_ENDIAN 1
#define CONFIG_MODULES 1
#define CONFIG_RWSEM_GENERIC_SPINLOCK 1
#define CONFIG_NET 1
#define CONFIG_INPUT 1
#define CONFIG_USB 1
#define CONFIG_USB_DEVICEFS 1
#define CONFIG_USB_HID 1
'''
VERSION = '''#define UTS_RELEASE "2.4.17_mvl21"
#define LINUX_VERSION_CODE 132113
#define KERNEL_VERSION(a,b,c) (((a) << 16) + ((b) << 8) + (c))
'''
CFLAGS = ('-D__KERNEL__ -DMODULE -O2 -Wall -Wstrict-prototypes -fno-strict-aliasing -fno-common '
          '-fomit-frame-pointer -G 0 -mno-abicalls -fno-pic -mlong-calls -mcpu=r5900 -mips2 -pipe')


def fail(msg):
    sys.exit(f'error: {msg}')


def sha1(path):
    h = hashlib.sha1()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def fetch():
    if not (os.path.exists(TAR) and sha1(TAR) == TAR_SHA1):
        os.makedirs(os.path.dirname(TAR), exist_ok=True)
        print(f'kmod: downloading the PS2 kernel 2.4.17 source (21 MB)')
        with urllib.request.urlopen(URL, timeout=120) as r, open(TAR + '.part', 'wb') as f:
            shutil.copyfileobj(r, f)
        if sha1(TAR + '.part') != TAR_SHA1:
            fail(f'{URL}: unexpected content (SHA1 {sha1(TAR + ".part")})')
        os.replace(TAR + '.part', TAR)
    if os.path.exists(f'{INC}/linux/version.h') and os.path.exists(f'{INC}/asm-generic/pgtable.h'):
        return
    shutil.rmtree(f'{OUT}/linux', ignore_errors=True)
    os.makedirs(f'{OUT}/linux', exist_ok=True)
    with tarfile.open(TAR) as t:
        members = [m for m in t.getmembers()
                   if m.name.startswith(tuple(f'{TOP}/include/{d}/' for d in ('linux', 'asm-mips', 'asm-generic')))]
        for m in members:
            m.name = m.name[len(TOP) + 1:]
            if m.issym() or m.islnk() or not (m.isfile() or m.isdir()):
                continue
            t.extract(m, f'{OUT}/linux')
    os.symlink('asm-mips', f'{INC}/asm')
    with open(f'{INC}/linux/version.h', 'w') as f:
        f.write(VERSION)
    print(f'kmod: kernel headers in {INC}')


def modversions():
    """The #defines of CONFIG_MODVERSIONS from orig/ksyms.txt; '' when the kernel has none."""
    if not os.path.exists(KSYMS):
        return ''
    defs = []
    for line in open(KSYMS):
        parts = line.split()
        if len(parts) >= 2:
            m = re.match(r'^(\w+)_R([0-9a-f]{8})$', parts[1])
            if m:
                defs.append(f'#define {m.group(1)} {parts[1]}')
    return '\n'.join(defs) + '\n' if defs else ''


def build():
    if not os.path.exists(f'{INC}/linux/version.h'):
        fail(f'no kernel headers in {INC}: run python3 tools/build_kmod.py --fetch (make kmod)')
    for p in (f'{TOOL}/gcc', AS, f'{GINCLUDE}/stdarg.h'):
        if not os.path.exists(p):
            fail(f'{p} missing: run make bootstrap')
    flags = CFLAGS
    mv = modversions()
    with open(f'{INC}/linux/modversions.h', 'w') as f:
        f.write(mv)
    with open(f'{INC}/linux/autoconf.h', 'w') as f:
        f.write(AUTOCONF + ('#define CONFIG_MODVERSIONS 1\n' if mv else ''))
    if mv:
        flags += ' -DMODVERSIONS -include linux/modversions.h'
    name = os.path.splitext(os.path.basename(SRC))[0]
    s, o = f'{OUT}/{name}.s', f'{OUT}/{name}.o'
    for cmd in (f'{TOOL}/gcc -B{TOOL}/ -S {flags} -nostdinc -I{INC}/asm/gcc -I{INC} -I{GINCLUDE} -o {s} {SRC}', f'{AS} -mips2 -m5900 -o {o} {s}'):
        r = subprocess.run(cmd, shell=True)
        if r.returncode:
            fail(f'{SRC}: build failed')
    print(f'kmod       {o}' + (' (with the symbol versions of orig/ksyms.txt)' if mv else
                               ' (no orig/ksyms.txt with versions: insmod may need -f)'))


def main():
    os.chdir(ROOT)
    if '--fetch' in sys.argv:
        fetch()
    else:
        build()


if __name__ == '__main__':
    main()
