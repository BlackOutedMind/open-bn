/*
 * The album, artist, year and track titles of the audio CD in the drive, looked up by the disc ID of its TOC on a
 * CDDB server (gnudb.org by default) in a thread of their own, for the natives cdinfo* (natives_cdinfo.cpp).
 * Results are cached in /opt0/bn/cddb/<disc id>, so a disc seen once is named again without the network.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <netdb.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <time.h>
#include <dirent.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <linux/cdrom.h>

#include "lib/resuid.h"
#include "bncdinfo.h"
#include "http/brtls.h"
#include "bnmusicdb.h"
#include "bnflac.h"

/* Four optional lines: the URL of the CDDB server or "0" for none; the hello of the CDDB protocol ("user host client
   version", or only an email address); the URL of the MusicBrainz web service or "0" for none; "host:port" of an
   HTTP proxy or "0" for none (bn speaks TLS 1.2 itself, src/http/brtls.c; with a proxy, https goes through it). */
#define CDINFO_CONF_FILE "/opt0/bn/sysconf/cddb"
#define CDINFO_CACHE_DIR "/opt0/bn/cddb"
#define CDINFO_DEFAULT_URL "http://gnudb.gnudb.org/~cddb/cddb.cgi"
#define CDINFO_DEFAULT_MB_URL "https://musicbrainz.org/ws/2"
#define CDINFO_DEFAULT_HELLO "psbbn ps2 PSBBN-open-bn-MusicChannel 1.0"
/* The client and version of the hello when the settings give only an email address. */
#define CDINFO_CLIENT "PSBBN-open-bn-MusicChannel 1.0"
#define CDINFO_LOG "/tmp/cdinfo.log"
/* The front cover of a release found on MusicBrainz, 250 pixels wide, from the Cover Art Archive (which redirects to
   archive.org), over https. Saved as /opt0/bn/cddb/<disc id>.jpg. */
#define CDINFO_COVER_URL "https://coverartarchive.org/release/%s/front-250"
#define CDINFO_COVER_MAX (2 * 1024 * 1024)
/* In a cache entry, the line of the MusicBrainz release (a comment for the xmcd format). */
#define CDINFO_MBID_KEY "# MBRELEASE="

#define CDINFO_MAX_TRACKS 99
#define CDINFO_TEXT 256
#define CDINFO_REPLY_MAX 262144
#define CDINFO_MAX_MATCHES 8

typedef struct {
	int first;
	int last;
	int count;                          /* last - first + 1 */
	int lba[CDINFO_MAX_TRACKS + 1];     /* start of each track, then the lead-out, without the 2 s pregap */
	int data[CDINFO_MAX_TRACKS];        /* 1 for a data track */
} CdInfoToc;

typedef struct {
	char discid[9];
	char album[CDINFO_TEXT];
	char artist[CDINFO_TEXT];
	char year[16];
	char genre[64];
	char mbid[40];                      /* the MusicBrainz release, or "" */
	int cover;                          /* 1 when /opt0/bn/cddb/<disc id>.jpg is there */
	int count;                          /* tracks of the TOC, data tracks included */
	int data[CDINFO_MAX_TRACKS];
	char track[CDINFO_MAX_TRACKS][CDINFO_TEXT];
} CdInfoResult;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_state = CDINFO_IDLE;
static int s_running = 0;
static int s_again = 0; /* a lookup was asked for while one ran: run it once more */
static CdInfoResult s_result;
static CdInfoResult s_work; /* filled by the thread, copied into s_result when found */
static char s_contact[128]; /* the email address of the settings, for the User-Agent MusicBrainz asks for */
static char s_proxy[128]; /* "host:port" of an HTTP proxy, or "": the only way to an https URL */

static void cdinfo_log(const char *fmt, const char *a, int n)
{
	FILE *f = fopen(CDINFO_LOG, "a");

	if (f == 0)
		return;
	fprintf(f, fmt, a, n);
	fputc('\n', f);
	fclose(f);
}

/* Reads the TOC of the disc through the cdrom ioctls of /dev/ps2cdvd; returns 0 when it has at least one audio
   track. */
static int cdinfo_read_toc(CdInfoToc *toc)
{
	struct cdrom_tochdr hdr;
	struct cdrom_tocentry ent;
	int fd;
	int i;
	int audio = 0;

	fd = open("/dev/ps2cdvd", O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		return -1;
	if (ioctl(fd, CDROMREADTOCHDR, &hdr) != 0) {
		close(fd);
		return -1;
	}
	toc->first = hdr.cdth_trk0;
	toc->last = hdr.cdth_trk1;
	toc->count = toc->last - toc->first + 1;
	if (toc->first < 1 || toc->count < 1 || toc->count > CDINFO_MAX_TRACKS) {
		close(fd);
		return -1;
	}
	for (i = 0; i <= toc->count; i++) {
		memset(&ent, 0, sizeof(ent));
		ent.cdte_track = i == toc->count ? CDROM_LEADOUT : toc->first + i;
		ent.cdte_format = CDROM_LBA;
		if (ioctl(fd, CDROMREADTOCENTRY, &ent) != 0) {
			close(fd);
			return -1;
		}
		toc->lba[i] = ent.cdte_addr.lba;
		if (i < toc->count) {
			toc->data[i] = (ent.cdte_ctrl & CDROM_DATA_TRACK) != 0;
			if (!toc->data[i])
				audio++;
		}
	}
	close(fd);
	return audio > 0 ? 0 : -1;
}

static int cddb_sum(int n)
{
	int s = 0;

	while (n > 0) {
		s += n % 10;
		n /= 10;
	}
	return s;
}

/* The freedb/CDDB disc ID: checksum of the track starts in seconds, length of the disc in seconds, tracks. */
static unsigned int cdinfo_discid(const CdInfoToc *toc)
{
	int i;
	int n = 0;
	int t;

	for (i = 0; i < toc->count; i++)
		n += cddb_sum((toc->lba[i] + 150) / 75);
	t = (toc->lba[toc->count] + 150) / 75 - (toc->lba[0] + 150) / 75;
	return ((unsigned int)(n % 0xff) << 24) | ((unsigned int)t << 8) | (unsigned int)toc->count;
}

/* Appends s to the query string with the characters a URL cannot hold as %XX, and ' ' as '+'. */
static void url_append(char *dst, int max, const char *s)
{
	int len = strlen(dst);

	for (; *s && len < max - 4; s++) {
		unsigned char c = *s;

		if (c == ' ') {
			dst[len++] = '+';
		} else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'
		    || c == '_' || c == '.' || c == '~') {
			dst[len++] = c;
		} else {
			sprintf(dst + len, "%%%02X", c);
			len += 3;
		}
	}
	dst[len] = 0;
}

/* Waits up to sec seconds for fd to be readable (write = 0) or writable (write = 1); returns > 0 when it is. */
static int wait_fd(int fd, int write, int sec)
{
	fd_set set;
	struct timeval tv;

	FD_ZERO(&set);
	FD_SET(fd, &set);
	tv.tv_sec = sec;
	tv.tv_usec = 0;
	return select(fd + 1, write ? 0 : &set, write ? &set : 0, 0, &tv);
}

static int http_request(int https, const char *host, int port, const char *path, const char *query);
static int http_request_ex(int https, const char *host, int port, const char *path, const char *query,
    const char *action, const char *body);

/* open-bn: the TLS 1.2 connections (src/http/brtls.c) of the sockets http_request opened for an https URL
   without a proxy; conn_read, conn_wait and conn_close go through them. */
#define CONN_MAX 8
static struct {
	int fd;
	struct brtls *tls;
} s_conns[CONN_MAX];
static pthread_mutex_t s_connLock = PTHREAD_MUTEX_INITIALIZER;

static struct brtls *conn_tls(int fd)
{
	struct brtls *t = 0;
	int i;

	pthread_mutex_lock(&s_connLock);
	for (i = 0; i < CONN_MAX; i++)
		if (s_conns[i].tls != 0 && s_conns[i].fd == fd)
			t = s_conns[i].tls;
	pthread_mutex_unlock(&s_connLock);
	return t;
}

static int conn_add(int fd, struct brtls *t)
{
	int i;

	pthread_mutex_lock(&s_connLock);
	for (i = 0; i < CONN_MAX; i++)
		if (s_conns[i].tls == 0) {
			s_conns[i].fd = fd;
			s_conns[i].tls = t;
			break;
		}
	pthread_mutex_unlock(&s_connLock);
	return i < CONN_MAX ? 0 : -1;
}

static int conn_read(int fd, void *buf, int len)
{
	struct brtls *t = conn_tls(fd);

	return t != 0 ? brtls_fd_read(t, buf, len) : read(fd, buf, len);
}

/* As wait_fd for reading, but at once when TLS has data decrypted already. */
static int conn_wait(int fd, int sec)
{
	struct brtls *t = conn_tls(fd);

	if (t != 0 && brtls_fd_pending(t))
		return 1;
	return wait_fd(fd, 0, sec);
}

static void conn_close(int fd)
{
	int i;

	pthread_mutex_lock(&s_connLock);
	for (i = 0; i < CONN_MAX; i++)
		if (s_conns[i].tls != 0 && s_conns[i].fd == fd) {
			brtls_fd_close(s_conns[i].tls);
			s_conns[i].tls = 0;
		}
	pthread_mutex_unlock(&s_connLock);
	close(fd);
}

/* GETs http[s]://host:port/path?query into reply (NUL-terminated body), through the proxy if there is one (the
   proxy speaks TLS to an https server); returns the body length, or -1. */
static int http_get_once(int https, const char *host, int port, const char *path, const char *query, char *reply,
    int max)
{
	int fd = http_request(https, host, port, path, query);
	int len = 0;
	int n;
	char *body;

	if (fd < 0)
		return -1;
	while (len < max - 1) {
		if (conn_wait(fd, 15) <= 0)
			break;
		n = conn_read(fd, reply + len, max - 1 - len);
		if (n <= 0)
			break;
		len += n;
	}
	conn_close(fd);
	reply[len] = 0;

	if (strncmp(reply, "HTTP/1.", 7) != 0 || strncmp(reply + 9, "200", 3) != 0) {
		const char *server = strstr(reply, "\r\nServer:");
		char line[80];

		if (server != 0) {
			snprintf(line, sizeof(line), "%s", server + 2);
			line[strcspn(line, "\r\n")] = 0;
		} else {
			line[0] = 0;
		}
		reply[strcspn(reply, "\r\n")] = 0;
		cdinfo_log("cdinfo: HTTP error from %s:", host, 0);
		cdinfo_log("cdinfo: %s", reply, len);
		if (line[0] != 0)
			cdinfo_log("cdinfo: %s", line, 0);
		/* a 5xx through the proxy: the caller tries again without it */
		return s_proxy[0] != 0 && reply[9] == '5' ? -2 : -1;
	}
	body = strstr(reply, "\r\n\r\n");
	if (body == 0)
		return -1;
	body += 4;
	len -= body - reply;
	memmove(reply, body, len + 1);
	return len;
}

/* http_get_once, and once more without the proxy when the proxy answers with a server error (bn speaks TLS 1.2
   itself, so the proxy is not needed): from then on, until the settings are read again, without it. */
static int http_get(int https, const char *host, int port, const char *path, const char *query, char *reply, int max)
{
	int len = http_get_once(https, host, port, path, query, reply, max);

	if (len == -2) {
		cdinfo_log("cdinfo: the proxy %s failed, going direct", s_proxy, 0);
		s_proxy[0] = 0;
		len = http_get_once(https, host, port, path, query, reply, max);
	}
	return len < 0 ? -1 : len;
}

/* Connects to host:port, or to the proxy, and sends the GET of path?query (path alone when query is 0 or ""); returns
   the socket, to read the answer from, or -1. */
static int http_request(int https, const char *host, int port, const char *path, const char *query)
{
	return http_request_ex(https, host, port, path, query, 0, 0);
}

/* http_request, or with action a SOAP POST of body (the SOAPACTION header is action), for the media servers of
   Get Media. */
/* A literal address of a private network (10/8, 172.16/12, 192.168/16, 127/8). */
static int is_local_host(const char *host)
{
	int a = 0;
	int b = 0;

	if (sscanf(host, "%d.%d.", &a, &b) != 2)
		return 0;
	return a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31);
}

