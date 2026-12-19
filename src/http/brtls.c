/*
 * open-bn: TLS 1.2 client on BearSSL (ref/bearssl-0.6) for the HTTP library.
 *
 * SSL-C, the TLS of PSBBN, stops at TLS 1.0 with 2002 ciphers: no server of
 * today accepts it. sceHTTPSOpen hands its connections here instead (see
 * brtls_wanted), so System Update and the channels can fetch https:// URLs
 * (GitHub) without a proxy. The server certificate is checked against
 * Mozilla's roots (brtls_ta.h, tools/brtls_ta.py) and the host name of the URL.
 * Each handshake is logged to /tmp/https.log.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <bearssl.h>

#include "http/brtls.h"
#include "http/scehttp.h"

#define BRTLS_LOG "/tmp/https.log"
#define BRTLS_LOG_MAX 65536
#define BRTLS_OFF_FILE "/opt0/bn/sysconf/sslc"
/* A clock before this (2026-12-01) is not set: certificates are checked at this date. */
#define BRTLS_MIN_TIME 1796083200L

char brtls_mark;

/* A root of brtls_ta.h: an RSA key (a = modulus, b = exponent) or an EC key
   (a = point, curve = BR_EC_*). */
struct brtls_root {
	const unsigned char *dn;
	unsigned int dn_len;
	int key_type;
	const unsigned char *a;
	unsigned int a_len;
	const unsigned char *b;
	unsigned int b_len;
	int curve;
};

#include "http/brtls_ta.h"

#define BRTLS_NROOTS (sizeof(brtls_roots) / sizeof(brtls_roots[0]))

static br_x509_trust_anchor g_tas[BRTLS_NROOTS];
static pthread_once_t g_tas_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;

struct brtls {
	br_ssl_client_context sc;
	br_x509_minimal_context xc;
	br_sslio_context io;
	int fd;
	int eof; /* the server closed the TCP connection */
	unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
};

static void brtls_init_tas(void)
{
	unsigned int i;

	for (i = 0; i < BRTLS_NROOTS; i++) {
		const struct brtls_root *r = &brtls_roots[i];
		br_x509_trust_anchor *ta = &g_tas[i];

		ta->dn.data = (unsigned char *)r->dn;
		ta->dn.len = r->dn_len;
		ta->flags = BR_X509_TA_CA;
		ta->pkey.key_type = r->key_type;
		if (r->key_type == BR_KEYTYPE_RSA) {
			ta->pkey.key.rsa.n = (unsigned char *)r->a;
			ta->pkey.key.rsa.nlen = r->a_len;
			ta->pkey.key.rsa.e = (unsigned char *)r->b;
			ta->pkey.key.rsa.elen = r->b_len;
		} else {
			ta->pkey.key.ec.curve = r->curve;
			ta->pkey.key.ec.q = (unsigned char *)r->a;
			ta->pkey.key.ec.qlen = r->a_len;
		}
	}
}

static void brtls_log(const char *host, const char *what, int err)
{
	FILE *f;
	struct stat st;
	time_t now = time(0);
	char when[32];

	pthread_mutex_lock(&g_log_lock);
	f = fopen(BRTLS_LOG, stat(BRTLS_LOG, &st) == 0 && st.st_size > BRTLS_LOG_MAX ? "w" : "a");
	if (f != 0) {
		strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", gmtime(&now));
		fprintf(f, "%s %s: %s (%d)\n", when, host, what, err);
		fclose(f);
	}
	pthread_mutex_unlock(&g_log_lock);
}

static int brtls_sock_read(void *ctx, unsigned char *buf, size_t len)
{
	struct brtls *t = (struct brtls *)ctx;
	int n = recv(t->fd, buf, len, 0);

	if (n == 0) {
		t->eof = 1;
		return -1;
	}
	return n < 0 ? -1 : n;
}

static int brtls_sock_write(void *ctx, const unsigned char *buf, size_t len)
{
	struct brtls *t = (struct brtls *)ctx;
	int n = send(t->fd, buf, len, 0);

	return n <= 0 ? -1 : n;
}

