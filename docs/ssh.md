# SSH on the console

`make ssh PS2=<address>` builds an SSH server for PSBBN's Linux, installs it on the console over
telnet and starts it. It is [dropbear](https://github.com/mkj/dropbear) 2026.95, built with the
toolchain of `bn` (Sony gcc 2.95.2, binutils 2.9EE) and linked against the console's own
`libc.so.6` and `libcrypt.so.1` (glibc 2.2.2), like `bn`: it needs nothing else on the console.

```sh
make venv                        # once, as for make deploy
make ssh PS2=<console address>        # build, install in /opt0/ssh/, start
ssh root@<console address>            # the password is root's, the one of telnet
```

The first start makes the host key (ed25519), which takes a moment on the EE;
`make ssh` prints their fingerprints, to compare with what `ssh` shows the first time.

## What goes where

| On the console | |
|---|---|
| `/opt0/ssh/dropbearmulti` | the server, `dropbearkey` and `scp` in one program |
| `/opt0/ssh/dropbear`, `dropbearkey`, `scp` | links to it, made by `sshd.sh` |
| `/opt0/ssh/sshd.sh` | starts the server if it is not running ([`tools/ssh/sshd.sh`](../tools/ssh/sshd.sh)) |
| `/opt0/ssh/dropbear_*_host_key` | the host keys, made once |
| `/opt0/ssh/authorized_keys` | public keys that may log in as root (optional) |
| `/opt0/bn/autostart.sh` | gets the line `sh /opt0/ssh/sshd.sh` |
| `/var/run/dropbear.pid`, `/tmp/dropbear.log` | its pid and its messages (logins, errors) |

The root file system is read-only, so nothing goes in `/etc`: everything is on the `__linux.4`
partition (`/opt0`).

**At boot**, `bn` runs `/opt0/bn/autostart.sh` in the background when it starts
(`appAutostart` in `src/app/jobinit2.cpp`), so SSH comes back after a restart once a `bn` of this
tree is installed (`make deploy`, or `make deploy P=bn`). With the original `bn`, start it by
hand over telnet: `sh /opt0/ssh/sshd.sh`.

## Using it

- **Keys**: put your public key in `/opt0/ssh/authorized_keys` (one per line), for example
  `ssh root@<ps2> 'cat >> /opt0/ssh/authorized_keys' < ~/.ssh/id_ed25519.pub`.
- **Copying files**: there is no SFTP server, so use the old scp protocol: `scp -O file
  root@<ps2>:/opt0/`. `sftp` and a plain `scp` (OpenSSH 9 and later use SFTP) do not work.
- **Port**: 22. `SSH_PORT=2222 sh /opt0/ssh/sshd.sh` starts it on another one.
- Key exchange: curve25519-sha256, diffie-hellman-group14-sha256;
  ciphers chacha20-poly1305, aes128/256-ctr; host key ed25519 (ECDSA and the ecdh-sha2-nistp exchanges are off: their keys crashed dropbear on the console). Any OpenSSH of the last
  ten years connects without options. A login takes a second or two: the EE is slow at the key
  exchange.

## Checking it

Over telnet on the console, after `make ssh`:

```sh
cat /var/run/dropbear.pid; ps | grep dropbear   # it runs
cat /opt0/bn/autostart.sh                       # sh /opt0/ssh/sshd.sh
tail /tmp/dropbear.log                          # its messages
```

If it does not start or a login fails, run it in the foreground with its messages on the terminal
(stop the running one first):

```sh
kill `cat /var/run/dropbear.pid`
/opt0/ssh/dropbear -F -E -r /opt0/ssh/dropbear_ed25519_host_key -D /opt0/ssh -p 22
```

and `ssh -v root@<ps2>` from the PC.

## How it is built

`make ssh-build` (part of `make ssh`) runs [`tools/build_ssh.py`](../tools/build_ssh.py): it clones
the pinned dropbear tag into `build/dl/dropbear/` (on the host), then in the container copies it to
`build/ssh/src/`, applies [`config/ssh/dropbear-ps2.patch`](../config/ssh/dropbear-ps2.patch) and
puts [`config/ssh/config.h`](../config/ssh/config.h) and
[`localoptions.h`](../config/ssh/localoptions.h) next to it. `configure` is not run (it would have
to run the programs it builds for the console): `config.h` is written by hand for glibc 2.2.2. The
sources of dropbear, libtomcrypt and libtommath are compiled like the units of `bn` into
`build/ssh/obj/`, and ld links `build/ssh/dropbearmulti`.

The patch:

- ptys come from glibc's `getpt()`, which opens `/dev/ptmx` when devpts is mounted and a BSD
  `/dev/pty??` otherwise (`openpty()` is in libutil, which the console may not have);
- any shell root can run is accepted (dropbear checks it against `/etc/shells`, which is on the
  read-only root and may not list it);
- two C89 fixes for gcc 2.95 in `scp`, which also uses integers for `-l` instead of doubles.

## Removing it

`make rollback` removes `dropbearmulti` and `sshd.sh` with the rest of what deploys added (from the
next restart). By hand, over telnet:

```sh
kill `cat /var/run/dropbear.pid`; rm -r /opt0/ssh; rm /opt0/bn/autostart.sh
```