static int http_request_ex(int https, const char *host, int port, const char *path, const char *query,
    const char *action, const char *body)
{
	char target[1024];
	char proxy[128];
	const char *chost = host;
	int cport = port;
	struct hostent hent;
	struct hostent *hp = 0;
	char hbuf[2048];
	int herr;
	struct sockaddr_in sa;
	char req[4096];
	int fd;
	int n;
	int flags;

	/* the proxy is for the internet: a server on the local network (the media server) is reached directly, and so
	   is last.fm (a form, action "") */
	if (s_proxy[0] != 0 && (action == 0 || action[0] != 0) && !is_local_host(host)) {
		char *colon;

		snprintf(proxy, sizeof(proxy), "%s", s_proxy);
		colon = strchr(proxy, ':');
		cport = 3128;
		if (colon != 0) {
			*colon = 0;
			cport = atoi(colon + 1);
		}
		chost = proxy;
		snprintf(target, sizeof(target), "%s://%s:%d%s", https ? "https" : "http", host, port, path);
	} else {
		snprintf(target, sizeof(target), "%s", path);
	}

	if (gethostbyname_r(chost, &hent, hbuf, sizeof(hbuf), &hp, &herr) != 0 || hp == 0) {
		cdinfo_log("cdinfo: cannot resolve %s (%d)", chost, herr);
		return -1;
	}
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(cport);
	memcpy(&sa.sin_addr, hp->h_addr_list[0], sizeof(sa.sin_addr));

	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	flags = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
		int err = 0;
		socklen_t elen = sizeof(err);

		if (errno != EINPROGRESS || wait_fd(fd, 1, 10) <= 0
		    || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) {
			cdinfo_log("cdinfo: cannot connect to %s:%d", chost, cport);
			close(fd);
			return -1;
		}
	}
	fcntl(fd, F_SETFL, flags);
	if (https && s_proxy[0] == 0) {
		/* open-bn: TLS 1.2 of bn's own (src/http/brtls.c); a stalled server cannot hold the
		   lookup for ever */
		struct timeval tv;
		struct brtls *t;

		tv.tv_sec = 15;
		tv.tv_usec = 0;
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		t = brtls_fd_open(fd, host);
		if (t == 0 || conn_add(fd, t) != 0) {
			cdinfo_log("cdinfo: TLS with %s failed (/tmp/https.log)", host, 0);
			if (t != 0)
				brtls_fd_close(t);
			close(fd);
			return -1;
		}
	}

	if (action != 0 && action[0] == 0)
		/* a form (last.fm) */
		snprintf(req, sizeof(req),
		    "POST %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: PSBBN-open-bn/1.0\r\n"
		    "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
		    target, host, (int)strlen(body), body);
	else if (action != 0)
		snprintf(req, sizeof(req),
		    "POST %s HTTP/1.0\r\nHost: %s:%d\r\nUser-Agent: PSBBN-open-bn/1.0 UPnP/1.0\r\n"
		    "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPACTION: \"%s\"\r\nContent-Length: %d\r\n"
		    "Connection: close\r\n\r\n%s",
		    target, host, port, action, (int)strlen(body), body);
	else
		snprintf(req, sizeof(req),
		    "GET %s%s%s HTTP/1.0\r\nHost: %s\r\nUser-Agent: PSBBN-open-bn-MusicChannel/1.0 ( %s )\r\n"
		    "Accept: */*\r\nConnection: close\r\n\r\n",
		    target, query && query[0] ? "?" : "", query ? query : "", host,
		    s_contact[0] ? s_contact : "PS2 music channel");
	n = strlen(req);
	{
		struct brtls *t = conn_tls(fd);

		if ((t != 0 ? brtls_fd_write(t, req, n) : write(fd, req, n)) != n) {
			conn_close(fd);
			return -1;
		}
	}
	return fd;
}

/* Splits http[s]://host[:port]/path; returns 0 on success. */
static int parse_url(const char *url, int *https, char *host, int hmax, int *port, char *path, int pmax)
{
	const char *p;
	const char *slash;
	const char *colon;
	int n;

	if (strncmp(url, "http://", 7) == 0) {
		*https = 0;
		p = url + 7;
	} else if (strncmp(url, "https://", 8) == 0) {
		*https = 1;
		p = url + 8;
	} else {
		return -1;
	}
	slash = strchr(p, '/');
	if (slash == 0)
		slash = p + strlen(p);
	colon = strchr(p, ':');
	if (colon != 0 && colon < slash) {
		n = colon - p;
		*port = atoi(colon + 1);
	} else {
		n = slash - p;
		*port = *https ? 443 : 80;
	}
	if (n <= 0 || n >= hmax)
		return -1;
	memcpy(host, p, n);
	host[n] = 0;
	snprintf(path, pmax, "%s", *slash ? slash : "/");
	return 0;
}

/* Downloads url into the file dst (through dst.new), following up to 5 redirects; returns its size, or -1. */
static int http_fetch_file_max(const char *url, const char *dst, int max);

static int http_fetch_file(const char *url, const char *dst)
{
	return http_fetch_file_max(url, dst, CDINFO_COVER_MAX);
}

/* Same, for a file of up to max bytes; a body shorter than its Content-Length is an error. */
static int http_fetch_file_max(const char *url, const char *dst, int max)
{
	char cur[1024];
	char host[128];
	char path[1024];
	char head[4096];
	char tmp[80];
	int https;
	int port;
	int hops;

	snprintf(cur, sizeof(cur), "%s", url);
	snprintf(tmp, sizeof(tmp), "%s.new", dst);
	for (hops = 0; hops < 6; hops++) {
		int fd;
		int len = 0;
		int n;
		int status;
		char *end;

		if (parse_url(cur, &https, host, sizeof(host), &port, path, sizeof(path)) != 0) {
			cdinfo_log("cdinfo: bad URL %s", cur, 0);
			return -1;
		}
		fd = http_request(https, host, port, path, 0);
		if (fd < 0) {
			cdinfo_log("getmedia: download: cannot connect to %s", host, port);
			return -1;
		}
		/* the status line and the headers */
		end = 0;
		while (end == 0 && len < (int)sizeof(head) - 1) {
			if (conn_wait(fd, 15) <= 0 || (n = conn_read(fd, head + len, sizeof(head) - 1 - len)) <= 0)
				break;
			len += n;
			head[len] = 0;
			end = strstr(head, "\r\n\r\n");
		}
		if (end == 0 || strncmp(head, "HTTP/1.", 7) != 0) {
			cdinfo_log("cdinfo: no HTTP answer from %s", host, 0);
			cdinfo_log("getmedia: download: no HTTP answer from %s", host, 0);
			conn_close(fd);
			return -1;
		}
		status = atoi(head + 9);
		if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
			char *loc = strstr(head, "\nLocation: ");

			if (loc == 0)
				loc = strstr(head, "\nlocation: ");
			conn_close(fd);
			if (loc == 0 || loc > end)
				return -1;
			loc += 11;
			n = strcspn(loc, "\r\n");
			if (loc[0] == '/') {
				/* a path on the same server */
				snprintf(cur, sizeof(cur), "%s://%s:%d%.*s", https ? "https" : "http", host, port, n,
				    loc);
			} else {
				snprintf(cur, sizeof(cur), "%.*s", n, loc);
			}
			continue;
		}
		if (status != 200) {
			head[strcspn(head, "\r\n")] = 0;
			cdinfo_log("cdinfo: cover: %s", head, status);
			cdinfo_log("getmedia: download: %s", head, status);
			conn_close(fd);
			return -1;
		}
		{
			int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
			int size = 0;
			int want = -1;
			char *cl = head;
			char buf[4096];
			char *body = end + 4;

			for (; (cl = strstr(cl, "\n")) != 0 && cl < end; cl++)
				if (strncasecmp(cl + 1, "Content-Length:", 15) == 0)
					want = atoi(cl + 16);

			if (out < 0) {
				conn_close(fd);
				return -1;
			}
			n = len - (body - head);
			if (n > 0 && write(out, body, n) == n)
				size = n;
			while (size < max && conn_wait(fd, 15) > 0 && (n = conn_read(fd, buf, sizeof(buf))) > 0) {
				if (write(out, buf, n) != n)
					break;
				size += n;
			}
			close(out);
			conn_close(fd);
			if (size <= 0 || size >= max || (want >= 0 && size != want) || rename(tmp, dst) != 0) {
				char got[64];

				snprintf(got, sizeof(got), "got %d bytes of ", size);
				cdinfo_log("getmedia: download: %s%d", got, want);
				unlink(tmp);
				return -1;
			}
			return size;
		}
	}
	cdinfo_log("cdinfo: too many redirects for %s", url, 0);
	return -1;
}

/* The path of the cover of disc discid. */
static void cover_path(const char *discid, char *path, int max)
{
	snprintf(path, max, "%s/%s.jpg", CDINFO_CACHE_DIR, discid);
}

/* Fetches the front cover of release mbid for disc discid when it is not there yet; returns 1 when it is there. */
static int fetch_cover(const char *discid, const char *mbid)
{
	char path[64];
	char url[160];
	struct stat st;
	int n;

	cover_path(discid, path, sizeof(path));
	if (stat(path, &st) == 0 && st.st_size > 0)
		return 1;
	if (mbid[0] == 0)
		return 0;
	mkdir(CDINFO_CACHE_DIR, 0755);
	snprintf(url, sizeof(url), CDINFO_COVER_URL, mbid);
	n = http_fetch_file(url, path);
	cdinfo_log(n > 0 ? "cdinfo: cover of %s saved" : "cdinfo: no cover for %s", mbid, n);
	return n > 0;
}

/* Copies the MusicBrainz release of the cache entry text (its CDINFO_MBID_KEY line) into mbid. */
static void read_mbid(const char *text, char *mbid, int max)
{
	const char *p = strstr(text, CDINFO_MBID_KEY);
	int n;

	mbid[0] = 0;
	if (p == 0)
		return;
	p += strlen(CDINFO_MBID_KEY);
	n = strcspn(p, "\r\n");
	if (n >= max)
		return;
	memcpy(mbid, p, n);
	mbid[n] = 0;
}

/* Reads the settings: the CDDB server, its hello, the MusicBrainz server and the proxy; a URL "0" turns that lookup
   off. */
static void read_conf(char *url, int umax, char *hello, int hmax, char *mburl, int mmax)
{
	FILE *f = fopen(CDINFO_CONF_FILE, "r");
	char line[512];
	int i;
	int n;

	snprintf(url, umax, "%s", CDINFO_DEFAULT_URL);
	snprintf(hello, hmax, "%s", CDINFO_DEFAULT_HELLO);
	snprintf(mburl, mmax, "%s", CDINFO_DEFAULT_MB_URL);
	s_proxy[0] = 0;
	s_contact[0] = 0;
	if (f == 0)
		return;
	for (i = 0; i < 4 && fgets(line, sizeof(line), f) != 0; i++) {
		n = strcspn(line, "\r\n");
		line[n] = 0;
		if (n == 0)
			continue;
		if (strchr(line, ' ') == 0 && strchr(line, '@') != 0 && strstr(line, "://") == 0) {
			/* an email address, on any line: user@host becomes "user host <client> <version>" */
			snprintf(s_contact, sizeof(s_contact), "%s", line);
			*strchr(line, '@') = ' ';
			snprintf(hello, hmax, "%s %s", line, CDINFO_CLIENT);
		} else if (i == 0) {
			snprintf(url, umax, "%s", line);
		} else if (i == 1) {
			snprintf(hello, hmax, "%s", line);
		} else if (i == 2) {
			snprintf(mburl, mmax, "%s", line);
		} else if (line[0] != '0') {
			snprintf(s_proxy, sizeof(s_proxy), "%s", line);
		}
	}
	fclose(f);
}

/* Appends the value of a KEY=value line of an xmcd entry (values longer than a line come in several lines). */
static void append_value(char *dst, int max, const char *v)
{
	int len = strlen(dst);
	int n = strlen(v);

	if (len + n >= max)
		n = max - 1 - len;
	if (n > 0) {
		memcpy(dst + len, v, n);
		dst[len + n] = 0;
	}
}

