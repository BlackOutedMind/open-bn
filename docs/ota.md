# Updates through PSBBN's System Update

PSBBN can update itself from its own menu (Utility › System Update). This `bn` can take its
updates from this repository's GitHub: `make release` packs a build, and the console downloads and
installs it from that menu, with the drive left in the console.

## Once

1. Install a `bn` that has this support on the console the usual way: `make build && make deploy
   PS2=<ip>` (docs/building.md).
2. Point its System Update at this repository: `make ota-config PS2=<ip>`. That writes
   `https://raw.githubusercontent.com/<owner>/<repo>/ota/bnversion.svr` (from the `origin` remote) to
   `/opt0/bn/sysconf/bnupdate.txt`, which `bn` fetches itself over TLS 1.2 (see "HTTPS" below). `URL=...` sets another URL, and `OFF=1` removes the file, so
   that the System Update uses the Definitive Patch's server again.

## Each release

```
make release PUBLISH=1               # build, pack into build/ota/, push to the branch ota
```

Then on the console: Utility › System Update. It shows the notes (`NOTES=<file>`, in place of
Sony's license agreement), downloads the update, installs it and restarts. `VERSION=<name>` names
the release (default: the version of the build, `<Definitive Patch version>-CUSTOM.<x>`, e.g.
`5.1.0-CUSTOM.a`: the release of the Definitive Patch this fork follows, from `config/dp-version`, and
the number in letters of the commit on `main` since that file last changed, `.a` for the first, then
`.b`; `-dirty` is added when tracked files were changed). The console compares it with
the first line of `/opt0/bn/sysconf/bnversion.dat`, so a console that already has the release is told
it is up to date. Every build of a commit has the same version, so a commit is released once.

`bn` shows the version it was built as in System Settings › Version Information, as the last
item, Custom Version (`tools/version.py` writes it into `build/gen/openbn_version.h` at each `make build`,
`VERSION=<name>` included). It is the version of the `bn` running, so it is right after a
`make deploy` too, which does not change `bnversion.dat`.

System Update says the console is up to date when the release served is the one it already has: a new
`make build` is only offered once `make release` packs it (with `PUBLISH=1` for GitHub and for
`make ota-serve`, which serves the branch `ota`; `make ota-serve LOCAL=1` serves `build/ota/` without
publishing). `make ota-serve` prints the version it serves, and the console's is the first line of
`/opt0/bn/sysconf/bnversion.dat`.

`make rollback PS2=<ip>` undoes an update as it undoes a deploy: the update is a `make deploy` run
by the console itself, so it keeps the same `.orig` files.

## Automatic releases

`.github/workflows/ota.yml` does `make release PUBLISH=1` on GitHub for every push to `main`
(changes to `docs/`, `tests/` and `.md` files alone are skipped), so a console pointed at GitHub
(`make ota-config PS2=<ip>`, once) is offered each new `main` from Utility › System Update, with no
PC involved. Actions › OTA release › Run workflow starts one by hand, with release notes if wanted.

- The first run builds the toolchain and downloads `orig/bn-jpn.elf`, the Definitive Patch files and
  the PS2 Linux Kit disc from archive.org (about 1 GB, 15 to 30 minutes). They are cached, so later
  runs take a few minutes. A change to `docker/` or to the fetch scripts rebuilds the cache.
- `usbpad.o` is built only when the repository has the secret `KSYMS_GZ`, the console's
  `/proc/ksyms` compressed: `gzip -9c orig/ksyms.txt | base64 -w0`, pasted in Settings › Secrets and
  variables › Actions. Without it the release leaves `usbpad.o` out, and the console keeps its own.
- The workflow and `make release PUBLISH=1` write the same branch: the last one wins.
- The workflow needs Settings › Actions › General › Workflow permissions › "Read and write", or the
  push to `ota` is refused.

## Pull requests

Each push to a pull request of this repository is built by the same workflow and published to a
branch of its own, `ota-pr-<number>`, with the version `<dp>-CUSTOM.pr<number>.<letter>` (the letter
counts the commits of the pull request: `5.1.0-CUSTOM.pr23.c`). The branch `ota` is only written by
`main`. To try a pull request on the console:

```sh
make ota-config PS2=<ip> BRANCH=ota-pr-23   # then Utility › System Update
make ota-config PS2=<ip>                     # back to the releases of main
```

The console then offers the pull request's build as an update, and later the next build of `main`,
whose version differs. The same files are kept for 14 days as the artifact `ota-pr-<number>` of the
workflow run (for `make ota-serve`-style serving from a PC: unpack it into `build/ota/` and run
`make ota-serve LOCAL=1`). The branch is deleted when the pull request is closed. A pull request from
a fork is built but not published (its token cannot push).

## HTTPS

PSBBN's own TLS (RSA's SSL-C, `src/http/scehttps.c`) stops at TLS 1.0 with the ciphers of 2002, and
no server of today accepts it; GitHub, jsDelivr and the other mirrors also answer plain `http://` with
a redirect to `https://`. So this `bn` has a second TLS client, `src/http/brtls.c`, on BearSSL 0.6
(`ref/bearssl-0.6`): TLS 1.2, the server's certificate checked against Mozilla's root certificates
(`src/http/brtls_ta.h`, written by `tools/brtls_ta.py` from the `certifi` package) and the host name
of the URL. `sceHTTPSOpen` uses it for every HTTPS connection without a client certificate, so
System Update downloads straight from `raw.githubusercontent.com`. Each handshake writes a line to
`/tmp/https.log` on the console (`TLS 1.2 ok`, or the BearSSL error: 62 = certificate not trusted,
54 = expired, which is also what a console clock far in the future gives, 56 = wrong host name). A
console clock that is not set (before 2026-12-01) is taken as that date. An empty file
`/opt0/bn/sysconf/sslc` switches back to SSL-C.

