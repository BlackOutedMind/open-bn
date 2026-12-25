/*
 * open-bn: the music database of the Music channel (/opt1/database/sqlite/music.db, SQLite 2), for the albums Get
 * Media imports. bnMusicDbDump writes its layout and the rows of a few albums to /tmp/musicdb.txt; bnMusicDbAddAlbum
 * writes the rows of an album the way a CD rip does (as read off the user's music.db, 2026-12-21):
 *   the album: url = its folder, trackno = number of tracks, discid = yyyymmdd of the import, length and datasize =
 *              the sums, format -1, album_no = the next one;
 *   a track:   url = its .pcm file, trackno, songname, length "hh:mm:ss", datasize = file size, format 0, usagerule
 *              /opt0/bn/openmg/ripping.tur;
 *   both: albumname, artistname, importdate "yyyy-mm-dd hh:mm:ss", and '' in albumname2/artistname2 (songname2).
 */

#include <stdio.h>
#include <stdlib.h>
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

/* "hh:mm:ss" of bytes of CD audio (176400 bytes a second). */
static void cd_length(char *dst, int max, unsigned long bytes)
{
	unsigned long sec = bytes / 176400;

	snprintf(dst, max, "%02lu:%02lu:%02lu", sec / 3600, sec / 60 % 60, sec % 60);
}

static int max_row(void *arg, int n, char **values, char **names)
{
	if (n > 0 && values[0] != 0)
		*(int *)arg = atoi(values[0]);
	return 0;
}

int bnMusicDbAddAlbum(const char *dir, const char *album, const char *artist, const MusicTrack *tracks, int count,
    const char *date)
{
	sqlite *db;
	char *err = 0;
	char discid[12];
	char length[16];
	unsigned long total = 0;
	int albumNo = 0;
	int rc;
	int i;

	db = sqlite_open(MUSIC_DB, 0644, &err);
	if (db == 0) {
		if (err != 0)
			sqlite_freemem(err);
		return -1;
	}
	sqlite_busy_timeout(db, 5000);
	/* yyyymmdd of "yyyy-mm-dd ..." */
	snprintf(discid, sizeof(discid), "%.4s%.2s%.2s", date, date + 5, date + 8);
	sqlite_exec(db, "select max(album_no) from scei_jukebox where format = -1", max_row, &albumNo, 0);
	rc = sqlite_exec(db, "BEGIN", 0, 0, 0);
	for (i = 0; rc == SQLITE_OK && i < count; i++) {
		cd_length(length, sizeof(length), tracks[i].bytes);
		total += tracks[i].bytes;
		rc = sqlite_exec_printf(db,
		    "insert into scei_jukebox (url, trackno, albumname, albumname2, songname, songname2, artistname, "
		    "artistname2, length, datasize, importdate, format, usagerule) values ('%q', %d, '%q', '', '%q', '', "
		    "'%q', '', '%q', %d, '%q', 0, '/opt0/bn/openmg/ripping.tur')",
		    0, 0, 0, tracks[i].path, tracks[i].trackno, album, tracks[i].title, artist, length,
		    (int)tracks[i].bytes, date);
	}
	if (rc == SQLITE_OK) {
		cd_length(length, sizeof(length), total);
		rc = sqlite_exec_printf(db,
		    "insert into scei_jukebox (url, trackno, discid, albumname, albumname2, artistname, artistname2, length, "
		    "datasize, importdate, format, album_no) values ('%q', %d, '%q', '%q', '', '%q', '', '%q', %d, '%q', -1, "
		    "%d)",
		    0, 0, 0, dir, count, discid, album, artist, length, (int)total, date, albumNo + 1);
	}
	sqlite_exec(db, rc == SQLITE_OK ? "COMMIT" : "ROLLBACK", 0, 0, 0);
	sqlite_close(db);
	return rc == SQLITE_OK ? 0 : -1;
}