/* Fills r from an xmcd entry (the reply of "cddb read" or a cache file); returns 0 when it has a title. */
static int parse_xmcd(char *text, CdInfoResult *r)
{
	char dtitle[CDINFO_TEXT * 2];
	char *line;
	char *next;
	char *sep;
	int i;

	dtitle[0] = 0;
	r->album[0] = 0;
	r->artist[0] = 0;
	r->year[0] = 0;
	r->genre[0] = 0;
	for (i = 0; i < CDINFO_MAX_TRACKS; i++)
		r->track[i][0] = 0;

	for (line = text; line != 0; line = next) {
		next = strchr(line, '\n');
		if (next != 0)
			*next++ = 0;
		i = strlen(line);
		if (i > 0 && line[i - 1] == '\r')
			line[i - 1] = 0;
		if (line[0] == '#')
			continue;
		if (strncmp(line, "DTITLE=", 7) == 0) {
			append_value(dtitle, sizeof(dtitle), line + 7);
		} else if (strncmp(line, "DYEAR=", 6) == 0) {
			append_value(r->year, sizeof(r->year), line + 6);
		} else if (strncmp(line, "DGENRE=", 7) == 0) {
			append_value(r->genre, sizeof(r->genre), line + 7);
		} else if (strncmp(line, "TTITLE", 6) == 0) {
			int t = atoi(line + 6);
			char *eq = strchr(line, '=');

			if (eq != 0 && t >= 0 && t < CDINFO_MAX_TRACKS)
				append_value(r->track[t], CDINFO_TEXT, eq + 1);
		}
	}
	if (dtitle[0] == 0)
		return -1;
	/* DTITLE is "artist / album", or only the album when artist and album are the same. */
	sep = strstr(dtitle, " / ");
	if (sep != 0) {
		*sep = 0;
		snprintf(r->artist, CDINFO_TEXT, "%s", dtitle);
		snprintf(r->album, CDINFO_TEXT, "%s", sep + 3);
	} else {
		snprintf(r->artist, CDINFO_TEXT, "%s", dtitle);
		snprintf(r->album, CDINFO_TEXT, "%s", dtitle);
	}
	return 0;
}

static int read_cache(const char *discid, char *buf, int max)
{
	char path[64];
	int fd;
	int n;
	int len = 0;

	snprintf(path, sizeof(path), "%s/%s", CDINFO_CACHE_DIR, discid);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	while (len < max - 1 && (n = read(fd, buf + len, max - 1 - len)) > 0)
		len += n;
	close(fd);
	buf[len] = 0;
	return len;
}

static void write_cache(const char *discid, const char *text, int len)
{
	char path[64];
	int fd;

	mkdir(CDINFO_CACHE_DIR, 0755);
	snprintf(path, sizeof(path), "%s/%s", CDINFO_CACHE_DIR, discid);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		if (write(fd, text, len) != len)
			unlink(path);
		close(fd);
	}
}

/* Looks the disc up: cache first, then "cddb query" and "cddb read" on the server. */
/* Looks the disc up on the CDDB server url: "cddb query", then "cddb read" of the matches until one has a title. */
static int gnudb_lookup(const CdInfoToc *toc, CdInfoResult *r, char *reply, const char *url, const char *hello)
{
	char host[128];
	char path[256];
	char query[1024];
	char num[16];
	char categ[CDINFO_MAX_MATCHES][32];
	char discid[CDINFO_MAX_MATCHES][16];
	int nmatch;
	char *copy;
	int pass;
	int m;
	int port;
	int https;
	int code;
	int i;
	int len;
	char *line;

	if (parse_url(url, &https, host, sizeof(host), &port, path, sizeof(path)) != 0) {
		cdinfo_log("cdinfo: bad server URL %s", url, 0);
		return CDINFO_ERR_NETWORK;
	}

	/* cddb query <discid> <ntrks> <off1> ... <offn> <nsecs> */
	query[0] = 0;
	snprintf(query, sizeof(query), "cmd=cddb+query+%s+%d", r->discid, toc->count);
	for (i = 0; i < toc->count; i++) {
		snprintf(num, sizeof(num), "+%d", toc->lba[i] + 150);
		strcat(query, num);
	}
	snprintf(num, sizeof(num), "+%d", (toc->lba[toc->count] + 150) / 75);
	strcat(query, num);
	strcat(query, "&hello=");
	url_append(query, sizeof(query), hello);
	strcat(query, "&proto=6");

	if (http_get(https, host, port, path, query, reply, CDINFO_REPLY_MAX) < 0)
		return CDINFO_ERR_NETWORK;
	code = atoi(reply);
	nmatch = 0;
	if (code == 200) {
		/* 200 categ discid title */
		if (sscanf(reply + 4, "%31s %15s", categ[0], discid[0]) == 2)
			nmatch = 1;
		if (nmatch && strcmp(categ[0], "data") == 0 && strstr(reply, " 500 ") != 0) {
			reply[strcspn(reply, "\r\n")] = 0;
			cdinfo_log("cdinfo: server refused the hello: %s", reply, 0);
			return CDINFO_ERR_NETWORK;
		}
	} else if (code == 210 || code == 211) {
		/* a list of "categ discid title" lines ended by "." */
		for (line = strchr(reply, '\n'); line != 0 && nmatch < CDINFO_MAX_MATCHES; line = strchr(line, '\n')) {
			line++;
			if (*line == '.' || sscanf(line, "%31s %15s", categ[nmatch], discid[nmatch]) != 2)
				break;
			/* gnudb answers a client it does not accept with a match of category "data" whose title is the
			   error ("500 Unknown application / developer email ...") */
			if (strcmp(categ[nmatch], "data") == 0 && strstr(line, " 500 ") != 0) {
				line[strcspn(line, "\r\n")] = 0;
				cdinfo_log("cdinfo: server refused the hello: %s", line, 0);
				return CDINFO_ERR_NETWORK;
			}
			nmatch++;
		}
	} else if (code == 202) {
		cdinfo_log("cdinfo: %s not in the database", r->discid, 0);
		return CDINFO_ERR_NOTFOUND;
	} else {
		reply[strcspn(reply, "\r\n")] = 0;
		cdinfo_log("cdinfo: query refused: %s", reply, code);
		return CDINFO_ERR_NETWORK;
	}
	if (nmatch == 0) {
		cdinfo_log("cdinfo: %s: empty list of matches", r->discid, code);
		return CDINFO_ERR_NOTFOUND;
	}

	/* The matches are read in turn until one has a title: first those with the disc ID of the disc, then the
	   others, the category "data" (entries of data discs) last. */
	for (pass = 0; pass < 3; pass++) {
		for (m = 0; m < nmatch; m++) {
			int exact = strcmp(discid[m], r->discid) == 0;
			int data = strcmp(categ[m], "data") == 0;

			if ((pass == 0) != (exact && !data) || (pass == 2) != data)
				continue;
			snprintf(query, sizeof(query), "cmd=cddb+read+%s+%s&hello=", categ[m], discid[m]);
			cdinfo_log("cdinfo: reading %s (query %d)", query + 14, code);
			url_append(query, sizeof(query), hello);
			strcat(query, "&proto=6");
			len = http_get(https, host, port, path, query, reply, CDINFO_REPLY_MAX);
			if (len < 0)
				return CDINFO_ERR_NETWORK;
			if (atoi(reply) != 210) {
				reply[strcspn(reply, "\r\n")] = 0;
				cdinfo_log("cdinfo: read refused: %s", reply, 0);
				continue;
			}
			/* The entry is the lines after the status line, ended by a line ".". */
			line = strchr(reply, '\n');
			if (line == 0)
				continue;
			line++;
			len = strlen(line);
			{
				char *end = strstr(line, "\n.\r\n");

				if (end == 0)
					end = strstr(line, "\n.\n");
				if (end != 0)
					len = end + 1 - line;
			}
			line[len] = 0;
			/* parse_xmcd cuts the text into lines: the cache gets a copy */
			copy = strdup(line);
			if (parse_xmcd(line, r) != 0) {
				cdinfo_log("cdinfo: %s: entry without DTITLE", discid[m], len);
				free(copy);
				continue;
			}
			if (copy != 0)
				write_cache(r->discid, copy, len);
			free(copy);
			return CDINFO_FOUND;
		}
	}
	return CDINFO_ERR_NOTFOUND;
}

/* SHA-1 of the MusicBrainz disc ID. */
typedef struct {
	unsigned int h[5];
	unsigned int len;
	unsigned char buf[64];
	int n;
} Sha1;

static unsigned int rol(unsigned int x, int n)
{
	return (x << n) | (x >> (32 - n));
}

static void sha1_block(Sha1 *c)
{
	unsigned int w[80];
	unsigned int a, b, d, e, f, k, t, cc;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = (c->buf[i * 4] << 24) | (c->buf[i * 4 + 1] << 16) | (c->buf[i * 4 + 2] << 8) | c->buf[i * 4 + 3];
	for (i = 16; i < 80; i++)
		w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	a = c->h[0];
	b = c->h[1];
	cc = c->h[2];
	d = c->h[3];
	e = c->h[4];
	for (i = 0; i < 80; i++) {
		if (i < 20) {
			f = (b & cc) | (~b & d);
			k = 0x5A827999;
		} else if (i < 40) {
			f = b ^ cc ^ d;
			k = 0x6ED9EBA1;
		} else if (i < 60) {
			f = (b & cc) | (b & d) | (cc & d);
			k = 0x8F1BBCDC;
		} else {
			f = b ^ cc ^ d;
			k = 0xCA62C1D6;
		}
		t = rol(a, 5) + f + e + k + w[i];
		e = d;
		d = cc;
		cc = rol(b, 30);
		b = a;
		a = t;
	}
	c->h[0] += a;
	c->h[1] += b;
	c->h[2] += cc;
	c->h[3] += d;
	c->h[4] += e;
	c->n = 0;
}

static void sha1_init(Sha1 *c)
{
	c->h[0] = 0x67452301;
	c->h[1] = 0xEFCDAB89;
	c->h[2] = 0x98BADCFE;
	c->h[3] = 0x10325476;
	c->h[4] = 0xC3D2E1F0;
	c->len = 0;
	c->n = 0;
}

static void sha1_add(Sha1 *c, const char *p, int n)
{
	while (n-- > 0) {
		c->buf[c->n++] = *p++;
		c->len++;
		if (c->n == 64)
			sha1_block(c);
	}
}

static void sha1_end(Sha1 *c, unsigned char *out)
{
	unsigned int bits = c->len * 8;
	char pad = (char)0x80;
	char zero = 0;
	char lenb[8];
	int i;

	sha1_add(c, &pad, 1);
	while (c->n != 56)
		sha1_add(c, &zero, 1);
	for (i = 0; i < 4; i++)
		lenb[i] = 0;
	for (i = 0; i < 4; i++)
		lenb[4 + i] = (char)(bits >> (24 - i * 8));
	sha1_add(c, lenb, 8);
	for (i = 0; i < 20; i++)
		out[i] = (unsigned char)(c->h[i / 4] >> (24 - (i % 4) * 8));
}

/* The tracks MusicBrainz counts: all but the data tracks at the end of an enhanced CD, whose lead-out it puts
   11400 sectors (the gap of the second session) before the data track. */
static void mb_toc(const CdInfoToc *toc, int *last, int *leadout)
{
	int n = toc->count;

	while (n > 1 && toc->data[n - 1])
		n--;
	*last = n;
	*leadout = n < toc->count ? toc->lba[n] - 11400 + 150 : toc->lba[toc->count] + 150;
}

/* The MusicBrainz disc ID: SHA-1 of the first and last track and 100 offsets in hex, in a base64 with ._- */
static void mb_discid(const CdInfoToc *toc, char *id)
{
	static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._";
	Sha1 c;
	unsigned char d[21];
	char hex[16];
	int last;
	int leadout;
	int i;
	int o;

	mb_toc(toc, &last, &leadout);
	sha1_init(&c);
	sprintf(hex, "%02X", toc->first);
	sha1_add(&c, hex, 2);
	sprintf(hex, "%02X", toc->first + last - 1);
	sha1_add(&c, hex, 2);
	for (i = 0; i < 100; i++) {
		o = i == 0 ? leadout : i <= last ? toc->lba[i - 1] + 150 : 0;
		sprintf(hex, "%08X", o);
		sha1_add(&c, hex, 8);
	}
	sha1_end(&c, d);
	d[20] = 0;
	for (i = 0, o = 0; i < 21; i += 3) {
		unsigned int v = (d[i] << 16) | ((i + 1 < 20 ? d[i + 1] : 0) << 8) | (i + 2 < 20 ? d[i + 2] : 0);

		id[o++] = b64[(v >> 18) & 63];
		id[o++] = b64[(v >> 12) & 63];
		id[o++] = i + 1 < 20 ? b64[(v >> 6) & 63] : '-';
		id[o++] = i + 2 < 20 ? b64[v & 63] : '-';
	}
	id[o] = 0;
}

