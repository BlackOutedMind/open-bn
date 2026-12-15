#!/usr/bin/env python3
"""Updates of open-bn through PSBBN's own System Update (docs/ota.md): `make release`,
`make ota-serve`, `make ota-config`.

Usage: python3 tools/ota.py release [--version V] [--notes FILE] [--publish] [--repo OWNER/NAME] [--branch B]
       python3 tools/ota.py serve [--port N] [--local] [--repo OWNER/NAME] [--branch B]
       .venv/bin/python tools/ota.py config HOST [URL | --off] [--branch B]
       (on the host, from the repository root, after make build)

release   packs what `make build` made (bn, the modules, the scripts, usbpad.o and the SSH server of
          `make ssh-build` when they are built) into build/ota/:
            content-V.dat   a tar archive: the files and run.sh, the console side of make deploy,
                            which the System Update of this bn unpacks and runs as root
            bnversion.svr   the version list: "V," (installed: nothing to do), "*,content-V.dat"
            tmversion.dat   no top menu packages
            bneura.txt      shown before the download, as Sony's license agreement was: the notes
          --publish puts build/ota/ alone on the branch `ota` of the repository (one commit,
          pushed with --force: the branch only carries the latest release) and asks jsDelivr to
          drop its copy, so that the console sees it at
          http://cdn.jsdelivr.net/gh/OWNER/NAME@ota/bnversion.svr
--branch B: the branch instead of `ota`, e.g. ota-pr-23, where CI publishes the build of pull
          request 23 (docs/ota.md, "Pull requests"); make ota-config BRANCH=ota-pr-23 points the
          console at it, and make ota-config without BRANCH back at main's releases.
serve     a plain HTTP server for the console, which cannot speak the TLS of GitHub: every file
          asked for is fetched from the branch `ota` on GitHub (--local: served from build/ota/)
config    writes the URL of the version list on the console, in /opt0/bn/sysconf/bnupdate.txt,
          which this bn reads before Sony's encrypted BNUPDATE (default: the jsDelivr URL);
          --off removes it

V defaults to the version of the build (tools/version.py: <Definitive Patch version>-CUSTOM.<x>, e.g. 5.1.0-CUSTOM.a,
x counting the commits since config/dp-version changed), which bn shows in System Settings > Version Information; the installed version is the first line of
/opt0/bn/sysconf/bnversion.dat, which each update writes (and make rollback puts back).
"""
import asyncio
import datetime
import http.server
import importlib.util
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_spec = importlib.util.spec_from_file_location('open_bn_deploy_ps2', os.path.join(ROOT, 'tools', 'deploy_ps2.py'))
deploy = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(deploy)

OUT = 'build/ota'
BRANCH = 'ota'
CONF = '/opt0/bn/sysconf/bnupdate.txt'
MAX_SIZE = 20 * 1024 * 1024  # jsDelivr serves no file of a GitHub repository above 20 MB


def git(*args, **kw):
    return subprocess.run(['git', *args], cwd=kw.pop('cwd', ROOT), check=True, text=True,
                          capture_output=True, **kw).stdout.strip()


def repo_name(arg):
    if arg:
        return arg
    url = git('remote', 'get-url', 'origin')
    m = re.search(r'github\.com[:/]([^/]+/[^/]+?)(?:\.git)?/?$', url)
    if not m:
        sys.exit(f'error: origin ({url}) is not on GitHub: give --repo OWNER/NAME')
    return m.group(1)


def jsdelivr_url(repo):
    return f'http://cdn.jsdelivr.net/gh/{repo}@{BRANCH}/bnversion.svr'


def raw_url(repo):
    return f'https://raw.githubusercontent.com/{repo}/{BRANCH}/bnversion.svr'


def default_version():
    """The version of the build (build/version.txt, tools/version.py), which bn shows as its Custom
    Version in System Settings, or one from the date and the commit for a build without it."""
    try:
        with open('build/version.txt') as f:
            built = f.read().strip()
        if built:
            return built
    except OSError:
        pass
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%d.%H%M')
    try:
        commit = git('rev-parse', '--short=7', 'HEAD')
    except (subprocess.CalledProcessError, OSError):
        commit = 'local'
    return f'OPENBN-{stamp}-{commit}'


def ota_script(parts):
    """The console side: make deploy's script, reading the files from $O, then the version."""
    text = deploy.deploy_script('', parts)
    # a dropbear that does not start is reported, but does not fail the update of everything else
    text = text.replace('tail -5 /tmp/dropbear.log; exit 1; }', 'tail -5 /tmp/dropbear.log; }')
    text = text.replace('set -e\n', 'set -e\necho "ota        $(date)"\n', 1)
    return text + 'get bnversion.dat $B/sysconf/bnversion.dat 644\nsync\necho "ota        done"\n'


