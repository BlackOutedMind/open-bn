/*
 * open-bn: scrobbling the songs of the Music channel to last.fm, with a queue on the hard disk for when the
 * internet or last.fm can't be reached.
 *
 * The player (music_player.sma) calls bnLastfmTick once a second with the song playing and the time played in it.
 * When the song changes or stops, a song longer than 30 s that played half of its length or 4 minutes is added to
 * LASTFM_QUEUE ("time\tartist\ttrack\talbum\tduration" lines). A thread sends the queue with track.scrobble
 * (up to LASTFM_BATCH songs a request) and the song playing with track.updateNowPlaying; it waits longer after each
 * failure (1 minute, doubling up to 30), and only a song last.fm answered for leaves the queue.
 *
 * Settings, LASTFM_CONF, one "name=value" a line: api_key, api_secret (from https://www.last.fm/api/account/create),
 * user and password; url= sends to another server with the same API (libre.fm: https://libre.fm/2.0/). bn signs in with auth.getMobileSession and keeps the session key in LASTFM_SESSION. Log:
 * LASTFM_LOG.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/time.h>
#include "bearssl.h"
#include "lib/resuid.h"
#include "bncdinfo.h"
#include "bnlastfm.h"

#define LASTFM_CONF "/opt0/bn/sysconf/lastfm"
#define LASTFM_SESSION "/opt0/bn/sysconf/lastfm.session"
#define LASTFM_QUEUE "/opt0/bn/lastfm.queue"
#define LASTFM_LOG "/tmp/lastfm.log"
#define LASTFM_URL "https://ws.audioscrobbler.com/2.0/"
#define LASTFM_BATCH 8
#define LASTFM_QUEUE_MAX 2000
#define LASTFM_REPLY_MAX 16384

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cond = PTHREAD_COND_INITIALIZER;
static int s_started;
static int s_enabled = -1; /* -1 until the settings were read */

/* the song playing */
static int s_key = -1;
static char s_raw[256]; /* the title as the player gave it */
static char s_title[256];
static char s_artist[256];
static char s_album[256];
static int s_length;
static int s_played;
static time_t s_start;
static int s_nowPlaying; /* the song playing is still to be sent as now playing */
static int s_queued;     /* songs were added to the queue */

static void lfm_log(const char *fmt, const char *a, int n)
{
	FILE *f = fopen(LASTFM_LOG, "a");
	time_t now = time(0);
	char stamp[24];

	if (f == 0)
		return;
	strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", localtime(&now));
	fprintf(f, "%s ", stamp);
	fprintf(f, fmt, a, n);
	fputc('\n', f);
	fclose(f);
}

/* The value of name in LASTFM_CONF, or "". */
static void conf_get(const char *name, char *value, int max)
{
	char line[256];
	int n = strlen(name);
	FILE *f = fopen(LASTFM_CONF, "r");

	value[0] = 0;
	while (f != 0 && fgets(line, sizeof(line), f) != 0)
		if (strncmp(line, name, n) == 0 && line[n] == '=')
			snprintf(value, max, "%.*s", (int)strcspn(line + n + 1, "\r\n"), line + n + 1);
	if (f != 0)
		fclose(f);
}

/* Appends "&name=value" (the first one without '&'), value percent-encoded as UTF-8 bytes. */
static void form_add(char *body, int max, const char *name, const char *value)
{
	static const char hex[] = "0123456789ABCDEF";
	int len = strlen(body);

	len += snprintf(body + len, max - len, "%s%s=", len ? "&" : "", name);
	for (; *value && len < max - 4; value++) {
		unsigned char c = (unsigned char)*value;

		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'
		    || c == '.' || c == '~') {
			body[len++] = c;
		} else {
			body[len++] = '%';
			body[len++] = hex[c >> 4];
			body[len++] = hex[c & 15];
		}
	}
	body[len < max ? len : max - 1] = 0;
}

/* The api_sig of the parameters names/values (count of them): md5 of the name+value pairs in name order, then the
   secret, as hex. */
static void api_sig(const char **names, const char **values, int count, const char *secret, char *sig)
{
	static const char hex[] = "0123456789abcdef";
	br_md5_context md5;
	unsigned char out[16];
	int order[48];
	int i;
	int j;

	for (i = 0; i < count; i++)
		order[i] = i;
	for (i = 1; i < count; i++)
		for (j = i; j > 0 && strcmp(names[order[j - 1]], names[order[j]]) > 0; j--) {
			int t = order[j];

			order[j] = order[j - 1];
			order[j - 1] = t;
		}
	br_md5_init(&md5);
	for (i = 0; i < count; i++) {
		br_md5_update(&md5, names[order[i]], strlen(names[order[i]]));
		br_md5_update(&md5, values[order[i]], strlen(values[order[i]]));
	}
	br_md5_update(&md5, secret, strlen(secret));
	br_md5_out(&md5, out);
	for (i = 0; i < 16; i++) {
		sig[i * 2] = hex[out[i] >> 4];
		sig[i * 2 + 1] = hex[out[i] & 15];
	}
	sig[32] = 0;
}

