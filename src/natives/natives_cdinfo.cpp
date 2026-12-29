/*
 * The natives cdinfo* (table smallext_cdinfo): the names of the audio CD in the drive, looked up on a CDDB server
 * by bncdinfo.c.
 */

#include "../../ref/small-fmt6/amx.h"
#include "natives/smallext.h"
#include <string.h>
#include "app/bncdinfo.h"
#include "app/bnlastfm.h"

/* cdinfoLookup(): starts looking up the disc in the drive; returns 0, or -1. */
static cell AMX_NATIVE_CALL n_cdinfoLookup(AMX *amx, cell *params)
{
	return bnCdInfoStart();
}

/* cdinfoState(): CDINFO_* of the last lookup. */
static cell AMX_NATIVE_CALL n_cdinfoState(AMX *amx, cell *params)
{
	return bnCdInfoState();
}

/* cdinfoGet(field, index, value[], maxlength): copies a value of the disc found into value, packed; returns its
   length, or -1 when there is none. */
static cell AMX_NATIVE_CALL n_cdinfoGet(AMX *amx, cell *params)
{
	char value[256];
	cell *cptr;
	int max = params[4] * 4; /* bytes in a packed string of maxlength cells */
	int len;

	if (max > (int)sizeof(value))
		max = sizeof(value);
	len = bnCdInfoGet(params[1], params[2], value, max);
	if (len < 0)
		return -1;
	if (!amx_addr_ok(amx, params[3], params[3] + len)) {
		amx_RaiseError(amx, AMX_ERR_MEMACCESS);
		return 0;
	}
	amx_GetAddr(amx, params[3], &cptr);
	amx_SetString(cptr, value, 1);
	return len;
}

/* cdinfoSaveCover(url): copies the front cover of the disc found into the folder of url, as cover.jpg; returns 0, or
   -1. */
static cell AMX_NATIVE_CALL n_cdinfoSaveCover(AMX *amx, cell *params)
{
	char dir[256];
	cell *cptr;
	int len;

	if (amx_GetAddr(amx, params[1], &cptr) != AMX_ERR_NONE)
		return -1;
	amx_StrLen(cptr, &len);
	if (len >= (int)sizeof(dir))
		return -1;
	amx_GetString(dir, cptr);
	return bnCdInfoSaveCover(dir);
}

/* cdinfoAlbumCover(url, value[], maxlength): the url of the cover.jpg of the folder of the album of url, packed;
   returns its length, or -1. */
static cell AMX_NATIVE_CALL n_cdinfoAlbumCover(AMX *amx, cell *params)
{
	char url[256];
	char value[256];
	cell *cptr;
	int max = params[3] * 4;
	int len;

	if (amx_GetAddr(amx, params[1], &cptr) != AMX_ERR_NONE)
		return -1;
	amx_StrLen(cptr, &len);
	if (len >= (int)sizeof(url))
		return -1;
	amx_GetString(url, cptr);
	if (max > (int)sizeof(value))
		max = sizeof(value);
	len = bnCdInfoAlbumCover(url, value, max);
	if (len < 0)
		return -1;
	if (!amx_addr_ok(amx, params[2], params[2] + len)) {
		amx_RaiseError(amx, AMX_ERR_MEMACCESS);
		return 0;
	}
	amx_GetAddr(amx, params[2], &cptr);
	amx_SetString(cptr, value, 1);
	return len;
}

/* cdinfoAlbumValue(url, field, value[], maxlength): the year or the genre of the album of the hard disk url, from the
   names saved for its CD, packed; returns its length, or -1. */
