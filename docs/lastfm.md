# last.fm scrobbling

Songs played in the Music channel (albums on the hard disk, favorites, and audio CDs whose names the CD lookup
found) are scrobbled to last.fm. A song counts once it is longer than 30 seconds and has played for half its
length or 4 minutes, whichever comes first, like the official last.fm players. The song playing is also shown as
"now playing" on your profile.

When the console can't reach the internet or last.fm, the songs wait in a queue on the hard disk
(`/opt0/bn/lastfm.queue`, up to 2000 songs) and are sent later: bn tries again after 1 minute, then waits twice as
long after each failure, up to 30 minutes, and right away when the next song is queued. Songs stay in the queue
until last.fm has answered for them, so turning the console off loses nothing.

## Setup

1. Sign in on last.fm and create an API account at <https://www.last.fm/api/account/create> (any application
   name; the callback URL can stay empty). Note the **API key** and the **Shared secret**.
2. On the console, write `/opt0/bn/sysconf/lastfm` with one `name=value` a line:

   ```
   api_key=<API key>
   api_secret=<Shared secret>
   user=<your last.fm user name>
   password=<your last.fm password>
   ```

   For example over SSH: `vi /opt0/bn/sysconf/lastfm`.
3. Play a song. bn signs in once (auth.getMobileSession) and keeps the session key in
   `/opt0/bn/sysconf/lastfm.session`; after that the password can be removed from the file. If last.fm says the
   session is no longer valid, bn deletes the key and signs in again with the password.

Without an `api_key` line nothing is sent and nothing is queued.

Optional: `url=https://libre.fm/2.0/` sends to another server with the same API instead of last.fm.

## Checking it

- `/tmp/lastfm.log`: songs queued, sign-in, scrobbles sent (`scrobble: 2 sent, 0 left`) and errors
  (`error 4`/`10`/`26` = wrong key, secret, user or password: bn waits 30 minutes before trying again).
- `cat /opt0/bn/lastfm.queue`: the songs waiting, one a line: time, artist, title, album, length in seconds.

The time of each scrobble comes from the console clock, so it must be right: last.fm ignores scrobbles more than
two weeks old. Requests go straight to last.fm over HTTPS (TLS 1.2, BearSSL), not through the CD lookup proxy.
