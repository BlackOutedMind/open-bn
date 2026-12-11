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
  and if there is none asks the server: `cddb query`, then `cddb read` of the first match, over
  plain HTTP with protocol level 6 (UTF-8). The entry is saved in `/opt0/bn/cddb/<disc id>`, so a
  disc seen once is named again without the network.
- The scripts use three natives (`src/bnx/include/cdinfo.inc`): `cdinfoLookup()`, `cdinfoState()`
  and `cdinfoGet(field, index, value[], maxlength)`. `music/music_player` starts a lookup once it has
  the TOC, and polls the state every frame; `music/music` does the same for the album list.
- After a rip, `music/music_player` renames the newest album of the hard disk, if it is not the one
  that was newest before the rip: `albumname`, `artistname`, and `songname` of each track in the order
  of `trackno` (the audio tracks of the CD in order; data tracks are not ripped and not counted).

A disc the server does not know keeps the default names, as before.

## Settings

`/opt0/bn/sysconf/cddb`, optional, two lines:

```
http://gnudb.gnudb.org/~cddb/cddb.cgi
yourname example.com open-bn 1.0
```

1. The URL of the CDDB server (`http://host[:port]/path`, no HTTPS). `0` turns the lookup off.
   Default: gnudb.org, above.
2. The `hello` of the CDDB protocol: user, host, client, version. gnudb.org asks for a real email
   address in the first two fields (`yourname` and `example.com` for `yourname@example.com`) so it can
   block a client that misuses the service; without this line `bn` sends `psbbn ps2 open-bn 1.0`, which
   the server may refuse.

To set it from a shell on the console (`make ssh`, or telnet):

```sh
printf 'http://gnudb.gnudb.org/~cddb/cddb.cgi\nyourname example.com open-bn 1.0\n' > /opt0/bn/sysconf/cddb
```

## Debugging

Each lookup writes a few lines to `/tmp/cdinfo.log`: the disc ID, why it failed (no DNS, no
connection, HTTP error, not in the database, query refused with the server's message), and the
final state (`2` found, `-1` no audio disc, `-2` network, `-3` not found, `-4` turned off).
Deleting `/opt0/bn/cddb/<disc id>` makes `bn` ask the server again.
