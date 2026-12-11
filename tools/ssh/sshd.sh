#!/bin/sh
# Starts the SSH server of the console, dropbear (tools/build_ssh.py), from /opt0/ssh/sshd.sh.
# bn runs it at every start through /opt0/bn/autostart.sh; make ssh runs it once it has installed it.
# The root file system is read-only: the program, its host keys and authorized_keys are in /opt0/ssh.
# Log in as root with root's password (the one of telnet), or with a key listed in
# /opt0/ssh/authorized_keys. SSH_PORT=<port> in the environment changes the port (22).
D=/opt0/ssh
PID=/var/run/dropbear.pid
cd $D || exit 1
for p in dropbear dropbearkey scp; do
  [ -e $p ] || ln -s dropbearmulti $p
done
# the host keys, once: ed25519 takes a moment on the EE, ecdsa a few seconds (no RSA: a minute or more)
for t in ed25519 ecdsa; do
  [ -s dropbear_${t}_host_key ] || ./dropbearkey -t $t -f dropbear_${t}_host_key >/dev/null 2>&1
done
if [ -s $PID ] && kill -0 `cat $PID` 2>/dev/null; then
  exit 0
fi
# dropbear forks into the background on its own; -E: its messages (logins, errors) go to the log
./dropbear -E -r $D/dropbear_ed25519_host_key -r $D/dropbear_ecdsa_host_key -D $D -P $PID \
  -p ${SSH_PORT:-22} </dev/null >>/tmp/dropbear.log 2>&1
