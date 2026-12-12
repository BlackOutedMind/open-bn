/*
 * The natives cdinfo* (table smallext_cdinfo): the names of the audio CD in the drive, looked up on a CDDB server
 * by bncdinfo.c.
 */

#include "../../ref/small-fmt6/amx.h"
#include "natives/smallext.h"
#include "app/bncdinfo.h"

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

AMX_NATIVE_INFO smallext_cdinfo[] = {
	{ "cdinfoLookup", n_cdinfoLookup },
	{ "cdinfoState", n_cdinfoState },
	{ "cdinfoGet", n_cdinfoGet },
	{ 0, 0 },
};
