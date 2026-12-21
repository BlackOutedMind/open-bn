/*
 * open-bn: the music database of the Music channel (bnmusicdb.c).
 */
#ifndef BNMUSICDB_H
#define BNMUSICDB_H

#ifdef __cplusplus
extern "C" {
#endif

/* A track of an album to add: its .pcm file, title, number and size in bytes. */
typedef struct {
	char path[128];
	char title[96];
	int trackno;
	unsigned long bytes;
} MusicTrack;

/* Adds the rows of the album in folder dir (the tracks, then the album) to music.db, as a CD rip does; date is
   "yyyy-mm-dd hh:mm:ss". Returns 0, or -1. */
int bnMusicDbAddAlbum(const char *dir, const char *album, const char *artist, const MusicTrack *tracks, int count,
    const char *date);

/* Writes the layout of music.db and the rows of a few albums and tracks to /tmp/musicdb.txt; returns 0, or -1. */
int bnMusicDbDump(void);

#ifdef __cplusplus
}
#endif

#endif