/* Calls method with the parameters (api_key and method added, signed); returns 0 on <lfm status="ok">, the error
   code of last.fm, or -1 when last.fm could not be reached. */
static int lfm_call(const char *method, const char **names, const char **values, int count, const char *key,
    const char *secret, char *reply)
{
	const char *n[48];
	const char *v[48];
	char body[3600];
	char sig[33];
	char url[256];
	int status;
	int len;
	int i;
	char *e;

	for (i = 0; i < count; i++) {
		n[i] = names[i];
		v[i] = values[i];
	}
	n[count] = "api_key";
	v[count] = key;
	n[count + 1] = "method";
	v[count + 1] = method;
	api_sig(n, v, count + 2, secret, sig);
	body[0] = 0;
	for (i = 0; i < count + 2; i++)
		form_add(body, sizeof(body), n[i], v[i]);
	form_add(body, sizeof(body), "api_sig", sig);
	conf_get("url", url, sizeof(url));
	len = bnHttpPostForm(url[0] ? url : LASTFM_URL, body, reply, LASTFM_REPLY_MAX, &status);
	if (len < 0) {
		lfm_log("%s: last.fm could not be reached", method, 0);
		return -1;
	}
	if (strstr(reply, "status=\"ok\"") != 0)
		return 0;
	e = strstr(reply, "<error code=\"");
	if (e == 0) {
		lfm_log("%s: no answer from the API (HTTP %d)", method, status);
		return -1;
	}
	lfm_log("%s: error %d", method, atoi(e + 13));
	return atoi(e + 13);
}

/* The session key: LASTFM_SESSION, or a new one from auth.getMobileSession; returns 0, an error code of last.fm,
   or -1. */
static int lfm_session(char *sk, int max, const char *key, const char *secret, char *reply)
{
	char user[128];
	char password[128];
	const char *n[2];
	const char *v[2];
	FILE *f = fopen(LASTFM_SESSION, "r");
	int r;
	char *k;

	sk[0] = 0;
	if (f != 0) {
		if (fgets(sk, max, f) == 0)
			sk[0] = 0;
		fclose(f);
		sk[strcspn(sk, "\r\n")] = 0;
		if (sk[0] != 0)
			return 0;
	}
	conf_get("user", user, sizeof(user));
	conf_get("password", password, sizeof(password));
	if (user[0] == 0 || password[0] == 0) {
		lfm_log("no user or password in " LASTFM_CONF "%s", "", 0);
		return 4;
	}
	n[0] = "username";
	v[0] = user;
	n[1] = "password";
	v[1] = password;
	r = lfm_call("auth.getMobileSession", n, v, 2, key, secret, reply);
	if (r != 0)
		return r;
	k = strstr(reply, "<key>");
	if (k == 0)
		return -1;
	snprintf(sk, max, "%.*s", (int)strcspn(k + 5, "<"), k + 5);
	f = fopen(LASTFM_SESSION, "w");
	if (f != 0) {
		fprintf(f, "%s\n", sk);
		fclose(f);
	}
	lfm_log("signed in as %s", user, 0);
	return 0;
}

/* Reads up to max lines of the queue into lines (each up to 1024 bytes); returns how many, and the total in *all. */
static int queue_read(char (*lines)[1024], int max, int *all)
{
	char line[1024];
	FILE *f = fopen(LASTFM_QUEUE, "r");
	int n = 0;

	*all = 0;
	while (f != 0 && fgets(line, sizeof(line), f) != 0) {
		if (strchr(line, '\t') == 0)
			continue;
		if (n < max)
			snprintf(lines[n++], 1024, "%s", line);
		(*all)++;
	}
	if (f != 0)
		fclose(f);
	return n;
}

/* Drops the first count songs of the queue. */
static void queue_drop(int count)
{
	char line[1024];
	FILE *in = fopen(LASTFM_QUEUE, "r");
	FILE *out = fopen(LASTFM_QUEUE ".new", "w");
	int n = 0;

	if (in == 0 || out == 0) {
		if (in != 0)
			fclose(in);
		if (out != 0)
			fclose(out);
		return;
	}
	while (fgets(line, sizeof(line), in) != 0) {
		if (strchr(line, '\t') == 0)
			continue;
		if (n++ >= count)
			fputs(line, out);
	}
	fclose(in);
	fclose(out);
	rename(LASTFM_QUEUE ".new", LASTFM_QUEUE);
}

