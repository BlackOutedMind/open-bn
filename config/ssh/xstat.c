/*
 * stat, fstat and lstat for dropbear (tools/build_ssh.py). In glibc 2.2.2 they are not in libc.so.6
 * but in libc_nonshared.a, as wrappers that pass the version of struct stat to __xstat, __fxstat
 * and __lxstat, which libc.so.6 exports. Like src/lib/libc_stat.c and libc_lstat.c for bn.
 */
#include <sys/stat.h>

#undef stat
#undef fstat
#undef lstat

int stat(const char *file, struct stat *buf)
{
	return __xstat(_STAT_VER, file, buf);
}

int fstat(int fd, struct stat *buf)
{
	return __fxstat(_STAT_VER, fd, buf);
}

int lstat(const char *file, struct stat *buf)
{
	return __lxstat(_STAT_VER, file, buf);
}