static cell AMX_NATIVE_CALL n_cdinfoAlbumValue(AMX *amx, cell *params)
{
	char url[256];
	char value[256];
	cell *cptr;
	int max = params[4] * 4;
	int len;

	if (amx_GetAddr(amx, params[1], &cptr) != AMX_ERR_NONE)
		return -1;
	amx_StrLen(cptr, &len);
	if (len >= (int)sizeof(url))
		return -1;
	amx_GetString(url, cptr);
	if (max > (int)sizeof(value))
		max = sizeof(value);
	len = bnCdInfoAlbumValue(url, params[2], value, max);
	if (len < 0)
		return -1;
	if (!amx_addr_ok(amx, params[3], params[3] + len)) {
		amx_RaiseError(amx, AMX_ERR_MEMACCESS);
		return 0;
	}
	amx_GetAddr(amx, params[3], &cptr);
	amx_SetString(cptr, value, 1);
	return len;
}

/* getmediaStart(): starts fetching the Get Media list; returns 0, or -1. */
static cell AMX_NATIVE_CALL n_getmediaStart(AMX *amx, cell *params)
{
	return bnGetMediaStart();
}

/* getmediaState(): GETMEDIA_* of the last fetch. */
static cell AMX_NATIVE_CALL n_getmediaState(AMX *amx, cell *params)
{
	return bnGetMediaState();
}

/* getmediaCount(type): the items of type in the list. */
static cell AMX_NATIVE_CALL n_getmediaCount(AMX *amx, cell *params)
{
	return bnGetMediaCount(params[1]);
}

/* getmediaGet(type, index, field, value[], maxlength): a field of an item, packed; returns its length, or -1. */
static cell AMX_NATIVE_CALL n_getmediaGet(AMX *amx, cell *params)
{
	char value[256];
	cell *cptr;
	int max = params[5] * 4;
	int len;

	if (max > (int)sizeof(value))
		max = sizeof(value);
	len = bnGetMediaGet(params[1], params[2], params[3], value, max);
	if (len < 0)
		return -1;
	if (!amx_addr_ok(amx, params[4], params[4] + len)) {
		amx_RaiseError(amx, AMX_ERR_MEMACCESS);
		return 0;
	}
	amx_GetAddr(amx, params[4], &cptr);
	amx_SetString(cptr, value, 1);
	return len;
}

/* dlnaBrowse(id): starts reading the folder id of the media server ("" = its top); returns 0, or -1. */
static cell AMX_NATIVE_CALL n_dlnaBrowse(AMX *amx, cell *params)
{
	char id[256];
	cell *cptr;
	int len;

	if (amx_GetAddr(amx, params[1], &cptr) != AMX_ERR_NONE)
		return -1;
	amx_StrLen(cptr, &len);
	if (len >= (int)sizeof(id))
		return -1;
	amx_GetString(id, cptr);
	return bnDlnaBrowse(id);
}

/* dlnaState(): GETMEDIA_* of the last folder read. */
static cell AMX_NATIVE_CALL n_dlnaState(AMX *amx, cell *params)
{
	return bnDlnaState();
}

/* dlnaCount(): the entries of the folder. */
static cell AMX_NATIVE_CALL n_dlnaCount(AMX *amx, cell *params)
{
	return bnDlnaCount();
}

/* dlnaKind(index): DLNA_FOLDER or the GETMEDIA_* type of an entry; -2 if there is none. */
static cell AMX_NATIVE_CALL n_dlnaKind(AMX *amx, cell *params)
{
	return bnDlnaKind(params[1]);
}

/* dlnaGet(index, field, value[], maxlength): the title (GETMEDIA_TITLE) or the folder id or file url (GETMEDIA_URL)
   of an entry, packed; returns its length, or -1. */
static cell AMX_NATIVE_CALL n_dlnaGet(AMX *amx, cell *params)
{
	char value[256];
	cell *cptr;
	int max = params[4] * 4;
	int len;

	if (max > (int)sizeof(value))
		max = sizeof(value);
	len = bnDlnaGet(params[1], params[2], value, max);
	if (len < 0)
		return -1;
	if (!amx_addr_ok(amx, params[3], params[3] + len)) {
		amx_RaiseError(amx, AMX_ERR_MEMACCESS);
		return 0;
	}
	amx_GetAddr(amx, params[3], &cptr);
	amx_SetString(cptr, value, 1);
	return len;
}

