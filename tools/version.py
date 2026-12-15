#!/usr/bin/env python3
"""The version of this build of open-bn, shown in System Settings > Console as "Custom Version".

Usage: python3 tools/version.py        writes build/gen/openbn_version.h and build/version.txt
                                       (only when the version changed) and prints the version

The version is $OPENBN_VERSION when it is set, otherwise <dp>-CUSTOM.<x>: dp is the release of the
PSBBN Definitive Patch this fork follows (config/dp-version, e.g. 5.1.0), and x counts in letters the
commits on the first-parent line since config/dp-version last changed, that commit included (.a, then
.b, ... .z, .aa), so it starts again at .a with each new Definitive Patch release. -dirty is added when
tracked files were changed. It is the same for every build of a commit, so make release
(tools/ota.py) uses it as the version of the update and the console shows the version of the System
Update it installed. Counting needs the history: CI checks out the whole history
(.github/workflows/ota.yml).

make build runs this on the host (where git works), then tools/build.py again in the container: there
git can fail (no git, or the checkout belongs to another user), and the version already written is
kept. Without one, it is CUSTOM-local.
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


DP_VERSION = 'config/dp-version'


def from_git():
    """<dp>-CUSTOM.<x>[-dirty], or None without git."""
    try:
        dp = open(os.path.join(ROOT, DP_VERSION)).read().strip()
        since = git('log', '-1', '--first-parent', '--format=%H', '--', DP_VERSION)
        n = int(git('rev-list', '--first-parent', '--count', f'{since}..HEAD')) + 1 if since else 1
        dirty = git('status', '--porcelain', '--untracked-files=no')
    except (subprocess.CalledProcessError, OSError, ValueError):
        return None
    return f'{dp}-CUSTOM.{letters(n)}' + ('-dirty' if dirty else '')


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
    version = os.environ.get('OPENBN_VERSION') or from_git() or current() or 'CUSTOM-local'
    if not re.match(r'^[A-Za-z0-9._-]{1,48}$', version):
        sys.exit(f'error: version {version!r}: 1 to 48 letters, digits, ".", "_" and "-"')
    write(version)
    return version


if __name__ == '__main__':
    print(update())
