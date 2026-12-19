# Audio CD names in the music channel

When an audio CD is in the drive, the music channel looks its names up on a CDDB server: the album
name, the artist and the title of each track replace "Audio CD", the default artist and "Track N"
on the page of the CD, in the box of the album list and in the information page. When the CD is
ripped to the hard disk, the new album gets the same names, so it does not have to be renamed by
hand.

## How it works

- `bn` reads the TOC of the disc with the cdrom ioctls of `/dev/ps2cdvd` (the player library does not
  give the track offsets), and computes the freedb/CDDB disc ID from it.
- A thread of its own (the page never waits for the network) looks for `/opt0/bn/cddb/<disc id>`,
  and if there is none asks MusicBrainz (`/ws/2/discid/<MusicBrainz disc id>?toc=...`, which also
  finds releases by their TOC; the first release, and in it the medium with the disc), then the CDDB
  server: `cddb query`, then `cddb read` of the matches, over plain HTTP with protocol level 6
  (UTF-8). MusicBrainz needs no account; gnudb.org only answers registered programs. The entry is saved in `/opt0/bn/cddb/<disc id>`, so a
  disc seen once is named again without the network.
- The scripts use three natives (`src/bnx/include/cdinfo.inc`): `cdinfoLookup()`, `cdinfoState()`
  and `cdinfoGet(field, index, value[], maxlength)`. `music/music_player` starts a lookup once it has
  the TOC, and polls the state every frame; `music/music` does the same for the album list.
- After a rip, `music/music_player` renames the newest album of the hard disk, if it is not the one
  that was newest before the rip: `albumname`, `artistname`, and `songname` of each track in the order
  of `trackno` (the audio tracks of the CD in order; data tracks are not ripped and not counted).

A disc the server does not know keeps the default names, as before.

## Album covers

When MusicBrainz names the disc, `bn` also fetches the front cover of that release (250 pixels) from the
Cover Art Archive: `https://coverartarchive.org/release/<release id>/front-250`, which redirects to
archive.org. `bn` fetches both over TLS 1.2 itself (`src/http/brtls.c`, the TLS of System Update; each
handshake is a line of `/tmp/https.log`), or through the proxy of line 4 below when one is set. The cover is saved as
`/opt0/bn/cddb/<disc id>.jpg`, next to the names, and the release id as a `# MBRELEASE=` line of the names, so
a disc seen before gets its cover later without a new lookup. Names saved without a release id (saved before
covers existed, or found on gnudb) are looked up on MusicBrainz once more to get one. The music page of the CD shows it in the jacket
panel (the 256 pixel image on the left) in place of the default icon.

When the CD is ripped, the cover is copied into the folder of the new album as `cover.jpg`, and the page of
any album of the hard disk that has a `cover.jpg` shows it. A release without a cover on the archive keeps the
default icon (`/tmp/cdinfo.log` says `no cover`).

## Settings

`/opt0/bn/sysconf/cddb`, optional, four lines. A line that is only an email address counts as line 2
wherever it is, so a file with just your email address works:

```
http://gnudb.gnudb.org/~cddb/cddb.cgi
you@example.com
https://musicbrainz.org/ws/2
proxy.example.lan:3128
```

1. The URL of the CDDB server (`http://host[:port]/path`, no HTTPS). `0` turns the lookup off.
   Default: gnudb.org, above.
2. Your email address. gnudb.org refuses a client without a valid email address in the `hello` of the
   CDDB protocol (it answers every query with a fake match of category `data` whose title is
   "500 Unknown application / developer email ..."), and asks new programs to register by writing to
   info@gnudb.org with the program name (`PSBBN-open-bn-MusicChannel`) and the email address
   ([gnudb.org/howtognudb.php](https://gnudb.org/howtognudb.php)). `bn` sends
   `you example.com PSBBN-open-bn-MusicChannel 1.0`. A line with spaces is sent as the whole `hello`
   (user, host, client, version) instead.
3. The MusicBrainz web service, or `0` to skip it. Default: above.
   MusicBrainz asks clients to identify themselves: with an email address here, `bn` also sends it in
   its User-Agent (`PSBBN-open-bn-MusicChannel/1.0 ( you@example.com )`).
4. An HTTP proxy, `host:port`, or `0` / nothing for none. When the proxy answers with a server error (5xx), `bn` tries again without it. Not needed: `bn` fetches `https://` URLs
   over TLS 1.2 itself. With a proxy, every request goes through it, `https://` ones with the whole URL
   (`GET https://musicbrainz.org:443/ws/2/... HTTP/1.0`), which Squid (the oldssl-proxy container,
   port 3128) fetches over TLS.

To set it from a shell on the console (`make ssh`, or telnet):

```sh
printf 'http://gnudb.gnudb.org/~cddb/cddb.cgi\nyou@example.com\n' > /opt0/bn/sysconf/cddb
```

When the server gives several matches, `bn` reads those with the disc ID of the disc first, then the
others, and entries of category `data` last, and takes the first that has a title.

## Debugging

Each lookup writes a few lines to `/tmp/cdinfo.log`: the disc ID, why it failed (no DNS, no
connection, HTTP error, not in the database, query refused with the server's message), and the
final state (`2` found, `-1` no audio disc, `-2` network, `-3` not found, `-4` turned off).
Deleting `/opt0/bn/cddb/<disc id>` makes `bn` ask the server again. A server refusal is logged as
`server refused the hello`.

## Year and genre

The music database (`/opt1/database/sqlite/music.db`, table `SCEI_Jukebox`, SQLite 2.1) has no year or genre
column, and SQLite 2 cannot add one. The Info page of the music channel takes them from the names saved in
`/opt0/bn/cddb/<disc id>` instead (`DYEAR=`, `DGENRE=`): for the CD in the drive, and for an album of the hard disk
ripped from a CD, whose folder is named by the disc id (`/opt2/MusicCh/contents/<disc id>/<date>/`). The genre is
the one of the release that most MusicBrainz users voted for; names saved from MusicBrainz before genres were asked
for are looked up once more.

