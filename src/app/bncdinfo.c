/*
 * The album, artist, year and track titles of the audio CD in the drive, looked up by the disc ID of its TOC on a
 * CDDB server (gnudb.org by default) in a thread of their own, for the natives cdinfo* (natives_cdinfo.cpp).
 * Results are cached in /opt0/bn/cddb/<disc id>, so a disc seen once is named again without the network.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <netdb.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <linux/cdrom.h>

#include "lib/resuid.h"
#include "bncdinfo.h"

/* One line: "0" turns the lookup off, else the URL of the CDDB server (http only); an optional second line is the
   hello of the CDDB protocol: "user host client version". */
#define CDINFO_CONF_FILE "/opt0/bn/sysconf/cddb"
#define CDINFO_CACHE_DIR "/opt0/bn/cddb"
#define CDINFO_DEFAULT_URL "http://gnudb.gnudb.org/~cddb/cddb.cgi"
#define CDINFO_DEFAULT_HELLO "psbbn ps2 PSBBN-open-bn-MusicChannel 1.0"
/* The client and version of the hello when the settings give only an email address. */
#define CDINFO_CLIENT "PSBBN-open-bn-MusicChannel 1.0"
#define CDINFO_LOG "/tmp/cdinfo.log"

#define CDINFO_MAX_TRACKS 99
#define CDINFO_TEXT 256
#define CDINFO_REPLY_MAX 65536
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

/* GETs http://host:port/path?query into reply (NUL-terminated body); returns the body length, or -1. */
static int http_get(const char *host, int port, const char *path, const char *query, char *reply, int max)
{
	struct hostent hent;
	struct hostent *hp = 0;
	char hbuf[2048];
	int herr;
	struct sockaddr_in sa;
	char req[4096];
	int fd;
	int len = 0;
	int n;
	int flags;
	char *body;

	if (gethostbyname_r(host, &hent, hbuf, sizeof(hbuf), &hp, &herr) != 0 || hp == 0) {
		cdinfo_log("cdinfo: cannot resolve %s (%d)", host, herr);
		return -1;
	}
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(port);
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
			cdinfo_log("cdinfo: cannot connect to %s:%d", host, port);
			close(fd);
			return -1;
		}
	}
	fcntl(fd, F_SETFL, flags);

	snprintf(req, sizeof(req),
	    "GET %s?%s HTTP/1.0\r\nHost: %s\r\nUser-Agent: open-bn/1.0\r\nAccept: text/plain\r\n"
	    "Connection: close\r\n\r\n",
	    path, query, host);
	n = strlen(req);
	if (write(fd, req, n) != n) {
		close(fd);
		return -1;
	}
	while (len < max - 1) {
		if (wait_fd(fd, 0, 15) <= 0)
			break;
		n = read(fd, reply + len, max - 1 - len);
		if (n <= 0)
			break;
		len += n;
	}
	close(fd);
	reply[len] = 0;

	if (strncmp(reply, "HTTP/1.", 7) != 0 || strncmp(reply + 9, "200", 3) != 0) {
		cdinfo_log("cdinfo: HTTP error from %s (%d bytes)", host, len);
		return -1;
	}
	body = strstr(reply, "\r\n\r\n");
	if (body == 0)
		return -1;
	body += 4;
	len -= body - reply;
	memmove(reply, body, len + 1);
	return len;
}

/* Splits http://host[:port]/path; returns 0 on success. */
static int parse_url(const char *url, char *host, int hmax, int *port, char *path, int pmax)
{
	const char *p;
	const char *slash;
	const char *colon;
	int n;

	if (strncmp(url, "http://", 7) != 0)
		return -1;
	p = url + 7;
	slash = strchr(p, '/');
	if (slash == 0)
		slash = p + strlen(p);
	colon = strchr(p, ':');
	if (colon != 0 && colon < slash) {
		n = colon - p;
		*port = atoi(colon + 1);
	} else {
		n = slash - p;
		*port = 80;
	}
	if (n <= 0 || n >= hmax)
		return -1;
	memcpy(host, p, n);
	host[n] = 0;
	snprintf(path, pmax, "%s", *slash ? slash : "/");
	return 0;
}

/* Reads the configuration: returns 0 if the lookup is off. */
static int read_conf(char *url, int umax, char *hello, int hmax)
{
	FILE *f = fopen(CDINFO_CONF_FILE, "r");
	char line[512];
	int n;

	snprintf(url, umax, "%s", CDINFO_DEFAULT_URL);
	snprintf(hello, hmax, "%s", CDINFO_DEFAULT_HELLO);
	if (f == 0)
		return 1;
	if (fgets(line, sizeof(line), f) != 0) {
		n = strcspn(line, "\r\n");
		line[n] = 0;
		if (line[0] == '0') {
			fclose(f);
			return 0;
		}
		if (n > 0)
			snprintf(url, umax, "%s", line);
	}
	if (fgets(line, sizeof(line), f) != 0) {
		n = strcspn(line, "\r\n");
		line[n] = 0;
		if (n > 0 && strchr(line, ' ') == 0 && strchr(line, '@') != 0) {
			/* an email address: user@host becomes "user host <client> <version>" */
			*strchr(line, '@') = ' ';
			snprintf(hello, hmax, "%s %s", line, CDINFO_CLIENT);
		} else if (n > 0) {
			snprintf(hello, hmax, "%s", line);
		}
	}
	fclose(f);
	return 1;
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
static int cdinfo_lookup(CdInfoResult *r, char *reply)
{
	CdInfoToc toc;
	char url[256];
	char hello[128];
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
	int code;
	int i;
	int len;
	char *line;

	if (cdinfo_read_toc(&toc) != 0)
		return CDINFO_ERR_NODISC;
	snprintf(r->discid, sizeof(r->discid), "%08x", cdinfo_discid(&toc));
	r->count = toc.count;
	for (i = 0; i < toc.count; i++)
		r->data[i] = toc.data[i];
	cdinfo_log("cdinfo: disc %s, %d tracks", r->discid, toc.count);

	if (read_cache(r->discid, reply, CDINFO_REPLY_MAX) > 0 && parse_xmcd(reply, r) == 0)
		return CDINFO_FOUND;

	if (!read_conf(url, sizeof(url), hello, sizeof(hello)))
		return CDINFO_ERR_DISABLED;
	if (parse_url(url, host, sizeof(host), &port, path, sizeof(path)) != 0) {
		cdinfo_log("cdinfo: bad server URL %s", url, 0);
		return CDINFO_ERR_NETWORK;
	}

	/* cddb query <discid> <ntrks> <off1> ... <offn> <nsecs> */
	query[0] = 0;
	snprintf(query, sizeof(query), "cmd=cddb+query+%s+%d", r->discid, toc.count);
	for (i = 0; i < toc.count; i++) {
		snprintf(num, sizeof(num), "+%d", toc.lba[i] + 150);
		strcat(query, num);
	}
	snprintf(num, sizeof(num), "+%d", (toc.lba[toc.count] + 150) / 75);
	strcat(query, num);
	strcat(query, "&hello=");
	url_append(query, sizeof(query), hello);
	strcat(query, "&proto=6");

	if (http_get(host, port, path, query, reply, CDINFO_REPLY_MAX) < 0)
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
			len = http_get(host, port, path, query, reply, CDINFO_REPLY_MAX);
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
