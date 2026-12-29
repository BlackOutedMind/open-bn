/*
 * open-bn: scrobbling the songs of the Music channel to last.fm (bnlastfm.c).
 */

#ifndef BNLASTFM_H
#define BNLASTFM_H

#ifdef __cplusplus
extern "C" {
#endif

/* The song playing: key changes with each song (-1 = stopped), seconds = time played in it, length = its
   "hh:mm:ss" length. Call it once a second while playing; it does nothing without an api_key in the settings. */
void bnLastfmTick(int key, int seconds, const char *title, const char *artist, const char *album, const char *length);

#ifdef __cplusplus
}
#endif

#endif
