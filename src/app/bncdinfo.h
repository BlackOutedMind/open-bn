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

/* bnGetMediaState */
#define GETMEDIA_IDLE 0
#define GETMEDIA_BUSY 1
#define GETMEDIA_DONE 2
#define GETMEDIA_ERR_NETWORK -1 /* the list cannot be fetched */
#define GETMEDIA_ERR_NOCONF -2  /* no URL in /opt0/bn/sysconf/getmedia */
#define GETMEDIA_ERR_EMPTY -3   /* the list has no item */
/* the types of the items */
#define GETMEDIA_MUSIC 0
#define GETMEDIA_MOVIE 1
#define GETMEDIA_PHOTO 2
/* the fields of bnGetMediaGet */
#define GETMEDIA_TITLE 0
#define GETMEDIA_URL 1
#define GETMEDIA_ALBUM 2
/* bnDlnaKind of a folder of the media server */
#define DLNA_FOLDER 9
/* bnDlnaKind of a media server, in the list of the servers found (the top, when there are more than one) */
#define DLNA_SERVER 10

#ifdef __cplusplus
extern "C" {
#endif

int bnCdInfoStart(void);
int bnCdInfoState(void);
int bnCdInfoGet(int field, int index, char *value, int max);
int bnCdInfoSaveCover(const char *dir);
int bnCdInfoAlbumCover(const char *url, char *value, int max);
int bnCdInfoAlbumValue(const char *url, int field, char *value, int max);
int bnGetMediaStart(void);
int bnGetMediaState(void);
int bnGetMediaCount(int type);
int bnGetMediaGet(int type, int index, int field, char *value, int max);
int bnDlnaBrowse(const char *id);
int bnDlnaState(void);
int bnDlnaCount(void);
int bnDlnaKind(int index);
int bnDlnaGet(int index, int field, char *value, int max);

/* POSTs the form body to url (no proxy); returns the length of the answer's body in reply, its HTTP status in
   *status, or -1 when there is no answer. */
int bnHttpPostForm(const char *url, const char *body, char *reply, int max, int *status);

/* bnDlnaImportState, besides the GETMEDIA_* ones */
#define GETMEDIA_ERR_FORMAT -4 /* no FLAC file in the folder */
#define GETMEDIA_ERR_DISK -5 /* the album could not be written */
#define GETMEDIA_ERR_CANCEL -6

/* Imports the music files of the folder browsed last as the album album of the Music channel, in the background;
   returns 0, or -1. */
int bnDlnaImportStart(const char *album);
/* GETMEDIA_* of the import; *done = files handled, *total = music files of the folder. */
int bnDlnaImportState(int *done, int *total);
/* Stops the import after the file being imported; nothing of it is kept. */
void bnDlnaImportCancel(void);

#ifdef __cplusplus
}
#endif

#endif
