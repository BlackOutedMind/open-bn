/*
 * open-bn: the music database of the Music channel (/opt1/database/sqlite/music.db, SQLite 2), for the albums Get
 * Media imports. bnMusicDbDump writes its layout and the rows of a few albums to /tmp/musicdb.txt, so an import can
 * be made to look like a CD rip.
 */

#include <stdio.h>
#include <string.h>
#include "../../ref/sqlite-2.7.2/gen/sqlite.h"
#include "bnmusicdb.h"

#define MUSIC_DB "/opt1/database/sqlite/music.db"
#define MUSIC_DB_DUMP "/tmp/musicdb.txt"

static int dump_row(void *arg, int n, char **values, char **names)
{
	FILE *f = (FILE *)arg;
	int i;

	for (i = 0; i < n; i++)
		fprintf(f, "%s%s=%s", i ? " | " : "", names[i], values[i] ? values[i] : "NULL");
	fputc('\n', f);
	return 0;
}

int bnMusicDbDump(void)
{
	static const char *queries[] = {
		"select name, sql from sqlite_master",
		"select * from scei_jukebox where format < 0 order by album_no desc limit 8",
		"select * from scei_jukebox where format >= 0 order by rowid desc limit 6",
		"select * from scei_jukebox where format >= 0 order by rowid asc limit 3",
	};
	sqlite *db;
	FILE *f;
	char *err = 0;
	unsigned i;

	f = fopen(MUSIC_DB_DUMP, "w");
	if (f == 0)
		return -1;
	db = sqlite_open(MUSIC_DB, 0444, &err);
	if (db == 0) {
		fprintf(f, "open: %s\n", err ? err : "?");
		fclose(f);
		return -1;
	}
	for (i = 0; i < sizeof(queries) / sizeof(queries[0]); i++) {
		fprintf(f, "-- %s\n", queries[i]);
		err = 0;
		if (sqlite_exec(db, queries[i], dump_row, f, &err) != SQLITE_OK)
			fprintf(f, "error: %s\n", err ? err : "?");
		if (err != 0)
			sqlite_freemem(err);
	}
	sqlite_close(db);
	fclose(f);
	return 0;
}
