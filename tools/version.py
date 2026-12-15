#!/usr/bin/env python3
"""The version of this build of open-bn, shown in System Settings > Console as "Custom Version".

Usage: python3 tools/version.py        writes build/gen/openbn_version.h and build/version.txt
                                       (only when the version changed) and prints the version

The version is $OPENBN_VERSION when it is set, otherwise openbn-<yyyymmdd>.<x>: the UTC date of the
commit checked out, and x, its number among the commits of that date on its first-parent line, in
letters (the first commit of a day is .a, the next .b, then .z, .aa, .ab...), with -dirty when tracked files were changed since. It
is the same for every build of a commit, so make release (tools/ota.py) uses it as the version of the
update and the console shows the version of the System Update it installed. Counting needs the
history of the day: CI checks out the whole history (.github/workflows/ota.yml).

make build runs this on the host (where git works), then tools/build.py again in the container: there
git can fail (no git, or the checkout belongs to another user), and the version already written is
kept. Without one, it is openbn-local.
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = 'build/gen/openbn_version.h'
TEXT = 'build/version.txt'


def git(*args):
    return subprocess.run(['git', *args], cwd=ROOT, check=True, text=True,
                          capture_output=True).stdout.strip()


def letters(n):
    """1 -> a, 26 -> z, 27 -> aa, ... (as spreadsheet columns, in lower case)."""
    out = ''
    while n > 0:
        n, r = divmod(n - 1, 26)
        out = chr(ord('a') + r) + out
    return out


def from_git():
    """openbn-<yyyymmdd>.<x>[-dirty], or None without git."""
    try:
        dates = git('log', '--first-parent', '--date=format-local:%Y%m%d', '--format=%cd', 'HEAD').split()
        dirty = git('status', '--porcelain', '--untracked-files=no')
    except (subprocess.CalledProcessError, OSError):
        return None
    if not dates:
        return None
    n = 0
    while n < len(dates) and dates[n] == dates[0]:
        n += 1
    return f'openbn-{dates[0]}.{letters(n)}' + ('-dirty' if dirty else '')


def current():
    """The version written by the last run, or None."""
    try:
        return open(TEXT).read().strip() or None
    except OSError:
        return None


def write(version):
    header = ('/* The version of this build (tools/version.py), do not edit. */\n'
              f'#define OPENBN_VERSION "{version}"\n')
    if not os.path.exists(HEADER) or open(HEADER).read() != header:
        os.makedirs(os.path.dirname(HEADER), exist_ok=True)
        open(HEADER, 'w').write(header)
    if current() != version:
        open(TEXT, 'w').write(version + '\n')


def update():
    """Writes the version (relative to the current directory, as tools/build.py's outputs) and returns it."""
    os.environ.setdefault('TZ', 'UTC')
    version = os.environ.get('OPENBN_VERSION') or from_git() or current() or 'openbn-local'
    if not re.match(r'^[A-Za-z0-9._-]{1,48}$', version):
        sys.exit(f'error: version {version!r}: 1 to 48 letters, digits, ".", "_" and "-"')
    write(version)
    return version


if __name__ == '__main__':
    print(update())