/* The first "<tag" (followed by '>' or ' ') at or after p and before end, or 0. */
static char *xml_find(char *p, char *end, const char *tag)
{
	int n = strlen(tag);

	for (; p != 0 && p + n < end; p++) {
		p = strchr(p, '<');
		if (p == 0 || p + n >= end)
			return 0;
		if (strncmp(p + 1, tag, n) == 0 && (p[n + 1] == '>' || p[n + 1] == ' '))
			return p;
	}
	return 0;
}

/* The end of the element that starts at p (its "</tag>"), or end. */
static char *xml_close(char *p, char *end, const char *tag)
{
	char close[40];
	char *q;

	snprintf(close, sizeof(close), "</%s>", tag);
	q = strstr(p, close);
	return q == 0 || q > end ? end : q;
}

/* Appends the text of the first <tag> between p and end to dst, entities decoded; returns 0 when there is one. */
static int xml_text(char *p, char *end, const char *tag, char *dst, int max)
{
	char *q = xml_find(p, end, tag);
	char *e;
	int len = strlen(dst);

	if (q == 0)
		return -1;
	q = strchr(q, '>');
	if (q == 0)
		return -1;
	q++;
	e = xml_close(q, end, tag);
	while (q < e && len < max - 1) {
		if (*q == '&') {
			char c = 0;

			if (strncmp(q, "&amp;", 5) == 0)
				c = '&';
			else if (strncmp(q, "&lt;", 4) == 0)
				c = '<';
			else if (strncmp(q, "&gt;", 4) == 0)
				c = '>';
			else if (strncmp(q, "&quot;", 6) == 0)
				c = '"';
			else if (strncmp(q, "&apos;", 6) == 0)
				c = '\'';
			if (c != 0) {
				dst[len++] = c;
				q = strchr(q, ';') + 1;
				continue;
			}
			if (q[1] == '#' && strchr(q, ';') != 0 && strchr(q, ';') < e && len < max - 4) {
				/* a character reference, written as UTF-8 */
				unsigned int u = q[2] == 'x' ? strtoul(q + 3, 0, 16) : strtoul(q + 2, 0, 10);

				if (u < 0x80) {
					dst[len++] = u;
				} else if (u < 0x800) {
					dst[len++] = 0xC0 | (u >> 6);
					dst[len++] = 0x80 | (u & 0x3F);
				} else {
					dst[len++] = 0xE0 | ((u >> 12) & 0x0F);
					dst[len++] = 0x80 | ((u >> 6) & 0x3F);
					dst[len++] = 0x80 | (u & 0x3F);
				}
				q = strchr(q, ';') + 1;
				continue;
			}
		}
		if (*q != '\n' && *q != '\r')
			dst[len++] = *q;
		q++;
	}
	dst[len] = 0;
	return 0;
}

/* Looks the disc up on the MusicBrainz web service base: by its disc ID, or by its TOC when MusicBrainz does not
   know the ID; takes the first release, and in it the medium with the disc (or with as many tracks). Writes the
   names as an xmcd entry into xmcd. */
/* The genre of the release between rel and end that the most users voted for (the first of its genre-list, outside
   its medium-list, whose recordings have genres of their own), its first letter in capitals, or "". */
static void mb_genre(char *rel, char *end, char *genre, int max)
{
	char *media = xml_find(rel, end, "medium-list");
	char *list = xml_find(rel, media != 0 ? media : end, "genre-list");
	char *best = 0;
	char *g;
	int votes = -1;

	genre[0] = 0;
	if (list == 0 && media != 0)
		list = xml_find(xml_close(media, end, "medium-list"), end, "genre-list");
	if (list == 0)
		return;
	end = xml_close(list, end, "genre-list");
	for (g = xml_find(list, end, "genre"); g != 0; g = xml_find(g + 1, end, "genre")) {
		char *count = strstr(g, "count=\"");
		char *gt = strchr(g, '>');
		int n = count != 0 && gt != 0 && count < gt ? atoi(count + 7) : 0;

		if (n > votes) {
			votes = n;
			best = g;
		}
	}
	if (best == 0)
		return;
	xml_text(best, xml_close(best, end, "genre"), "name", genre, max);
	if (genre[0] >= 'a' && genre[0] <= 'z')
		genre[0] -= 'a' - 'A';
}

static int mb_lookup(const CdInfoToc *toc, CdInfoResult *r, char *reply, const char *base, char *xmcd, int xmax)
{
	char host[128];
	char path[256];
	char query[1024];
	char num[16];
	char id[32];
	char artist[CDINFO_TEXT];
	char album[CDINFO_TEXT];
	char year[16];
	char genre[64];
	char title[CDINFO_TEXT];
	char *end;
	char *rel;
	char *rel_end;
	char *med;
	char *med_end;
	char *pick = 0;
	char *pick_end = 0;
	char *trk;
	int port;
	int https;
	int last;
	int leadout;
	int audio;
	int len;
	int t;
	int i;

	mb_discid(toc, id);
	mb_toc(toc, &last, &leadout);
	cdinfo_log("cdinfo: MusicBrainz disc id %s", id, last);
	snprintf(query, sizeof(query), "%s/discid/%s", base, id);
	if (parse_url(query, &https, host, sizeof(host), &port, path, sizeof(path)) != 0) {
		cdinfo_log("cdinfo: bad MusicBrainz URL %s", base, 0);
		return CDINFO_ERR_NETWORK;
	}
	snprintf(query, sizeof(query), "toc=%d+%d+%d", toc->first, toc->first + last - 1, leadout);
	for (i = 0; i < last; i++) {
		snprintf(num, sizeof(num), "+%d", toc->lba[i] + 150);
		strcat(query, num);
	}
	strcat(query, "&inc=artist-credits+recordings+genres");
	len = http_get(https, host, port, path, query, reply, CDINFO_REPLY_MAX);
	if (len < 0)
		return CDINFO_ERR_NETWORK;
	end = reply + len;

	rel = xml_find(reply, end, "release");
	if (rel == 0) {
		cdinfo_log("cdinfo: %s not in MusicBrainz", id, 0);
		return CDINFO_ERR_NOTFOUND;
	}
	rel_end = xml_close(rel, end, "release");
	{
		/* <release id="..."> */
		char *gt = strchr(rel, '>');
		char *idp = strstr(rel, " id=\"");

		r->mbid[0] = 0;
		if (idp != 0 && gt != 0 && idp < gt) {
			int n = strcspn(idp + 5, "\"");

			if (n < (int)sizeof(r->mbid)) {
				memcpy(r->mbid, idp + 5, n);
				r->mbid[n] = 0;
			}
		}
	}
	album[0] = 0;
	artist[0] = 0;
	year[0] = 0;
	xml_text(rel, rel_end, "title", album, sizeof(album));
	if (xml_find(rel, rel_end, "artist-credit") != 0)
		xml_text(xml_find(rel, rel_end, "artist-credit"), rel_end, "name", artist, sizeof(artist));
	xml_text(rel, rel_end, "date", year, 5);
	if (album[0] == 0)
		return CDINFO_ERR_NOTFOUND;
	mb_genre(rel, rel_end, genre, sizeof(genre));

	audio = 0;
	for (i = 0; i < toc->count; i++)
		audio += !toc->data[i];
	for (med = xml_find(rel, rel_end, "medium"); med != 0; med = xml_find(med_end, rel_end, "medium")) {
		char *list;

		med_end = xml_close(med, rel_end, "medium");
		if (strstr(med, id) != 0 && strstr(med, id) < med_end) {
			pick = med;
			pick_end = med_end;
			break;
		}
		list = xml_find(med, med_end, "track-list");
		if (pick == 0 && list != 0 && strstr(list, "count=\"") != 0
		    && atoi(strstr(list, "count=\"") + 7) == audio) {
			pick = med;
			pick_end = med_end;
		}
	}
	if (pick == 0) {
		pick = xml_find(rel, rel_end, "medium");
		pick_end = pick != 0 ? xml_close(pick, rel_end, "medium") : 0;
	}

	len = snprintf(xmcd, xmax, "%s%s\nDTITLE=%s / %s\nDYEAR=%s\nDGENRE=%s\n", CDINFO_MBID_KEY, r->mbid,
	    artist[0] ? artist : album, album, year, genre);
	/* the tracks of the medium go to the audio tracks of the TOC, in order */
	t = 0;
	for (trk = pick ? xml_find(pick, pick_end, "track") : 0; trk != 0 && len < xmax - 1;
	    trk = xml_find(trk + 1, pick_end, "track")) {
		char *trk_end = xml_close(trk, pick_end, "track");

		while (t < toc->count && toc->data[t])
			t++;
		if (t >= toc->count)
			break;
		title[0] = 0;
		xml_text(trk, trk_end, "title", title, sizeof(title));
		len += snprintf(xmcd + len, xmax - len, "TTITLE%d=%s\n", t, title);
		t++;
	}
	return CDINFO_FOUND;
}

/* 1 when the cover of disc discid is saved. */
static int cover_cached(const char *discid)
{
	char path[64];
	struct stat st;

	cover_path(discid, path, sizeof(path));
	return stat(path, &st) == 0 && st.st_size > 0;
}

/* Finds the MusicBrainz release of a disc whose saved names have none, and saves the names found there in their
   place (r keeps the names it has when the disc is not found). */
static void cache_add_mbid(const CdInfoToc *toc, CdInfoResult *r, char *reply, const char *mburl)
{
	CdInfoResult *found = (CdInfoResult *)malloc(sizeof(CdInfoResult));
	char *xmcd = (char *)malloc(CDINFO_MAX_TRACKS * CDINFO_TEXT + 1024);

	if (found != 0 && xmcd != 0) {
		cdinfo_log("cdinfo: %s saved without a MusicBrainz release or genre, looking it up", r->discid, 0);
		memcpy(found, r, sizeof(CdInfoResult));
		/* parse_xmcd cuts the text into lines, so it is saved first (a release found always has a title) */
		if (mb_lookup(toc, found, reply, mburl, xmcd, CDINFO_MAX_TRACKS * CDINFO_TEXT + 1024) == CDINFO_FOUND
		    && found->mbid[0] != 0) {
			write_cache(r->discid, xmcd, strlen(xmcd));
			if (parse_xmcd(xmcd, found) == 0)
				memcpy(r, found, sizeof(CdInfoResult));
		}
	}
	free(found);
	free(xmcd);
}

/* Looks the disc up: cache first, then MusicBrainz, then the CDDB server. */
static int cdinfo_lookup(CdInfoResult *r, char *reply)
{
	CdInfoToc toc;
	char url[256];
	char hello[128];
	char mburl[256];
	char *xmcd;
	int state = CDINFO_ERR_DISABLED;
	int s;
	int i;

	if (cdinfo_read_toc(&toc) != 0)
		return CDINFO_ERR_NODISC;
	snprintf(r->discid, sizeof(r->discid), "%08x", cdinfo_discid(&toc));
	r->count = toc.count;
	for (i = 0; i < toc.count; i++)
		r->data[i] = toc.data[i];
	cdinfo_log("cdinfo: disc %s, %d tracks", r->discid, toc.count);

	read_conf(url, sizeof(url), hello, sizeof(hello), mburl, sizeof(mburl));
	if (read_cache(r->discid, reply, CDINFO_REPLY_MAX) > 0) {
		/* names from MusicBrainz saved before genres were asked for have no DGENRE line */
		int genre = strstr(reply, "\nDGENRE=") != 0;

		read_mbid(reply, r->mbid, sizeof(r->mbid));
		if (parse_xmcd(reply, r) == 0) {
			/* names saved before covers existed, or found on gnudb, have no release: look the disc up on
			   MusicBrainz once more for it, and keep the names saved when it is not found there */
			if (mburl[0] != '0'
			    && ((r->mbid[0] == 0 && !cover_cached(r->discid)) || (r->mbid[0] != 0 && !genre)))
				cache_add_mbid(&toc, r, reply, mburl);
			r->cover = fetch_cover(r->discid, r->mbid);
			return CDINFO_FOUND;
		}
	}

	if (mburl[0] != '0') {
		xmcd = (char *)malloc(CDINFO_MAX_TRACKS * CDINFO_TEXT + 1024);
		if (xmcd != 0) {
			state = mb_lookup(&toc, r, reply, mburl, xmcd, CDINFO_MAX_TRACKS * CDINFO_TEXT + 1024);
			if (state == CDINFO_FOUND) {
				write_cache(r->discid, xmcd, strlen(xmcd));
				if (parse_xmcd(xmcd, r) != 0)
					state = CDINFO_ERR_NOTFOUND;
				else
					r->cover = fetch_cover(r->discid, r->mbid);
			}
			free(xmcd);
		}
		if (state == CDINFO_FOUND)
			return state;
	}
	if (url[0] != '0') {
		s = gnudb_lookup(&toc, r, reply, url, hello);
		/* not found anywhere beats a network error */
		if (s == CDINFO_FOUND || state == CDINFO_ERR_DISABLED || state == CDINFO_ERR_NETWORK)
			state = s;
	}
	return state;
}

