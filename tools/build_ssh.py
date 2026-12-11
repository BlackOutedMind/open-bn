#!/usr/bin/env python3
"""Build the SSH server of the console: dropbear, for PSBBN's Linux, with the toolchain of bn.

Usage: python3 tools/build_ssh.py --fetch   (on the host: it needs the network and git; make ssh-build)
       python3 tools/build_ssh.py [-jN]     (in the open-bn-env container, from the repository root)

1. --fetch clones the pinned dropbear release (DROPBEAR_TAG, checked against DROPBEAR_COMMIT) into
   build/dl/dropbear/.
2. The tree is copied into build/ssh/src/, config/ssh/dropbear-ps2.patch is applied, and
   config/ssh/config.h and localoptions.h go next to it: configure is not run, it cannot run the
   programs it builds for the console. config.h is written by hand for glibc 2.2.2.
3. Every source of the programs dropbear, dropbearkey and scp, of libtomcrypt and of libtommath is
   compiled like a unit of bn (Sony gcc 2.95.2 -O2, gas 2.9EE -mips2 -m5900) into build/ssh/obj/.
4. ld links one multi-call program, build/ssh/dropbearmulti, against the console's own libc.so.6
   and libcrypt.so.1 (build/libs/, the libraries bn links with), like bn: it runs with what is
   already on the console. `dropbear`, `dropbearkey` and `scp` are links to it (tools/ssh/sshd.sh).

tools/deploy_ps2.py installs it: `make ssh PS2=<address>` (docs/ssh.md).
"""
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))

DROPBEAR_URL = 'https://github.com/mkj/dropbear'
DROPBEAR_TAG = 'DROPBEAR_2026.95'
DROPBEAR_COMMIT = 'c83774d6d8271172def0d430af521b4605133e0d'
DL = 'build/dl/dropbear'
OUT = 'build/ssh'
SRC = f'{OUT}/src'
OBJ = f'{OUT}/obj'
PROG = f'{OUT}/dropbearmulti'
CONF = 'config/ssh'
PATCH = f'{CONF}/dropbear-ps2.patch'
PROGRAMS = ('dropbear', 'dropbearkey', 'scp')
# the object lists of dropbear's Makefile.in that make up these programs
OBJ_LISTS = ('_COMMONOBJS', '_CLISVROBJS', '_SVROBJS', '_KEYOBJS', '_SCPOBJS')
CFLAGS = '-O2 -fno-strict-aliasing -DLOCALOPTIONS_H_EXISTS -DDROPBEAR_SERVER -DDROPBEAR_MULTI ' + \
    ' '.join(f'-DDBMULTI_{p}' for p in PROGRAMS)


def fail(msg):
    sys.exit(f'error: {msg}')


def git(*args, cwd=None):
    return subprocess.run(['git', *args], cwd=cwd, capture_output=True, text=True)


def fetch():
    head = git('rev-parse', 'HEAD', cwd=DL).stdout.strip() if os.path.isdir(f'{DL}/.git') else ''
    if head != DROPBEAR_COMMIT:
        shutil.rmtree(DL, ignore_errors=True)
        print(f'fetch: cloning {DROPBEAR_URL} {DROPBEAR_TAG}')
        r = git('clone', '-q', '--depth', '1', '-b', DROPBEAR_TAG, DROPBEAR_URL, DL)
        if r.returncode:
            fail(f'git clone: {r.stderr.strip()}')
        head = git('rev-parse', 'HEAD', cwd=DL).stdout.strip()
        if head != DROPBEAR_COMMIT:
            fail(f'{DROPBEAR_TAG} is {head}, expected {DROPBEAR_COMMIT}')
    print(f'fetch      dropbear {DROPBEAR_TAG} in {DL}')


def make_list(text, name):
    """The words of `name=...` in a Makefile, with its continuation lines."""
    m = re.search(rf'^{name}\s*=((?:.*\\\n)*.*)$', text, re.M)
    if not m:
        fail(f'{name} not found in a Makefile.in of dropbear')
    return m.group(1).replace('\\\n', ' ').split()


def prepare():
    """build/ssh/src/: a patched copy of the tree, redone when the tree, the patch or the config change."""
    if not os.path.isfile(f'{DL}/src/svr-main.c'):
        fail(f'{DL} missing: run make ssh-build (python3 tools/build_ssh.py --fetch on the host)')
    stamp = f'{SRC}/.ps2-stamp'
    key = DROPBEAR_COMMIT + ''.join(open(p).read() for p in (PATCH, f'{CONF}/config.h', f'{CONF}/localoptions.h'))
    if os.path.exists(stamp) and open(stamp).read() == key:
        return
    shutil.rmtree(OUT, ignore_errors=True)
    shutil.copytree(DL, SRC, ignore=shutil.ignore_patterns('.git'))
    r = subprocess.run(['patch', '-p1', '-s', '-d', SRC, '-i', os.path.abspath(PATCH)], capture_output=True, text=True)
    if r.returncode:
        fail(f'{PATCH} does not apply:\n{r.stdout}{r.stderr}')
    for f in ('config.h', 'localoptions.h'):
        shutil.copyfile(f'{CONF}/{f}', f'{SRC}/{f}')
    # what src/ifndef_wrapper.sh does for the Makefile: every #define of default_options.h under an
    # #ifndef, so that localoptions.h wins
    guard = re.sub(r'^( *#define ([^ \n]+) .*)$', r'#ifndef \2\n\1\n#endif', open(f'{SRC}/src/default_options.h').read(),
                   flags=re.M)
    open(f'{SRC}/default_options_guard.h', 'w').write(guard)
    open(stamp, 'w').write(key)


