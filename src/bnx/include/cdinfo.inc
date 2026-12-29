/*
 * The names of the audio CD in the drive (album, artist, track titles), looked up by bn on a CDDB server from the
 * TOC of the disc, in the background, and kept in /opt0/bn/cddb. /opt0/bn/sysconf/cddb holds the server, or "0"
 * to turn the lookup off.
 */

/* cdinfoState */
const CDINFO_IDLE = 0;
const CDINFO_BUSY = 1;
const CDINFO_FOUND = 2;
const CDINFO_ERR_NODISC = -1;
const CDINFO_ERR_NETWORK = -2;
const CDINFO_ERR_NOTFOUND = -3;
const CDINFO_ERR_DISABLED = -4;

/* The fields of cdinfoGet. */
const CDINFO_ALBUM = 0;
const CDINFO_ARTIST = 1;
const CDINFO_YEAR = 2;
const CDINFO_GENRE = 3;
const CDINFO_TRACK = 4; /* index: the audio track, counted from 0 (data tracks are not counted) */
const CDINFO_DISCID = 5;
const CDINFO_COVER = 6; /* the url of the front cover, when it was found */

/* Starts looking up the disc in the drive; a lookup that runs starts again. Returns 0, or -1. */
native cdinfoLookup();
/* CDINFO_* of the last lookup. */
native cdinfoState();
/* Copies a value of the disc found into value, packed; returns its length, or -1 when there is none. */
native cdinfoGet(field, index, value[], maxlength);
/* Copies the front cover of the disc found into the folder of the album of url, as cover.jpg; returns 0, or -1. */
native cdinfoSaveCover(const url[]);
/* Copies into value, packed, the url of the cover.jpg of the folder of the album of url; returns its length, or -1. */
native cdinfoAlbumCover(const url[], value[], maxlength);
/* Copies into value, packed, the year (CDINFO_YEAR) or the genre (CDINFO_GENRE) of the album of the hard disk url,
   from the names saved for the CD it was ripped from; returns its length, or -1. */
native cdinfoAlbumValue(const url[], field, value[], maxlength);
/* last.fm: the song playing (key changes with each song, -1 = stopped), the seconds played in it, its names and
   "hh:mm:ss" length; call it once a second while playing. */
native lastfmTick(key, seconds, const title[], const artist[], const album[], const length[]);