def add(tar, name, data, mode=0o644):
    info = tarfile.TarInfo(name)
    info.size, info.mode, info.mtime = len(data), mode, 0
    info.uname = info.gname = 'root'
    tar.addfile(info, io.BytesIO(data))


def release(version, notes, publish, repo):
    os.chdir(ROOT)
    parts = [p for p in deploy.built_parts()]
    if 'bn' not in parts:
        sys.exit('error: no build/bn.elf: run make build first')
    if deploy.ssh_built():  # the SSH server of make ssh-build, installed and started as make ssh does
        parts.append('ssh')
        deploy.stage_ssh()
    files = {'bn': ['bn.elf'], 'script': ['script.tar.gz'], 'usbpad': ['kmod/usbpad.o'],
             'ssh': ['ssh/dropbearmulti', 'ssh/sshd.sh']}
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(OUT)
    content = f'content-{version}.dat'
    with tarfile.open(f'{OUT}/{content}', 'w', format=tarfile.USTAR_FORMAT) as tar:
        add(tar, 'run.sh', ota_script(parts).encode(), 0o755)
        add(tar, 'bnversion.dat', f'{version}\n'.encode())
        for p in parts:
            for f in files.get(p, [f'modules/{p}.so']):
                with open(f'{deploy.BUILD}/{f}', 'rb') as src:
                    add(tar, f, src.read())
    size = os.path.getsize(f'{OUT}/{content}')
    with open(f'{OUT}/bnversion.svr', 'w', newline='\n') as f:
        f.write(f'{version},\n*,{content}\n')
    with open(f'{OUT}/tmversion.dat', 'w', newline='\n') as f:
        f.write('\n')
    text = open(notes).read() if notes else ''
    if not text.strip():
        text = f'open-bn {version}\n\nInstalls: {", ".join(parts)}.\nmake rollback puts back what it replaced.\n'
    if text.strip().replace('-', '').isdigit():
        sys.exit('error: the notes must not be only digits (the console takes that for an error code)')
    with open(f'{OUT}/bneura.txt', 'w', newline='\n') as f:
        f.write(text)
    print(f'release    {version}: {", ".join(parts)}, {size // 1024} KB, in {OUT}/')
    if size > MAX_SIZE:
        print(f'warning: {content} is above 20 MB: jsDelivr will not serve it, only make ota-serve can')
    if publish:
        publish_branch(version, repo_name(repo))


def publish_branch(version, repo):
    with tempfile.TemporaryDirectory() as tmp:
        git('init', '-q', tmp)
        for f in os.listdir(OUT):
            shutil.copy(f'{ROOT}/{OUT}/{f}', tmp)
        git('add', '-A', cwd=tmp)
        git('-c', 'user.name=open-bn release', '-c', 'user.email=release@localhost', 'commit', '-q',
            '-m', f'open-bn update {version}', cwd=tmp)
        url = git('remote', 'get-url', 'origin')
        subprocess.run(['git', 'push', '-q', '--force', url, f'HEAD:refs/heads/{BRANCH}'], cwd=tmp,
                       check=True)
    print(f'publish    branch {BRANCH} of {repo}')
    for f in ('bnversion.svr', 'tmversion.dat', 'bneura.txt'):
        try:
            urllib.request.urlopen(f'https://purge.jsdelivr.net/gh/{repo}@{BRANCH}/{f}', timeout=30).read()
        except OSError as e:
            print(f'warning: jsDelivr purge of {f} failed ({e}): its copy may stay old for up to 12 hours')
    print(f'url        {jsdelivr_url(repo)}')


class Relay(http.server.BaseHTTPRequestHandler):
    """GET /<file>: the file of the branch `ota` on GitHub, or of build/ota/ with --local."""
    protocol_version = 'HTTP/1.0'  # one request per connection, as the console's HTTP library expects
    repo = local = None

    def do_GET(self):
        name = self.path.split('?')[0].rsplit('/', 1)[-1]
        if not re.match(r'^[A-Za-z0-9._-]+$', name):
            return self.send_error(404)
        try:
            if self.local:
                with open(f'{ROOT}/{OUT}/{name}', 'rb') as f:
                    data = f.read()
            else:
                url = f'https://raw.githubusercontent.com/{self.repo}/{BRANCH}/{name}'
                with urllib.request.urlopen(url, timeout=60) as r:
                    data = r.read()
        except (OSError, urllib.error.HTTPError) as e:
            print(f'serve      {name}: {e}', flush=True)
            return self.send_error(404)
        self.send_response(200)
        # never text/html: the console takes that for an error page
        self.send_header('Content-Type', 'text/plain' if name.endswith('.txt') else 'application/octet-stream')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)
        print(f'serve      {name} ({len(data) // 1024} KB) to {self.client_address[0]}', flush=True)

    def log_message(self, *args):
        pass