int brtls_wanted(void)
{
	struct stat st;

	return stat(BRTLS_OFF_FILE, &st) != 0;
}

struct brtls *brtls_fd_open(int fd, const char *host)
{
	struct brtls *t;
	time_t now;
	int err;

	pthread_once(&g_tas_once, brtls_init_tas);
	t = (struct brtls *)malloc(sizeof(*t));
	if (t == 0) {
		brtls_log(host, "out of memory", 0);
		return 0;
	}
	memset(t, 0, sizeof(*t));
	t->fd = fd;
	br_ssl_client_init_full(&t->sc, &t->xc, g_tas, BRTLS_NROOTS);
	br_ssl_engine_set_buffer(&t->sc.eng, t->iobuf, sizeof(t->iobuf), 1);
	now = time(0);
	if (now < BRTLS_MIN_TIME)
		now = BRTLS_MIN_TIME;
	/* days since January 1st, 0 AD (719528 at 1970-01-01) */
	br_x509_minimal_set_time(&t->xc, (uint32_t)(719528 + now / 86400), (uint32_t)(now % 86400));
	if (!br_ssl_client_reset(&t->sc, host, 0)) {
		brtls_log(host, "setup failed", br_ssl_engine_last_error(&t->sc.eng));
		free(t);
		return 0;
	}
	br_sslio_init(&t->io, &t->sc.eng, brtls_sock_read, t, brtls_sock_write, t);

	/* the handshake runs until the engine can take application data */
	br_sslio_flush(&t->io);
	if (br_ssl_engine_current_state(&t->sc.eng) == BR_SSL_CLOSED) {
		err = br_ssl_engine_last_error(&t->sc.eng);
		/* BearSSL's error codes: 32..63 X.509 (62 = BR_ERR_X509_NOT_TRUSTED,
		   54 = expired, 56 = bad server name), 31 = I/O */
		brtls_log(host, "handshake failed", err);
		free(t);
		return 0;
	}
	brtls_log(host, "TLS 1.2 ok", br_ssl_engine_get_version(&t->sc.eng));
	return t;
}

int brtls_fd_read(struct brtls *t, void *buf, int len)
{
	int n;

	if (len <= 0)
		return 0;
	n = br_sslio_read(&t->io, buf, len);
	if (n < 0) {
		/* a close_notify, or the server closing the socket without
		   one (common after Connection: close): the end of the stream */
		if (br_ssl_engine_last_error(&t->sc.eng) == BR_ERR_OK || t->eof)
			return 0;
		return -1;
	}
	return n;
}

int brtls_fd_write(struct brtls *t, const void *buf, int len)
{
	if (br_sslio_write_all(&t->io, buf, len) < 0 || br_sslio_flush(&t->io) < 0)
		return -1;
	return len;
}

int brtls_fd_pending(struct brtls *t)
{
	return (br_ssl_engine_current_state(&t->sc.eng) & BR_SSL_RECVAPP) != 0;
}

void brtls_fd_close(struct brtls *t)
{
	free(t);
}

int brtls_open(struct sceHTTPClient *c)
{
	struct brtls *t = brtls_fd_open(c->sock, c->uri != 0 && c->uri->host != 0 ? c->uri->host : "");

	if (t == 0) {
		c->ssl_errnum = -2001;
		return -1;
	}
	c->ssl_ctx = &brtls_mark;
	c->ssl = t;
	c->ssl_errnum = 0;
	return 0;
}

int brtls_send(struct sceHTTPClient *c, const void *buf, int len)
{
	if (brtls_fd_write((struct brtls *)c->ssl, buf, len) < 0) {
		c->ssl_errnum = -2002;
		return -1;
	}
	return len;
}

int brtls_recv(struct sceHTTPClient *c, void *buf, unsigned int len)
{
	int n = brtls_fd_read((struct brtls *)c->ssl, buf, len);

	if (n < 0)
		c->ssl_errnum = -2002;
	return n;
}

void brtls_close(struct sceHTTPClient *c)
{
	if (c->ssl != 0)
		brtls_fd_close((struct brtls *)c->ssl);
	c->ssl = 0;
	c->ssl_ctx = 0;
}
