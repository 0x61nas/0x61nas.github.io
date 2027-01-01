# musicStats

A small C program (built from `.tt` templates by the repo's `tt` compiler) that
reads an AT Protocol `fm.teal.feed.play` collection and writes a modern,
self-contained HTML statistics page, plus a tiny live "now playing" widget.

The page has no external CSS or fonts at load time. Album and track covers are
downloaded once into a local artwork cache and referenced with relative URLs, so
the page works from `file://` and from any static host. Light and dark mode
follow `prefers-color-scheme`; the accent palette can optionally be derived from
the first track with artwork on each page and playlist.

All charts and tables are static HTML/CSS. The main page's only JavaScript is
the now-playing widget, which polls the repo's PDS once a second; pass
`-live=false` for a page with no scripts at all. The optional separate play log
page uses a small script for search, year and artist filters, and paging.

Every fetched structure is also written to a JSON data cache
(`<output dir>/cache.json`), so a later `-offline` run can regenerate the page
without contacting the AT Protocol collection at all. Artist, album, and track
names link to external music sites. The lookup order is ListenBrainz, Discogs
(when `-discogs-token` is set), MusicBrainz, and Last.fm as the last fallback.
Lookups are made lazily for names that are actually shown and are remembered
in the cache.

## Quick start

```sh
# Build from the repository root first
./templates_builder/build.sh

# Then run from musicStats/
../templates_builder/build/musicStats -out index.html -tz Africa/Cairo
```

The defaults point at:

```text
at://did:plc:3bccblko4lpuzhhpootcbhqm/fm.teal.feed.play
```

Open `index.html` in a browser, or serve it:

```bash
python3 -m http.server 8000
```

## Nix

```bash
nix run . -- -out index.html -tz Africa/Cairo

# Build the generator binary
nix build
./result/bin/musicStats -out index.html

# Development shell
nix develop
```

## Flags

| Flag | Default | Description |
| --- | --- | --- |
| `-at` | — | AT-URI, e.g. `at://did:plc:.../fm.teal.feed.play` |
| `-repo` | `did:plc:3bccblko4lpuzhhpootcbhqm` | Repo DID or handle |
| `-collection` | `fm.teal.feed.play` | Collection NSID |
| `-pds` | auto | PDS base URL; resolved from the DID document when empty |
| `-out` | `index.html` | Output HTML file |
| `-tz` | `Local` | IANA time zone for display and daily buckets |
| `-title` | auto | Page title |
| `-top` | `15` | Rows in the top artist/album/track lists |
| `-recent` | `30` | Recent plays shown in the table |
| `-full-log` | `false` | Write every play to a separate searchable page at `<output dir>/log/index.html` |
| `-max-records` | `0` | Maximum records to fetch; `0` means all |
| `-incremental` | `true` | Only fetch records newer than the cached plays; stop at the first cached record |
| `-full-fetch` | `false` | Ignore the incremental shortcut and read the whole collection |
| `-cache` | `<output dir>/cache.json` | JSON data cache with plays, metadata, and external link answers |
| `-offline` | `false` | Generate from the JSON cache without fetching the AT collection |
| `-live` | `true` | Include the live now-playing widget |
| `-status-collection` | `fm.teal.actor.status` | Collection holding the now-playing record |
| `-status-rkey` | `self` | Record key of the now-playing record |
| `-artwork` | `true` | Fetch and cache album/track covers |
| `-artwork-dir` | `<output dir>/artwork` | Artwork cache directory |
| `-artwork-refresh` | `false` | Re-check covers that were previously marked missing |
| `-try-missig-art` | `false` | Retry only missing covers now; `-try-missing-art` is an alias |
| `-dynamic-theme` | `true` | Derive theme colors from the first track with artwork on each page and playlist |
| `-lastfm` | `true` | Link artist, album, and track names to music sites: ListenBrainz, Discogs, MusicBrainz, then Last.fm |
| `-lastfm-api-key` | `$LASTFM_API_KEY` | Last.fm API key for the final fallback, optional (`$LASTFM_KEY` also works) |
| `-lastfm-refresh` | `false` | Re-check every cached external music link |
| `-jellyfin-url` | `$JELLYFIN_URL` | Jellyfin base URL, used as the final artwork fallback when set with an API key |
| `-jellyfin-api-key` | `$JELLYFIN_API_KEY` | Jellyfin API key (`$JELLYFIN_TOKEN` also works) |
| `-lyrics` | `true` | Build the page-wide lyric backdrop from Jellyfin lyrics, with LRCLIB fallback |
| `-youtube` | `false` | Look up YouTube-imported tracks with `yt-dlp` for URLs, durations, and covers |
| `-lyrics-top` | `20` | Number of top tracks to read lyrics from |
| `-lyrics-refresh` | `false` | Re-fetch cached lyrics |
| `-playlists` | `true` | Generate static playlist pages under `<output dir>/playlists` |
| `-export-playlists` | `false` | Export or update the generated playlists on Jellyfin after generation |
| `-refresh` | `false` | With `-export-playlists`, force update existing Jellyfin playlists even when unchanged |
| `-dry-run` | `false` | With `-export-playlists`, show planned Jellyfin playlist changes and missing tracks without writing |
| `-playlists-dir` | `<output dir>/playlists` | Playlist output directory |
| `-playlist-include` | — | With `-export-playlists`, only export playlists whose path or title matches comma-separated glob patterns |
| `-playlist-exclude` | — | With `-export-playlists`, skip playlists whose path or title matches comma-separated glob patterns |
| `-latest-daylist-only` | `false` | With `-export-playlists`, export only the newest dated Daylist |
| `-daylist-refresh` | `false` | Regenerate today's Daylist page and `tracks.txt` even if they already exist |
| `-daylist-rebuild-all` | `false` | Generate/overwrite Daylists for every active historical date plus today |
| `-genre-refresh` | `false` | Re-check cached genre metadata (online runs) |
| `-audiodb-key` | `$THEAUDIODB_API_KEY` or `123` | TheAudioDB API key |
| `-discogs-token` | `$DISCOGS_TOKEN` | Optional Discogs token for links and artwork; Discogs is skipped without it |
| `-year-review` | `auto` | Year in review: `auto`, `force`, `off`, `archive`/`all`, or a year such as `2025` |
| `-timeout` | `30s` | Per-request HTTP timeout |
| `-workers` | `8` | Parallel workers for artwork, external link, and genre lookups (1-64); provider rate limits are kept |
| `-quiet` | `false` | Suppress progress output |
| `-version` | — | Print the version and exit |

Examples:

```bash
# Explicit AT-URI and a larger recent table
../templates_builder/build/musicStats -at at://did:plc:3bccblko4lpuzhhpootcbhqm/fm.teal.feed.play \
  -recent 100 -full-log -tz Africa/Cairo

# Use a specific PDS and write into a subdirectory
../templates_builder/build/musicStats -pds https://porcini.us-east.host.bsky.network \
  -out public/index.html

# Retry only covers that are still missing from the artwork cache
../templates_builder/build/musicStats -try-missig-art
```

## What it fetches

`pdsls.dev` is a viewer. The program reads the underlying records directly with
`com.atproto.repo.listRecords` on the repo's PDS, following the cursor until the
collection is exhausted. It resolves:

- handles through the public AT Protocol identity endpoint,
- DIDs through `plc.directory` (or `did:web`'s DID document),
- the PDS from the DID document's `#atproto_pds` service.

It also checks the same repo for `click.croft.toolkit.use` records for the
import mode and count. A missing collection is ignored. YouTube lookups with
`yt-dlp` fill in missing durations, cover art, and direct video links, but are
disabled by default; pass `-youtube` to enable them. Those links replace Last.fm track links
only for YouTube-imported tracks. Lookup results (including failures) are stored
in `cache.json`, so `yt-dlp` only runs once per new track.

Records are deduplicated by URI, sorted by `playedTime`, and invalid records are
skipped. HTTP 429/5xx responses are retried with backoff and `Retry-After`
support.

### Incremental fetching

Online runs are incremental by default. When `cache.json` belongs to the same
repo and collection, `listRecords` is read newest-first and stops as soon as a
record already in the cache is reached. New plays are merged with the cached
plays, keeping all cached external link, artwork, and lyric metadata. The cache
is then updated as usual.

Use `-full-fetch` to read the complete collection. This is needed after large
history changes (such as the Spotify duration repair), after deleting or
editing old records, or when the cache is missing or from another repo. The
cache is also fetched in full automatically when its schema version does not
match the current one.

### Fixing Spotify durations

Spotify-imported plays often lack a `duration` field even though the Spotify
extended export has `ms_played`. The `fix-durations` subcommand logs into the
account's PDS and patches those records in place:

```bash
BSKY_HANDLE=anelgarhy.bsky.social \
BSKY_APP_PASSWORD='xxxx-xxxx-xxxx-xxxx' \
../templates_builder/build/musicStats fix-durations \
  -spotify-dir "$HOME/Downloads/Spotify Extended Streaming History"
```

- Parses every `Streaming_History_Audio_*.json` and `Streaming_History_Video_*.json`
  from `-spotify-dir` (or `SPOTIFY_EXPORT_DIR`) without modifying them, and
  records a typical full-play duration for each Spotify track ID. It uses the
  90th percentile of `ms_played` values (or the longest value for one or two
  plays), so one overlong entry does not inflate every repaired play.
- Matches records that have a Spotify `originUri` and a missing or invalid
  `duration`, and sets `duration` to that track's typical duration in seconds
  while preserving every other field on the record.
- Lists records from the PDS, logs in with `BSKY_HANDLE` /
  `BSKY_APP_PASSWORD` (or `-handle` / `-app-password`), resolves the PDS from the
  DID document, and applies updates in `applyWrites` batches with retry and
  session refresh.
- Updates matching play durations in `-cache` (default `cache.json`). Run
  `-full-fetch` once afterwards if the cache was stale or predates a large
  import, so all records and repaired durations are read back from the PDS.

Use `-dry-run` to print matching counts and sample changes without logging in
or writing anything. Use `-cache-only` to update matching durations in the local
cache file without logging in or pushing any changes to the PDS. Changes are
applied to both the PDS and the cache by default. Other flags:
`-collection`, `-pds`, `-repo` (for dry-run or cache-only without a handle),
`-batch-size` (1–200, default 200), `-workers` (default 8), `-timeout`, and
`-quiet`.

## Generated playlists

With `-playlists` (the default), every run writes a static **Playlists** section
to `index.html` and standalone pages under `playlists/` (override the directory
with `-playlists-dir`). Each playlist page also has a sibling `tracks.txt`
with a `# Playlist title` header, a column-header row, and one row per track in
playlist order. Rows use `|` as the field separator by default; if `|` occurs in
the playlist title or track/artist/album text, a different separator absent from
  the text is chosen. Every non-comment row starts with the chosen separator,
  followed by the `Track`, `Artist`, and `Album` fields separated by it.
  Playlist pages show each track's reported length and total runtime, using its
  most recent valid play duration.

- **On Repeat** — up to 60 tracks ranked by plays during the latest 30 days of
  cached listening history (anchored to the newest play, so offline runs are
  deterministic; ties use repeat days, listening time, and last play).
- **Repeat Rewind** — up to 60 past favorites whose last play is outside the On
  Repeat window, ranked across earlier listening history by plays, repeat days,
  and listening time.
- **Daylist** — a contextual daily mix of up to 50 tracks blending that day's
  plays with tracks favored on the same weekday and time of day, plus recent
  favorites leading up to that date. By default only the current day's Daylist
  is generated when it is missing; an existing date is left untouched unless
  `-daylist-refresh` (today only) or `-daylist-rebuild-all` (all active
  historical dates plus today) is passed. Dated pages live in
  `playlists/daylist/YYYY-MM-DD/`; `playlists/daylist/index.html` and
  `playlists/daylist/tracks.txt` are relative symlinks to the newest dated files.
- **Year in Review** — each generated year review also writes `<year>/playlist/`
  with a playlist page and `tracks.txt` for up to 50 of that year's top tracks,
  ranked by plays and listening time. The review page links to both files. This
  playlist is written with the review even when `-playlists=false`.
- **This Is {Artist}** — one playlist for each of the top three artists in your
  history (ranked like the Top Artists table by plays, then listening time).
  Each collects up to 50 tracks credited to that artist, ranked by plays,
  listening time, and last play, under `playlists/artist/<artist-slug>/`.
- **Genre Mixes** — up to 12 genre mixes by listening time, each ranked up to
  50 tracks. Genres come from the configured Jellyfin library first, matched
  per track by searching audio items, then albums, then artists; online runs
  fill gaps from TheAudioDB and iTunes. Answers are cached in `cache.json` under
  `genres`, so offline runs reuse them. Genre lookups run in parallel with
  `-workers` workers while keeping provider rate limits; a failing or
  rate-limited provider cools down instead of being retried for every
  remaining track. Pass `-genre-refresh` to re-check cached genre labels.

```text
playlists/
├── playlist.css
├── on-repeat/{index.html,tracks.txt}
├── repeat-rewind/{index.html,tracks.txt}
├── daylist/
│   ├── index.html -> YYYY-MM-DD/index.html
│   ├── tracks.txt -> YYYY-MM-DD/tracks.txt
│   └── YYYY-MM-DD/{index.html,tracks.txt}
├── artist/<artist-slug>/{index.html,tracks.txt}
└── genre/<genre-slug>/{index.html,tracks.txt}
```

### Exporting playlists to Jellyfin

Pass `-export-playlists` to a normal run, or use the `export-playlists`
subcommand to export the existing generated playlist files without rebuilding
the pages:

```sh
../templates_builder/build/musicStats export-playlists \
  -jellyfin-url "$JELLYFIN_URL" -jellyfin-api-key "$JELLYFIN_API_KEY"
# or simply, when JELLYFIN_URL and JELLYFIN_API_KEY are exported:
../templates_builder/build/musicStats export-playlists
```

The exporter reads every `tracks.txt` under `<output dir>/playlists` (or
`-playlists-dir`) and every `<year>/playlist/tracks.txt` under the output
directory. It fetches the Jellyfin audio library once and matches each track by
name, artist, and album. Local matching accepts small title differences, such
as remaster, version, live, or edit suffixes. If the library fetch fails or a
track has no local match, it falls back to searching the Jellyfin server for
that track. Tracks that are found are added to a Jellyfin playlist
with the same name; missing tracks are written to `missing-traks.txt` next to
that playlist's `tracks.txt`, in the same plain-text format. Existing playlists
that the exporter created are updated only when their item list changed. Pass
`-refresh` to the subcommand or to a main run with `-export-playlists` to
force update existing playlists even when their item list is unchanged. Pass
`-dry-run` to the subcommand or to a main run with `-export-playlists` to print
planned creates, updates, removals, and missing tracks. A dry run does not
change Jellyfin, the manifest, or `missing-traks.txt` files.

Filters select which playlists are exported. `-playlist-include` and
`-playlist-exclude` take a comma-separated list of case-insensitive glob
patterns. Patterns match the relative `tracks.txt` path, its directory, and the
playlist title. Exclude wins over include. `-latest-daylist-only` keeps only the
newest dated Daylist. A filtered-out playlist does not count as selected, so
the exporter removes its owned Jellyfin playlist and drops it from the
manifest.

```sh
# Keep only the newest Daylist and skip all year playlists
../templates_builder/build/musicStats export-playlists \
  -latest-daylist-only -playlist-exclude '*/playlist/*'

# Export only the fixed mixes and artist mixes
../templates_builder/build/musicStats export-playlists \
  -playlist-include 'on-repeat,repeat-rewind,artist/*'
```

The exporter records the Jellyfin playlists it owns in
`<output dir>/jellyfin-playlists.json`. The exporter saves this manifest after
each Jellyfin playlist create or update, so a failed run keeps ownership of the
playlists it changed. A Jellyfin playlist with the same name that is not in
this manifest is left untouched and reported as protected. When a local
playlist disappears, the exporter removes its owned Jellyfin playlist and drops
it from the manifest. Delete the manifest to make the exporter treat
all existing Jellyfin playlists as hand-made again. The subcommand accepts
`-jellyfin-url`, `-jellyfin-api-key`, `-out`, `-playlists-dir`, `-playlist-include`,
`-playlist-exclude`, `-latest-daylist-only`, `-refresh`, `-dry-run`, `-timeout`,
and `-quiet`.

Playlist pages use relative links and relative artwork paths, so they work from
`file://` or a static host. Daylist pages resolve the same stylesheet, artwork,
and home link whether opened at their dated path or through the
`daylist/index.html` symlink; small helper links (`playlists/artwork`,
`playlists/home.html`, `daylist/artwork`, `daylist/home.html`, and
`daylist/playlist.css`) keep both paths working. `-playlists=false` skips the
files, genre lookups, and the Playlists section.

## Year in Review archive

Each generated review is written to `<output dir>/<year>/index.html`, with its
playlist export under `<output dir>/<year>/playlist/`. Review pages include a
year switcher for all review years found in the output directory. The "What
changed" section shows returning and dropped artist favorites, songs played in
all 12 months, one-season hits, and new artists that returned in later years.
The "Rhythm" section pairs the month chart with the top song and cover art for
each month.

- `-year-review auto` generates every year with plays once in December when the
  current year's page is missing.
- `-year-review force` or `-year-review archive` (alias `all`) regenerates every
  year with plays plus the current year.
- `-year-review 2025` regenerates only the chosen year.
- `-year-review off` skips review generation.

Offline runs can rebuild the archive from `cache.json`.

## JSON cache and offline generation

Every online run writes a JSON data cache (default `<output dir>/cache.json`,
override with `-cache`). The cache starts with a version header:

```json
{
  "schema": "musicStats.cache",
  "version": 5,
  "generatedAt": "2026-12-27T12:00:00Z",
  "meta": {},
  "stats": {},
  "artists": {},
  "albums": {},
  "tracks": {},
  "plays": [],
  "lyrics": {},
  "youtube": {},
  "genres": {}
}
```

Old caches with the `tealstats.cache` schema are still accepted. The next save
writes the new `musicStats.cache` schema; `-offline` runs that use an old cache
rewrite it with the new schema after they finish. A cache with another `schema`
or `version` is rejected. Delete the old cache and run online once to build a
new one. In `-offline` mode the header error is shown; online runs ignore the old
cache and fetch fresh data.

All maps are keyed by stable IDs, so entity records do not repeat their own
ID or composite key. Artists are keyed by their slug ID, albums and tracks by
their hashed ID, and plays reference `track` and `album` IDs. Each entity has
deterministic IDs, so the same item keeps its ID across runs. Plays are compact
records with `track`, `album`, `uri`, `duration`, `played`, and `client`.

External link URLs (`url`, `urlChecked`), artwork (`artwork.file`,
`artwork.source`, `artwork.sourceUrl`), and precomputed entity totals live once
on the unique entity records rather than on every play. The artwork bytes stay
in the artwork cache. Lyrics are keyed by track ID; YouTube metadata uses the
same track ID key.

### Precomputed statistics

`stats` contains the full statistics so JavaScript does not need to recalculate
them:

- `overview`: plays, total time, unique counts, days, averages, replay rate,
top-5 artist share, and first/last play times.
- `kpis`: display-ready label/value rows.
- `rankings.artists`, `rankings.albums`, `rankings.tracks`: ordered ID arrays.
- `repeats` and `repeatPlays`: repeated-track stats with per-track day counts.
- `days`, `heatmap`, `weekdays`, `hours`, `months`, and `durations`: chart data.
- `clients` and `clientSegments`: client totals and segments.
- `highlights`: display-ready highlight cards.

Artist, album, and track records also carry their own precomputed `plays`,
`time`, `share`, `timeShare`, `bar`, and 1-based `rank` (plus entity-specific
counts or first/last times). Days use `date`, `plays`, `time`, `artistCount`,
`trackCount`, `newArtistCount`, `newTrackCount`, `first`, `last`, `level`, and
`title`. Heatmap cells are `null` for empty cells or objects with `date`, `day`,
`plays`, `time`, `level`, and `title`. ISO times are strings, or `null` when
absent.

```bash
# Fetch once and write index.html plus cache.json and artwork/
../templates_builder/build/musicStats -out index.html -tz Africa/Cairo

# Regenerate from the cache with no AT Protocol requests
../templates_builder/build/musicStats -offline -cache cache.json -out index.html
```

Online runs also reuse the cache: freshly fetched plays inherit matching
external links and artwork metadata from the cached records, so only new names
and albums need to be resolved. In `-offline` mode the saved plays, time zone,
repo identity, live status record settings, and cached artwork are reused.
Artwork lookups and external link checks are disabled: only covers already on
disk and link answers already in the cache can appear. The page is still fully
rebuilt, including the live widget, which keeps polling the PDS in the browser.
Offline builds use the cache `syncedAt` time (falling back to `generatedAt`) as
the build time, so repeated offline builds from the same cache give the same
output.

## Live now-playing

The page includes a small widget that reads the repo's
`fm.teal.actor.status/self` record via
`com.atproto.repo.getRecord` on the resolved PDS, once every second. It shows
the current track, artists, release, and elapsed/duration progress. When the
record's `expiry` has passed it falls back to “Nothing playing right now”, and
it pauses polling while the tab is hidden.

The live card uses an artwork URL from the status record when one is present;
otherwise it falls back to the matching cover from the local artwork cache,
matched by album and artist and then by track. If neither exists, it keeps the
spinning record icon.

The widget uses an absolute PDS URL embedded at generation time, so it works
from `file://` as well. The PDS must send permissive CORS headers; the default
host (`porcini.us-east.host.bsky.network`) does. Use `-live=false` to omit the
widget and the script entirely, `-status-collection` / `-status-rkey` to point
at a different record.

## Artwork and dynamic theme

Covers are resolved once per album (or once per track for releases grouped as
singles) and stored under `<output dir>/artwork` by default. Files are named by
a hash of the album key, with metadata in `artwork/.cache.json`. Later runs
reuse anything already cached and make no lookup for it.

The provider order is:

1. YouTube thumbnail, for tracks imported from YouTube;
2. TheAudioDB (free key `123` works without registration);
3. Discogs, when `-discogs-token` is set;
4. iTunes;
5. Deezer;
6. Jellyfin, when both `-jellyfin-url` and `-jellyfin-api-key` are set, as the
   final fallback when the online sources have no cover.

Candidates are matched against the artist and album/track names before an image
is accepted. Artwork lookups run in parallel with `-workers` workers while
keeping the provider order above. Images that cannot be fetched or decoded are
remembered as missing for seven days so repeated runs stay fast;
`-artwork-refresh` forces those lookups again. `-try-missig-art` (alias `-try-missing-art`) forces those lookups
and skips covers already on disk, so only missing artwork is retried. Pass
`-artwork=false` to skip artwork entirely and emit a page without any images.

With `-dynamic-theme` (the default), each page and playlist reads the artwork
of the first title on that page that has one, and derives the accent,
background, surface, border, and chart colors from it. If that image cannot be
decoded, it moves to the next title with artwork; if nothing works, the default
teal palette is kept. This applies to the main page, year reviews, the play log,
and all playlist pages. Disable it with `-dynamic-theme=false`. The chosen track
is named in the footer.

Example with a local Jellyfin server:

```bash
JELLYFIN_URL=https://jellyfin.example.com \
JELLYFIN_API_KEY=... \
../templates_builder/build/musicStats -out index.html -tz Africa/Cairo
```

## Lyrics

With `-lyrics` (the default), the generator asks Jellyfin for the lyrics of the
top `-lyrics-top` tracks and builds a page-wide backdrop from them. If Jellyfin
is not configured, has no lyrics for a track, or fails, it falls back to
[LRCLIB](https://lrclib.net/docs); no API key is needed. Each of the
six most-played songs with lyrics gets its own column. A column keeps all of its
song's usable lines and repeats them at a steady rhythm, so short songs still
fill the page instead of leaving tall blank bands. The lines are stacked as
small horizontal, journal-style lines. The backdrop is absolutely positioned
over the whole document, so it scrolls with the page. Hovering or tapping a line
fades the other lines and brings that line and its track/artist forward. There
is no dictionary panel, translation, or fixed overlay.

Raw lyric lines are cached in `cache.json`, so `-offline` rebuilds the backdrop
without contacting Jellyfin or LRCLIB. Tracks without lyrics are skipped; use
`-lyrics-refresh` to retry them. Set `-lyrics=false` to leave the backdrop out.
When a year review is generated online, it fetches missing lyrics for that
year's top tracks through the same Jellyfin and LRCLIB path, then saves them to
the cache. This lets older review pages show lyric cards too.

## Last.fm links

With `-lastfm` (the default), artist, album, and track names link to
ListenBrainz first, then Discogs when a token is set, then MusicBrainz, and
finally Last.fm. Last.fm URLs use `https://www.last.fm/music/<artist>` for
artists, `https://www.last.fm/music/<artist>/<album>` for albums, and
`https://www.last.fm/music/<artist>/<album>/<track>` for tracks.

Checks are lazy: only names that are actually rendered are tested, each unique
URL is checked at most once, and the results are stored on the matching artist,
album, and track records in the JSON data cache. Link lookups run in parallel
with `-workers` workers. Shared provider rate limits are still kept. If a
provider is unavailable or Last.fm returns a rate limit or challenge, further
lookups to that source are skipped for the rest of the run while the other
sources are kept. Unresolved uncached names are also retried later instead of
being cached as missing. Each run limits online link lookups to a short time
budget, prioritizing the featured tables and recent plays; links already in the
cache stay available for skipped names. Later runs, including `-offline`, reuse
cached answers. `-lastfm-refresh` re-checks cached URLs.

Set `-lastfm-api-key` or `LASTFM_API_KEY` to use the official Last.fm API. The
API rejects some keys with `Pro Required`, and the public pages sometimes answer
automated requests with a challenge or rate-limit page; those responses are
treated as unknown and are not cached, so re-running can fill in more links
later. Without a key the program falls back to checking the public page. Use
`-lastfm=false` to skip linking entirely.

## Statistics

The page includes:

- total plays, listening time, unique artists/tracks/albums;
- days tracked, active days, averages, replay rate, top-5 concentration;
- top artists, albums, and tracks by plays, with listening time and share;
- complete ranked tables for every artist, album, and track;
- tracks played more than once on the same day, ranked by extra repeat plays;
- a per-year daily activity calendar heatmap with a year switcher;
- weekday and 24-hour distributions;
- monthly plays and listening time;
- track-duration buckets;
- submission-client share;
- a page-wide lyric backdrop, one column per song, drawn from the most-played tracks;
- highlights such as busiest day, peak hour, longest streak, longest gap,
  longest session, track/artist of the day, and longest/shortest track;
- recent plays, plus an optional separate play log page with search and year or artist filters.

The page templates live in `musicStats/` and are compiled into C headers by the `tt` compiler during the build. Record text is escaped by the C render helpers in `musicStats_render.c`.

## Notes on the numbers

- **Listening time** is the sum of the reported `duration` values, not measured
  playback time.
- Multi-artist records are credited to each artist; their duration is split
  evenly between the credited artists.
- Records with no release name are grouped as `Track name (single)`.
- Records with no artist are grouped as `Unknown artist`.
- Daily, weekday, hour, and month buckets use the time zone passed with `-tz`.
- The daily heatmap levels are relative to the busiest day in the range.
- **Repeat plays** count extra same-day plays after the first one, not total
  plays. A track played twice on each of three days has 3 repeat plays.

## Files

- `musicStats/template.html.tt` — main dashboard HTML/CSS template
- `musicStats/review_template.html.tt` — year-in-review page template
- `musicStats/log_template.html.tt` — play log page template
- `musicStats/playlist_template.html.tt`, `musicStats/playlist.css` — standalone playlist page template and stylesheet
- `flake.nix` — Nix package, app, dev shell, and formatter (at the repo root)
- `index.html` — generated main page
- `cache.json` — generated JSON data cache used by `-offline`
- `artwork/` — generated cover cache and `.cache.json`
- `playlists/`, `<year>/`, `log/` — generated playlists, year reviews, and play log

The generator sources live in `templates_builder/`:

```text
templates_builder/
├── common.h                   shared base types, helpers, and declarations
├── common_util.c              shared strings, time, paths, URLs, SHA-256, maps
├── common_json.c              shared JSON parser and string writer
├── common_image.c             shared stb_image theme and dominant-hue sampling
├── common_progress.c          shared progress bars with elapsed time and ETA
├── common_http.c              shared HTTP and shell helpers
├── common_atproto.c           shared AT Protocol identity and CAR helpers
├── common_atproto.h           shared AT Protocol types and declarations
├── musicStats.h               musicStats data model and declarations
├── musicStats_main.c          CLI, defaults, validation, and orchestration
├── musicStats_cache.c         JSON cache load/save and precomputed stats
├── musicStats_net.c           PDS play fetching, sorting, and artwork lookup
├── musicStats_media.c         external links, lyrics, genres, and word filtering
├── musicStats_stats.c         aggregation, statistics, heatmaps, and year reviews
├── musicStats_playlist.c      playlist pages, Daylist, year playlists, and symlinks
├── musicStats_export.c        Jellyfin export, matching, manifest, and filters
├── musicStats_render.c        template rendering, escaping, and atomic writes
├── musicStats_util.c          musicStats text, time, ID, and parallel helpers
├── musicStats_playlist_css.h  embedded playlist stylesheet
├── musicStats_words.h         common-word list for lyric word filtering
└── stb_image.h                vendored image decoder
```
