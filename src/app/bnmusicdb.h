/*
 * open-bn: the music database of the Music channel (bnmusicdb.c).
 */
#ifndef BNMUSICDB_H
#define BNMUSICDB_H

#ifdef __cplusplus
extern "C" {
#endif

/* Writes the layout of music.db and the rows of a few albums and tracks to /tmp/musicdb.txt; returns 0, or -1. */
int bnMusicDbDump(void);

#ifdef __cplusplus
}
#endif

#endif
