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
