/*
 * open-bn: Get Media, the music, movies and photos of a list on a server of the user (its URL is the first line of
 * /opt0/bn/sysconf/getmedia), fetched by bn in the background (bncdinfo.c).
 */

/* getmediaState */
const GETMEDIA_IDLE = 0;
const GETMEDIA_BUSY = 1;
const GETMEDIA_DONE = 2;
const GETMEDIA_ERR_NETWORK = -1;
const GETMEDIA_ERR_NOCONF = -2;
const GETMEDIA_ERR_EMPTY = -3;

/* The types of the items. */
const GETMEDIA_MUSIC = 0;
const GETMEDIA_MOVIE = 1;
const GETMEDIA_PHOTO = 2;

/* The fields of getmediaGet. */
const GETMEDIA_TITLE = 0;
const GETMEDIA_URL = 1;
const GETMEDIA_ALBUM = 2;

/* Starts fetching the list; returns 0, or -1. */
native getmediaStart();
/* GETMEDIA_* of the last fetch. */
native getmediaState();
/* The number of items of type. */
native getmediaCount(type);
/* Copies a field of item index of type into value, packed; returns its length, or -1. */
native getmediaGet(type, index, field, value[], maxlength);

/* The media server (DLNA) on the network: the server= line of /opt0/bn/sysconf/getmedia, else the first one found. */
/* dlnaKind of a folder. */
const DLNA_FOLDER = 9;
/* dlnaKind of a media server, in the list of the servers found (the top, when there are more than one). */
const DLNA_SERVER = 10;
/* Starts reading folder id ("" = the top: looks for the servers again); returns 0, or -1. dlnaState then gives
   GETMEDIA_*. */
native dlnaBrowse(id[]);
native dlnaState();
native dlnaCount();
/* DLNA_FOLDER, DLNA_SERVER or GETMEDIA_MUSIC/MOVIE/PHOTO; -2 if there is no such entry. */
native dlnaKind(index);
/* GETMEDIA_TITLE, or GETMEDIA_URL (folder id or file url), packed; returns its length, or -1. */
native dlnaGet(index, field, value[], maxlength);

/* dlnaImportState, besides the GETMEDIA_* states */
const GETMEDIA_ERR_FORMAT = -4; /* no FLAC file in the folder */
const GETMEDIA_ERR_DISK = -5; /* the album could not be written */
const GETMEDIA_ERR_CANCEL = -6;
/* Imports the music files (FLAC) of the folder read last as album of the Music channel, like a CD rip; returns 0, or
   -1. */
native dlnaImportStart(album[]);
/* GETMEDIA_* of the import; done = files handled, total = music files of the folder. */
native dlnaImportState(&done, &total);
native dlnaImportCancel();