/* Splits a queue line into its 5 fields (in place). */
static int queue_fields(char *line, char **f)
{
	int i;

	line[strcspn(line, "\r\n")] = 0;
	for (i = 0; i < 5; i++) {
		f[i] = line;
		line = strchr(line, '\t');
		if (line == 0)
			return i == 4 ? 0 : -1;
		*line++ = 0;
	}
	return 0;
}

/* Sends one batch of the queue; returns 0 when it is empty or the batch went (or was refused for good), else the
   error of lfm_call. */
static int send_queue(const char *sk, const char *key, const char *secret, char *reply, int *left)
{
	static char lines[LASTFM_BATCH][1024];
	const char *n[LASTFM_BATCH * 5 + 1];
	const char *v[LASTFM_BATCH * 5 + 1];
	char names[LASTFM_BATCH * 5][24];
	int all;
	int count = queue_read(lines, LASTFM_BATCH, &all);
	int used = 0;
	int i;
	int r;

	*left = all;
	if (count == 0)
		return 0;
	for (i = 0; i < count; i++) {
		static const char *fields[5] = { "timestamp", "artist", "track", "album", "duration" };
		char *f[5];
		int j;

		if (queue_fields(lines[i], f) != 0)
			continue;
		for (j = 0; j < 5; j++) {
			if (j >= 3 && f[j][0] == 0)
				continue;
			snprintf(names[used], sizeof(names[used]), "%s[%d]", fields[j], i);
			n[used] = names[used];
			v[used] = f[j];
			used++;
		}
	}
	n[used] = "sk";
	v[used] = sk;
	r = lfm_call("track.scrobble", n, v, used + 1, key, secret, reply);
	/* sent, or refused for good (bad parameters): either way off the queue; a session or service error keeps them */
	if (r == 0 || r == 6 || r == 7 || r == 13) {
		char got[64];

		queue_drop(count);
		*left = all - count;
		snprintf(got, sizeof(got), "%d sent, %d left", count, all - count);
		lfm_log("scrobble: %s", got, r);
		return 0;
	}
	return r;
}

static void *lfm_thread(void *arg)
{
	char *reply = (char *)malloc(LASTFM_REPLY_MAX);
	int wait = 0; /* seconds before the next try, after a failure */

	for (;;) {
		char key[64];
		char secret[64];
		char sk[64];
		char title[256];
		char artist[256];
		char album[256];
		int length;
		int now;
		int r;
		int left = 0;
		uid_t ruid;
		uid_t euid;
		uid_t suid;
		int root;

		pthread_mutex_lock(&s_lock);
		{
			struct timeval tv;
			struct timespec ts;

			gettimeofday(&tv, 0);
			ts.tv_sec = tv.tv_sec + (wait > 0 ? wait : 300);
			ts.tv_nsec = tv.tv_usec * 1000;
			if (wait > 0 || (!s_nowPlaying && !s_queued))
				pthread_cond_timedwait(&s_cond, &s_lock, &ts);
		}
		now = s_nowPlaying;
		s_nowPlaying = 0;
		s_queued = 0;
		snprintf(title, sizeof(title), "%s", s_title);
		snprintf(artist, sizeof(artist), "%s", s_artist);
		snprintf(album, sizeof(album), "%s", s_album);
		length = s_length;
		pthread_mutex_unlock(&s_lock);
		if (reply == 0)
			continue;
		root = getresuid(&ruid, &euid, &suid) == 0 && euid != 0 && setresuid(ruid, 0, suid) == 0;
		conf_get("api_key", key, sizeof(key));
		conf_get("api_secret", secret, sizeof(secret));
		r = key[0] && secret[0] ? lfm_session(sk, sizeof(sk), key, secret, reply) : 4;
		if (r == 0 && now && title[0] != 0) {
			const char *n[5];
			const char *v[5];
			char len[16];
			int c = 0;

			n[c] = "artist";
			v[c++] = artist;
			n[c] = "track";
			v[c++] = title;
			if (album[0]) {
				n[c] = "album";
				v[c++] = album;
			}
			if (length > 0) {
				snprintf(len, sizeof(len), "%d", length);
				n[c] = "duration";
				v[c++] = len;
			}
			n[c] = "sk";
			v[c++] = sk;
			/* best effort: now playing is not queued */
			lfm_call("track.updateNowPlaying", n, v, c, key, secret, reply);
		}
		while (r == 0) {
			r = send_queue(sk, key, secret, reply, &left);
			if (r != 0 || left == 0)
				break;
		}
		if (r == 9) {
			/* the session is no longer valid: sign in again next time */
			unlink(LASTFM_SESSION);
			lfm_log("session expired, signing in again%s", "", 0);
		}
		if (root)
			setresuid(ruid, euid, suid);
		if (r == 0)
			wait = 0;
		else if (r == 4 || r == 10 || r == 26)
			wait = 1800; /* wrong key, secret, user or password: try again in half an hour */
		else
			wait = wait == 0 ? 60 : (wait * 2 > 1800 ? 1800 : wait * 2);
	}
	return 0;
}