def units():
    """(source, object, extra flags) of every file to compile."""
    top = open(f'{SRC}/Makefile.in').read()
    names = sorted({o for n in OBJ_LISTS for o in make_list(top, n)} | {'dbmulti.o'})
    inc = f'-I{SRC} -I{SRC}/src -I{SRC}/libtomcrypt/src/headers'
    out = [(f'{SRC}/src/{o[:-2]}.c', f'{OBJ}/{o}', inc) for o in names]
    ltc = f'-I{SRC}/libtomcrypt/src/headers -I{SRC} -I{SRC}/src -DLTC_SOURCE -I{SRC}/libtommath'
    for o in make_list(open(f'{SRC}/libtomcrypt/Makefile.in').read(), 'OBJECTS'):
        if o.endswith('/aes_enc.o'):  # aes.c again, encryption only (the rule of Makefile.in)
            out.append((f'{SRC}/libtomcrypt/src/ciphers/aes/aes.c', f'{OBJ}/ltc/{o}', ltc + ' -DENCRYPT_ONLY'))
        else:
            out.append((f'{SRC}/libtomcrypt/{o[:-2]}.c', f'{OBJ}/ltc/{o}', ltc))
    ltm = f'-I{SRC}/libtommath -I{SRC}/libtomcrypt/src/headers -I{SRC} -I{SRC}/src'
    for o in make_list(open(f'{SRC}/libtommath/Makefile.in').read(), 'OBJECTS'):
        out.append((f'{SRC}/libtommath/{o[:-2]}.c', f'{OBJ}/ltm/{o}', ltm))
    # stat, fstat and lstat: in glibc 2.2.2 they are wrappers of libc_nonshared.a
    out.append((f'{CONF}/xstat.c', f'{OBJ}/xstat.o', ''))
    return out


def compile_one(u):
    import build
    src, obj, flags = u
    if os.path.exists(obj) and os.path.getmtime(obj) >= os.path.getmtime(src):
        return []
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    s = obj[:-2] + '.s'
    cc = (f'{build.TOOL}/gcc -B{build.TOOL}/ -S {CFLAGS} {flags} {build.INC_C.replace("-Isrc ", "")} '
          f'-I{build.KIT}/usr/include -o {s} {src}')
    r = build.run(cc)
    if r.returncode:
        err = [l for l in r.stderr.splitlines()
               if 'warning:' not in l and not l.lstrip().startswith(('In file included', 'from '))][:8]
        return [f'{src}: compilation failed'] + [f'    {l}' for l in err]
    r = build.run(f'{build.AS} -mips2 -m5900 -o {obj} {s}')
    if r.returncode:
        return [f'{src}: assembly failed'] + [f'    {l}' for l in r.stderr.splitlines()[:5]]
    os.remove(s)
    return []


def link(objs):
    import build
    build.libs()
    nonshared = f'{build.KIT}/usr/lib/libc_nonshared.a'
    unstripped = f'{OUT}/dropbearmulti.unstripped'
    for p in (unstripped, PROG):
        if os.path.exists(p):
            os.remove(p)
    r = build.run(f'{build.LD} -m elf32lsmip -dynamic-linker /lib/ld.so.1 -o {unstripped} -Map {OUT}/dropbearmulti.map '
                  f'{" ".join(build.CRT_HEAD + objs + build.CRT_TAIL)} -L{build.LIBS} -rpath-link {build.LIBS} '
                  f'-lcrypt -lc {nonshared if os.path.exists(nonshared) else ""} {build.GCCLIB}/libgcc.a')
    if r.returncode:
        fail('link failed\n' + r.stderr)
    for l in r.stderr.splitlines():
        print(f'warning: ld: {l}', file=sys.stderr)
    r = build.run(f'{build.STRIP} -o {PROG} {unstripped}')
    if r.returncode:
        fail(f'strip: {r.stderr.strip()}')
    os.chmod(PROG, 0o755)


def main():
    os.chdir(ROOT)
    args = sys.argv[1:]
    if '--fetch' in args:
        return fetch()
    import build
    sys.stdout.reconfigure(line_buffering=True)
    jobs = next((int(a[2:]) for a in args if a.startswith('-j') and a[2:]), os.cpu_count() or 1)
    if '--compile-only' not in args:
        build.check_toolchain()
    prepare()
    us = units()
    with ThreadPoolExecutor(jobs) as ex:
        errs = [l for el in ex.map(compile_one, us) for l in el]
    print(f'units      dropbear: {len(us)}' + (f', {sum(1 for l in errs if not l.startswith(" "))} failed' if errs else ''))
    if errs:
        print('\n'.join(errs), file=sys.stderr)
        sys.exit(1)
    if '--compile-only' in args:
        return
    link([o for _, o, _ in us])
    print(f'linked     {PROG} ({os.path.getsize(PROG) // 1024} KB)')


if __name__ == '__main__':
    main()
