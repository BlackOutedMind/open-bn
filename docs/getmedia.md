# Get Media

**Get Media** in the navigation menu (Select) has two sources:

- **Media server**: browses a DLNA (UPnP AV) media server on your network, folder by folder
  (folders are shown as `[Name]`, 8 entries a page, cross goes back up).
- **My list**: the music, movies and photos of a list on a server of yours, in three groups.

Picking a file opens bn's own download page (`system/download.xml`), which saves it in an album of the
Music, Movie or Photo channel and offers to play it. A file from the media server goes into an album named
after its folder.

## Media server

bn finds the servers with SSDP (multicast to 239.255.255.250:1900; it collects answers until 3 s pass
without one). With more than one, Media server first lists them by name (other UPnP devices, such as AV
receivers, answer too); with one, it opens its top folder. If none is found, or to pin the servers, add
`server=` lines (one per server) with the URL of its device description to
`/opt0/bn/sysconf/getmedia` (MiniDLNA: `http://<ip>:8200/rootDesc.xml`; Jellyfin and others print theirs
in their logs or show it in a UPnP browser):

```
server=http://192.168.1.140:8200/rootDesc.xml
```

The kind of a file comes from its `upnp:class` (audio, video, image); other files can't be downloaded.

### Importing an album

A folder with music starts with **Import this album (N songs)**. bn downloads each FLAC file of the folder
(in track-number order), decodes it to 44.1 kHz 16-bit stereo (`src/app/bnflac.c`, dr_flac), and stores the
album exactly like a CD rip: `/opt2/MusicCh/contents/<8 hex>/<yyyymmddhhmmss>/trackNN.pcm` (padded to whole
CD sectors), a copy of a ripped album's `bitrate` file, the server's album art as `../cover.jpg`, and the
rows of `music.db` (`src/app/bnmusicdb.c`: one row per track with format 0, then the album row with format
-1 and the next `album_no`). The album is named after the folder, the artist comes from `upnp:artist` (or
`dc:creator`). Files that aren't FLAC (mp3 and others) are skipped for now. If anything fails, nothing of the
import is kept; `/tmp/cdinfo.log` has a `getmedia: import:` line per song.

Opening Media server also writes the layout of `music.db` and a few of its rows to `/tmp/musicdb.txt`.
At most 200 entries of a folder are read. `/tmp/cdinfo.log` gets `getmedia:` lines with the server's
ContentDirectory URL, the folder id and the number of entries.

## The settings

`/opt0/bn/sysconf/getmedia`: the URL of the list on its first line that is not a `server=` line, `http://` or `https://` (bn speaks
TLS 1.2 itself, `src/http/brtls.c`; redirects are followed):

```
https://raw.githubusercontent.com/you/media/main/list.txt
```

## The list

Plain text (UTF-8), one item a line, fields separated by `|`; blank lines and lines starting with `#`
are skipped:

```
# type  | title              | url                                         | album (optional)
music   | My Song            | https://example.com/music/my-song.mp3       | Mixes
movie   | Trailer            | https://example.com/movies/trailer.pss
photo   | Sunset             | https://example.com/photos/sunset.jpg       | Holiday
```

- type: `music`, `movie` or `photo` (also `audio`, `video`, `picture`, `image`).
- title: what the list and the album show.
- url: the file. The download page takes what PSBBN's own download service offered: movies as
  `.pss` / `.psm`, photos as JPEG, music as the channel imports it. A URL with `;` in it is skipped.
- album: the album it goes into; without one, the page's default album (`Download`).

At most 300 items are read. `/tmp/cdinfo.log` gets a `getmedia:` line with the URL and the number of
items at every fetch.

## Where it lives

The list is fetched by `bnGetMediaStart` (`src/app/bncdinfo.c`, with the HTTP client of the CD lookup), the
natives `getmedia*` (`src/natives/natives_cdinfo.cpp`, `src/bnx/include/getmedia.inc`) give it to the
navigation menu (`src/bnx/system/navimenu/navimenu.sma`). The media server is read by `bnDlnaBrowse` (same
file) and the natives `dlna*`. PS2 games are not offered yet.
