# moviesStats

Generate a self-contained watching-stats page from an [OpenShelf](https://opnshelf.xyz) AT Protocol repo.

The program reads six public collections from the repo's PDS, enriches the TMDB IDs with titles, posters, runtimes, and genres through the OpenShelf metadata API, caches everything in `cache.json`, and renders a static `index.html` with an embedded stylesheet and a small live-status script. Posters and the profile avatar are cached next to the page, so the finished page works offline and needs no JavaScript build step.

Default target: `did:plc:3bccblko4lpuzhhpootcbhqm` (`@anelgarhy.bsky.social`).

## What it reads

| Collection | Used for |
| --- | --- |
| `xyz.opnshelf.movie` | Movie watch records (`movieId`, `watchedAt`) |
| `xyz.opnshelf.episode` | Episode watch records (`showId`, `seasonNumber`, `episodeNumber`, `watchedAt`) |
| `xyz.opnshelf.rating` | Ratings for movies, shows, seasons, and episodes (1–10) |
| `xyz.opnshelf.list` | Named lists (Favorites, Watchlist, …) |
| `xyz.opnshelf.list.item` | Items inside each list (`mediaId`, `mediaType`, `listRkey`) |
| `xyz.opnshelf.follow` | Followed DIDs, resolved to handles |
| `xyz.opnshelf.profile` | Display name and avatar |

Records are fetched directly from the PDS with `com.atproto.repo.listRecords`, 100 records per page, following the cursor until every record has been read. Record fields that contain only a TMDB ID are resolved through `https://api.opnshelf.xyz`:

- `/movies/tmdb/{id}` for titles, runtimes, genres, and posters
- `/shows/tmdb/{id}` for show names and episode runtimes
- `/shows/tmdb/{id}/season/{n}` for episode names and runtimes

No TMDB API key is required; the public OpenShelf API proxies the metadata.

## What the page shows

- Movie and episode totals, unique titles, seasons, active days, re-watches, and estimated watch time
- A daily activity heatmap across the whole watch history, with a collapsible per-day breakdown
- Watches by month (last 24 months), year, weekday, and hour of day
- Recently watched movies and episodes, interleaved by `watchedAt`
- Most-watched shows, top movies, and a scrollable highest-rated list
- The ten most-watched artists (cast plus directors/creators), ranked by the number of distinct works watched
- Rating distribution (1–10) and the most-watched genres
- Named lists with their items (posters, titles, and type), plus followed accounts
- An optional full watch log
- A live badge that polls the PDS for the newest movie/episode record every 60 seconds
- A Gruvbox dark palette (mirroring `assets/style/colors/gruvbox.css`) whose accent is picked from the top poster's dominant hue, defaulting to yellow

All timestamps are rendered in the chosen time zone; daily buckets and hour-of-day charts use the same zone.

## Quick start

```sh
# Build from the repository root first
./templates_builder/build.sh

# Then run from moviesStats/
../templates_builder/build/moviesStats -out index.html
```

This fetches every record, resolves metadata, downloads posters into `artwork/`, writes `cache.json`, and renders `index.html`.

Subsequent runs reuse cached metadata and existing poster files. Use `-metadata-refresh` to re-fetch TMDB data and `-artwork-refresh` to retry posters that were previously marked missing.

### Offline rendering

```sh
../templates_builder/build/moviesStats -offline -out index.html
```

`-offline` renders entirely from `cache.json` and the existing `artwork/` directory. It does not contact the PDS or the metadata API. If `-tz` is not passed, the time zone stored in the cache is reused. Offline builds use the cache `synced_at` time as the build time, so repeated offline builds from the same cache give the same output.

## Flags

```text
-at string            AT-URI, e.g. at://did:plc:.../xyz.opnshelf.movie
-repo string          repo DID or handle (default did:plc:3bccblko4lpuzhhpootcbhqm)
-pds string           PDS base URL (resolved from the DID document when empty)
-api string           OpenShelf metadata API base URL (default https://api.opnshelf.xyz)
-out string           output HTML file (default index.html)
-tz string            IANA time zone for display and daily buckets (default Local)
-title string         page title
-top int              number of rows/cards in top lists (default 15)
-artists int          number of most-watched artists to show (default 10)
-recent int           number of recent watches to show (default 30)
-full-log             include every watch in a collapsible table
-max-records int      maximum records to fetch per collection (0 = all)
-timeout duration     per-request HTTP timeout (default 30s)
-quiet                suppress progress output
-version              print version and exit
-offline              render from the JSON cache without fetching records
-cache string         JSON data cache file (default <output dir>/cache.json)
-artwork              download and cache posters (default true)
-artwork-dir string   artwork cache directory (default <output dir>/artwork)
-artwork-refresh      re-check posters that were previously marked missing
-metadata-refresh     re-fetch every TMDB metadata record
-dynamic-theme        pick a Gruvbox accent from the top poster's dominant hue (default true)
```

Examples:

```sh
# Refresh everything and rebuild the page
../templates_builder/build/moviesStats -metadata-refresh -artwork-refresh -out index.html

# A smaller page for a different repo, fixed time zone, no poster downloads
../templates_builder/build/moviesStats \
  -repo did:plc:example \
  -tz Europe/Berlin \
  -top 10 -recent 20 \
  -artwork=false \
  -out /tmp/openshelf/index.html

# Render from the checked-in cache only
../templates_builder/build/moviesStats -offline -out index.html
```

## Cache and artwork

`cache.json` is deterministic JSON with:

- repo metadata (`did`, `handle`, `pds`, `tz`, `synced_at`, collection counts, artwork prefix)
- compact watch/rating/follow/list/list-item records
- one profile record with avatar blob CID and cached filename
- `movie_meta`, `show_meta`, `episode_meta` maps keyed by TMDB ID (or `show/season/episode`), including credited cast, directors, and creators for the artist ranking
- `season_checked` timestamps so seasons are not re-fetched on every run

The cache is written atomically. Poster files are named with a short SHA-256 key (`movie-<id>`, `show-<id>`) plus a `.jpg`/`.png`/`.webp` extension, and cached beside the page in `artwork/`. Avatar blobs are fetched from the PDS with `com.atproto.sync.getBlob`.

Metadata failures are non-fatal: the page still renders with fallback names such as `Movie 123`, and the failure count is reported on stderr. Missing metadata is retried after 7 days (or immediately with `-metadata-refresh`). Failed poster downloads are also retried after 7 days (or with `-artwork-refresh`).

## Build

```sh
# From the repository root
./templates_builder/build.sh
./templates_builder/build/moviesStats -out moviesStats/index.html
```

The HTML template lives in `moviesStats/template.html.tt` and is compiled into a C header by `templates_builder/tt.c` during the build. The generator is written in C under `templates_builder/moviesStats_*.c` and calls the `curl` command for HTTP requests.

With Nix (from the repository root):

```sh
nix build .#moviesStats
nix run .#moviesStats -- -out moviesStats/index.html
```

## Files

```text
moviesStats/
├── template.html.tt  page template (compiled with templates_builder/tt.c)
├── cache.json        generated compact data cache
├── artwork/          generated poster and avatar cache
├── index.html        generated page
└── README.md
```

The generator sources live in `templates_builder/`:

```text
templates_builder/
├── common.h               shared base types, helpers, and declarations
├── common_util.c          shared strings, time, paths, URLs, SHA-256, maps
├── common_json.c          shared JSON parser
├── common_image.c         shared stb_image theme and dominant-hue sampling
├── common_progress.c      shared progress bars with elapsed time and ETA
├── common_http.c          shared HTTP and shell helpers
├── common_atproto.c       shared AT Protocol identity and CAR helpers
├── common_atproto.h       shared AT Protocol types and declarations
├── moviesStats.h          moviesStats data model and declarations
├── moviesStats_main.c     CLI, defaults, validation, and orchestration
├── moviesStats_cache.c    cache load/save
├── moviesStats_net.c      HTTP, identity, records, metadata, artwork
├── moviesStats_stats.c    aggregation, charts, heatmaps, theme selection
├── moviesStats_render.c   template rendering and atomic page write
└── stb_image.h    vendored image decoder
```

## Notes

- The live badge polls the PDS directly from the browser. If the page is opened from `file://` and the browser blocks the request, the badge simply reports that the live check is unavailable; the rest of the page is static.
- Duplicate watch records are preserved and counted as re-watches. Ratings are de-duplicated to the newest record per media item when displayed.
- Records with an invalid or missing `watchedAt` fall back to `createdAt`; those are counted in the footer as estimated timestamps.
- Season `0` (specials) is supported and is fetched like any other season.
- The page has no external runtime dependencies. Poster URLs point at the local `artwork/` cache; TMDB links are only used for outbound “view on TMDB” links.