/* Adds the song that was playing to the queue if it played long enough. Called with s_lock held. */
static void finish_song(void)
{
	FILE *f;
	int need = s_length / 2 < 240 ? s_length / 2 : 240;
	char line[1024];
	int queued = 0;

	if (s_title[0] == 0 || s_artist[0] == 0 || strcasecmp(s_artist, "Unknown Artist") == 0 || s_length <= 30
	    || s_played < need)
		return;
	{
		char dummy[1024];
		FILE *q = fopen(LASTFM_QUEUE, "r");

		while (q != 0 && fgets(dummy, sizeof(dummy), q) != 0)
			queued++;
		if (q != 0)
			fclose(q);
	}
	if (queued >= LASTFM_QUEUE_MAX) {
		lfm_log("queue full, not kept: %s", s_title, 0);
		return;
	}
	snprintf(line, sizeof(line), "%ld\t%s\t%s\t%s\t%d\n", (long)s_start, s_artist, s_title, s_album, s_length);
	f = fopen(LASTFM_QUEUE, "a");
	if (f != 0) {
		fputs(line, f);
		fclose(f);
		s_queued = 1;
		pthread_cond_signal(&s_cond);
	}
	lfm_log("queued: %s", s_title, s_played);
}

/* Copies src without tabs and line ends (the queue's separators). */
static void clean_copy(char *dst, int max, const char *src)
{
	int i;

	snprintf(dst, max, "%s", src);
	for (i = 0; dst[i]; i++)
		if (dst[i] == '\t' || dst[i] == '\r' || dst[i] == '\n')
			dst[i] = ' ';
}

void bnLastfmTick(int key, int seconds, const char *title, const char *artist, const char *album, const char *length)
{
	uid_t ruid;
	uid_t euid;
	uid_t suid;
	int root;

	pthread_mutex_lock(&s_lock);
	if (s_enabled < 0) {
		char apikey[64];

		root = getresuid(&ruid, &euid, &suid) == 0 && euid != 0 && setresuid(ruid, 0, suid) == 0;
		conf_get("api_key", apikey, sizeof(apikey));
		if (root)
			setresuid(ruid, euid, suid);
		s_enabled = apikey[0] != 0;
	}
	if (!s_enabled) {
		pthread_mutex_unlock(&s_lock);
		return;
	}
	/* the same song from its start again (repeat) is a new play */
	if (key == s_key && seconds < 5 && s_played > 30)
		s_key = -2;
	if (key != s_key || strcmp(title, s_raw) != 0) {
		int h = 0;
		int m = 0;
		int s = 0;
		char t[256];

		root = getresuid(&ruid, &euid, &suid) == 0 && euid != 0 && setresuid(ruid, 0, suid) == 0;
		finish_song();
		if (root)
			setresuid(ruid, euid, suid);
		s_key = key;
		snprintf(s_raw, sizeof(s_raw), "%s", title);
		clean_copy(s_title, sizeof(s_title), title);
		clean_copy(s_artist, sizeof(s_artist), artist);
		clean_copy(s_album, sizeof(s_album), album);
		/* a favorite album shows "song / album" */
		snprintf(t, sizeof(t), "%s", s_title);
		if (s_album[0] == 0) {
			char *slash = strstr(t, " / ");

			if (slash != 0) {
				snprintf(s_album, sizeof(s_album), "%s", slash + 3);
				*slash = 0;
				snprintf(s_title, sizeof(s_title), "%s", t);
			}
		}
		sscanf(length, "%d:%d:%d", &h, &m, &s);
		s_length = h * 3600 + m * 60 + s;
		s_played = 0;
		s_start = time(0) - (seconds > 0 ? seconds : 0);
		if (s_title[0] != 0) {
			s_nowPlaying = 1;
			if (!s_started) {
				pthread_t th;
				pthread_attr_t attr;

				pthread_attr_init(&attr);
				pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
				if (pthread_create(&th, &attr, lfm_thread, 0) == 0)
					s_started = 1;
				pthread_attr_destroy(&attr);
			}
			pthread_cond_signal(&s_cond);
		}
	}
	if (seconds > s_played)
		s_played = seconds;
	pthread_mutex_unlock(&s_lock);
}
