#!/usr/bin/env python3
"""Install a build on a PS2 over the network, or put back what was installed before (`make deploy`,
`make rollback`).

Usage: .venv/bin/python tools/deploy_ps2.py HOST [PART ...] [--no-reboot]
       .venv/bin/python tools/deploy_ps2.py HOST --rollback [--no-reboot]
       (on the host, from the repository root, after make build; `make venv` installs telnetlib3)

PART is bn, script, ssh, usbpad (build/kmod/usbpad.o of make kmod) or the name of a module in build/modules/ (top, photo, ...); without any,
every part that was built is installed, except ssh, installed only when named (`make ssh`). The steps are those of docs/building.md, run for you:

1. build/ is served over HTTP on the address this machine uses to reach the console;
2. a telnet session (user and password from PS2_USER and PS2_PASSWORD, default those of the
   Definitive Patch) downloads a shell script, which does the rest on the console:
   - the first time a file is replaced, the installed one is kept next to it as <file>.orig, and
     the page XMLs as /opt0/bn/script-xml.orig.tar.gz; a file that was not installed before (a new
     module) is listed in /opt0/bn/deploy-added.txt;
   - each file is downloaded next to its place and moved over it, so a failed download leaves the
     installed one alone, and the running bn is never written to;
   - the scripts are unpacked and the XMLs made to name the .amx files;
3. the console restarts the way its menu does it, when the running bn is one of this tree (it
   restarts on SIGUSR2); otherwise restart it from the PSBBN menu, or power it off and on.
   /sbin/reboot from a shell leaves PSBBN on a black screen. --no-reboot: no restart.

ssh (build/ssh/, tools/build_ssh.py) installs the SSH server in /opt0/ssh/: dropbearmulti and
tools/ssh/sshd.sh, adds `sh /opt0/ssh/sshd.sh` to /opt0/bn/autostart.sh (which bn runs when it
starts), stops a dropbear that runs and starts the new one (docs/ssh.md).

usbpad installs the USB pad module as /opt0/bn/usbpad.o, adds a line that insmods it (once) to
/opt0/bn/autostart.sh, and loads it now if it is not loaded.

--rollback puts back the XMLs, takes the usbpad line out of autostart.sh, then every <file>.orig, removes the files listed in
deploy-added.txt (dropbearmulti and sshd.sh among them: SSH stops working from the next start),
and restarts as a deploy does. The .orig files stay, so a later deploy still keeps the originals.
Only the .orig files of an earlier deploy are taken as originals: never copy a build over them.
"""
import asyncio
import functools
import http.server
import importlib.util
import os
import socket
import sys
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# tools/test_ps2.py by its path, for the telnet session (login, Session.run)
# (not needed to write the scripts alone: tools/ota.py imports this module without telnetlib3)
_spec = importlib.util.spec_from_file_location('open_bn_test_ps2', os.path.join(ROOT, 'tools', 'test_ps2.py'))
_ps2 = importlib.util.module_from_spec(_spec)
try:
    _spec.loader.exec_module(_ps2)
except ImportError:
    _ps2 = None

BUILD = 'build'
SCRIPT = 'deploy/run.sh'  # under BUILD, written by this program, served with the rest
BN = '/opt0/bn'
STEP_TIMEOUT = 600  # the script tarball is a few MB, the console's network is slow

# Shell functions of the console side: short lines, plain sh (the console has busybox-like tools).
PRELUDE = r'''set -e
B=/opt0/bn
A=$B/deploy-added.txt
keep() {
  if [ -e $A ] && grep -qx "$1" $A; then :
  elif [ -e "$1" ]; then [ -e "$1.orig" ] || cp -p "$1" "$1.orig"
  else echo "$1" >> $A; fi
}
# fetch FILE DEST: FILE of the build, from the HTTP server $U, or from the directory $O where the
# system update unpacked it (tools/ota.py)
fetch() {
  if [ -n "$O" ]; then cp "$O/$1" "$2"; else wget -q -O "$2" "$U/$1"; fi
}
get() {
  keep "$2"
  fetch "$1" "$2.new"
  chmod $3 "$2.new"
  mv "$2.new" "$2"
  echo "deploy     $2"
}
'''