/* bn runs as an ordinary user, which cannot read /opt0/bn/sysconf or write /opt0/bn: the thread takes root for the
   lookup. The uids of a thread are its own, the rest of bn keeps its user. */
static void *cdinfo_thread(void *arg)
{
	char *reply = (char *)malloc(CDINFO_REPLY_MAX);
	int state;
	uid_t ruid;
	uid_t euid;
	uid_t suid;
	int root;

	root = getresuid(&ruid, &euid, &suid) == 0 && euid != 0 && setresuid(ruid, 0, suid) == 0;

	for (;;) {
		state = reply ? cdinfo_lookup(&s_work, reply) : CDINFO_ERR_NETWORK;
		cdinfo_log("cdinfo: %s state %d", s_work.discid, state);
		pthread_mutex_lock(&s_lock);
		if (s_again) {
			s_again = 0;
			pthread_mutex_unlock(&s_lock);
			continue;
		}
		if (state == CDINFO_FOUND)
			memcpy(&s_result, &s_work, sizeof(s_result));
		s_state = state;
		s_running = 0;
		pthread_mutex_unlock(&s_lock);
		break;
	}
	if (root)
		setresuid(ruid, euid, suid);
	free(reply);
	return 0;
}

/* Starts looking up the disc in the drive (again, after a disc change); returns 0, or -1 when the thread cannot
   start. */
int bnCdInfoStart(void)
{
	pthread_t th;
	pthread_attr_t attr;
	int ret = 0;

	pthread_mutex_lock(&s_lock);
	s_state = CDINFO_BUSY;
	s_result.discid[0] = 0;
	if (s_running) {
		s_again = 1;
	} else {
		memset(&s_work, 0, sizeof(s_work));
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		if (pthread_create(&th, &attr, cdinfo_thread, 0) == 0) {
			s_running = 1;
		} else {
			s_state = CDINFO_ERR_NETWORK;
			ret = -1;
		}
		pthread_attr_destroy(&attr);
	}
	pthread_mutex_unlock(&s_lock);
	return ret;
}

int bnCdInfoState(void)
{
	int state;

	pthread_mutex_lock(&s_lock);
	state = s_state;
	pthread_mutex_unlock(&s_lock);
	return state;
}

/* Copies a value of the disc found into value (max bytes, not cutting a UTF-8 sequence); returns its length, or
   -1 when there is none. */
int bnCdInfoGet(int field, int index, char *value, int max)
{
	char text[CDINFO_TEXT];
	int len;
	int i;

	text[0] = 0;
	pthread_mutex_lock(&s_lock);
	if (s_state == CDINFO_FOUND) {
		switch (field) {
		case CDINFO_ALBUM:
			snprintf(text, sizeof(text), "%s", s_result.album);
			break;
		case CDINFO_ARTIST:
			snprintf(text, sizeof(text), "%s", s_result.artist);
			break;
		case CDINFO_YEAR:
			snprintf(text, sizeof(text), "%s", s_result.year);
			break;
		case CDINFO_GENRE:
			snprintf(text, sizeof(text), "%s", s_result.genre);
			break;
		case CDINFO_TRACK:
			/* the index-th audio track */
			for (i = 0; i < s_result.count; i++) {
				if (s_result.data[i])
					continue;
				if (index-- == 0) {
					snprintf(text, sizeof(text), "%s", s_result.track[i]);
					break;
				}
			}
			break;
		case CDINFO_DISCID:
			snprintf(text, sizeof(text), "%s", s_result.discid);
			break;
		case CDINFO_COVER:
			if (s_result.cover)
				snprintf(text, sizeof(text), "file:%s/%s.jpg", CDINFO_CACHE_DIR, s_result.discid);
			break;
		}
	}
	pthread_mutex_unlock(&s_lock);

	len = strlen(text);
	if (len == 0 || max < 1)
		return -1;
	if (len > max - 1) {
		len = max - 1;
		while (len > 0 && ((unsigned char)text[len] & 0xC0) == 0x80)
			len--;
		text[len] = 0;
	}
	memcpy(value, text, len + 1);
	return len;
}

/* The cover.jpg of the folder of the album url (a track or the folder; "file:" and the spaces after it are dropped)
   into path; returns 0, or -1. */
static int album_cover_path(const char *url, char *path, int max)
{
	const char *slash;
	int n;

	if (strncmp(url, "file:", 5) == 0)
		url += 5;
	while (url[0] == '/' && url[1] == '/')
		url++;
	n = strlen(url);
	while (n > 0 && url[n - 1] == ' ')
		n--;
	for (slash = url + n - 1; slash >= url && *slash != '/'; slash--)
		;
	if (slash < url || url[0] != '/')
		return -1;
	snprintf(path, max, "%.*scover.jpg", (int)(slash - url + 1), url);
	return 0;
}

/* Copies into value the year (CDINFO_YEAR) or the genre (CDINFO_GENRE) of the album of the hard disk url, from the
   names saved for the CD it was ripped from: the folder of a ripped album is named by the disc id
   (/opt2/MusicCh/contents/<disc id>/<date>/trackN.pcm). Returns its length, or -1 when there is none. */
int bnCdInfoAlbumValue(const char *url, int field, char *value, int max)
{
	const char *p;
	char discid[9];
	char *text;
	CdInfoResult *r;
	int len = -1;

	if (max <= 0 || (field != CDINFO_YEAR && field != CDINFO_GENRE))
		return -1;
	/* the first path element of 8 hex digits */
	discid[0] = 0;
	for (p = strchr(url, '/'); p != 0; p = strchr(p + 1, '/')) {
		if (strspn(p + 1, "0123456789abcdef") == 8 && (p[9] == '/' || p[9] == 0)) {
			memcpy(discid, p + 1, 8);
			discid[8] = 0;
			break;
		}
	}
	if (discid[0] == 0)
		return -1;
	text = (char *)malloc(CDINFO_REPLY_MAX);
	r = (CdInfoResult *)malloc(sizeof(CdInfoResult));
	if (text != 0 && r != 0 && read_cache(discid, text, CDINFO_REPLY_MAX) > 0 && parse_xmcd(text, r) == 0) {
		const char *v = field == CDINFO_YEAR ? r->year : r->genre;

		if (v[0] != 0) {
			snprintf(value, max, "%s", v);
			len = strlen(value);
		}
	}
	free(text);
	free(r);
	return len;
}

/* Copies into value the url of the cover.jpg of the folder of the album url, when there is one; returns its length,
   or -1. */
int bnCdInfoAlbumCover(const char *url, char *value, int max)
{
	char path[512];
	struct stat st;

	if (album_cover_path(url, path, sizeof(path)) != 0 || stat(path, &st) != 0 || st.st_size <= 0)
		return -1;
	if ((int)strlen(path) + 6 > max)
		return -1;
	snprintf(value, max, "file:%s", path);
	return strlen(value);
}

/* Copies the cover of the disc found into the folder dir of an album (as cover.jpg, readable by all), as root; returns
   0, or -1 when there is no cover or it cannot be copied. dir may start with "file:" and end with a file name. */
int bnCdInfoSaveCover(const char *dir)
{
	char src[64];
	char dst[512];
	char buf[4096];
	uid_t ruid;
	uid_t euid;
	uid_t suid;
	int root;
	int in;
	int out = -1;
	int n;
	int ret = -1;

	pthread_mutex_lock(&s_lock);
	if (s_state != CDINFO_FOUND || !s_result.cover) {
		pthread_mutex_unlock(&s_lock);
		return -1;
	}
	cover_path(s_result.discid, src, sizeof(src));
	pthread_mutex_unlock(&s_lock);

	if (album_cover_path(dir, dst, sizeof(dst)) != 0)
		return -1;

	root = getresuid(&ruid, &euid, &suid) == 0 && euid != 0 && setresuid(ruid, 0, suid) == 0;
	in = open(src, O_RDONLY);
	if (in >= 0)
		out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (in >= 0 && out >= 0) {
		ret = 0;
		while ((n = read(in, buf, sizeof(buf))) > 0) {
			if (write(out, buf, n) != n) {
				ret = -1;
				break;
			}
		}
	}
	if (in >= 0)
		close(in);
	if (out >= 0)
		close(out);
	if (ret != 0)
		unlink(dst);
	if (root)
		setresuid(ruid, euid, suid);
	cdinfo_log(ret == 0 ? "cdinfo: cover copied to %s" : "cdinfo: cannot copy the cover to %s", dst, 0);
	return ret;
}

/*
 * open-bn: Get Media (the navigation menu): the list of the music, movies and photos offered by a server of the
 * user. GETMEDIA_CONF holds its URL on its first line that is not a server= line; the list is text, one item a line, "type|title|url" or
 * "type|title|url|album" (type music, movie or photo; '#' starts a comment). The script hands an item to the
 * download page of bn (system/download.xml), which puts it in an album of its channel.
 */
#define GETMEDIA_CONF "/opt0/bn/sysconf/getmedia"
#define GETMEDIA_FILE "/tmp/getmedia.txt"
#define GETMEDIA_MAX 300
#define GETMEDIA_TEXT_MAX (96 * 1024)

typedef struct {
	int type; /* GETMEDIA_MUSIC, GETMEDIA_MOVIE, GETMEDIA_PHOTO */
	char title[96];
	char url[256];
	char album[64];
} GmItem;

static pthread_mutex_t s_gmLock = PTHREAD_MUTEX_INITIALIZER;
static GmItem *s_gm;
static int s_gmCount;
static int s_gmState = GETMEDIA_IDLE;
static int s_gmRunning;

/* The type of a list line, or -1. */
static int gm_type(const char *s)
{
	if (strncasecmp(s, "mu", 2) == 0 || strncasecmp(s, "au", 2) == 0)
		return GETMEDIA_MUSIC;
	if (strncasecmp(s, "mo", 2) == 0 || strncasecmp(s, "vi", 2) == 0)
		return GETMEDIA_MOVIE;
	if (strncasecmp(s, "ph", 2) == 0 || strncasecmp(s, "pi", 2) == 0 || strncasecmp(s, "im", 2) == 0)
		return GETMEDIA_PHOTO;
	return -1;
}

/* Copies the field of line that ends at '|' or at its end into dst, without the blanks around it; returns the
   start of the next field, or 0 at the end of the line. */