def served_version(local, repo):
    """The version of the release in build/ota/ (local) or on the branch ota, or None."""
    try:
        if local:
            with open(f'{ROOT}/{OUT}/bnversion.svr') as f:
                text = f.read()
        else:
            url = f'https://raw.githubusercontent.com/{repo}/{BRANCH}/bnversion.svr'
            with urllib.request.urlopen(url, timeout=30) as r:
                text = r.read().decode()
    except OSError:
        return None
    first = text.split('\n', 1)[0]
    return first.split(',', 1)[0] or None


def serve(port, local, repo):
    Relay.repo, Relay.local = repo_name(repo), local
    server = http.server.ThreadingHTTPServer(('0.0.0.0', port), Relay)
    src = f'{OUT}/' if local else f'branch {BRANCH} of {Relay.repo}'
    print(f'serve      {src} on port {port}; on the console: make ota-config PS2=<ip> '
          f'URL=http://<this PC>:{port}/bnversion.svr')
    # The console says it is up to date when the version served is the one it has: say which one that is.
    served = served_version(local, Relay.repo)
    built = served_version(True, None)
    print(f'version    {served or "none (run make release)"}')
    if not local and built and built != served:
        print(f'warning: build/ota/ holds {built}, which is not published: run make release PUBLISH=1, '
              f'or make ota-serve LOCAL=1 to serve it from here')
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


async def config_async(host, url, proxy=None):
    s = await deploy._ps2.login(host)
    try:
        if url is None:
            cmd = f'rm -f {CONF}'
        else:
            cmd = f"echo '{url}' > {CONF}" + (f" && echo 'proxy={proxy}' >> {CONF}" if proxy else '') \
                + f' && chmod 644 {CONF}'
        rc, out = await s.run(cmd)
        if rc:
            sys.exit(f'error: {cmd}: {out.strip()}')
        print(f'config     {CONF} ' + ('removed: the update server is BNUPDATE again' if url is None else f'= {url}')
              + (f', through the proxy {proxy}' if url is not None and proxy else ''))
    finally:
        s.writer.write(b'exit\r\n')
        s.writer.close()
    return 0


def option(args, name, default=None):
    if name in args:
        i = args.index(name)
        value = args[i + 1]
        del args[i:i + 2]
        return value
    return default


def main():
    args = sys.argv[1:]
    if not args or args[0] not in ('release', 'serve', 'config'):
        sys.exit(__doc__.split('\n\n')[1])
    cmd, args = args[0], args[1:]
    repo = option(args, '--repo')
    global BRANCH
    BRANCH = option(args, '--branch', BRANCH)
    if not re.match(r'^[A-Za-z0-9._-]+$', BRANCH) or BRANCH in ('main', 'master'):
        sys.exit(f'error: --branch {BRANCH}: a branch for the updates only, such as ota or ota-pr-23')
    if cmd == 'release':
        version = option(args, '--version') or default_version()
        if not re.match(r'^[A-Za-z0-9._-]+$', version):
            sys.exit('error: --version: letters, digits, ".", "_" and "-" only')
        return release(version, option(args, '--notes'), '--publish' in args, repo)
    if cmd == 'serve':
        return serve(int(option(args, '--port', '8080')), '--local' in args, repo)
    proxy = option(args, '--proxy')
    hosts = [a for a in args if not a.startswith('--')]
    if not hosts or deploy._ps2 is None:
        sys.exit('error: config HOST [URL | --off] [--proxy HOST:PORT] (and make venv for telnetlib3)')
    if proxy is not None and not re.match(r'^[A-Za-z0-9.-]+:[0-9]+$', proxy):
        sys.exit(f'error: --proxy {proxy}: give HOST:PORT of the proxy (an oldssl-proxy, docs/ota.md)')
    # jsDelivr answers plain HTTP with a redirect to HTTPS, which the console cannot follow. Through a
    # proxy that does the TLS, GitHub's own raw URL: jsDelivr's has an "@" (repo@branch), which the
    # console's URL parser takes for the end of a user name
    default = raw_url(repo_name(repo)) if proxy else jsdelivr_url(repo_name(repo))
    url = None if '--off' in args else (hosts[1] if len(hosts) > 1 else default)
    if url is not None and not re.match(r'^https?://[^\s\']+$', url):
        sys.exit(f'error: {url}: not an http:// or https:// URL')
    if url is not None and '@' in url.split('://', 1)[1].split('?')[0]:
        sys.exit(f'error: {url}: the console reads the text before an "@" as a user name (use the raw.githubusercontent.com URL)')
    if url is not None and url.startswith('https://') and not proxy:
        sys.exit(f'error: {url}: the console cannot fetch https:// itself (TLS 1.0): add PROXY=<host>:<port>')
    try:
        return asyncio.run(config_async(hosts[0], url, proxy))
    except (OSError, asyncio.IncompleteReadError) + deploy._ps2.TIMEOUTS as e:
        sys.exit(f'error: {hosts[0]}: {e}')


if __name__ == '__main__':
    sys.exit(main())