SSH = r'''mkdir -p /opt0/ssh
P=/var/run/dropbear.pid
if [ -s $P ]; then kill `cat $P` 2>/dev/null || true; rm -f $P; sleep 1; fi
get ssh/dropbearmulti /opt0/ssh/dropbearmulti 755
get ssh/sshd.sh /opt0/ssh/sshd.sh 755
S=$B/autostart.sh
grep -qx 'sh /opt0/ssh/sshd.sh' $S 2>/dev/null || echo 'sh /opt0/ssh/sshd.sh' >> $S
echo "deploy     $S starts it at boot"
echo "start      dropbear (the first time it makes the host keys: wait a few seconds)"
# the downloaded file can stay open for writing (exec fails with "Text file busy", seen on the
# console): a fresh copy is a new file that nothing holds
cp /opt0/ssh/dropbearmulti /opt0/ssh/d.new && mv /opt0/ssh/d.new /opt0/ssh/dropbearmulti
sync
sh /opt0/ssh/sshd.sh || true
sleep 1
[ -s $P ] && kill -0 `cat $P` || { echo "error: dropbear did not start, /tmp/dropbear.log:"; tail -5 /tmp/dropbear.log; exit 1; }
echo "running    dropbear, pid `cat $P`, port 22"
for k in /opt0/ssh/dropbear_*_host_key; do /opt0/ssh/dropbearkey -y -f $k | grep -i fingerprint || true; done
'''

# The kernel module of the USB pads (make kmod): kept in /opt0/bn, loaded at every start of bn
# through autostart.sh (bn runs it as root, before it drops to uid 500), and right away when it is
# not loaded yet. bn's own USB scan claims the pads within two seconds of the module loading.
USBPAD = r'''get kmod/usbpad.o $B/usbpad.o 644
S=$B/autostart.sh
L='grep -q "^usbpad " /proc/modules || insmod /opt0/bn/usbpad.o'
grep -q usbpad.o $S 2>/dev/null || echo "$L" >> $S
echo "deploy     $S loads usbpad.o at boot"
grep -q "^usbpad " /proc/modules || insmod $B/usbpad.o || echo "warning: insmod usbpad.o failed (dmesg)"
'''

SCRIPTS = r'''cd $B/script
X=../script-xml.orig.tar.gz
[ -e $X ] || find . -name '*.xml' | tar czf $X -T -
fetch script.tar.gz /tmp/script.tar.gz
tar xzf /tmp/script.tar.gz
rm /tmp/script.tar.gz
find . -name '*.xml' | xargs perl -pi -e 's{(<SCRIPT\b[^>]*\bsrc=")([^"]+?)(?:\.amx)?"}{$1$2.amx"}g'
echo "deploy     $B/script (XMLs name the .amx files)"
cd /
'''

ROLLBACK = r'''set -e
B=/opt0/bn
A=$B/deploy-added.txt
if [ -e $B/script-xml.orig.tar.gz ]; then
  cd $B/script && tar xzf ../script-xml.orig.tar.gz && cd /
  echo "rollback   $B/script XMLs"
fi
for f in $B/bn $B/modules/*.so $B/sysconf/bnversion.dat; do
  [ -e "$f.orig" ] || continue
  cp -p "$f.orig" "$f.new" && mv "$f.new" "$f"
  echo "rollback   $f"
done
S=$B/autostart.sh
if [ -e $S ] && grep -q usbpad.o $S; then
  grep -v usbpad.o $S > $S.new || true
  mv $S.new $S
  echo "rollback   $S no longer loads usbpad.o"
fi
if [ -e $A ]; then
  while read f; do rm -f "$f"; echo "removed    $f"; done < $A
  rm $A
fi
'''


# Asks the running bn to restart the console, when it can (see main_async); exits 1 when it cannot.
RESTART = r'''P=$(cat /var/run/bn.pid 2>/dev/null)
[ -n "$P" ] || exit 1
set -- $(cat /var/run/bn.restart 2>/dev/null)
M=$1; T=$2; F=$3
set -- $(cat /proc/$P/stat 2>/dev/null)
[ "$M" = "$P" ] && [ -n "$T" ] && [ "$T" = "${22}" ] || exit 1
if [ "$F" = file ]; then
  rm -f /var/run/bn.reboot.new && : > /var/run/bn.reboot.new && mv /var/run/bn.reboot.new /var/run/bn.reboot
  # bn looks for the file twice a second: it is gone once bn took the request
  for i in 1 2 3 4 5 6 7 8 9 10; do [ -e /var/run/bn.reboot ] || exit 0; sleep 1; done
  rm -f /var/run/bn.reboot
  exit 2
fi
kill -USR2 $P
'''


def built_parts():
    parts = []
    if os.path.exists(f'{BUILD}/bn.elf'):
        parts.append('bn')
    mods = f'{BUILD}/modules'
    if os.path.isdir(mods):
        parts += sorted(n[:-3] for n in os.listdir(mods) if n.endswith('.so'))
    if os.path.exists(f'{BUILD}/script.tar.gz'):
        parts.append('script')
    if os.path.exists(f'{BUILD}/kmod/usbpad.o'):
        parts.append('usbpad')
    return parts


def ssh_built():
    return os.path.exists(f'{BUILD}/ssh/dropbearmulti')