static char *gm_field(char *line, char *dst, int max)
{
	char *end = strchr(line, '|');
	char *next = end != 0 ? end + 1 : 0;
	int n;

	if (end == 0)
		end = line + strlen(line);
	while (line < end && (*line == ' ' || *line == '\t'))
		line++;
	while (end > line && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
		end--;
	n = end - line;
	if (n >= max)
		n = max - 1;
	memcpy(dst, line, n);
	dst[n] = 0;
	return next;
}

/* Parses the list text into items; returns their number. */
static int gm_parse(char *text, GmItem *items, int max)
{
	char *line;
	char *next;
	int count = 0;

	for (line = text; line != 0 && count < max; line = next) {
		char type[16];
		char *p;
		GmItem *it = &items[count];

		next = strchr(line, '\n');
		if (next != 0)
			*next++ = 0;
		while (*line == ' ' || *line == '\t')
			line++;
		if (*line == '#' || *line == 0 || *line == '\r')
			continue;
		p = gm_field(line, type, sizeof(type));
		it->type = gm_type(type);
		if (it->type < 0 || p == 0)
			continue;
		p = gm_field(p, it->title, sizeof(it->title));
		if (p == 0)
			continue;
		p = gm_field(p, it->url, sizeof(it->url));
		it->album[0] = 0;
		if (p != 0)
			gm_field(p, it->album, sizeof(it->album));
		/* the download page takes its arguments as "name=value;": no ';' in them */
		if (strchr(it->url, ';') != 0
		    || (strncmp(it->url, "http://", 7) != 0 && strncmp(it->url, "https://", 8)))
			continue;
		for (p = it->title; *p; p++)
			if (*p == ';')
				*p = ',';
		for (p = it->album; *p; p++)
			if (*p == ';')
				*p = ',';
		if (it->title[0] == 0)
			continue;
		count++;
	}
	return count;
}

static void *gm_thread(void *arg)
{
	char url[512];
	char *text = (char *)malloc(GETMEDIA_TEXT_MAX);
	GmItem *items = (GmItem *)malloc(GETMEDIA_MAX * sizeof(GmItem));
	int state = GETMEDIA_ERR_NETWORK;
	int count = 0;
	uid_t ruid;
	uid_t euid;
	uid_t suid;
	int root;
	FILE *f;

	root = getresuid(&ruid, &euid, &suid) == 0 && euid != 0 && setresuid(ruid, 0, suid) == 0;
	url[0] = 0;
	f = fopen(GETMEDIA_CONF, "r");
	if (f != 0) {
		/* the first line that is not a server= line (the media server, below) */
		while (fgets(url, sizeof(url), f) != 0 && strncmp(url, "server=", 7) == 0)
			url[0] = 0;
		if (strncmp(url, "server=", 7) == 0)
			url[0] = 0;
		fclose(f);
	}
	url[strcspn(url, "\r\n \t")] = 0;
	if (url[0] == 0) {
		state = GETMEDIA_ERR_NOCONF;
	} else if (text != 0 && items != 0 && http_fetch_file(url, GETMEDIA_FILE) > 0) {
		int fd = open(GETMEDIA_FILE, O_RDONLY);
		int len = 0;
		int n;

		if (fd >= 0) {
			while (
			    len < GETMEDIA_TEXT_MAX - 1 && (n = read(fd, text + len, GETMEDIA_TEXT_MAX - 1 - len)) > 0)
				len += n;
			close(fd);
		}
		text[len] = 0;
		count = gm_parse(text, items, GETMEDIA_MAX);
		state = count > 0 ? GETMEDIA_DONE : GETMEDIA_ERR_EMPTY;
		cdinfo_log("getmedia: %s", url, 0);
		cdinfo_log("getmedia: %s%d items", "", count);
	} else {
		cdinfo_log("getmedia: cannot fetch %s", url, 0);
	}
	if (root)
		setresuid(ruid, euid, suid);
	free(text);
	pthread_mutex_lock(&s_gmLock);
	free(s_gm);
	s_gm = state == GETMEDIA_DONE ? items : 0;
	s_gmCount = state == GETMEDIA_DONE ? count : 0;
	if (state != GETMEDIA_DONE)
		free(items);
	s_gmState = state;
	s_gmRunning = 0;
	pthread_mutex_unlock(&s_gmLock);
	return 0;
}

/* Starts fetching the list in the background; returns 0, or -1. */
int bnGetMediaStart(void)
{
	pthread_t th;
	pthread_attr_t attr;
	int ret = 0;

	pthread_mutex_lock(&s_gmLock);
	if (!s_gmRunning) {
		s_gmState = GETMEDIA_BUSY;
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		if (pthread_create(&th, &attr, gm_thread, 0) == 0) {
			s_gmRunning = 1;
		} else {
			s_gmState = GETMEDIA_ERR_NETWORK;
			ret = -1;
		}
		pthread_attr_destroy(&attr);
	}
	pthread_mutex_unlock(&s_gmLock);
	return ret;
}

int bnGetMediaState(void)
{
	int state;

	pthread_mutex_lock(&s_gmLock);
	state = s_gmState;
	pthread_mutex_unlock(&s_gmLock);
	return state;
}

/* The number of items of type in the list. */
int bnGetMediaCount(int type)
{
	int n = 0;
	int i;

	pthread_mutex_lock(&s_gmLock);
	for (i = 0; i < s_gmCount; i++)
		n += s_gm[i].type == type;
	pthread_mutex_unlock(&s_gmLock);
	return n;
}

/* Copies field (GETMEDIA_TITLE, GETMEDIA_URL, GETMEDIA_ALBUM) of item index of type into value; returns its length,
   or -1. */
int bnGetMediaGet(int type, int index, int field, char *value, int max)
{
	int len = -1;
	int i;

	if (max <= 0)
		return -1;
	pthread_mutex_lock(&s_gmLock);
	for (i = 0; i < s_gmCount; i++) {
		if (s_gm[i].type != type)
			continue;
		if (index-- > 0)
			continue;
		snprintf(value, max, "%s",
		    field == GETMEDIA_TITLE     ? s_gm[i].title
		        : field == GETMEDIA_URL ? s_gm[i].url
		                                : s_gm[i].album);
		len = strlen(value);
		break;
	}
	pthread_mutex_unlock(&s_gmLock);
	return len;
}

/*
 * open-bn: the media server of Get Media, a DLNA (UPnP AV) server on the network: found by SSDP, or named by a
 * "server=<url of its description>" line of GETMEDIA_CONF; bn browses its ContentDirectory and gives the script
 * the folders and the files of one folder at a time. A file is fetched by its http URL, as the items of the list.
 */
#define DLNA_MAX 200
#define DLNA_CD "urn:schemas-upnp-org:service:ContentDirectory:1"

typedef struct {
	int kind; /* DLNA_FOLDER, DLNA_SERVER, or the GETMEDIA_* type of a file (-1: another kind of file) */
	char title[96];
	char ref[768]; /* the object id of a folder, "@<n>" for server n, the URL of a file (Jellyfin's are long) */
	char artist[64]; /* of a music file */
	char art[768]; /* the URL of the cover of a music file's album */
	int trackno; /* of a music file, 0 when unknown */
} DlnaEntry;

static pthread_mutex_t s_dlLock = PTHREAD_MUTEX_INITIALIZER;
static DlnaEntry *s_dl;
static int s_dlCount;
static int s_dlState = GETMEDIA_IDLE;
static int s_dlRunning;
static char s_dlId[256];      /* the folder asked for */
static char s_dlControl[384]; /* the control URL of the ContentDirectory of the server browsed */
/* The media servers found at the last look (the top of Media server). */
#define DLNA_SERVERS 8
typedef struct {
	char control[384];
	char name[96];
} DlnaServer;
static DlnaServer s_srv[DLNA_SERVERS];
static int s_srvCount;
static time_t s_srvTime;

/* open-bn: POSTs the form body (application/x-www-form-urlencoded) to url, without the proxy (bnlastfm.c); returns
   the length of the body of the answer in reply, with its HTTP status in *status, or -1 when there is no answer. */
int bnHttpPostForm(const char *url, const char *body, char *reply, int max, int *status)
{
	char host[128];
	char path[384];
	int https;
	int port;
	int fd;
	int len = 0;
	int n;
	char *b;

	*status = 0;
	if (parse_url(url, &https, host, sizeof(host), &port, path, sizeof(path)) != 0)
		return -1;
	if ((int)strlen(body) > 3500)
		return -1;
	fd = http_request_ex(https, host, port, path, 0, "", body);
	if (fd < 0)
		return -1;
	while (len < max - 1) {
		if (conn_wait(fd, 20) <= 0)
			break;
		n = conn_read(fd, reply + len, max - 1 - len);
		if (n <= 0)
			break;
		len += n;
	}
	conn_close(fd);
	reply[len] = 0;
	b = strstr(reply, "\r\n\r\n");
	if (strncmp(reply, "HTTP/1.", 7) != 0 || b == 0)
		return -1;
	*status = atoi(reply + 9);
	b += 4;
	len -= b - reply;
	memmove(reply, b, len + 1);
	return len;
}

/* POSTs a SOAP request of action with body to url; returns the length of the body of the answer in reply, or -1. */
static int http_soap(const char *url, const char *action, const char *body, char *reply, int max)
{
	char host[128];
	char path[384];
	int https;
	int port;
	int fd;
	int len = 0;
	int n;
	char *b;

	if (parse_url(url, &https, host, sizeof(host), &port, path, sizeof(path)) != 0)
		return -1;
	fd = http_request_ex(https, host, port, path, 0, action, body);
	if (fd < 0)
		return -1;
	while (len < max - 1) {
		if (conn_wait(fd, 15) <= 0)
			break;
		n = conn_read(fd, reply + len, max - 1 - len);
		if (n <= 0)
			break;
		len += n;
	}
	conn_close(fd);
	reply[len] = 0;
	if (strncmp(reply, "HTTP/1.", 7) != 0 || strncmp(reply + 9, "200", 3) != 0) {
		reply[strcspn(reply, "\r\n")] = 0;
		cdinfo_log("getmedia: server answered %s", reply, 0);
		return -1;
	}
	b = strstr(reply, "\r\n\r\n");
	if (b == 0)
		return -1;
	b += 4;
	len -= b - reply;
	memmove(reply, b, len + 1);
	return len;
}

/* Asks the network for media servers by SSDP and puts the description URLs of up to max of them in locs; returns
   how many. */
static int dlna_discover(char locs[][256], int max)
{
	static const char msearch[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\n"
	                              "MX: 2\r\nST: " DLNA_CD "\r\n\r\n";
	struct sockaddr_in sa;
	char buf[1536];
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	int tries;
	int count = 0;

	if (fd < 0)
		return 0;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(1900);
	sa.sin_addr.s_addr = inet_addr("239.255.255.250");
	/* every answer until 3 s without one; a second ask only if nobody answered */
	for (tries = 0; tries < 2 && count == 0; tries++) {
		sendto(fd, msearch, sizeof(msearch) - 1, 0, (struct sockaddr *)&sa, sizeof(sa));
		while (count < max && wait_fd(fd, 0, 3) > 0) {
			int n = recv(fd, buf, sizeof(buf) - 1, 0);
			char *p;

			if (n <= 0)
				break;
			buf[n] = 0;
			for (p = buf; p != 0; p = strstr(p, "\r\n")) {
				if (*p == '\r')
					p += 2;
				if (strncasecmp(p, "LOCATION:", 9) == 0) {
					int i;

					p += 9;
					while (*p == ' ')
						p++;
					snprintf(locs[count], 256, "%.*s", (int)strcspn(p, "\r\n"), p);
					for (i = 0; i < count && strcmp(locs[i], locs[count]) != 0; i++)
						;
					if (i == count) {
						cdinfo_log("getmedia: media server at %s", locs[count], 0);
						count++;
					}
					break;
				}
			}
		}
	}
	close(fd);
	if (count == 0)
		cdinfo_log("getmedia: no media server answered SSDP%s", "", 0);
	return count;
}

/* Jellyfin escapes the '&' of its URLs twice in DIDL-Lite: turns what is left as "&amp;" into '&'. */
static void url_unescape_amp(char *url)
{
	char *p;

	while ((p = strstr(url, "&amp;")) != 0)
		memmove(p + 1, p + 5, strlen(p + 5) + 1);
}

/* Jellyfin gives absolute URLs (control, files, art) on its host but without its port: adds port to an http URL of
   host that has none. */
static void url_add_port(char *url, int max, const char *host, int port)
{
	char rest[1024];
	int n = strlen(host);

	if (port == 80 || strncmp(url, "http://", 7) != 0 || strncmp(url + 7, host, n) != 0
	    || (url[7 + n] != '/' && url[7 + n] != 0))
		return;
	snprintf(rest, sizeof(rest), "%s", url + 7 + n);
	snprintf(url, max, "http://%s:%d%s", host, port, rest);
}

/* Reads the description at loc into srv: the control URL of its ContentDirectory and its name; returns 0, or -1. */
static int dlna_control(const char *loc, char *reply, DlnaServer *srv)
{
	char host[128];
	char path[384];
	char ctl[256];
	char base[256];
	char *end;
	char *cd;
	char *svc;
	int https;
	int port;
	int len;

	if (parse_url(loc, &https, host, sizeof(host), &port, path, sizeof(path)) != 0)
		return -1;
	len = http_get(https, host, port, path, 0, reply, CDINFO_REPLY_MAX);
	if (len < 0)
		return -1;
	end = reply + len;
	cd = strstr(reply, "service:ContentDirectory:");
	if (cd == 0)
		return -1;
	/* the <service> around it */
	for (svc = cd; svc > reply && strncmp(svc, "<service>", 9) != 0; svc--)
		;
	ctl[0] = 0;
	xml_text(svc, xml_close(svc, end, "service"), "controlURL", ctl, sizeof(ctl));
	if (ctl[0] == 0)
		return -1;
	base[0] = 0;
	xml_text(reply, end, "URLBase", base, sizeof(base));
	/* An absolute path goes to the host and port of the description (UPnP 1.1); URLBase is old and some servers
	   (Jellyfin) leave their port out of it. */
	if (strncmp(ctl, "http://", 7) == 0) {
		snprintf(srv->control, sizeof(srv->control), "%s", ctl);
		url_add_port(srv->control, sizeof(srv->control), host, port);
	} else if (base[0] != 0 && ctl[0] != '/') {
		int n = strlen(base);

		if (n > 0 && base[n - 1] == '/' && ctl[0] == '/')
			base[n - 1] = 0;
		snprintf(srv->control, sizeof(srv->control), "%s%s%s", base, ctl[0] == '/' ? "" : "/", ctl);
	} else if (ctl[0] == '/') {
		snprintf(srv->control, sizeof(srv->control), "http://%s:%d%s", host, port, ctl);
	} else {
		/* relative to the folder of the description */
		char *slash = strrchr(path, '/');

		if (slash != 0)
			slash[1] = 0;
		snprintf(srv->control, sizeof(srv->control), "http://%s:%d%s%s", host, port, slash != 0 ? path : "/",
		    ctl);
	}
	srv->name[0] = 0;
	xml_text(reply, end, "friendlyName", srv->name, sizeof(srv->name));
	for (cd = srv->name; *cd; cd++)
		if (*cd == ';')
			*cd = ',';
	if (srv->name[0] == 0)
		snprintf(srv->name, sizeof(srv->name), "%s", host);
	cdinfo_log("getmedia: ContentDirectory at %s", srv->control, 0);
	cdinfo_log("getmedia: name %s", srv->name, 0);
	return 0;
}

/* Appends s to dst with the XML characters escaped. */
static void xml_escape(char *dst, int max, const char *s)
{
	int len = strlen(dst);

	for (; *s && len < max - 7; s++) {
		const char *e = *s == '&' ? "&amp;"
		    : *s == '<'           ? "&lt;"
		    : *s == '>'           ? "&gt;"
		    : *s == '"'           ? "&quot;"
		                          : 0;

		if (e != 0) {
			strcpy(dst + len, e);
			len += strlen(e);
		} else {
			dst[len++] = *s;
		}
	}
	dst[len] = 0;
}

/* The GETMEDIA_* type of an upnp:class, or -1. */
static int dlna_type(const char *cls)
{
	if (strstr(cls, "audioItem") != 0)
		return GETMEDIA_MUSIC;
	if (strstr(cls, "videoItem") != 0)
		return GETMEDIA_MOVIE;
	if (strstr(cls, "imageItem") != 0)
		return GETMEDIA_PHOTO;
	return -1;
}

/* Browses the children of folder id, up to DLNA_MAX of them, into list; returns their number, or -1. */
static int dlna_browse(const char *id, DlnaEntry *list, char *reply, char *didl)
{
	char body[1536];
	char chost[128];
	char cpath[384];
	int chttps;
	int cport = 80;
	int count = 0;
	int start = 0;
	int total = 1;

	chost[0] = 0;
	parse_url(s_dlControl, &chttps, chost, sizeof(chost), &cport, cpath, sizeof(cpath));
	while (start < total && count < DLNA_MAX) {
		char num[16];
		char *end;
		char *p;
		int len;
		int returned;

		snprintf(body, sizeof(body),
		    "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope "
		    "xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
		    "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:Browse xmlns:u=\"" DLNA_CD
		    "\"><ObjectID>");
		xml_escape(body, sizeof(body), id);
		len = strlen(body);
		snprintf(body + len, sizeof(body) - len,
		    "</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag><Filter>*</Filter><StartingIndex>%d"
		    "</StartingIndex><RequestedCount>25</RequestedCount><SortCriteria></SortCriteria></u:Browse>"
		    "</s:Body></s:Envelope>",
		    start);
		len = http_soap(s_dlControl, DLNA_CD "#Browse", body, reply, CDINFO_REPLY_MAX);
		if (len < 0)
			return count > 0 ? count : -1;
		end = reply + len;
		num[0] = 0;
		xml_text(reply, end, "NumberReturned", num, sizeof(num));
		returned = atoi(num);
		num[0] = 0;
		xml_text(reply, end, "TotalMatches", num, sizeof(num));
		total = atoi(num);
		/* the DIDL-Lite document, escaped in <Result> */
		didl[0] = 0;
		if (xml_text(reply, end, "Result", didl, CDINFO_REPLY_MAX) != 0)
			break;
		end = didl + strlen(didl);
		for (p = didl; p < end && count < DLNA_MAX;) {
			char *c = xml_find(p, end, "container");
			char *i = xml_find(p, end, "item");
			char *e;
			char *q;
			DlnaEntry *d = &list[count];

			if (c == 0 && i == 0)
				break;
			if (c != 0 && (i == 0 || c < i)) {
				char *gt = strchr(c, '>');

				e = xml_close(c, end, "container");
				d->kind = DLNA_FOLDER;
				d->ref[0] = 0;
				d->artist[0] = 0;
				d->art[0] = 0;
				d->trackno = 0;
				q = strstr(c, " id=\"");
				if (q != 0 && gt != 0 && q < gt)
					snprintf(d->ref, sizeof(d->ref), "%.*s", (int)strcspn(q + 5, "\""), q + 5);
			} else {
				char cls[96];

				e = xml_close(i, end, "item");
				cls[0] = 0;
				xml_text(i, e, "upnp:class", cls, sizeof(cls));
				d->kind = dlna_type(cls);
				d->ref[0] = 0;
				xml_text(i, e, "res", d->ref, sizeof(d->ref));
				d->artist[0] = 0;
				if (xml_text(i, e, "upnp:artist", d->artist, sizeof(d->artist)) != 0)
					xml_text(i, e, "dc:creator", d->artist, sizeof(d->artist));
				d->art[0] = 0;
				xml_text(i, e, "upnp:albumArtURI", d->art, sizeof(d->art));
				url_unescape_amp(d->ref);
				url_unescape_amp(d->art);
				url_add_port(d->ref, sizeof(d->ref), chost, cport);
				url_add_port(d->art, sizeof(d->art), chost, cport);
				cls[0] = 0;
				xml_text(i, e, "upnp:originalTrackNumber", cls, sizeof(cls));
				d->trackno = atoi(cls);
				c = i;
			}
			d->title[0] = 0;
			xml_text(c, e, "dc:title", d->title, sizeof(d->title));
			/* the download page takes "name=value;" arguments */
			for (q = d->title; *q; q++)
				if (*q == ';')
					*q = ',';
			/* the download page (movies, photos) keeps 255 characters of its url: a longer one would be cut; music is
			   imported by bn itself */
			if (strlen(d->ref) >= sizeof(d->ref) - 1
			    || (d->kind != GETMEDIA_MUSIC && d->kind != DLNA_FOLDER && strlen(d->ref) > 255)) {
				cdinfo_log("getmedia: url too long, skipped: %s", d->title, 0);
				d->ref[0] = 0;
			}
			if (d->ref[0] != 0 && d->title[0] != 0 && strchr(d->ref, ';') == 0
			    && (d->kind == DLNA_FOLDER || d->kind >= 0))
				count++;
			p = e + 1;
		}
		if (returned <= 0)
			break;
		start += returned;
	}
	return count;
}

static void *dl_thread(void *arg)
{
	char *reply = (char *)malloc(CDINFO_REPLY_MAX);
	char *didl = (char *)malloc(CDINFO_REPLY_MAX);
	DlnaEntry *list = (DlnaEntry *)malloc(DLNA_MAX * sizeof(DlnaEntry));
	char id[256];
	int count = -1;
	int state = GETMEDIA_ERR_NETWORK;
	uid_t ruid;
	uid_t euid;
	uid_t suid;
	int root;

	root = getresuid(&ruid, &euid, &suid) == 0 && euid != 0 && setresuid(ruid, 0, suid) == 0;
	pthread_mutex_lock(&s_dlLock);
	snprintf(id, sizeof(id), "%s", s_dlId);
	pthread_mutex_unlock(&s_dlLock);
	if (reply != 0 && didl != 0 && list != 0) {
		if (id[0] == 0) {
			static int dumped;
			/* the top: look for the servers again (the server= lines, else SSDP) */
			char (*locs)[256] = (char (*)[256])malloc(DLNA_SERVERS * 256);
			int n = 0;
			int i;

			/* the layout of the music database, once a run, for the album import (/tmp/musicdb.txt) */
			if (!dumped) {
				dumped = 1;
				bnMusicDbDump();
			}

			/* coming back to the top within a minute: the servers already found */
			if (s_srvCount > 0 && time(0) - s_srvTime < 60) {
				n = s_srvCount;
			} else if (locs != 0) {
				char line[512];
				FILE *f = fopen(GETMEDIA_CONF, "r");

				s_srvCount = 0;
				while (f != 0 && n < DLNA_SERVERS && fgets(line, sizeof(line), f) != 0)
					if (strncmp(line, "server=", 7) == 0)
						snprintf(locs[n++], 256, "%.*s", (int)strcspn(line + 7, "\r\n \t"),
						    line + 7);
				if (f != 0)
					fclose(f);
				if (n == 0)
					n = dlna_discover(locs, DLNA_SERVERS);
				for (i = 0; i < n; i++)
					if (dlna_control(locs[i], reply, &s_srv[s_srvCount]) == 0)
						s_srvCount++;
				s_srvTime = time(0);
			}
			free(locs);
			if (s_srvCount == 0) {
				state = n == 0 ? GETMEDIA_ERR_NOCONF : GETMEDIA_ERR_NETWORK;
			} else if (s_srvCount == 1) {
				snprintf(s_dlControl, sizeof(s_dlControl), "%s", s_srv[0].control);
				snprintf(id, sizeof(id), "0");
			} else {
				/* more than one: the list of the servers */
				for (count = 0; count < s_srvCount; count++) {
					memset(&list[count], 0, sizeof(list[count]));
					list[count].kind = DLNA_SERVER;
					snprintf(list[count].title, sizeof(list[count].title), "%s", s_srv[count].name);
					snprintf(list[count].ref, sizeof(list[count].ref), "@%d", count);
				}
				state = GETMEDIA_DONE;
			}
		} else if (id[0] == '@') {
			int i = atoi(id + 1);

			if (i >= 0 && i < s_srvCount)
				snprintf(s_dlControl, sizeof(s_dlControl), "%s", s_srv[i].control);
			snprintf(id, sizeof(id), "0");
		}
		if (state != GETMEDIA_DONE && id[0] != 0 && s_dlControl[0] != 0) {
			count = dlna_browse(id, list, reply, didl);
			state = count > 0 ? GETMEDIA_DONE : count == 0 ? GETMEDIA_ERR_EMPTY : GETMEDIA_ERR_NETWORK;
			cdinfo_log("getmedia: folder %s", id, 0);
			cdinfo_log("getmedia: %s%d entries", "", count);
		}
	}
	if (root)
		setresuid(ruid, euid, suid);
	free(reply);
	free(didl);
	pthread_mutex_lock(&s_dlLock);
	free(s_dl);
	s_dl = state == GETMEDIA_DONE ? list : 0;
	s_dlCount = state == GETMEDIA_DONE ? count : 0;
	if (state != GETMEDIA_DONE)
		free(list);
	s_dlState = state;
	s_dlRunning = 0;
	pthread_mutex_unlock(&s_dlLock);
	return 0;
}

/* Starts browsing folder id of the media server ("" or "0": its root) in the background; returns 0, or -1. */
int bnDlnaBrowse(const char *id)
{
	pthread_t th;
	pthread_attr_t attr;
	int ret = -1;

	pthread_mutex_lock(&s_dlLock);
	if (!s_dlRunning) {
		snprintf(s_dlId, sizeof(s_dlId), "%s", id);
		s_dlState = GETMEDIA_BUSY;
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		if (pthread_create(&th, &attr, dl_thread, 0) == 0) {
			s_dlRunning = 1;
			ret = 0;
		} else {
			s_dlState = GETMEDIA_ERR_NETWORK;
		}
		pthread_attr_destroy(&attr);
	}
	pthread_mutex_unlock(&s_dlLock);
	return ret;
}

int bnDlnaState(void)
{
	int state;

	pthread_mutex_lock(&s_dlLock);
	state = s_dlState;
	pthread_mutex_unlock(&s_dlLock);
	return state;
}

int bnDlnaCount(void)
{
	int n;

	pthread_mutex_lock(&s_dlLock);
	n = s_dlCount;
	pthread_mutex_unlock(&s_dlLock);
	return n;
}

/* The kind of entry index (DLNA_FOLDER or a GETMEDIA_* type), or -2. */
int bnDlnaKind(int index)
{
	int kind = -2;

	pthread_mutex_lock(&s_dlLock);
	if (index >= 0 && index < s_dlCount)
		kind = s_dl[index].kind;
	pthread_mutex_unlock(&s_dlLock);
	return kind;
}

/* Copies the title (field GETMEDIA_TITLE) or the folder id / file URL (GETMEDIA_URL) of entry index into value;
   returns its length, or -1. */
int bnDlnaGet(int index, int field, char *value, int max)
{
	int len = -1;

	if (max <= 0)
		return -1;
	pthread_mutex_lock(&s_dlLock);
	if (index >= 0 && index < s_dlCount) {
		snprintf(value, max, "%s", field == GETMEDIA_TITLE ? s_dl[index].title : s_dl[index].ref);
		len = strlen(value);
		if (field != GETMEDIA_TITLE && s_dl[index].kind < DLNA_FOLDER)
			cdinfo_log("getmedia: file %s", s_dl[index].ref, 0);
	}
	pthread_mutex_unlock(&s_dlLock);
	return len;
}

/*
 * open-bn: importing the music files of the folder browsed last as an album of the Music channel, the way a CD rip
 * is stored: /opt2/MusicCh/contents/<8 hex>/<yyyymmddhhmmss>/trackNN.pcm (44.1 kHz 16-bit stereo, a whole number
 * of CD sectors), a "bitrate" file, the cover as ../cover.jpg, and the rows of music.db (bnmusicdb.c). FLAC files are
 * decoded by bnflac.c; other files are skipped.
 */
#define MUSIC_CONTENTS "/opt2/MusicCh/contents"
#define IMPORT_MAX 99

static pthread_mutex_t s_imLock = PTHREAD_MUTEX_INITIALIZER;
static DlnaEntry *s_im;
static int s_imCount;
static int s_imState = GETMEDIA_IDLE;
static int s_imDone;
static int s_imRunning;
static int s_imCancel;
static char s_imAlbum[96];

static void im_set(int state, int done)
{
	pthread_mutex_lock(&s_imLock);
	if (state != GETMEDIA_IDLE)
		s_imState = state;
	if (done >= 0)
		s_imDone = done;
	pthread_mutex_unlock(&s_imLock);
}

/* Pads the file at path with silence up to a whole number of CD sectors (2352 bytes); returns its size, or -1. */
static long im_pad(const char *path)
{
	static const char zero[2352] = { 0 };
	struct stat st;
	FILE *f;
	long pad;

	if (stat(path, &st) != 0)
		return -1;
	pad = (2352 - st.st_size % 2352) % 2352;
	if (pad == 0)
		return st.st_size;
	f = fopen(path, "ab");
	if (f == 0)
		return -1;
	fwrite(zero, 1, pad, f);
	fclose(f);
	return st.st_size + pad;
}

/* Copies the "bitrate" file of an album already ripped into dir; there may be none. */
static void im_bitrate(const char *dir)
{
	DIR *d = opendir(MUSIC_CONTENTS);
	struct dirent *e;
	char data[64];
	int len = -1;

	while (d != 0 && len < 0 && (e = readdir(d)) != 0) {
		DIR *d2;
		struct dirent *e2;
		char sub[192];

		if (e->d_name[0] == '.')
			continue;
		snprintf(sub, sizeof(sub), MUSIC_CONTENTS "/%s", e->d_name);
		d2 = opendir(sub);
		while (d2 != 0 && len < 0 && (e2 = readdir(d2)) != 0) {
			char path[320];
			int fd;

			if (e2->d_name[0] == '.')
				continue;
			snprintf(path, sizeof(path), "%s/%s/bitrate", sub, e2->d_name);
			fd = open(path, O_RDONLY);
			if (fd >= 0) {
				len = read(fd, data, sizeof(data));
				close(fd);
			}
		}
		if (d2 != 0)
			closedir(d2);
	}
	if (d != 0)
		closedir(d);
	if (len > 0) {
		char path[160];
		int fd;

		snprintf(path, sizeof(path), "%s/bitrate", dir);
		fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
		if (fd >= 0) {
			write(fd, data, len);
			close(fd);
		}
	}
}

static void *im_thread(void *arg)
{
	MusicTrack *tracks = (MusicTrack *)malloc(IMPORT_MAX * sizeof(MusicTrack));
	char album[96];
	char artist[64];
	char top[96];
	char dir[128];
	char tmp[140];
	char date[24];
	char stamp[16];
	const char *art = 0;
	unsigned hash = 5381;
	time_t now = time(0);
	struct tm tm;
	int n = 0;
	int i;
	int state = GETMEDIA_DONE;
	int cancelled = 0;
	uid_t ruid;
	uid_t euid;
	uid_t suid;
	int root;

	root = getresuid(&ruid, &euid, &suid) == 0 && euid != 0 && setresuid(ruid, 0, suid) == 0;
	pthread_mutex_lock(&s_imLock);
	snprintf(album, sizeof(album), "%s", s_imAlbum);
	pthread_mutex_unlock(&s_imLock);
	artist[0] = 0;
	for (i = 0; i < s_imCount && artist[0] == 0; i++)
		snprintf(artist, sizeof(artist), "%s", s_im[i].artist);
	for (i = 0; i < s_imCount && art == 0; i++)
		if (s_im[i].art[0] != 0)
			art = s_im[i].art;
	/* the folder: a hash of the album and artist in place of the disc id, then the time, as a rip */
	for (i = 0; album[i]; i++)
		hash = hash * 33 + (unsigned char)album[i];
	for (i = 0; artist[i]; i++)
		hash = hash * 33 + (unsigned char)artist[i];
	localtime_r(&now, &tm);
	strftime(stamp, sizeof(stamp), "%Y%m%d%H%M%S", &tm);
	strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &tm);
	snprintf(top, sizeof(top), MUSIC_CONTENTS "/%08x", hash);
	snprintf(dir, sizeof(dir), "%s/%s", top, stamp);
	mkdir("/opt2/MusicCh", 0755);
	mkdir(MUSIC_CONTENTS, 0755);
	mkdir(top, 0755);
	if (tracks == 0 || mkdir(dir, 0755) != 0) {
		cdinfo_log("getmedia: import: cannot make %s", dir, 0);
		state = GETMEDIA_ERR_DISK;
	}
	cdinfo_log("getmedia: import into %s", dir, 0);
	snprintf(tmp, sizeof(tmp), "%s/dl.tmp", dir);
	for (i = 0; state == GETMEDIA_DONE && i < s_imCount && n < IMPORT_MAX; i++) {
		DlnaEntry *t = &s_im[i];
		MusicTrack *m = &tracks[n];
		unsigned frames = 0;
		int r;

		pthread_mutex_lock(&s_imLock);
		cancelled = s_imCancel;
		pthread_mutex_unlock(&s_imLock);
		if (cancelled)
			break;
		/* up to 1 GB (a long FLAC track is a few hundred MB at most) */
		if (http_fetch_file_max(t->ref, tmp, 1024 * 1024 * 1024) <= 0) {
			cdinfo_log("getmedia: import: cannot download %s", t->ref, 0);
			im_set(GETMEDIA_IDLE, i + 1);
			continue;
		}
		snprintf(m->path, sizeof(m->path), "%s/track%02d.pcm", dir, n + 1);
		r = bnFlacToPcm(tmp, m->path, 0, &frames);
		remove(tmp);
		if (r == BNFLAC_ERR_WRITE) {
			cdinfo_log("getmedia: import: cannot write %s (disk full?)", m->path, 0);
			state = GETMEDIA_ERR_DISK;
			break;
		}
		if (r != 0) {
			cdinfo_log("getmedia: import: not a FLAC file, skipped: %s", t->title, 0);
			im_set(GETMEDIA_IDLE, i + 1);
			continue;
		}
		{
			int rate;
			int bits;
			int ch;
			char fmt[48];

			bnFlacLastFormat(&rate, &bits, &ch);
			snprintf(fmt, sizeof(fmt), "%d Hz, %d bits, %d channels, frames ", rate, bits, ch);
			cdinfo_log("getmedia: import: %s%d", fmt, (int)frames);
		}
		m->bytes = im_pad(m->path);
		snprintf(m->title, sizeof(m->title), "%s", t->title);
		m->trackno = n + 1;
		cdinfo_log("getmedia: import: %s", m->title, (int)frames);
		n++;
		im_set(GETMEDIA_IDLE, i + 1);
	}
	if (state == GETMEDIA_DONE && (cancelled || n == 0)) {
		state = cancelled ? GETMEDIA_IDLE : GETMEDIA_ERR_FORMAT;
	}
	if (state == GETMEDIA_DONE) {
		im_bitrate(dir);
		if (art != 0) {
			char cover[128];

			snprintf(cover, sizeof(cover), "%s/cover.jpg", top);
			if (access(cover, F_OK) != 0 && http_fetch_file(art, cover) > 0)
				chmod(cover, 0755);
		}
		if (bnMusicDbAddAlbum(dir, album, artist[0] ? artist : "Unknown Artist", tracks, n, date) != 0) {
			cdinfo_log("getmedia: import: cannot write music.db%s", "", 0);
			state = GETMEDIA_ERR_DISK;
		} else {
			cdinfo_log("getmedia: import: album saved, %s%d tracks", "", n);
		}
	}
	if (state != GETMEDIA_DONE) {
		/* nothing half done stays behind */
		for (i = 0; i < n; i++)
			remove(tracks[i].path);
		remove(tmp);
		snprintf(tmp, sizeof(tmp), "%s/bitrate", dir);
		remove(tmp);
		rmdir(dir);
		rmdir(top);
		if (state == GETMEDIA_IDLE)
			state = GETMEDIA_ERR_CANCEL;
	}
	if (root)
		setresuid(ruid, euid, suid);
	free(tracks);
	pthread_mutex_lock(&s_imLock);
	s_imState = state;
	s_imRunning = 0;
	pthread_mutex_unlock(&s_imLock);
	return 0;
}

int bnDlnaImportStart(const char *album)
{
	pthread_t th;
	pthread_attr_t attr;
	int ret = -1;
	int i;

	pthread_mutex_lock(&s_imLock);
	if (!s_imRunning) {
		free(s_im);
		s_im = 0;
		s_imCount = 0;
		pthread_mutex_lock(&s_dlLock);
		if (s_dlCount > 0)
			s_im = (DlnaEntry *)malloc(s_dlCount * sizeof(DlnaEntry));
		for (i = 0; s_im != 0 && i < s_dlCount; i++)
			if (s_dl[i].kind == GETMEDIA_MUSIC)
				s_im[s_imCount++] = s_dl[i];
		pthread_mutex_unlock(&s_dlLock);
		/* in the order of the track numbers, when every file has one */
		for (i = 0; i < s_imCount && s_im[i].trackno > 0; i++)
			;
		if (i == s_imCount) {
			int j;

			for (i = 1; i < s_imCount; i++)
				for (j = i; j > 0 && s_im[j - 1].trackno > s_im[j].trackno; j--) {
					DlnaEntry t = s_im[j];

					s_im[j] = s_im[j - 1];
					s_im[j - 1] = t;
				}
		}
		snprintf(s_imAlbum, sizeof(s_imAlbum), "%s", album[0] ? album : "Unknown title");
		s_imDone = 0;
		s_imCancel = 0;
		if (s_imCount > 0) {
			s_imState = GETMEDIA_BUSY;
			pthread_attr_init(&attr);
			pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
			if (pthread_create(&th, &attr, im_thread, 0) == 0) {
				s_imRunning = 1;
				ret = 0;
			} else {
				s_imState = GETMEDIA_ERR_NETWORK;
			}
			pthread_attr_destroy(&attr);
		} else {
			s_imState = GETMEDIA_ERR_EMPTY;
		}
	}
	pthread_mutex_unlock(&s_imLock);
	return ret;
}

int bnDlnaImportState(int *done, int *total)
{
	int state;

	pthread_mutex_lock(&s_imLock);
	state = s_imState;
	if (done != 0)
		*done = s_imDone;
	if (total != 0)
		*total = s_imCount;
	pthread_mutex_unlock(&s_imLock);
	return state;
}

void bnDlnaImportCancel(void)
{
	pthread_mutex_lock(&s_imLock);
	s_imCancel = 1;
	pthread_mutex_unlock(&s_imLock);
}
