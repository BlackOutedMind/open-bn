/* config.h of dropbear for the PS2 (tools/build_ssh.py): written by hand for the glibc 2.2.2 and the
   Linux 2.4.17 of PSBBN, in place of the one ./configure writes (configure cannot run the programs
   it builds for the console). A HAVE_ left out is a function or header glibc 2.2.2 does not have:
   dropbear uses its own fallback. */
#define _GNU_SOURCE
#define BUNDLED_LIBTOM 1
#define DROPBEAR_FUZZ 0

/* no PAM, zlib, login records: the root file system is read-only. syslog stays: without it dropbear
   has no -E (messages to stderr), which tools/ssh/sshd.sh uses to log to /tmp/dropbear.log */
#define DISABLE_PAM 1
#define DISABLE_ZLIB 1
#define DISABLE_LASTLOG 1
#define DISABLE_UTMP 1
#define DISABLE_UTMPX 1
#define DISABLE_WTMP 1
#define DISABLE_WTMPX 1
#define DISABLE_PUTUTLINE 1
#define DISABLE_PUTUTXLINE 1

/* headers */
#define STDC_HEADERS 1
#define HAVE_CRYPT_H 1
#define HAVE_ENDIAN_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LIBGEN_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_NETINET_IN_SYSTM_H 1
#define HAVE_NETINET_TCP_H 1
#define HAVE_PATHS_H 1
#define HAVE_PTY_H 1
#define HAVE_SHADOW_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_PRCTL_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_UIO_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_UNISTD_H 1

/* types */
#define HAVE_UINT8_T 1
#define HAVE_UINT16_T 1
#define HAVE_UINT32_T 1
#define HAVE_U_INT8_T 1
#define HAVE_U_INT16_T 1
#define HAVE_U_INT32_T 1
#define HAVE_STRUCT_ADDRINFO 1
#define HAVE_STRUCT_IN6_ADDR 1
#define HAVE_STRUCT_SOCKADDR_IN6 1
#define HAVE_STRUCT_SOCKADDR_STORAGE 1
#define HAVE_STRUCT_SOCKADDR_STORAGE_SS_FAMILY 1

/* functions of glibc 2.2.2 (not: clock_gettime, in librt; explicit_bzero, getrandom, strlcpy,
   strlcat, setresgid, getgrouplist, fexecve, htole64, static_assert: later) */
#define HAVE_BASENAME 1
#define HAVE_CLEARENV 1
#define HAVE_CONST_GAI_STRERROR_PROTO 1
#define HAVE_CRYPT 1
#define HAVE_DAEMON 1
#define HAVE_FORK 1
#define HAVE_FREEADDRINFO 1
#define HAVE_GAI_STRERROR 1
#define HAVE_GETADDRINFO 1
#define HAVE_GETNAMEINFO 1
#define HAVE_GETPASS 1
#define HAVE_GETSPNAM 1
#define HAVE_GETUSERSHELL 1
#define HAVE_PUTENV 1
#define HAVE_WRITEV 1

/* ptys: getpt() of glibc, which opens /dev/ptmx when devpts is mounted and a BSD /dev/pty?? pty
   otherwise (config/ssh/dropbear-ps2.patch); openpty() is in libutil, which the console may lack */
#define USE_DEV_PTMX 1
