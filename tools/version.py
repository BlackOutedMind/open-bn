#!/usr/bin/env python3
"""The version of this build of open-bn, shown in System Settings > Console as "Custom Version".

Usage: python3 tools/version.py        writes build/gen/openbn_version.h and build/version.txt
                                       (only when the version changed) and prints the version

The version is $OPENBN_VERSION when it is set, otherwise OPENBN-<date>.<time>-<commit>: the UTC date
and time of the commit checked out and its short hash written in letters only (each hex digit 0-f as
a-p, so 2f8614b is cpigbel; letters_to_hash turns it back), with -dirty when tracked files were
changed since. It is the same for every build of a commit, so make release (tools/ota.py) uses it as the
version of the update and the console shows the version of the System Update it installed.

make build runs this on the host (where git works), then tools/build.py again in the container: there
git can fail (no git, or the checkout belongs to another user), and the version already written is
kept. Without one, it is OPENBN-local.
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


def hash_to_letters(commit):
    """The hex digits 0-9a-f of commit as the letters a-p."""
    return ''.join(chr(ord('a') + int(c, 16)) for c in commit)


def letters_to_hash(letters):
    """The commit hash back from hash_to_letters, for git show."""
    return ''.join('%x' % (ord(c) - ord('a')) for c in letters)


def from_git():
    """OPENBN-<date>.<time>-<commit>[-dirty], or None without git."""
    try:
        commit = git('rev-parse', '--short=7', 'HEAD')
        stamp = git('show', '-s', '--date=format-local:%Y%m%d.%H%M', '--format=%cd', 'HEAD')
        dirty = git('status', '--porcelain', '--untracked-files=no')
    except (subprocess.CalledProcessError, OSError):
        return None
    return f'OPENBN-{stamp}-{hash_to_letters(commit)}' + ('-dirty' if dirty else '')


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
    version = os.environ.get('OPENBN_VERSION') or from_git() or current() or 'OPENBN-local'
    if not re.match(r'^[A-Za-z0-9._-]{1,48}$', version):
        sys.exit(f'error: version {version!r}: 1 to 48 letters, digits, ".", "_" and "-"')
    write(version)
    return version


if __name__ == '__main__':
    print(update())
