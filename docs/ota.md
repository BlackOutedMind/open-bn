# Updates through PSBBN's System Update

PSBBN can update itself from its own menu (Utility › System Update). This `bn` can take its
updates from this repository's GitHub: `make release` packs a build, and the console downloads and
installs it from that menu, with the drive left in the console.

## Once

1. Install a `bn` that has this support on the console the usual way: `make build && make deploy
   PS2=<ip>` (docs/building.md).
2. Point its System Update at this repository: `make ota-config PS2=<ip> PROXY=<host>:<port>`, with
   an oldssl-proxy (see "Why a proxy" below); without `PROXY`, `make ota-config PS2=<ip>`. That writes
   `http://cdn.jsdelivr.net/gh/<owner>/<repo>@ota/bnversion.svr` (from the `origin` remote) to
   `/opt0/bn/sysconf/bnupdate.txt`. `URL=...` sets another URL, and `OFF=1` removes the file, so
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
`make build` is only offered once `make release` packs it (with `PUBLISH=1` for jsDelivr and for
`make ota-serve`, which serves the branch `ota`; `make ota-serve LOCAL=1` serves `build/ota/` without
publishing). `make ota-serve` prints the version it serves, and the console's is the first line of
`/opt0/bn/sysconf/bnversion.dat`.

`make rollback PS2=<ip>` undoes an update as it undoes a deploy: the update is a `make deploy` run
by the console itself, so it keeps the same `.orig` files.

## Automatic releases

`.github/workflows/ota.yml` does `make release PUBLISH=1` on GitHub for every push to `main`
(changes to `docs/`, `tests/` and `.md` files alone are skipped), so a console pointed at jsDelivr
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
make ota-config PS2=<ip> BRANCH=ota-pr-23 PROXY=<host>:<port>   # then Utility › System Update
make ota-config PS2=<ip> PROXY=<host>:<port>                    # back to the releases of main
```

The console then offers the pull request's build as an update, and later the next build of `main`,
whose version differs. The same files are kept for 14 days as the artifact `ota-pr-<number>` of the
workflow run (for `make ota-serve`-style serving from a PC: unpack it into `build/ota/` and run
`make ota-serve LOCAL=1`). The branch is deleted when the pull request is closed. A pull request from
a fork is built but not published (its token cannot push).

## Why a proxy

jsDelivr answers plain `http://` with a `301` redirect to `https://`, which the console's System
Update does not follow ("failed to obtain the version"), and the console's own HTTPS stops at TLS
1.0. With `PROXY=<host>:<port>`, `make ota-config` writes GitHub's own
`https://raw.githubusercontent.com/<owner>/<repo>/ota/bnversion.svr` and a line
`proxy=<host>:<port>` to `/opt0/bn/sysconf/bnupdate.txt`. This `bn` then sends the requests of
System Update for that host to the proxy in plain HTTP, as `GET https://raw.githubusercontent.com/... HTTP/1.0`,
and the proxy makes the TLS connection. An oldssl-proxy (ValdikSS, a Squid) accepts that; the CD
lookup of the music channel uses it the same way (docs/cdinfo.md). Without a proxy, use
`make ota-serve` below. (Not jsDelivr's `https://` URL through the proxy: its `repo@branch` has an
`@`, which the console's URL parser takes for the end of a user name, so it asks for a wrong path.)

## Why jsDelivr, or a PC

The console's HTTPS stops at TLS 1.0, and GitHub accepts TLS 1.2 or later, so the console cannot
download from GitHub itself. Two plain-HTTP copies of the branch `ota` work instead:

- jsDelivr (`cdn.jsdelivr.net`) mirrors public GitHub repositories and also answers over plain
  HTTP. `PUBLISH=1` asks it to refresh its copy. Nothing runs on the PC, but jsDelivr serves no file
  above 20 MB (`make release` warns), and this has not been tried from a console yet.
- `make ota-serve` on a PC of the same network fetches each file from GitHub over HTTPS and serves
  it to the console over HTTP. Run `make ota-config PS2=<ip> URL=http://<PC>:8080/bnversion.svr`
  once, and keep `make ota-serve` running while the console updates. `LOCAL=1` serves `build/ota/`
  without publishing.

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

The download is plain HTTP and is not signed. Anyone who can answer in place of the server, on your
network or on the way to jsDelivr, can make the console run their `run.sh` as root. That is no
worse than Sony's update with the Definitive Patch, which has the same limit (docs/scripts.md), but
it is a reason to run System Update only when you have published a release. Signed updates are
left for later.