/* dlnaImportStart(album): imports the music files of the folder read last as an album of the Music channel; returns 0,
   or -1. */
static cell AMX_NATIVE_CALL n_dlnaImportStart(AMX *amx, cell *params)
{
	char album[96];
	cell *cptr;
	int len;

	if (amx_GetAddr(amx, params[1], &cptr) != AMX_ERR_NONE)
		return -1;
	amx_StrLen(cptr, &len);
	if (len >= (int)sizeof(album))
		len = sizeof(album) - 1;
	{
		char full[512];

		if (len >= (int)sizeof(full))
			return -1;
		amx_GetString(full, cptr);
		memcpy(album, full, len);
		album[len] = 0;
	}
	return bnDlnaImportStart(album);
}

/* dlnaImportState(&done, &total): GETMEDIA_* of the import, with the files handled and the music files of the
   folder. */
static cell AMX_NATIVE_CALL n_dlnaImportState(AMX *amx, cell *params)
{
	int done;
	int total;
	int state = bnDlnaImportState(&done, &total);
	cell *cptr;

	if (amx_GetAddr(amx, params[1], &cptr) == AMX_ERR_NONE)
		*cptr = done;
	if (amx_GetAddr(amx, params[2], &cptr) == AMX_ERR_NONE)
		*cptr = total;
	return state;
}

/* dlnaImportCancel(): stops the import; nothing of it is kept. */
static cell AMX_NATIVE_CALL n_dlnaImportCancel(AMX *amx, cell *params)
{
	bnDlnaImportCancel();
	return 0;
}

/* Copies the string at addr (packed or not) into buf; "" when it can't be read. */
static void get_str(AMX *amx, cell addr, char *buf, int max)
{
	char full[1024];
	cell *cptr;
	int len;

	buf[0] = 0;
	if (amx_GetAddr(amx, addr, &cptr) != AMX_ERR_NONE)
		return;
	amx_StrLen(cptr, &len);
	if (len >= (int)sizeof(full))
		return;
	amx_GetString(full, cptr);
	if (len >= max)
		len = max - 1;
	memcpy(buf, full, len);
	buf[len] = 0;
}

/* lastfmTick(key, seconds, title[], artist[], album[], length[]): the song playing (key changes with each song,
   -1 = stopped), the seconds played in it and its "hh:mm:ss" length; call it once a second. */
static cell AMX_NATIVE_CALL n_lastfmTick(AMX *amx, cell *params)
{
	char title[256];
	char artist[256];
	char album[256];
	char length[16];

	get_str(amx, params[3], title, sizeof(title));
	get_str(amx, params[4], artist, sizeof(artist));
	get_str(amx, params[5], album, sizeof(album));
	get_str(amx, params[6], length, sizeof(length));
	bnLastfmTick(params[1], params[2], title, artist, album, length);
	return 0;
}

AMX_NATIVE_INFO smallext_cdinfo[] = {
	{ "cdinfoLookup", n_cdinfoLookup },
	{ "cdinfoState", n_cdinfoState },
	{ "cdinfoGet", n_cdinfoGet },
	{ "cdinfoSaveCover", n_cdinfoSaveCover },
	{ "cdinfoAlbumCover", n_cdinfoAlbumCover },
	{ "cdinfoAlbumValue", n_cdinfoAlbumValue },
	{ "getmediaStart", n_getmediaStart },
	{ "getmediaState", n_getmediaState },
	{ "getmediaCount", n_getmediaCount },
	{ "getmediaGet", n_getmediaGet },
	{ "dlnaBrowse", n_dlnaBrowse },
	{ "dlnaState", n_dlnaState },
	{ "dlnaCount", n_dlnaCount },
	{ "dlnaKind", n_dlnaKind },
	{ "dlnaGet", n_dlnaGet },
	{ "dlnaImportStart", n_dlnaImportStart },
	{ "dlnaImportState", n_dlnaImportState },
	{ "dlnaImportCancel", n_dlnaImportCancel },
	{ "lastfmTick", n_lastfmTick },
	{ 0, 0 },
};