def stage_ssh():
    """tools/ssh/sshd.sh next to dropbearmulti, served with it."""
    with open(os.path.join(ROOT, 'tools', 'ssh', 'sshd.sh')) as f, \
            open(f'{BUILD}/ssh/sshd.sh', 'w', newline='\n') as out:
        out.write(f.read())


def deploy_script(url, parts):
    lines = [f'U={url}', PRELUDE]
    for p in parts:
        if p == 'bn':
            lines.append('get bn.elf $B/bn 755')
        elif p == 'usbpad':
            lines.append(USBPAD)
        elif p not in ('script', 'ssh'):
            lines.append(f'get modules/{p}.so $B/modules/{p}.so 700')
    if 'ssh' in parts:
        lines.append(SSH)
    if 'script' in parts:  # last: only a bn that loads plain modules opens these pages
        lines.append(SCRIPTS)
    return '\n'.join(lines) + '\n'


def serve(host):
    """Serves BUILD on the address that routes to `host`; returns the server's URL."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((host, 23))
        ip = s.getsockname()[0]
    server = http.server.ThreadingHTTPServer((ip, 0), functools.partial(_ps2.Quiet, directory=BUILD))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return f'http://{ip}:{server.server_address[1]}'


async def main_async(host, parts, rollback, reboot):
    url = serve(host)
    text = ROLLBACK if rollback else deploy_script(url, parts)
    os.makedirs(os.path.dirname(f'{BUILD}/{SCRIPT}'), exist_ok=True)
    with open(f'{BUILD}/{SCRIPT}', 'w', newline='\n') as f:
        f.write(text)
    s = await _ps2.login(host)
    try:
        rc, out = await s.run(f'wget -q -O /tmp/bn-deploy.sh {url}/{SCRIPT}')
        if rc:
            sys.exit(f'error: the console could not download {url}/{SCRIPT} ({rc}): {out.strip()}'
                     ' (a firewall on this machine?)')
        rc, out = await s.run('sh /tmp/bn-deploy.sh 2>&1; R=$?; rm -f /tmp/bn-deploy.sh; (exit $R)',
                              STEP_TIMEOUT, echo=_ps2.Echo())
        if rc:
            sys.exit(f'error: {"rollback" if rollback else "deploy"} stopped on the console ({rc}); '
                     'what was done before the error stays, run it again or make rollback')
        # /sbin/reboot from a shell leaves the PS2 on a black screen: PSBBN restarts by loading a
        # program through /dev/akmem first (bn_do_reboot, src/app/bnexec.cpp). A bn of this tree
        # does that when /var/run/bn.reboot appears (it removes the file), and says so in
        # /var/run/bn.restart ("<pid> <start time> file"). Without "file" the running bn only takes
        # SIGUSR2, which did not reach it on the console; one with no matching file would die of the
        # signal, so nothing is sent then.
        await s.run('sync')
        if reboot:
            with open(f'{BUILD}/{SCRIPT}', 'w', newline='\n') as f:
                f.write(RESTART)
            rc, out = await s.run(f'wget -q -O /tmp/bn-restart.sh {url}/{SCRIPT} && sh /tmp/bn-restart.sh; '
                                  'R=$?; rm -f /tmp/bn-restart.sh; (exit $R)')
            if rc == 0:
                print('restart    the console is restarting (as from the PSBBN menu)')
                return 0
        print('restart    not done: restart the console from the PSBBN menu, hold the PS button of a USB pad,')
        print('           or power it off and on (the running bn cannot restart it on request; the one just')
        print('           deployed can, from the next deploy on)')
    finally:
        try:
            s.writer.write(b'exit\r\n')
            s.writer.close()
        except OSError:
            pass
    return 0


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if not args:
        sys.exit(__doc__.split('\n\n')[1])
    host, parts = args[0], args[1:]
    rollback = '--rollback' in sys.argv
    os.chdir(ROOT)
    if not rollback:
        built = built_parts()
        unknown = [p for p in parts if p not in built and not (p == 'ssh' and ssh_built())]
        if unknown:
            sys.exit(f'error: not built: {", ".join(unknown)} (built: {", ".join(built) or "nothing, run make build"})'
                     + ('; ssh: run make ssh-build' if 'ssh' in unknown else ''))
        parts = parts or built
        if 'ssh' in parts:
            stage_ssh()
        if not parts:
            sys.exit('error: nothing built: run make build')
    try:
        return asyncio.run(main_async(host, parts, rollback, '--no-reboot' not in sys.argv))
    except (OSError, asyncio.IncompleteReadError) + _ps2.TIMEOUTS as e:
        sys.exit(f'error: {host}: {e}')


if __name__ == '__main__':
    sys.exit(main())
