# Get Media

**Get Media** in the navigation menu (Select) lists the music, movies and photos of a list on a server of
yours, in three groups: Music, Movies and Photos. Picking an item opens bn's own download page
(`system/download.xml`), which saves it in an album of the Music, Movie or Photo channel and offers to
play it.

## The settings

`/opt0/bn/sysconf/getmedia`: the URL of the list on its first line, `http://` or `https://` (bn speaks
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
navigation menu (`src/bnx/system/navimenu/navimenu.sma`). PS2 games are not offered yet.
