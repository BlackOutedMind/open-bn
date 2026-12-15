/*
 * open-bn: TLS 1.2 client on BearSSL for the HTTP library (src/http/brtls.c), used by
 * sceHTTPSOpen instead of SSL-C, which only speaks SSL 3.0 and TLS 1.0.
 */

#ifndef BRTLS_H
#define BRTLS_H

struct sceHTTPClient;

/* The value of c->ssl_ctx while c->ssl is a BearSSL connection. */
extern char brtls_mark;
#define BRTLS_CONN(c) ((c)->ssl_ctx == (void *)&brtls_mark)

/* 1 if this connection goes through BearSSL: always, unless the file
   /opt0/bn/sysconf/sslc exists (back to SSL-C). */
int brtls_wanted(void);
/* Handshake on c->sock, the server name being c->uri->host, checked against
   Mozilla's roots. Returns 0, or -1 with c->ssl_errnum set (-2003 setup,
   -2001 handshake). */
int brtls_open(struct sceHTTPClient *c);
/* As SSL_write: the count, or -1 with c->ssl_errnum -2002. */
int brtls_send(struct sceHTTPClient *c, const void *buf, int len);
/* As recv: 1 to len bytes as soon as some are there, 0 at the end of the
   stream, -1 with c->ssl_errnum -2002 on error (http_recv_raw loops). */
int brtls_recv(struct sceHTTPClient *c, void *buf, unsigned int len);
/* Frees the connection; c->ssl and c->ssl_ctx become 0. */
void brtls_close(struct sceHTTPClient *c);

#endif