A `bn` from before this (before pull request 25) still needs one of the old ways to reach its first
update with TLS 1.2:

- `PROXY=<host>:<port>` for `make ota-config`: a line `proxy=<host>:<port>` in `bnupdate.txt` makes
  `bn` send the requests for that host to the proxy in plain HTTP, as `GET https://... HTTP/1.0`,
  and an oldssl-proxy (ValdikSS, a Squid) makes the TLS connection. (Not jsDelivr's URL: its
  `repo@branch` has an `@`, which the console's URL parser takes for the end of a user name.)
- `make ota-serve` on a PC of the same network fetches each file from GitHub over HTTPS and serves
  it to the console over HTTP. Run `make ota-config PS2=<ip> URL=http://<PC>:8080/bnversion.svr`
  once, and keep `make ota-serve` running while the console updates. `LOCAL=1` serves `build/ota/`
  without publishing.
- or `make deploy`.

## What is published

The branch `ota` holds only the latest release, in one commit pushed with `--force`:

- `bnversion.svr`: the version list, `<version>,` (already installed) and `*,content-<version>.dat`
  (any other version). The `*` line, and a URL relative to the list, are additions of this `bn`.
- `content-<version>.dat`: a tar archive with `bn`, the modules, the scripts, `usbpad.o` and the
  SSH server (`make ssh-build`) when they are built, `bnversion.dat`, and `run.sh`, the console side of `make deploy`. This `bn` takes a tar
  archive where Sony's update has a `SceBNSysupDef` package of RPMs. It copies the archive to
  `/bntmp`, unpacks it, and runs `run.sh` as root. The output goes to `/tmp/ota.log` on the
  console.
- `tmversion.dat`: empty (no top menu packages); `bneura.txt`: the notes.

## Security

The download comes over HTTPS from GitHub, with the server's certificate checked, so only who can
push to the branch `ota` (or `ota-pr-<number>`) can make the console run their `run.sh` as root.
The release itself is not signed, and with a proxy or `make ota-serve` the last hop is plain HTTP
again: anyone on your network could answer in its place. The Definitive Patch's own update is plain
HTTP all the way (to `en.bbn.side99.com`, through its local Apache).
