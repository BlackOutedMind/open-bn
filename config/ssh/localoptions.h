/* localoptions.h of dropbear for the PS2 (tools/build_ssh.py): what differs from default_options.h. */

/* Everything lives in /opt0/ssh (the __linux.4 partition): the root file system is read-only.
   tools/ssh/sshd.sh passes the host keys and the authorized_keys directory on the command line. */
#define DROPBEAR_PIDFILE "/var/run/dropbear.pid"
#define DSS_PRIV_FILENAME "/opt0/ssh/dropbear_dss_host_key"
#define RSA_PRIV_FILENAME "/opt0/ssh/dropbear_rsa_host_key"
#define ECDSA_PRIV_FILENAME "/opt0/ssh/dropbear_ecdsa_host_key"
#define ED25519_PRIV_FILENAME "/opt0/ssh/dropbear_ed25519_host_key"

/* the PATH of a session: scp (the remote end of `scp -O`) is /opt0/ssh/scp */
#define DEFAULT_PATH "/opt0/ssh:/usr/bin:/bin"
#define DEFAULT_ROOT_PATH "/opt0/ssh:/usr/sbin:/usr/bin:/sbin:/bin"

/* no sftp-server on the console: `scp -O` (the old protocol) copies files */
#define DROPBEAR_SFTPSERVER 0

/* Not C89, and too slow on a 300 MHz EE: the post-quantum key exchanges. curve25519-sha256,
   ecdh-sha2-nistp* and diffie-hellman-group14-sha256 stay, which every OpenSSH accepts. */
#define DROPBEAR_SNTRUP761 0
#define DROPBEAR_MLKEM768 0

/* The console has one user, root: allow its password and its keys. */
#define DROPBEAR_SVR_PASSWORD_AUTH 1
#define DROPBEAR_SVR_PUBKEY_AUTH 1


/* No elliptic curves of libtomcrypt on the console: dropbearkey -t ecdsa writes a key dropbear
   cannot load, and dropbear then crashes (SIGSEGV) at start. ed25519 (host key) and curve25519
   (key exchange) have their own code and stay, with diffie-hellman-group14 for old clients. */
#define DROPBEAR_ECDSA 0
#define DROPBEAR_ECDH 0
