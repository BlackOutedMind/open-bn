/*
 * The lookup of the names of the audio CD in the drive on a CDDB server (bncdinfo.c).
 */

#ifndef BNCDINFO_H
#define BNCDINFO_H

/* bnCdInfoState */
#define CDINFO_IDLE 0
#define CDINFO_BUSY 1
#define CDINFO_FOUND 2
#define CDINFO_ERR_NODISC -1   /* no audio CD, or its TOC cannot be read */
#define CDINFO_ERR_NETWORK -2  /* the server cannot be reached or answered garbage */
#define CDINFO_ERR_NOTFOUND -3 /* the server does not know the disc */
#define CDINFO_ERR_DISABLED -4 /* turned off in /opt0/bn/sysconf/cddb */

/* The fields of bnCdInfoGet. */
#define CDINFO_ALBUM 0
#define CDINFO_ARTIST 1
#define CDINFO_YEAR 2
#define CDINFO_GENRE 3
#define CDINFO_TRACK 4 /* index: the audio track, counted from 0 (data tracks are skipped) */
#define CDINFO_DISCID 5
#define CDINFO_COVER 6 /* "file:/opt0/bn/cddb/<disc id>.jpg", when the front cover was found */

#ifdef __cplusplus
extern "C" {
#endif

int bnCdInfoStart(void);
int bnCdInfoState(void);
int bnCdInfoGet(int field, int index, char *value, int max);
int bnCdInfoSaveCover(const char *dir);
int bnCdInfoAlbumCover(const char *url, char *value, int max);
int bnCdInfoAlbumValue(const char *url, int field, char *value, int max);

#ifdef __cplusplus
}
#endif

#endif
