package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"embed"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"html/template"
	"image"
	_ "image/gif"
	_ "image/jpeg"
	_ "image/png"
	"io"
	"math"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
	"unicode"
)

// -----------------------------------------------------------------------------
// CLI, fetching, aggregation, and rendering
// -----------------------------------------------------------------------------

//go:embed template.html playlist_template.html playlist.css
var templateFS embed.FS

const (
	appName             = "tealstats"
	appVersion          = "0.5.0"
	defaultRepo         = "did:plc:3bccblko4lpuzhhpootcbhqm"
	defaultCollection   = "fm.teal.feed.play"
	defaultStatusColl   = "fm.teal.actor.status"
	defaultStatusRKey   = "self"
	toolkitUseColl      = "click.croft.toolkit.use"
	rockskyScrobbleColl = "app.rocksky.scrobble"
	recordsPerPage      = 100
	defaultHTTPTimeout  = 30 * time.Second
	maxResponseBytes    = 16 << 20
	sessionGap          = 30 * time.Minute
)

type artistJSON struct {
	ArtistName string `json:"artistName"`
}

type recordValue struct {
	Artists               []artistJSON `json:"artists"`
	Duration              float64      `json:"duration"`
	TrackName             string       `json:"trackName"`
	PlayedTime            string       `json:"playedTime"`
	ReleaseName           string       `json:"releaseName"`
	SubmissionClientAgent string       `json:"submissionClientAgent"`
}

type listResponse struct {
	Records []struct {
		URI   string          `json:"uri"`
		CID   string          `json:"cid,omitempty"`
		Value json.RawMessage `json:"value"`
	} `json:"records"`
	Cursor string `json:"cursor"`
}

type didDocument struct {
	ID          string   `json:"id"`
	AlsoKnownAs []string `json:"alsoKnownAs"`
	Service     []struct {
		ID              string `json:"id"`
		Type            string `json:"type"`
		ServiceEndpoint string `json:"serviceEndpoint"`
	} `json:"service"`
}

type resolveHandleResponse struct {
	DID string `json:"did"`
}

type Play struct {
	URI          string    `json:"uri"`
	Track        string    `json:"track"`
	ArtistNames  []string  `json:"artistNames,omitempty"`
	ArtistCredit string    `json:"artistCredit"`
	Album        string    `json:"album"`   // grouping name; singles use "Track (single)"
	Release      string    `json:"release"` // actual release name, may be empty
	Duration     float64   `json:"duration"`
	Played       time.Time `json:"played"`
	Client       string    `json:"client,omitempty"`
	TrackKey     string    `json:"trackKey"`
	AlbumKey     string    `json:"albumKey"`
	// Source/import metadata (e.g. youtube/spotify import via toolkit/rocksky).
	Source    string `json:"source,omitempty"`    // e.g. "youtube", "spotify"
	SourceURL string `json:"sourceURL,omitempty"` // direct link to source (YouTube URL etc)

	// Filled in during generation and persisted in the JSON data cache, so an
	// offline run can rebuild the same links and artwork references.
	ArtistLastFM        string `json:"artistLastFM,omitempty"`
	AlbumLastFM         string `json:"albumLastFM,omitempty"`
	TrackLastFM         string `json:"trackLastFM,omitempty"`
	ArtistLastFMChecked bool   `json:"artistLastFMChecked,omitempty"`
	AlbumLastFMChecked  bool   `json:"albumLastFMChecked,omitempty"`
	TrackLastFMChecked  bool   `json:"trackLastFMChecked,omitempty"`
	ArtworkFile         string `json:"artworkFile,omitempty"`
	ArtworkSource       string `json:"artworkSource,omitempty"`
	ArtworkSourceURL    string `json:"artworkSourceURL,omitempty"`
}

type meta struct {
	Handle           string
	DID              string
	Collection       string
	ATURI            string
	PDS              string
	TZLabel          string
	GeneratedAt      time.Time
	RecordCount      int
	Skipped          int
	InvalidDurations int
	Live             bool
	StatusCollection string
	StatusRKey       string
}

func main() {
	loadDotEnv(".env")
	if len(os.Args) > 1 && os.Args[1] == "fix-durations" {
		os.Args = append([]string{os.Args[0]}, os.Args[2:]...)
		if err := runFixDurations(); err != nil {
			fmt.Fprintf(os.Stderr, "%s fix-durations: %v\n", appName, err)
			os.Exit(1)
		}
		return
	}
	if err := run(); err != nil {
		fmt.Fprintf(os.Stderr, "%s: %v\n", appName, err)
		os.Exit(1)
	}
}

func envOr(key, fallback string) string {
	if value := strings.TrimSpace(os.Getenv(key)); value != "" {
		return value
	}
	return fallback
}

func envFirst(keys ...string) string {
	for _, key := range keys {
		if value := strings.TrimSpace(os.Getenv(key)); value != "" {
			return value
		}
	}
	return ""
}

func loadDotEnv(path string) {
	data, err := os.ReadFile(path)
	if err != nil {
		return
	}
	for _, raw := range strings.Split(string(data), "\n") {
		line := strings.TrimSpace(raw)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		line = strings.TrimPrefix(line, "export ")
		key, value, ok := strings.Cut(line, "=")
		if !ok {
			continue
		}
		key = strings.TrimPrefix(strings.TrimSpace(key), "\ufeff")
		if key == "" {
			continue
		}
		if _, exists := os.LookupEnv(key); exists {
			continue
		}
		value = strings.TrimSpace(value)
		if len(value) >= 2 {
			first, last := value[0], value[len(value)-1]
			if (first == '"' && last == '"') || (first == '\'' && last == '\'') {
				value = value[1 : len(value)-1]
			}
		}
		_ = os.Setenv(key, value)
	}
}

func flagWasSet(name string) bool {
	set := false
	flag.Visit(func(f *flag.Flag) {
		if f.Name == name {
			set = true
		}
	})
	return set
}

// parseFlags accepts an optional leading "--" (common with `go run . -- ...`).
// The standard flag package would otherwise stop parsing at it and silently
// ignore every flag that follows.
func parseFlags() {
	args := os.Args[1:]
	if len(args) > 0 && args[0] == "--" {
		args = args[1:]
	}
	flag.CommandLine.Parse(args)
}

func run() error {
	var (
		atFlag      = flag.String("at", "", "AT-URI, e.g. at://did:plc:.../fm.teal.feed.play")
		repoFlag    = flag.String("repo", defaultRepo, "repo DID or handle")
		collFlag    = flag.String("collection", defaultCollection, "collection NSID")
		pdsFlag     = flag.String("pds", "", "PDS base URL (resolved from the DID document when empty)")
		outFlag     = flag.String("out", "index.html", "output HTML file")
		tzFlag      = flag.String("tz", "Local", "IANA time zone for display and daily buckets")
		titleFlag   = flag.String("title", "", "page title")
		topFlag     = flag.Int("top", 15, "number of rows in top lists")
		recentFlag  = flag.Int("recent", 30, "number of recent plays to show")
		fullLogFlag = flag.Bool("full-log", false, "include every play in a collapsible table")
		maxFlag     = flag.Int("max-records", 0, "maximum records to fetch (0 = all)")
		incremental = flag.Bool("incremental", true, "incremental fetch: stop at records already in the cache")
		fullFetch   = flag.Bool("full-fetch", false, "fetch the whole collection, ignoring the incremental cache shortcut")
		timeoutFlag = flag.Duration("timeout", defaultHTTPTimeout, "per-request HTTP timeout")
		quietFlag   = flag.Bool("quiet", false, "suppress progress output")
		versionFlag = flag.Bool("version", false, "print version and exit")
		liveFlag    = flag.Bool("live", true, "include the live now-playing widget (needs JavaScript)")
		statusColl  = flag.String("status-collection", defaultStatusColl, "now-playing status collection NSID")
		statusRKey  = flag.String("status-rkey", defaultStatusRKey, "now-playing status record key")

		offlineFlag   = flag.Bool("offline", false, "generate from the JSON cache without fetching the AT collection")
		cacheFlag     = flag.String("cache", "", "JSON data cache file (default: <output dir>/cache.json)")
		lastfmFlag    = flag.Bool("lastfm", true, "add links to matching Last.fm pages")
		lastfmAPIKey  = flag.String("lastfm-api-key", envFirst("LASTFM_API_KEY", "LASTFM_KEY"), "Last.fm API key, optional (env: LASTFM_API_KEY)")
		lastfmRefresh = flag.Bool("lastfm-refresh", false, "re-check every cached Last.fm link")

		artworkFlag    = flag.Bool("artwork", true, "fetch and cache album/track artwork")
		artworkDirFlag = flag.String("artwork-dir", "", "artwork cache directory (default: <output dir>/artwork)")
		artworkRefresh = flag.Bool("artwork-refresh", false, "re-check covers that were previously marked missing")
		tryMissigArt   = flag.Bool("try-missig-art", false, "retry only missing artwork now (alias: -try-missing-art)")
		tryMissingArt  = flag.Bool("try-missing-art", false, "alias of -try-missig-art")
		dynamicTheme   = flag.Bool("dynamic-theme", true, "infer page theme colors from the latest month's top track artwork")
		jellyfinURL    = flag.String("jellyfin-url", envOr("JELLYFIN_URL", ""), "Jellyfin base URL (env: JELLYFIN_URL)")
		jellyfinKey    = flag.String("jellyfin-api-key", envFirst("JELLYFIN_API_KEY", "JELLYFIN_TOKEN"), "Jellyfin API key (env: JELLYFIN_API_KEY)")
		lyricsFlag     = flag.Bool("lyrics", true, "build the lyric-line field from Jellyfin lyrics")
		lyricsTopFlag  = flag.Int("lyrics-top", 20, "number of top tracks to read lyrics from")
		lyricsRefresh  = flag.Bool("lyrics-refresh", false, "re-fetch cached lyrics")
		playlistsFlag  = flag.Bool("playlists", true, "generate static playlist pages under <output dir>/playlists")
		playlistsDirF  = flag.String("playlists-dir", "", "playlist output directory (default: <output dir>/playlists)")
		daylistRefresh = flag.Bool("daylist-refresh", false, "regenerate today's Daylist page and tracks.txt even if it already exists")
		daylistRebuild = flag.Bool("daylist-rebuild-all", false, "regenerate Daylists for every active historical date plus today")
		genreRefresh   = flag.Bool("genre-refresh", false, "re-check cached genre metadata")
		youtubeFlag    = flag.Bool("youtube", false, "look up YouTube-imported tracks with yt-dlp (URLs, durations, covers)")
		audioDBKey     = flag.String("audiodb-key", envOr("THEAUDIODB_API_KEY", "123"), "TheAudioDB API key (env: THEAUDIODB_API_KEY)")
		discogsToken   = flag.String("discogs-token", envOr("DISCOGS_TOKEN", ""), "Discogs API token, optional (env: DISCOGS_TOKEN)")
	)
	parseFlags()
	tryMissing := *tryMissigArt || *tryMissingArt

	if *versionFlag {
		fmt.Printf("%s %s\n", appName, appVersion)
		return nil
	}
	if tryMissing && *offlineFlag {
		return fmt.Errorf("-try-missig-art cannot be used with -offline")
	}
	if tryMissing && !*artworkFlag {
		return fmt.Errorf("-try-missig-art requires -artwork=true")
	}
	if tryMissing && !*quietFlag && (strings.TrimSpace(*jellyfinURL) == "" || strings.TrimSpace(*jellyfinKey) == "") {
		fmt.Fprintln(os.Stderr, "try-missig-art: Jellyfin is not configured; retrying with online sources only")
	}
	if *topFlag < 1 {
		return fmt.Errorf("-top must be at least 1")
	}
	if *recentFlag < 0 {
		return fmt.Errorf("-recent must be zero or greater")
	}
	if *maxFlag < 0 {
		return fmt.Errorf("-max-records must be zero or greater")
	}
	if *lyricsTopFlag < 1 {
		return fmt.Errorf("-lyrics-top must be at least 1")
	}
	if !*playlistsFlag && (*daylistRefresh || *daylistRebuild) {
		return fmt.Errorf("-daylist-refresh and -daylist-rebuild-all require -playlists=true")
	}
	if *timeoutFlag <= 0 {
		return fmt.Errorf("-timeout must be greater than zero")
	}
	cachePath := strings.TrimSpace(*cacheFlag)
	if cachePath == "" {
		cachePath = filepath.Join(filepath.Dir(*outFlag), "cache.json")
	}
	data, cacheErr := loadDataCache(cachePath)
	if cacheErr != nil {
		if *offlineFlag {
			return fmt.Errorf("load -cache %q: %w", cachePath, cacheErr)
		}
		data = emptyDataCache()
	}
	cachedPlays := data.Plays

	tzName := *tzFlag
	if *offlineFlag && !flagWasSet("tz") && strings.TrimSpace(data.Meta.TZ) != "" {
		tzName = data.Meta.TZ
	}
	loc, err := time.LoadLocation(tzName)
	if err != nil {
		return fmt.Errorf("invalid -tz %q: %w", tzName, err)
	}

	liveCollection := strings.TrimSpace(*statusColl)
	liveRKey := strings.TrimSpace(*statusRKey)
	if *offlineFlag {
		if !flagWasSet("status-collection") && data.Meta.StatusCollection != "" {
			liveCollection = data.Meta.StatusCollection
		}
		if !flagWasSet("status-rkey") && data.Meta.StatusRKey != "" {
			liveRKey = data.Meta.StatusRKey
		}
	}
	if *liveFlag && (liveCollection == "" || liveRKey == "") {
		return fmt.Errorf("-status-collection and -status-rkey must not be empty when -live is set")
	}

	ctx := context.Background()
	hc := newHTTPClient(*timeoutFlag)

	var (
		did              string
		handle           string
		pds              string
		collection       string
		plays            []Play
		skipped          int
		invalidDurations int
		toolkitInfo      ToolkitUseInfo
		rockskyItems     []RockskyScrobble
		ytMetaByAlbum    map[string]ytMeta
		terr             error
		rerr             error
	)
	if *offlineFlag {
		if strings.TrimSpace(data.Meta.DID) == "" || strings.TrimSpace(data.Meta.Collection) == "" {
			return fmt.Errorf("-offline cache %q has no repo metadata; run once without -offline first", cachePath)
		}
		did = data.Meta.DID
		handle = data.Meta.Handle
		pds = data.Meta.PDS
		collection = data.Meta.Collection
		plays = data.Plays
		skipped = data.Meta.Skipped
		invalidDurations = data.Meta.InvalidDurations
		if !*quietFlag {
			fmt.Fprintf(os.Stderr, "using %d cached plays from %s (synced %s)\n", len(plays), cachePath, data.Meta.SyncedAt.Format(time.RFC3339))
		}
	} else {
		repo := *repoFlag
		collection = *collFlag
		if strings.TrimSpace(*atFlag) != "" {
			var err error
			repo, collection, err = parseATURI(*atFlag)
			if err != nil {
				return err
			}
		}
		repo = strings.TrimSpace(repo)
		collection = strings.TrimSpace(collection)
		if repo == "" || collection == "" {
			return fmt.Errorf("repo and collection must not be empty")
		}

		var err error
		did, handle, pds, err = resolveIdentity(ctx, hc, repo, *pdsFlag)
		if err != nil {
			return err
		}
		if !*quietFlag {
			fmt.Fprintf(os.Stderr, "using PDS %s\n", pds)
		}

		useIncremental := *incremental && !*fullFetch && cacheErr == nil &&
			data.Version == dataCacheVersion && len(cachedPlays) > 0 &&
			strings.EqualFold(data.Meta.DID, did) && data.Meta.Collection == collection
		if useIncremental && !*quietFlag {
			fmt.Fprintf(os.Stderr, "incremental fetch: using %d cached plays from %s (synced %s)\n", len(cachedPlays), cachePath, data.Meta.SyncedAt.Format(time.RFC3339))
		} else if *incremental && !*fullFetch && !*quietFlag {
			fmt.Fprintln(os.Stderr, "incremental fetch unavailable for this cache; fetching the full collection")
		}
		var stopAt map[string]struct{}
		if useIncremental {
			stopAt = make(map[string]struct{}, len(cachedPlays))
			for _, p := range cachedPlays {
				if p.URI != "" {
					stopAt[p.URI] = struct{}{}
				}
			}
		}

		fetched, fetchedSkipped, fetchedInvalid, err := fetchPlays(ctx, hc, pds, did, collection, *maxFlag, *quietFlag, stopAt)
		if err != nil {
			return err
		}
		mergeCachedMetadata(fetched, cachedPlays)
		if useIncremental {
			plays = mergeIncrementalPlays(cachedPlays, fetched)
			skipped = fetchedSkipped + data.Meta.Skipped
			invalidDurations = fetchedInvalid + data.Meta.InvalidDurations
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "incremental fetch: %d new records, %d total plays\n", len(fetched), len(plays))
			}
		} else {
			plays = fetched
			skipped = fetchedSkipped
			invalidDurations = fetchedInvalid
		}

		// Fetch toolkit.use (import mode) and rocksky.scrobble (imported items) from the same repo.
		toolkitInfo, terr = fetchToolkitUse(ctx, hc, pds, did, *quietFlag)
		if terr != nil && !*quietFlag {
			fmt.Fprintf(os.Stderr, "toolkit.use: %v\n", terr)
		}
		rockskyItems, rerr = fetchRockskyScrobbles(ctx, hc, pds, did, *quietFlag)
		if rerr != nil && !*quietFlag {
			fmt.Fprintf(os.Stderr, "rocksky.scrobble: %v\n", rerr)
		}
		if len(rockskyItems) > 0 && strings.TrimSpace(toolkitInfo.Mode) != "" {
			markImportedPlays(plays, rockskyItems, toolkitInfo.Mode)
		}
		// For youtube-imported items, use yt-dlp only for tracks not already cached.
		if *youtubeFlag && strings.EqualFold(toolkitInfo.Mode, "youtube") {
			if data.YouTube == nil {
				data.YouTube = map[string]ytMeta{}
			}
			ytMetaByAlbum = enrichYouTubePlays(ctx, plays, data.YouTube, *quietFlag)
		}

		data.Meta = cacheMeta{
			Handle:               handle,
			DID:                  did,
			Collection:           collection,
			PDS:                  pds,
			TZ:                   tzName,
			RecordCount:          len(plays),
			Skipped:              skipped,
			InvalidDurations:     invalidDurations,
			StatusCollection:     liveCollection,
			StatusRKey:           liveRKey,
			SyncedAt:             time.Now(),
			ToolkitMode:          toolkitInfo.Mode,
			ToolkitImported:      toolkitInfo.RecordsImported,
			RockskyScrobbleCount: len(rockskyItems),
		}
		data.Plays = plays
	}

	now := time.Now()
	zoneName, offset := now.In(loc).Zone()
	m := meta{
		Handle:           handle,
		DID:              did,
		Collection:       collection,
		ATURI:            "at://" + did + "/" + collection,
		PDS:              pds,
		TZLabel:          fmt.Sprintf("%s (UTC%s)", zoneName, formatOffset(offset)),
		GeneratedAt:      now,
		RecordCount:      len(plays),
		Skipped:          skipped,
		InvalidDurations: invalidDurations,
		Live:             *liveFlag,
		StatusCollection: liveCollection,
		StatusRKey:       liveRKey,
	}

	page := buildPage(plays, m, *topFlag, *recentFlag, *fullLogFlag, loc, *titleFlag)
	var (
		lastfmLinks    map[string]string
		lastfmKnown    map[string]bool
		artworkEntries map[string]artworkEntry
		lyricsEntries  = data.Lyrics
		genreEntries   = data.Genres
	)
	outDir := filepath.Dir(*outFlag)
	artDir := strings.TrimSpace(*artworkDirFlag)
	if artDir == "" {
		artDir = filepath.Join(outDir, "artwork")
	}
	if *artworkFlag && !page.Empty {
		absOutDir, err := filepath.Abs(outDir)
		if err != nil {
			absOutDir = outDir
		}
		absArtDir, err := filepath.Abs(artDir)
		if err != nil {
			absArtDir = artDir
		}
		cfg := artworkConfig{
			Dir:          absArtDir,
			Prefix:       artworkPrefix(absOutDir, absArtDir),
			JellyfinURL:  *jellyfinURL,
			JellyfinKey:  *jellyfinKey,
			AudioDBKey:   *audioDBKey,
			DiscogsToken: *discogsToken,
			YouTube:      ytMetaByAlbum,
			Refresh:      (*artworkRefresh || tryMissing) && !*offlineFlag,
			OnlyMissing:  tryMissing,
			Offline:      *offlineFlag,
			RetryAfter:   7 * 24 * time.Hour,
			Quiet:        *quietFlag,
		}
		result, err := resolveArtwork(ctx, hc, cfg, plays)
		if err != nil {
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "artwork: %v\n", err)
			}
		} else {
			applyArtwork(&page, result)
			storeArtworkMetadata(plays, result.Entries)
			artworkEntries = result.Entries
			if *dynamicTheme {
				applyArtworkTheme(&page, result, plays)
			}
		}
	}
	if *lyricsFlag && !page.Empty {
		cfg := lyricsConfig{
			JellyfinURL: *jellyfinURL,
			JellyfinKey: *jellyfinKey,
			TopN:        *lyricsTopFlag,
			Offline:     *offlineFlag,
			Refresh:     *lyricsRefresh && !*offlineFlag,
			Quiet:       *quietFlag,
		}
		result, err := resolveLyrics(ctx, hc, cfg, plays, data.Lyrics)
		if err != nil {
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "lyrics: %v\n", err)
			}
		} else {
			applyLyrics(&page, result)
			lyricsEntries = result.Entries
			if !*quietFlag && len(result.Songs) > 0 {
				shown := 0
				for _, song := range result.Songs {
					shown += len(song.Lines)
				}
				fmt.Fprintf(os.Stderr, "lyrics: %d distinct lines from %d songs across %d plays (%d shown in %d columns)\n",
					result.Distinct, result.Tracks, result.Plays, shown, len(result.Songs))
			}
		}
	}
	if *lastfmFlag && !page.Empty {
		known := map[string]bool{}
		for u, exists := range data.Known {
			known[u] = exists
		}
		for u, exists := range cachedLastFMLinks(plays) {
			if _, ok := known[u]; !ok || exists {
				known[u] = exists
			}
		}
		cfg := lastfmConfig{
			APIKey:      strings.TrimSpace(*lastfmAPIKey),
			Known:       known,
			CachedLinks: cachedLastFMLinkMap(plays),
			Offline:     *offlineFlag,
			Refresh:     *lastfmRefresh && !*offlineFlag,
			Quiet:       *quietFlag,
		}
		result, err := resolveLastFM(ctx, hc, cfg, &page)
		if err != nil {
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "lastfm: %v\n", err)
			}
		} else {
			applyLastFM(&page, result, cachePath)
			lastfmLinks = result.Links
			lastfmKnown = known
		}
	}
	if *playlistsFlag && !page.Empty {
		gcfg := genreConfig{
			JellyfinURL: *jellyfinURL,
			JellyfinKey: *jellyfinKey,
			AudioDBKey:  *audioDBKey,
			Offline:     *offlineFlag,
			Refresh:     *genreRefresh && !*offlineFlag,
			Quiet:       *quietFlag,
		}
		gres, gerr := resolveGenres(ctx, hc, gcfg, plays, data.Genres)
		if gerr != nil {
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "genres: %v\n", gerr)
			}
		} else {
			genreEntries = gres.Entries
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "genres: %d tracks (%d cached, %d Jellyfin, %d fallback, %d missing)\n",
					gres.Total, gres.Cached, gres.Jellyfin, gres.Fallback, gres.Missing)
			}
		}
	}
	if genreEntries == nil {
		genreEntries = newGenreCache()
	}
	if !*offlineFlag {
		data = buildCache(data.Meta, plays, lastfmLinks, lastfmKnown, artworkEntries, data)
		data.Lyrics = lyricsEntries
		data.Genres = genreEntries
		if err := saveDataCache(cachePath, data); err != nil {
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "cache: %v\n", err)
			}
		}
	}
	if *playlistsFlag && !page.Empty {
		playlistsDir := strings.TrimSpace(*playlistsDirF)
		if playlistsDir == "" {
			playlistsDir = filepath.Join(outDir, "playlists")
		}
		pres, perr := generatePlaylists(plays, playlistConfig{
			OutputPath:     *outFlag,
			Dir:            playlistsDir,
			ArtworkDir:     artDir,
			Loc:            loc,
			Now:            now,
			RefreshToday:   *daylistRefresh,
			RebuildAll:     *daylistRebuild,
			Genres:         genreEntries,
			ArtworkEntries: artworkEntries,
			LastFMLinks:    page.LastFMLinks,
		})
		if perr != nil {
			return perr
		}
		page.PlaylistsEnabled = true
		page.Playlists = pres.Summaries
		page.GenrePlaylists = pres.GenrePlaylists
		page.DaylistArchive = pres.DaylistArchive
		if !*quietFlag {
			fmt.Fprintf(os.Stderr, "wrote playlists under %s (%d playlists, %d genre mixes)\n",
				pres.DirLabel, len(pres.Summaries), len(pres.GenrePlaylists))
		}
	}
	if err := writePage(*outFlag, page); err != nil {
		return err
	}
	if !*quietFlag {
		fmt.Fprintf(os.Stderr, "wrote %s (%d plays)\n", *outFlag, len(plays))
	}
	return nil
}

func parseATURI(raw string) (repo, collection string, err error) {
	raw = strings.TrimSpace(raw)
	if !strings.HasPrefix(raw, "at://") {
		return "", "", fmt.Errorf("invalid AT-URI %q: must start with at://", raw)
	}
	rest := strings.TrimPrefix(raw, "at://")
	parts := strings.Split(rest, "/")
	if len(parts) < 2 || strings.TrimSpace(parts[0]) == "" || strings.TrimSpace(parts[1]) == "" {
		return "", "", fmt.Errorf("invalid AT-URI %q: expected at://repo/collection", raw)
	}
	return strings.TrimSpace(parts[0]), strings.TrimSpace(parts[1]), nil
}

func resolveIdentity(ctx context.Context, hc *httpClient, repo, pdsOverride string) (did, handle, pds string, err error) {
	repo = strings.TrimPrefix(strings.TrimSpace(repo), "@")
	if repo == "" {
		return "", "", "", fmt.Errorf("empty repo")
	}
	pdsOverride = strings.TrimRight(strings.TrimSpace(pdsOverride), "/")

	if strings.HasPrefix(repo, "did:") {
		did = repo
	} else {
		handle = repo
		did, err = resolveHandle(ctx, hc, handle)
		if err != nil {
			return "", "", "", err
		}
	}

	doc, docErr := fetchDIDDocument(ctx, hc, did)
	if docErr != nil {
		if pdsOverride == "" {
			return "", "", "", fmt.Errorf("resolve DID document for %s: %w", did, docErr)
		}
		return did, handle, pdsOverride, nil
	}
	if handle == "" {
		for _, aka := range doc.AlsoKnownAs {
			if strings.HasPrefix(aka, "at://") {
				handle = strings.TrimPrefix(aka, "at://")
				break
			}
		}
	}
	if pdsOverride != "" {
		return did, handle, pdsOverride, nil
	}
	pds = findPDS(doc)
	if pds == "" {
		return "", "", "", fmt.Errorf("DID document for %s has no atproto PDS service", did)
	}
	return did, handle, strings.TrimRight(pds, "/"), nil
}

func resolveHandle(ctx context.Context, hc *httpClient, handle string) (string, error) {
	candidates := []string{
		"https://public.api.bsky.app/xrpc/com.atproto.identity.resolveHandle",
		"https://bsky.social/xrpc/com.atproto.identity.resolveHandle",
	}
	var lastErr error
	for _, base := range candidates {
		u, _ := url.Parse(base)
		q := u.Query()
		q.Set("handle", handle)
		u.RawQuery = q.Encode()
		var out resolveHandleResponse
		if err := hc.getJSON(ctx, u.String(), &out); err != nil {
			lastErr = err
			continue
		}
		if strings.HasPrefix(out.DID, "did:") {
			return out.DID, nil
		}
		lastErr = fmt.Errorf("unexpected DID %q", out.DID)
	}
	return "", fmt.Errorf("resolve handle %q: %w", handle, lastErr)
}

func fetchDIDDocument(ctx context.Context, hc *httpClient, did string) (*didDocument, error) {
	var u string
	switch {
	case strings.HasPrefix(did, "did:plc:"):
		u = "https://plc.directory/" + url.PathEscape(did)
	case strings.HasPrefix(did, "did:web:"):
		host := strings.TrimPrefix(did, "did:web:")
		if host == "" || strings.ContainsAny(host, "/?#") {
			return nil, fmt.Errorf("unsupported did:web identifier %q", did)
		}
		u = "https://" + host + "/.well-known/did.json"
	default:
		return nil, fmt.Errorf("unsupported DID method in %q", did)
	}
	var doc didDocument
	if err := hc.getJSON(ctx, u, &doc); err != nil {
		return nil, err
	}
	return &doc, nil
}

func findPDS(doc *didDocument) string {
	var fallback string
	for _, svc := range doc.Service {
		if strings.HasSuffix(svc.ID, "#atproto_pds") || svc.Type == "AtprotoPersonalDataServer" {
			if svc.ServiceEndpoint != "" {
				return svc.ServiceEndpoint
			}
			fallback = svc.ServiceEndpoint
		}
	}
	return fallback
}

func formatOffset(offset int) string {
	sign := "+"
	if offset < 0 {
		sign = "-"
		offset = -offset
	}
	return fmt.Sprintf("%s%02d:%02d", sign, offset/3600, (offset%3600)/60)
}

type toolkitUseValue struct {
	Tool struct {
		Mode            string `json:"mode"`
		Type            string `json:"$type"`
		RecordsImported int    `json:"recordsImported"`
	} `json:"tool"`
	Type      string `json:"$type"`
	CreatedAt string `json:"createdAt"`
}

type ToolkitUseInfo struct {
	Mode            string
	RecordsImported int
	Raw             []toolkitUseValue
}

type rockskyScrobbleValue struct {
	Type        string  `json:"$type"`
	Album       string  `json:"album"`
	Title       string  `json:"title"`
	Artist      string  `json:"artist"`
	Duration    float64 `json:"duration"`
	CreatedAt   string  `json:"createdAt"`
	AlbumArtist string  `json:"albumArtist"`
}

type RockskyScrobble struct {
	URI   string
	Value rockskyScrobbleValue
}

func fetchToolkitUse(ctx context.Context, hc *httpClient, pds, repo string, quiet bool) (ToolkitUseInfo, error) {
	base := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.repo.listRecords"
	var info ToolkitUseInfo
	cursor := ""
	for {
		q := url.Values{}
		q.Set("repo", repo)
		q.Set("collection", toolkitUseColl)
		q.Set("limit", strconv.Itoa(recordsPerPage))
		if cursor != "" {
			q.Set("cursor", cursor)
		}
		var resp listResponse
		if err := hc.getJSON(ctx, base+"?"+q.Encode(), &resp); err != nil {
			// collection may not exist; treat as empty
			var ae *apiError
			if errors.As(err, &ae) && (ae.Status == 400 || ae.Status == 404) {
				return info, nil
			}
			return info, err
		}
		for _, rec := range resp.Records {
			var v toolkitUseValue
			if err := json.Unmarshal(rec.Value, &v); err != nil {
				continue
			}
			info.Raw = append(info.Raw, v)
		}
		if resp.Cursor == "" || resp.Cursor == cursor || len(resp.Records) == 0 {
			break
		}
		cursor = resp.Cursor
	}
	// Pick the newest record that declares a mode. listRecords is newest-first,
	// but we compare createdAt to be safe.
	newest := ""
	for _, v := range info.Raw {
		if strings.TrimSpace(v.Tool.Mode) == "" {
			continue
		}
		if v.CreatedAt >= newest {
			newest = v.CreatedAt
			info.Mode = strings.TrimSpace(v.Tool.Mode)
			info.RecordsImported = v.Tool.RecordsImported
		}
	}
	if !quiet && len(info.Raw) > 0 {
		fmt.Fprintf(os.Stderr, "toolkit.use: mode=%s imported=%d records=%d\n", info.Mode, info.RecordsImported, len(info.Raw))
	}
	return info, nil
}

func fetchRockskyScrobbles(ctx context.Context, hc *httpClient, pds, repo string, quiet bool) ([]RockskyScrobble, error) {
	base := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.repo.listRecords"
	var out []RockskyScrobble
	cursor := ""
	for {
		q := url.Values{}
		q.Set("repo", repo)
		q.Set("collection", rockskyScrobbleColl)
		q.Set("limit", strconv.Itoa(recordsPerPage))
		if cursor != "" {
			q.Set("cursor", cursor)
		}
		var resp listResponse
		if err := hc.getJSON(ctx, base+"?"+q.Encode(), &resp); err != nil {
			var ae *apiError
			if errors.As(err, &ae) && (ae.Status == 400 || ae.Status == 404) {
				return nil, nil
			}
			return nil, err
		}
		for _, rec := range resp.Records {
			var v rockskyScrobbleValue
			if err := json.Unmarshal(rec.Value, &v); err != nil {
				continue
			}
			out = append(out, RockskyScrobble{URI: rec.URI, Value: v})
		}
		if !quiet && len(resp.Records) > 0 && (len(out)%500 == 0) {
			fmt.Fprintf(os.Stderr, "rocksky.scrobble: fetched %d...\n", len(out))
		}
		if resp.Cursor == "" || resp.Cursor == cursor || len(resp.Records) == 0 {
			break
		}
		cursor = resp.Cursor
	}
	if !quiet {
		fmt.Fprintf(os.Stderr, "rocksky.scrobble: %d records\n", len(out))
	}
	return out, nil
}

func normMatch(s string) string {
	s = strings.ToLower(cleanSpace(s))
	var b strings.Builder
	for _, r := range s {
		if unicode.IsLetter(r) || unicode.IsDigit(r) {
			b.WriteRune(r)
		}
	}
	return b.String()
}

// markImportedPlays matches teal plays against rocksky scrobbles and tags them with source/mode.
// This is best-effort (title + artist normalized match). The raw scrobble list is the set of
// imported items; the toolkit.use mode tells us where they came from (youtube/spotify).
func markImportedPlays(plays []Play, scrobbles []RockskyScrobble, mode string) {
	if len(scrobbles) == 0 || mode == "" {
		return
	}
	type key struct{ t, a string }
	idx := map[key]RockskyScrobble{}
	for _, sc := range scrobbles {
		t := normMatch(sc.Value.Title)
		if t == "" {
			continue
		}
		artists := []string{sc.Value.Artist, sc.Value.AlbumArtist}
		for _, a := range artists {
			a = normMatch(a)
			if a == "" {
				continue
			}
			idx[key{t: t, a: a}] = sc
		}
	}
	for i := range plays {
		p := &plays[i]
		t := normMatch(p.Track)
		if t == "" {
			continue
		}
		candidates := make([]string, 0, len(p.ArtistNames)+2)
		candidates = append(candidates, normMatch(p.ArtistCredit))
		for _, name := range p.ArtistNames {
			candidates = append(candidates, normMatch(name))
		}
		var sc RockskyScrobble
		found := false
		for _, a := range candidates {
			if a == "" {
				continue
			}
			if sc, found = idx[key{t: t, a: a}]; found {
				break
			}
		}
		if !found {
			continue
		}
		p.Source = mode
		// If the play has no duration but the imported item does, borrow it.
		if p.Duration <= 0 && sc.Value.Duration > 0 {
			p.Duration = sc.Value.Duration
		}
	}
}

type ytMeta struct {
	URL       string    `json:"webpage_url,omitempty"`
	Thumb     string    `json:"thumbnail,omitempty"`
	Duration  float64   `json:"duration,omitempty"`
	ID        string    `json:"id,omitempty"`
	Missing   bool      `json:"missing,omitempty"`
	Error     string    `json:"error,omitempty"`
	CheckedAt time.Time `json:"checked_at,omitempty"`
}

func ytDlpLookup(ctx context.Context, track, artist string) (ytMeta, error) {
	query := fmt.Sprintf("ytsearch1:%s %s", track, artist)
	cmd := execCommandContext(ctx, "yt-dlp", "--no-playlist", "--skip-download", "--dump-json", "--no-warnings", query)
	out, err := cmd.Output()
	if err != nil {
		return ytMeta{}, err
	}
	var m ytMeta
	if err := json.Unmarshal(bytes.TrimSpace(out), &m); err != nil {
		// sometimes yt-dlp prints warnings before json; try last line
		lines := bytes.Split(bytes.TrimSpace(out), []byte("\n"))
		if len(lines) > 0 {
			if err2 := json.Unmarshal(lines[len(lines)-1], &m); err2 == nil {
				return m, nil
			}
		}
		return ytMeta{}, err
	}
	return m, nil
}

// execCommandContext is a small wrapper to allow testing; uses exec.CommandContext.
func execCommandContext(ctx context.Context, name string, args ...string) *exec.Cmd {
	return exec.CommandContext(ctx, name, args...)
}

// enrichYouTubePlays tags YouTube-imported plays with their source URL, duration,
// and thumbnail. Lookup results are kept in the data cache, so yt-dlp only runs
// for track keys that have not been seen before (including failed lookups).
func enrichYouTubePlays(ctx context.Context, plays []Play, cache map[string]ytMeta, quiet bool) map[string]ytMeta {
	if cache == nil {
		cache = map[string]ytMeta{}
	}
	byAlbum := map[string]ytMeta{}
	lookups := 0
	for i := range plays {
		p := &plays[i]
		if !strings.EqualFold(p.Source, "youtube") {
			continue
		}

		m, found := cache[p.TrackKey]
		if !found && strings.TrimSpace(p.SourceURL) != "" {
			// Caches written before the yt-dlp cache existed already carry the
			// result on the play. Seed from them instead of looking up again.
			m = ytMeta{URL: p.SourceURL, Duration: p.Duration, CheckedAt: time.Now()}
			if strings.EqualFold(p.ArtworkSource, "YouTube") {
				m.Thumb = p.ArtworkSourceURL
			}
			cache[p.TrackKey] = m
			found = true
		}
		if !found {
			if ctx.Err() != nil {
				break
			}
			looked, err := ytDlpLookup(ctx, p.Track, p.ArtistCredit)
			lookups++
			if err != nil {
				m = ytMeta{Missing: true, Error: err.Error(), CheckedAt: time.Now()}
				if !quiet {
					fmt.Fprintf(os.Stderr, "yt-dlp: %s — %s: %v\n", p.Track, p.ArtistCredit, err)
				}
			} else {
				looked.CheckedAt = time.Now()
				m = looked
				if !quiet && lookups%10 == 0 {
					fmt.Fprintf(os.Stderr, "yt-dlp: looked up %d tracks...\n", lookups)
				}
			}
			cache[p.TrackKey] = m
		}
		if m.Missing || strings.TrimSpace(m.URL) == "" {
			continue
		}
		if strings.TrimSpace(p.SourceURL) == "" {
			p.SourceURL = m.URL
		}
		if p.Duration <= 0 && m.Duration > 0 {
			p.Duration = m.Duration
		}
		byAlbum[p.AlbumKey] = m
	}
	if !quiet && lookups > 0 {
		fmt.Fprintf(os.Stderr, "yt-dlp: %d new lookups\n", lookups)
	}
	return byAlbum
}

func fetchPlays(ctx context.Context, hc *httpClient, pds, repo, collection string, maxRecords int, quiet bool, stopAt map[string]struct{}) ([]Play, int, int, error) {
	base := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.repo.listRecords"
	var (
		plays            []Play
		cursor           string
		skipped          int
		invalidDurations int
		seen             = map[string]struct{}{}
	)

outer:
	for page := 0; ; page++ {
		q := url.Values{}
		q.Set("repo", repo)
		q.Set("collection", collection)
		q.Set("limit", strconv.Itoa(recordsPerPage))
		if cursor != "" {
			q.Set("cursor", cursor)
		}

		var resp listResponse
		if err := hc.getJSON(ctx, base+"?"+q.Encode(), &resp); err != nil {
			return nil, skipped, invalidDurations, err
		}
		if len(resp.Records) == 0 {
			break
		}

		for _, rec := range resp.Records {
			if rec.URI != "" {
				if stopAt != nil {
					if _, ok := stopAt[rec.URI]; ok {
						if !quiet {
							fmt.Fprintf(os.Stderr, "incremental fetch: reached cached record after %d new records\n", len(plays))
						}
						break outer
					}
				}
				if _, ok := seen[rec.URI]; ok {
					continue
				}
				seen[rec.URI] = struct{}{}
			}

			var value recordValue
			if err := json.Unmarshal(rec.Value, &value); err != nil {
				skipped++
				continue
			}
			played, err := time.Parse(time.RFC3339Nano, strings.TrimSpace(value.PlayedTime))
			if err != nil {
				skipped++
				continue
			}

			duration := value.Duration
			if duration <= 0 || duration > 86400 {
				invalidDurations++
				duration = 0
			}
			artists := cleanArtists(value.Artists)
			track := cleanSpace(value.TrackName)
			if track == "" {
				track = "(untitled)"
			}
			release := cleanSpace(value.ReleaseName)
			album := release
			if album == "" {
				album = track + " (single)"
			}
			client := cleanSpace(value.SubmissionClientAgent)
			if client == "" {
				client = "Unknown client"
			}
			credit := joinArtists(artists)

			plays = append(plays, Play{
				URI:          rec.URI,
				Track:        track,
				ArtistNames:  artists,
				ArtistCredit: credit,
				Album:        album,
				Release:      release,
				Duration:     duration,
				Played:       played,
				Client:       client,
				TrackKey:     strings.ToLower(track) + "\x00" + strings.ToLower(credit),
				AlbumKey:     strings.ToLower(album) + "\x00" + strings.ToLower(credit),
			})
			if maxRecords > 0 && len(plays) >= maxRecords {
				break outer
			}
		}

		if !quiet && (page%5 == 0 || len(resp.Records) < recordsPerPage) {
			fmt.Fprintf(os.Stderr, "fetched %d records...\n", len(plays))
		}
		if maxRecords > 0 && len(plays) >= maxRecords {
			break
		}
		if resp.Cursor == "" || resp.Cursor == cursor {
			break
		}
		cursor = resp.Cursor
	}

	sort.SliceStable(plays, func(i, j int) bool {
		return plays[i].Played.Before(plays[j].Played)
	})
	return plays, skipped, invalidDurations, nil
}

func cleanSpace(s string) string {
	return strings.Join(strings.Fields(strings.TrimSpace(s)), " ")
}

func cleanArtists(in []artistJSON) []string {
	out := make([]string, 0, len(in))
	seen := map[string]struct{}{}
	for _, a := range in {
		name := cleanSpace(a.ArtistName)
		if name == "" {
			continue
		}
		key := strings.ToLower(name)
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		out = append(out, name)
	}
	if len(out) == 0 {
		return []string{"Unknown artist"}
	}
	return out
}

func joinArtists(artists []string) string {
	switch len(artists) {
	case 0:
		return "Unknown artist"
	case 1:
		return artists[0]
	case 2:
		return artists[0] + " & " + artists[1]
	default:
		return strings.Join(artists[:len(artists)-1], ", ") + " & " + artists[len(artists)-1]
	}
}

type httpClient struct {
	client *http.Client
}

func newHTTPClient(timeout time.Duration) *httpClient {
	return &httpClient{
		client: &http.Client{Timeout: timeout},
	}
}

type apiError struct {
	Status  int
	Name    string
	Message string
}

func (e *apiError) Error() string {
	if e.Message != "" {
		return fmt.Sprintf("HTTP %d: %s: %s", e.Status, e.Name, e.Message)
	}
	if e.Name != "" {
		return fmt.Sprintf("HTTP %d: %s", e.Status, e.Name)
	}
	return fmt.Sprintf("HTTP %d", e.Status)
}

func (hc *httpClient) getJSON(ctx context.Context, rawURL string, out any) error {
	return hc.getJSONHeaders(ctx, rawURL, nil, out)
}

func (hc *httpClient) getJSONHeaders(ctx context.Context, rawURL string, headers map[string]string, out any) error {
	body, _, err := hc.fetch(ctx, rawURL, "application/json", headers)
	if err != nil {
		return err
	}
	if err := json.Unmarshal(body, out); err != nil {
		return fmt.Errorf("decode %s: %w (response: %s)", rawURL, err, bodySnippet(body))
	}
	return nil
}

func (hc *httpClient) getBytes(ctx context.Context, rawURL string, headers map[string]string) ([]byte, http.Header, error) {
	return hc.fetch(ctx, rawURL, "image/*,*/*;q=0.8", headers)
}

func (hc *httpClient) fetch(ctx context.Context, rawURL, accept string, headers map[string]string) ([]byte, http.Header, error) {
	const attempts = 4
	var lastErr error
	var retryAfter time.Duration

	for attempt := 0; attempt < attempts; attempt++ {
		if attempt > 0 {
			delay := time.Duration(1<<uint(attempt-1)) * time.Second
			if retryAfter > 0 {
				delay = retryAfter
			}
			if delay > 15*time.Second {
				delay = 15 * time.Second
			}
			if err := sleepContext(ctx, delay); err != nil {
				return nil, nil, err
			}
		}
		retryAfter = 0

		req, err := http.NewRequestWithContext(ctx, http.MethodGet, rawURL, nil)
		if err != nil {
			return nil, nil, err
		}
		if accept != "" {
			req.Header.Set("Accept", accept)
		}
		req.Header.Set("User-Agent", appName+"/"+appVersion)
		for k, v := range headers {
			req.Header.Set(k, v)
		}

		resp, err := hc.client.Do(req)
		if err != nil {
			lastErr = err
			if ctx.Err() != nil {
				return nil, nil, ctx.Err()
			}
			continue
		}
		body, readErr := io.ReadAll(io.LimitReader(resp.Body, maxResponseBytes))
		resp.Body.Close()
		if readErr != nil {
			lastErr = readErr
			continue
		}
		if resp.StatusCode >= 200 && resp.StatusCode < 300 {
			return body, resp.Header, nil
		}

		apiErr := parseAPIError(resp.StatusCode, body)
		if !retryableStatus(resp.StatusCode) {
			return nil, resp.Header, apiErr
		}
		lastErr = apiErr
		retryAfter = parseRetryAfter(resp.Header.Get("Retry-After"))
	}
	return nil, nil, fmt.Errorf("GET %s failed after %d attempts: %w", rawURL, attempts, lastErr)
}

func retryableStatus(status int) bool {
	switch status {
	case http.StatusRequestTimeout, http.StatusTooManyRequests,
		http.StatusInternalServerError, http.StatusBadGateway,
		http.StatusServiceUnavailable, http.StatusGatewayTimeout:
		return true
	default:
		return false
	}
}

func parseRetryAfter(value string) time.Duration {
	value = strings.TrimSpace(value)
	if value == "" {
		return 0
	}
	if seconds, err := strconv.Atoi(value); err == nil {
		if seconds < 0 {
			return 0
		}
		return time.Duration(seconds) * time.Second
	}
	if when, err := http.ParseTime(value); err == nil {
		if d := time.Until(when); d > 0 {
			return d
		}
	}
	return 0
}

func parseAPIError(status int, body []byte) error {
	var payload struct {
		Error   string `json:"error"`
		Message string `json:"message"`
	}
	if err := json.Unmarshal(body, &payload); err == nil && (payload.Error != "" || payload.Message != "") {
		return &apiError{Status: status, Name: payload.Error, Message: payload.Message}
	}
	return &apiError{Status: status, Message: bodySnippet(body)}
}

func bodySnippet(body []byte) string {
	s := strings.TrimSpace(string(body))
	if len(s) > 300 {
		s = s[:300] + "..."
	}
	if s == "" {
		return "(empty response)"
	}
	return s
}

func sleepContext(ctx context.Context, d time.Duration) error {
	if d <= 0 {
		return nil
	}
	timer := time.NewTimer(d)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-timer.C:
		return nil
	}
}

type KPI struct {
	Label  string
	Value  string
	Sub    string
	Accent bool
	Small  bool
}

type Overview struct {
	Plays           int
	TotalTime       float64
	UniqueArtists   int
	UniqueTracks    int
	UniqueAlbums    int
	DaysTracked     int
	ActiveDays      int
	AvgPlaysPerDay  float64
	AvgTimePerDay   float64
	AvgTrackLength  float64
	ReplayRate      float64
	Top5ArtistShare float64
	FirstPlay       time.Time
	LastPlay        time.Time
}

type ArtistStat struct {
	Name      string
	Plays     int
	Time      float64
	Tracks    int
	Albums    int
	Share     float64
	TimeShare float64
	Bar       float64
}

type AlbumStat struct {
	Key        string
	Name       string
	Artist     string
	ArtistName string
	Release    string
	Plays      int
	Time       float64
	Tracks     int
	Share      float64
	TimeShare  float64
	Bar        float64
	Artwork    string
}

type TrackStat struct {
	Key        string
	AlbumKey   string
	Name       string
	Artist     string
	ArtistName string
	Album      string
	Release    string
	Plays      int
	Time       float64
	First      time.Time
	Last       time.Time
	Share      float64
	TimeShare  float64
	Bar        float64
	Artwork    string
	Source     string
	SourceURL  string
}

type RepeatStat struct {
	Key          string
	AlbumKey     string
	Name         string
	Artist       string
	ArtistName   string
	Album        string
	Release      string
	Plays        int
	Time         float64
	Days         int
	RepeatDays   int
	RepeatPlays  int
	BestDayPlays int
	First        time.Time
	Last         time.Time
	BestDay      time.Time
	Bar          float64
	Artwork      string
	Source       string
	SourceURL    string
}

type Bucket struct {
	Label     string
	Plays     int
	Time      float64
	Share     float64
	Bar       float64
	ShowLabel bool
	Title     string
}

type DayStat struct {
	Date       time.Time
	Plays      int
	Time       float64
	Artists    int
	Tracks     int
	NewArtists int
	NewTracks  int
	First      time.Time
	Last       time.Time
	Level      int
	Title      string
}

type HeatCell struct {
	Empty bool
	Date  string
	Day   int
	Plays int
	Time  float64
	Level int
	Title string
}

type HeatYear struct {
	Year    int
	Cells   []HeatCell
	Weeks   int
	Plays   int
	Active  int
	Default bool
}

type MonthStat struct {
	Label   string
	Plays   int
	Time    float64
	Artists int
	Tracks  int
	Bar     float64
	Title   string
}

type ClientStat struct {
	Name  string
	Plays int
	Time  float64
	Share float64
	Color int
}

type Highlight struct {
	Label  string
	Value  string
	Detail string
	Accent bool
}

type PlayRow struct {
	Played     time.Time
	Track      string
	Artist     string
	ArtistName string
	Album      string
	Release    string
	Client     string
	Duration   float64
	URI        string
	TrackKey   string
	AlbumKey   string
	Artwork    string
	Source     string
	SourceURL  string
}

type PageData struct {
	Title            string
	Handle           string
	DID              string
	Collection       string
	ATURI            string
	PDS              string
	TZLabel          string
	Loc              *time.Location
	GeneratedAt      time.Time
	RecordCount      int
	Skipped          int
	InvalidDurations int
	Empty            bool
	Live             bool
	StatusCollection string
	StatusRKey       string
	StatusATURI      string
	LiveStatusURL    string
	LiveArtworkJSON  template.JS

	ArtworkEnabled  bool
	ArtworkCount    int
	ArtworkCached   int
	ArtworkFetched  int
	ArtworkMissing  int
	ArtworkSources  []string
	ArtworkDirLabel string

	LastFMEnabled    bool
	LastFMLinks      map[string]string
	LastFMLinkCount  int
	LastFMVerified   int
	LastFMCached     int
	LastFMMissing    int
	LastFMUnknown    int
	LastFMCacheLabel string

	ThemeCSS        template.CSS
	ThemeColorLight string
	ThemeColorDark  string
	ThemeFrom       string

	Overview Overview
	KPIs     []KPI

	TopArtists []ArtistStat
	AllArtists []ArtistStat
	TopAlbums  []AlbumStat
	AllAlbums  []AlbumStat
	TopTracks  []TrackStat
	AllTracks  []TrackStat

	Repeats     []RepeatStat
	AllRepeats  []RepeatStat
	RepeatPlays int

	Days      []DayStat
	HeatYears []HeatYear
	Weekdays  []Bucket
	Hours     []Bucket
	Months    []MonthStat
	Durations []Bucket

	Clients        []ClientStat
	ClientSegments []ClientStat

	Highlights []Highlight
	Recent     []PlayRow
	FullLog    []PlayRow
	HasFullLog bool

	LyricSongs      []LyricSong
	LyricLinesShown int
	LyricDistinct   int
	LyricPlays      int
	LyricTracks     int
	LyricSources    []string

	PlaylistsEnabled bool
	Playlists        []PlaylistSummary
	GenrePlaylists   []PlaylistSummary
	DaylistArchive   []DaylistLink
}

type artistAgg struct {
	Name   string
	Plays  int
	Time   float64
	Tracks map[string]struct{}
	Albums map[string]struct{}
}

type albumAgg struct {
	Name       string
	Artist     string
	ArtistName string
	Release    string
	Plays      int
	Time       float64
	Tracks     map[string]struct{}
}

type trackAgg struct {
	Key        string
	AlbumKey   string
	Name       string
	Artist     string
	ArtistName string
	Album      string
	Release    string
	Plays      int
	Time       float64
	First      time.Time
	Last       time.Time
	Source     string
	SourceURL  string
}

type dayAgg struct {
	Date       time.Time
	Plays      int
	Time       float64
	First      time.Time
	Last       time.Time
	Artists    map[string]struct{}
	Tracks     map[string]struct{}
	NewArtists int
	NewTracks  int
}

type monthAgg struct {
	Month   time.Time
	Plays   int
	Time    float64
	Artists map[string]struct{}
	Tracks  map[string]struct{}
}

type clientAgg struct {
	Name  string
	Plays int
	Time  float64
}

type bucketAgg struct {
	Label string
	Plays int
	Time  float64
}

type trackDayAgg struct {
	Key    string
	Track  string
	Artist string
	Date   time.Time
	Plays  int
}

type artistDayAgg struct {
	Artist string
	Date   time.Time
	Plays  int
}

var weekdayLabels = []string{"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"}
var weekdayFull = []string{"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"}
var durationLabels = []string{"< 2 min", "2–3 min", "3–4 min", "4–5 min", "5–7 min", "7 min+"}

func buildPage(plays []Play, m meta, topN, recentN int, fullLog bool, loc *time.Location, title string) PageData {
	sort.SliceStable(plays, func(i, j int) bool {
		return plays[i].Played.Before(plays[j].Played)
	})

	page := PageData{
		Title:            title,
		Handle:           m.Handle,
		DID:              m.DID,
		Collection:       m.Collection,
		ATURI:            m.ATURI,
		PDS:              m.PDS,
		TZLabel:          m.TZLabel,
		Loc:              loc,
		GeneratedAt:      m.GeneratedAt,
		RecordCount:      m.RecordCount,
		Skipped:          m.Skipped,
		InvalidDurations: m.InvalidDurations,
		Empty:            len(plays) == 0,
		Live:             m.Live,
		StatusCollection: m.StatusCollection,
		StatusRKey:       m.StatusRKey,
		LiveStatusURL:    "/xrpc/com.atproto.repo.getRecord?repo=" + url.QueryEscape(m.DID) + "&collection=" + url.QueryEscape(m.StatusCollection) + "&rkey=" + url.QueryEscape(m.StatusRKey),
		StatusATURI:      "at://" + m.DID + "/" + m.StatusCollection + "/" + m.StatusRKey,
	}
	if page.Title == "" {
		if m.Handle != "" {
			page.Title = m.Handle + "'s Listening stats"
		} else {
			page.Title = "Anas's listening stats"
		}
	}
	if page.Empty {
		return page
	}

	artistMap := map[string]*artistAgg{}
	albumMap := map[string]*albumAgg{}
	trackMap := map[string]*trackAgg{}
	dayMap := map[string]*dayAgg{}
	monthMap := map[string]*monthAgg{}
	clientMap := map[string]*clientAgg{}
	trackDays := map[string]*trackDayAgg{}
	artistDays := map[string]*artistDayAgg{}
	seenTracks := map[string]struct{}{}
	seenArtists := map[string]struct{}{}
	seenClients := map[string]string{}
	var weekdayBuckets [7]bucketAgg
	var hourBuckets [24]bucketAgg
	durationBuckets := make([]bucketAgg, len(durationLabels))
	for i, label := range durationLabels {
		durationBuckets[i].Label = label
	}

	totalTime := 0.0
	validDurationPlays := 0
	creditedPlays := 0
	var longestPlay, shortestPlay Play

	for _, p := range plays {
		totalTime += p.Duration
		if p.Duration > 0 {
			validDurationPlays++
			if longestPlay.Duration == 0 || p.Duration > longestPlay.Duration {
				longestPlay = p
			}
			if shortestPlay.Duration == 0 || p.Duration < shortestPlay.Duration {
				shortestPlay = p
			}
			idx := durationBucketIndex(p.Duration)
			durationBuckets[idx].Plays++
			durationBuckets[idx].Time += p.Duration
		}

		local := p.Played.In(loc)
		dayKey := local.Format("2006-01-02")
		day := dayMap[dayKey]
		if day == nil {
			day = &dayAgg{
				Date:    time.Date(local.Year(), local.Month(), local.Day(), 0, 0, 0, 0, loc),
				Artists: map[string]struct{}{},
				Tracks:  map[string]struct{}{},
			}
			dayMap[dayKey] = day
		}
		day.Plays++
		day.Time += p.Duration
		if day.First.IsZero() || p.Played.Before(day.First) {
			day.First = p.Played
		}
		if p.Played.After(day.Last) {
			day.Last = p.Played
		}
		day.Tracks[p.TrackKey] = struct{}{}
		if _, ok := seenTracks[p.TrackKey]; !ok {
			day.NewTracks++
			seenTracks[p.TrackKey] = struct{}{}
		}

		for _, name := range p.ArtistNames {
			key := strings.ToLower(name)
			creditedPlays++

			a := artistMap[key]
			if a == nil {
				a = &artistAgg{
					Name:   name,
					Tracks: map[string]struct{}{},
					Albums: map[string]struct{}{},
				}
				artistMap[key] = a
			}
			a.Plays++
			a.Time += p.Duration / float64(len(p.ArtistNames))
			a.Tracks[p.TrackKey] = struct{}{}
			a.Albums[p.AlbumKey] = struct{}{}

			day.Artists[key] = struct{}{}
			if _, ok := seenArtists[key]; !ok {
				day.NewArtists++
				seenArtists[key] = struct{}{}
			}

			adKey := key + "\x00" + dayKey
			ad := artistDays[adKey]
			if ad == nil {
				ad = &artistDayAgg{Artist: name, Date: day.Date}
				artistDays[adKey] = ad
			}
			ad.Plays++
		}

		artistName := p.ArtistCredit
		if len(p.ArtistNames) > 0 {
			artistName = p.ArtistNames[0]
		}

		album := albumMap[p.AlbumKey]
		if album == nil {
			album = &albumAgg{
				Name:       p.Album,
				Artist:     p.ArtistCredit,
				ArtistName: artistName,
				Release:    p.Release,
				Tracks:     map[string]struct{}{},
			}
			albumMap[p.AlbumKey] = album
		}
		album.Plays++
		album.Time += p.Duration
		album.Tracks[p.TrackKey] = struct{}{}

		track := trackMap[p.TrackKey]
		if track == nil {
			track = &trackAgg{
				Key:        p.TrackKey,
				AlbumKey:   p.AlbumKey,
				Name:       p.Track,
				Artist:     p.ArtistCredit,
				ArtistName: artistName,
				Album:      p.Album,
				Release:    p.Release,
				First:      p.Played,
				Source:     p.Source,
				SourceURL:  p.SourceURL,
			}
			trackMap[p.TrackKey] = track
		}
		track.Plays++
		track.Time += p.Duration
		track.Last = p.Played
		if track.Source == "" && p.Source != "" {
			track.Source = p.Source
		}
		if track.SourceURL == "" && p.SourceURL != "" {
			track.SourceURL = p.SourceURL
		}

		tdKey := p.TrackKey + "\x00" + dayKey
		td := trackDays[tdKey]
		if td == nil {
			td = &trackDayAgg{Key: p.TrackKey, Track: p.Track, Artist: p.ArtistCredit, Date: day.Date}
			trackDays[tdKey] = td
		}
		td.Plays++

		wd := (int(local.Weekday()) + 6) % 7
		weekdayBuckets[wd].Plays++
		weekdayBuckets[wd].Time += p.Duration
		hourBuckets[local.Hour()].Plays++
		hourBuckets[local.Hour()].Time += p.Duration

		monthKey := local.Format("2006-01")
		month := monthMap[monthKey]
		if month == nil {
			month = &monthAgg{
				Month:   time.Date(local.Year(), local.Month(), 1, 0, 0, 0, 0, loc),
				Artists: map[string]struct{}{},
				Tracks:  map[string]struct{}{},
			}
			monthMap[monthKey] = month
		}
		month.Plays++
		month.Time += p.Duration
		month.Tracks[p.TrackKey] = struct{}{}
		for _, name := range p.ArtistNames {
			month.Artists[strings.ToLower(name)] = struct{}{}
		}

		clientKey := strings.ToLower(p.Client)
		clientName, ok := seenClients[clientKey]
		if !ok {
			clientName = p.Client
			seenClients[clientKey] = clientName
		}
		client := clientMap[clientKey]
		if client == nil {
			client = &clientAgg{Name: clientName}
			clientMap[clientKey] = client
		}
		client.Plays++
		client.Time += p.Duration
	}

	firstLocal := plays[0].Played.In(loc)
	lastLocal := plays[len(plays)-1].Played.In(loc)
	startDate := time.Date(firstLocal.Year(), firstLocal.Month(), firstLocal.Day(), 0, 0, 0, 0, loc)
	endDate := time.Date(lastLocal.Year(), lastLocal.Month(), lastLocal.Day(), 0, 0, 0, 0, loc)

	var days []DayStat
	for d := startDate; !d.After(endDate); d = d.AddDate(0, 0, 1) {
		key := d.Format("2006-01-02")
		agg := dayMap[key]
		if agg == nil {
			agg = &dayAgg{Date: d, Artists: map[string]struct{}{}, Tracks: map[string]struct{}{}}
			dayMap[key] = agg
		}
		days = append(days, DayStat{
			Date:       d,
			Plays:      agg.Plays,
			Time:       agg.Time,
			Artists:    len(agg.Artists),
			Tracks:     len(agg.Tracks),
			NewArtists: agg.NewArtists,
			NewTracks:  agg.NewTracks,
			First:      agg.First,
			Last:       agg.Last,
		})
	}

	maxDayPlays := 0
	for i := range days {
		if days[i].Plays > maxDayPlays {
			maxDayPlays = days[i].Plays
		}
	}
	for i := range days {
		days[i].Level = heatLevel(days[i].Plays, maxDayPlays)
		days[i].Title = fmt.Sprintf("%s · %s plays · %s",
			days[i].Date.Format("Mon, Jan 2, 2006"), comma(days[i].Plays), fmtDuration(days[i].Time))
	}

	dayLookup := make(map[string]DayStat, len(days))
	for _, d := range days {
		dayLookup[d.Date.Format("2006-01-02")] = d
	}

	firstYear := startDate.Year()
	lastYear := endDate.Year()
	nowLocal := time.Now().In(loc)
	todayCivil := time.Date(nowLocal.Year(), nowLocal.Month(), nowLocal.Day(), 0, 0, 0, 0, time.UTC)
	defaultYear := nowLocal.Year()
	if defaultYear < firstYear || defaultYear > lastYear {
		defaultYear = lastYear
	}

	// One heatmap per year, newest first, like GitHub's contribution years.
	// Civil dates are iterated in UTC to avoid DST drift.
	var heatYears []HeatYear
	for year := lastYear; year >= firstYear; year-- {
		start := time.Date(year, 1, 1, 0, 0, 0, 0, time.UTC)
		end := time.Date(year, 12, 31, 0, 0, 0, 0, time.UTC)
		cells := make([]HeatCell, 0, 371)
		plays, active := 0, 0
		for i := 0; i < (int(start.Weekday())+6)%7; i++ {
			cells = append(cells, HeatCell{Empty: true})
		}
		for d := start; !d.After(end); d = d.AddDate(0, 0, 1) {
			if d.After(todayCivil) {
				cells = append(cells, HeatCell{Empty: true})
				continue
			}
			key := d.Format("2006-01-02")
			stat, ok := dayLookup[key]
			if !ok {
				cells = append(cells, HeatCell{Title: d.Format("Mon, Jan 2, 2006") + " · no plays"})
				continue
			}
			cells = append(cells, HeatCell{
				Date:  key,
				Day:   d.Day(),
				Plays: stat.Plays,
				Time:  stat.Time,
				Level: stat.Level,
				Title: stat.Title,
			})
			plays += stat.Plays
			if stat.Plays > 0 {
				active++
			}
		}
		for len(cells)%7 != 0 {
			cells = append(cells, HeatCell{Empty: true})
		}
		if plays == 0 {
			continue
		}
		heatYears = append(heatYears, HeatYear{
			Year:    year,
			Cells:   cells,
			Weeks:   len(cells) / 7,
			Plays:   plays,
			Active:  active,
			Default: year == defaultYear,
		})
	}
	// The preferred year can be empty (for example, the current year before
	// the first play), so fall back to the newest year that has data.
	if len(heatYears) > 0 {
		hasDefault := false
		for i := range heatYears {
			if heatYears[i].Default {
				hasDefault = true
				break
			}
		}
		if !hasDefault {
			heatYears[0].Default = true
		}
	}

	overview := Overview{
		Plays:         len(plays),
		TotalTime:     totalTime,
		UniqueArtists: len(artistMap),
		UniqueTracks:  len(trackMap),
		UniqueAlbums:  len(albumMap),
		DaysTracked:   len(days),
		FirstPlay:     plays[0].Played,
		LastPlay:      plays[len(plays)-1].Played,
	}
	for _, d := range days {
		if d.Plays > 0 {
			overview.ActiveDays++
		}
	}
	if overview.DaysTracked > 0 {
		overview.AvgPlaysPerDay = float64(overview.Plays) / float64(overview.DaysTracked)
		overview.AvgTimePerDay = overview.TotalTime / float64(overview.DaysTracked)
	}
	if validDurationPlays > 0 {
		overview.AvgTrackLength = overview.TotalTime / float64(validDurationPlays)
	}
	if overview.UniqueTracks > 0 {
		overview.ReplayRate = float64(overview.Plays) / float64(overview.UniqueTracks)
	}

	artists := make([]ArtistStat, 0, len(artistMap))
	for _, a := range artistMap {
		artists = append(artists, ArtistStat{
			Name:   a.Name,
			Plays:  a.Plays,
			Time:   a.Time,
			Tracks: len(a.Tracks),
			Albums: len(a.Albums),
		})
	}
	sort.SliceStable(artists, func(i, j int) bool {
		if artists[i].Plays != artists[j].Plays {
			return artists[i].Plays > artists[j].Plays
		}
		if artists[i].Time != artists[j].Time {
			return artists[i].Time > artists[j].Time
		}
		return artists[i].Name < artists[j].Name
	})
	maxArtistPlays := 0
	if len(artists) > 0 {
		maxArtistPlays = artists[0].Plays
	}
	for i := range artists {
		artists[i].Share = percent(float64(artists[i].Plays), float64(creditedPlays))
		artists[i].TimeShare = percent(artists[i].Time, totalTime)
		artists[i].Bar = percent(float64(artists[i].Plays), float64(maxArtistPlays))
	}
	top5 := 5
	if len(artists) < top5 {
		top5 = len(artists)
	}
	top5Plays := 0
	for i := 0; i < top5; i++ {
		top5Plays += artists[i].Plays
	}
	overview.Top5ArtistShare = percent(float64(top5Plays), float64(creditedPlays))

	albums := make([]AlbumStat, 0, len(albumMap))
	for key, a := range albumMap {
		albums = append(albums, AlbumStat{
			Key:        key,
			Name:       a.Name,
			Artist:     a.Artist,
			ArtistName: a.ArtistName,
			Release:    a.Release,
			Plays:      a.Plays,
			Time:       a.Time,
			Tracks:     len(a.Tracks),
		})
	}
	sort.SliceStable(albums, func(i, j int) bool {
		if albums[i].Plays != albums[j].Plays {
			return albums[i].Plays > albums[j].Plays
		}
		if albums[i].Time != albums[j].Time {
			return albums[i].Time > albums[j].Time
		}
		if albums[i].Name != albums[j].Name {
			return albums[i].Name < albums[j].Name
		}
		return albums[i].Artist < albums[j].Artist
	})
	maxAlbumPlays := 0
	if len(albums) > 0 {
		maxAlbumPlays = albums[0].Plays
	}
	for i := range albums {
		albums[i].Share = percent(float64(albums[i].Plays), float64(len(plays)))
		albums[i].TimeShare = percent(albums[i].Time, totalTime)
		albums[i].Bar = percent(float64(albums[i].Plays), float64(maxAlbumPlays))
	}

	tracks := make([]TrackStat, 0, len(trackMap))
	for _, t := range trackMap {
		tracks = append(tracks, TrackStat{
			Key:        t.Key,
			AlbumKey:   t.AlbumKey,
			Name:       t.Name,
			Artist:     t.Artist,
			ArtistName: t.ArtistName,
			Album:      t.Album,
			Release:    t.Release,
			Plays:      t.Plays,
			Time:       t.Time,
			First:      t.First,
			Last:       t.Last,
			Source:     t.Source,
			SourceURL:  t.SourceURL,
		})
	}
	sort.SliceStable(tracks, func(i, j int) bool {
		if tracks[i].Plays != tracks[j].Plays {
			return tracks[i].Plays > tracks[j].Plays
		}
		if tracks[i].Time != tracks[j].Time {
			return tracks[i].Time > tracks[j].Time
		}
		return tracks[i].Name < tracks[j].Name
	})
	maxTrackPlays := 0
	if len(tracks) > 0 {
		maxTrackPlays = tracks[0].Plays
	}
	for i := range tracks {
		tracks[i].Share = percent(float64(tracks[i].Plays), float64(len(plays)))
		tracks[i].TimeShare = percent(tracks[i].Time, totalTime)
		tracks[i].Bar = percent(float64(tracks[i].Plays), float64(maxTrackPlays))
	}

	weekdays := buildBuckets(weekdayBuckets[:], weekdayLabels, weekdayFull, len(plays))
	hours := buildHourBuckets(hourBuckets[:], len(plays))
	months := buildMonths(monthMap, startDate, endDate)
	durations := buildDurationBuckets(durationBuckets, validDurationPlays)
	clients := buildClients(clientMap, len(plays))
	repeats, repeatPlays := buildRepeats(trackMap, trackDays)

	page.Overview = overview
	page.KPIs = buildKPIs(overview, artists)
	page.TopArtists = limitArtists(artists, topN)
	page.AllArtists = artists
	page.TopAlbums = limitAlbums(albums, topN)
	page.AllAlbums = albums
	page.TopTracks = limitTracks(tracks, topN)
	page.AllTracks = tracks
	page.Repeats = limitRepeats(repeats, topN)
	page.AllRepeats = repeats
	page.RepeatPlays = repeatPlays
	page.Days = days
	page.HeatYears = heatYears
	page.Weekdays = weekdays
	page.Hours = hours
	page.Months = months
	page.Durations = durations
	page.Clients = clients
	page.ClientSegments = clientSegments(clients)
	page.Highlights = buildHighlights(plays, days, artists, tracks, weekdays, hours, trackDays, artistDays, longestPlay, shortestPlay, loc)
	page.Recent = buildRecent(plays, recentN)
	if fullLog {
		page.FullLog = buildRecent(plays, len(plays))
		page.HasFullLog = len(page.FullLog) > 0
	}
	return page
}

func durationBucketIndex(d float64) int {
	switch {
	case d < 120:
		return 0
	case d < 180:
		return 1
	case d < 240:
		return 2
	case d < 300:
		return 3
	case d < 420:
		return 4
	default:
		return 5
	}
}

func heatLevel(plays, max int) int {
	if plays <= 0 || max <= 0 {
		return 0
	}
	ratio := float64(plays) / float64(max)
	switch {
	case ratio <= 0.25:
		return 1
	case ratio <= 0.50:
		return 2
	case ratio <= 0.75:
		return 3
	default:
		return 4
	}
}

func percent(part, whole float64) float64 {
	if whole <= 0 {
		return 0
	}
	return part / whole * 100
}

func limitArtists(in []ArtistStat, n int) []ArtistStat {
	if n > len(in) {
		n = len(in)
	}
	return in[:n]
}

func limitAlbums(in []AlbumStat, n int) []AlbumStat {
	if n > len(in) {
		n = len(in)
	}
	return in[:n]
}

func limitTracks(in []TrackStat, n int) []TrackStat {
	if n > len(in) {
		n = len(in)
	}
	return in[:n]
}

func limitRepeats(in []RepeatStat, n int) []RepeatStat {
	if n > len(in) {
		n = len(in)
	}
	return in[:n]
}

// buildRepeats finds tracks that were played more than once on the same day.
// RepeatPlays counts the extra same-day plays beyond the first one.
func buildRepeats(trackMap map[string]*trackAgg, trackDays map[string]*trackDayAgg) ([]RepeatStat, int) {
	type repeatAgg struct {
		days         map[string]struct{}
		repeatDays   int
		repeatPlays  int
		bestDay      time.Time
		bestDayPlays int
	}

	byTrack := map[string]*repeatAgg{}
	for _, day := range trackDays {
		agg := byTrack[day.Key]
		if agg == nil {
			agg = &repeatAgg{days: map[string]struct{}{}}
			byTrack[day.Key] = agg
		}
		agg.days[day.Date.Format("2006-01-02")] = struct{}{}
		if day.Plays > agg.bestDayPlays ||
			(day.Plays == agg.bestDayPlays && (agg.bestDay.IsZero() || day.Date.Before(agg.bestDay))) {
			agg.bestDay = day.Date
			agg.bestDayPlays = day.Plays
		}
		if day.Plays > 1 {
			agg.repeatDays++
			agg.repeatPlays += day.Plays - 1
		}
	}

	repeats := make([]RepeatStat, 0, len(byTrack))
	totalRepeatPlays := 0
	for key, agg := range byTrack {
		track := trackMap[key]
		if track == nil || agg.repeatPlays == 0 {
			continue
		}
		totalRepeatPlays += agg.repeatPlays
		repeats = append(repeats, RepeatStat{
			Key:          track.Key,
			AlbumKey:     track.AlbumKey,
			Name:         track.Name,
			Artist:       track.Artist,
			ArtistName:   track.ArtistName,
			Album:        track.Album,
			Release:      track.Release,
			Plays:        track.Plays,
			Time:         track.Time,
			Days:         len(agg.days),
			RepeatDays:   agg.repeatDays,
			RepeatPlays:  agg.repeatPlays,
			BestDayPlays: agg.bestDayPlays,
			First:        track.First,
			Last:         track.Last,
			BestDay:      agg.bestDay,
			Source:       track.Source,
			SourceURL:    track.SourceURL,
		})
	}
	sort.SliceStable(repeats, func(i, j int) bool {
		if repeats[i].RepeatPlays != repeats[j].RepeatPlays {
			return repeats[i].RepeatPlays > repeats[j].RepeatPlays
		}
		if repeats[i].RepeatDays != repeats[j].RepeatDays {
			return repeats[i].RepeatDays > repeats[j].RepeatDays
		}
		if repeats[i].BestDayPlays != repeats[j].BestDayPlays {
			return repeats[i].BestDayPlays > repeats[j].BestDayPlays
		}
		if repeats[i].Plays != repeats[j].Plays {
			return repeats[i].Plays > repeats[j].Plays
		}
		if repeats[i].Time != repeats[j].Time {
			return repeats[i].Time > repeats[j].Time
		}
		return repeats[i].Name < repeats[j].Name
	})
	maxRepeatPlays := 0
	if len(repeats) > 0 {
		maxRepeatPlays = repeats[0].RepeatPlays
	}
	for i := range repeats {
		repeats[i].Bar = percent(float64(repeats[i].RepeatPlays), float64(maxRepeatPlays))
	}
	return repeats, totalRepeatPlays
}

func buildBuckets(aggs []bucketAgg, labels, titles []string, total int) []Bucket {
	out := make([]Bucket, len(aggs))
	max := 0
	for _, a := range aggs {
		if a.Plays > max {
			max = a.Plays
		}
	}
	for i, a := range aggs {
		out[i] = Bucket{
			Label:     labels[i],
			Plays:     a.Plays,
			Time:      a.Time,
			Share:     percent(float64(a.Plays), float64(total)),
			Bar:       percent(float64(a.Plays), float64(max)),
			ShowLabel: true,
			Title:     fmt.Sprintf("%s: %s plays · %s", titles[i], comma(a.Plays), fmtDuration(a.Time)),
		}
	}
	return out
}

func buildHourBuckets(aggs []bucketAgg, total int) []Bucket {
	out := make([]Bucket, len(aggs))
	max := 0
	for _, a := range aggs {
		if a.Plays > max {
			max = a.Plays
		}
	}
	for i, a := range aggs {
		out[i] = Bucket{
			Label:     fmt.Sprintf("%02d", i),
			Plays:     a.Plays,
			Time:      a.Time,
			Share:     percent(float64(a.Plays), float64(total)),
			Bar:       percent(float64(a.Plays), float64(max)),
			ShowLabel: i%3 == 0 || i == len(aggs)-1,
			Title:     fmt.Sprintf("%02d:00–%02d:59: %s plays · %s", i, i, comma(a.Plays), fmtDuration(a.Time)),
		}
	}
	return out
}

func buildMonths(monthMap map[string]*monthAgg, start, end time.Time) []MonthStat {
	if len(monthMap) == 0 {
		return nil
	}
	startMonth := time.Date(start.Year(), start.Month(), 1, 0, 0, 0, 0, start.Location())
	endMonth := time.Date(end.Year(), end.Month(), 1, 0, 0, 0, 0, end.Location())
	var out []MonthStat
	max := 0
	for m := startMonth; !m.After(endMonth); m = m.AddDate(0, 1, 0) {
		key := m.Format("2006-01")
		a := monthMap[key]
		if a == nil {
			a = &monthAgg{Month: m, Artists: map[string]struct{}{}, Tracks: map[string]struct{}{}}
		}
		out = append(out, MonthStat{
			Label:   m.Format("Jan 2006"),
			Plays:   a.Plays,
			Time:    a.Time,
			Artists: len(a.Artists),
			Tracks:  len(a.Tracks),
		})
		if a.Plays > max {
			max = a.Plays
		}
	}
	for i := range out {
		out[i].Bar = percent(float64(out[i].Plays), float64(max))
		out[i].Title = fmt.Sprintf("%s: %s plays · %s · %s artists · %s tracks",
			out[i].Label, comma(out[i].Plays), fmtDuration(out[i].Time), comma(out[i].Artists), comma(out[i].Tracks))
	}
	// Newest month first, so the list opens on the most recent releases.
	for i, j := 0, len(out)-1; i < j; i, j = i+1, j-1 {
		out[i], out[j] = out[j], out[i]
	}
	return out
}

func buildDurationBuckets(aggs []bucketAgg, valid int) []Bucket {
	out := make([]Bucket, len(aggs))
	max := 0
	for _, a := range aggs {
		if a.Plays > max {
			max = a.Plays
		}
	}
	for i, a := range aggs {
		out[i] = Bucket{
			Label:     a.Label,
			Plays:     a.Plays,
			Time:      a.Time,
			Share:     percent(float64(a.Plays), float64(valid)),
			Bar:       percent(float64(a.Plays), float64(max)),
			ShowLabel: true,
			Title:     fmt.Sprintf("%s: %s plays · %s", a.Label, comma(a.Plays), fmtDuration(a.Time)),
		}
	}
	return out
}

func buildClients(clientMap map[string]*clientAgg, total int) []ClientStat {
	out := make([]ClientStat, 0, len(clientMap))
	for _, c := range clientMap {
		out = append(out, ClientStat{
			Name:  c.Name,
			Plays: c.Plays,
			Time:  c.Time,
			Share: percent(float64(c.Plays), float64(total)),
		})
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Plays != out[j].Plays {
			return out[i].Plays > out[j].Plays
		}
		return out[i].Name < out[j].Name
	})
	for i := range out {
		out[i].Color = i
		if out[i].Color > 5 {
			out[i].Color = 5
		}
	}
	return out
}

func clientSegments(clients []ClientStat) []ClientStat {
	if len(clients) <= 6 {
		return clients
	}
	out := append([]ClientStat(nil), clients[:5]...)
	other := ClientStat{
		Name:  fmt.Sprintf("Other (%d clients)", len(clients)-5),
		Color: 5,
	}
	for _, c := range clients[5:] {
		other.Plays += c.Plays
		other.Time += c.Time
		other.Share += c.Share
	}
	return append(out, other)
}

func buildKPIs(o Overview, artists []ArtistStat) []KPI {
	kpis := []KPI{
		{Label: "Plays", Value: comma(o.Plays), Sub: fmt.Sprintf("%s per day", fmtFloat(o.AvgPlaysPerDay, 1)), Accent: true},
		{Label: "Listening time", Value: fmtDuration(o.TotalTime), Sub: fmt.Sprintf("%s per day", fmtDuration(o.AvgTimePerDay)), Accent: true},
		{Label: "Artists", Value: comma(o.UniqueArtists), Sub: fmt.Sprintf("%s per 100 plays", fmtFloat(percent(float64(o.UniqueArtists), float64(o.Plays)), 1))},
		{Label: "Tracks", Value: comma(o.UniqueTracks), Sub: fmt.Sprintf("%.2f plays per track", o.ReplayRate)},
		{Label: "Albums", Value: comma(o.UniqueAlbums), Sub: "releases with at least one play"},
		{Label: "Days tracked", Value: comma(o.DaysTracked), Sub: fmt.Sprintf("%s active", comma(o.ActiveDays))},
		{Label: "Avg plays / day", Value: fmtFloat(o.AvgPlaysPerDay, 1), Sub: fmt.Sprintf("over %s days", comma(o.DaysTracked))},
		{Label: "Avg listening / day", Value: fmtDuration(o.AvgTimePerDay), Sub: fmt.Sprintf("over %s days", comma(o.DaysTracked))},
		{Label: "Avg track length", Value: fmtTrackDuration(o.AvgTrackLength), Sub: "reported duration"},
		{Label: "Replay rate", Value: fmt.Sprintf("%.2f×", o.ReplayRate), Sub: "plays per unique track"},
		{Label: "Top 5 artists", Value: fmtPercent(o.Top5ArtistShare), Sub: "of credited plays"},
	}
	if len(artists) > 0 {
		kpis = append(kpis, KPI{Label: "Top artist", Value: artists[0].Name, Sub: fmt.Sprintf("%s plays · %s", comma(artists[0].Plays), fmtDuration(artists[0].Time)), Small: true})
	}
	return kpis
}

func buildRecent(plays []Play, n int) []PlayRow {
	if n > len(plays) {
		n = len(plays)
	}
	out := make([]PlayRow, 0, n)
	for i := len(plays) - 1; i >= 0 && len(out) < n; i-- {
		p := plays[i]
		album := p.Release
		if album == "" {
			album = "—"
		}
		artistName := p.ArtistCredit
		if len(p.ArtistNames) > 0 {
			artistName = p.ArtistNames[0]
		}
		out = append(out, PlayRow{
			Played:     p.Played,
			Track:      p.Track,
			Artist:     p.ArtistCredit,
			ArtistName: artistName,
			Album:      album,
			Release:    p.Release,
			Client:     p.Client,
			Duration:   p.Duration,
			URI:        p.URI,
			TrackKey:   p.TrackKey,
			AlbumKey:   p.AlbumKey,
			Source:     p.Source,
			SourceURL:  p.SourceURL,
		})
	}
	return out
}

func buildHighlights(plays []Play, days []DayStat, artists []ArtistStat, tracks []TrackStat, weekdays, hours []Bucket, trackDays map[string]*trackDayAgg, artistDays map[string]*artistDayAgg, longestPlay, shortestPlay Play, loc *time.Location) []Highlight {
	var out []Highlight
	add := func(label, value, detail string, accent bool) {
		out = append(out, Highlight{Label: label, Value: value, Detail: detail, Accent: accent})
	}

	if len(artists) > 0 {
		a := artists[0]
		add("Top artist", a.Name, fmt.Sprintf("%s plays · %s · %s of credited plays", comma(a.Plays), fmtDuration(a.Time), fmtPercent(a.Share)), true)
	}
	if len(tracks) > 0 {
		t := tracks[0]
		add("Top track", t.Name, fmt.Sprintf("%s plays · %s · %s", comma(t.Plays), fmtDuration(t.Time), t.Artist), false)
	}

	var busiestDay, busiestTimeDay DayStat
	for _, d := range days {
		if d.Plays > busiestDay.Plays || (d.Plays == busiestDay.Plays && d.Time > busiestDay.Time) {
			busiestDay = d
		}
		if d.Time > busiestTimeDay.Time || (d.Time == busiestTimeDay.Time && d.Plays > busiestTimeDay.Plays) {
			busiestTimeDay = d
		}
	}
	if busiestDay.Plays > 0 {
		add("Busiest day", fmt.Sprintf("%s plays", comma(busiestDay.Plays)), fmt.Sprintf("%s · %s", busiestDay.Date.Format("Mon, Jan 2"), fmtDuration(busiestDay.Time)), false)
	}
	if busiestTimeDay.Time > 0 {
		add("Most listening in a day", fmtDuration(busiestTimeDay.Time), fmt.Sprintf("%s · %s plays", busiestTimeDay.Date.Format("Mon, Jan 2"), comma(busiestTimeDay.Plays)), false)
	}

	peakWeekday := Bucket{}
	for _, b := range weekdays {
		if b.Plays > peakWeekday.Plays || (b.Plays == peakWeekday.Plays && b.Time > peakWeekday.Time) {
			peakWeekday = b
		}
	}
	if peakWeekday.Plays > 0 {
		idx := indexOf(weekdayLabels, peakWeekday.Label)
		name := peakWeekday.Label
		if idx >= 0 {
			name = weekdayFull[idx]
		}
		add("Peak weekday", name, fmt.Sprintf("%s plays · %s · %s", comma(peakWeekday.Plays), fmtDuration(peakWeekday.Time), fmtPercent(peakWeekday.Share)), false)
	}

	peakHour := Bucket{}
	for _, b := range hours {
		if b.Plays > peakHour.Plays || (b.Plays == peakHour.Plays && b.Time > peakHour.Time) {
			peakHour = b
		}
	}
	if peakHour.Plays > 0 {
		add("Peak hour", peakHour.Label+":00", fmt.Sprintf("%s plays · %s · %s", comma(peakHour.Plays), fmtDuration(peakHour.Time), fmtPercent(peakHour.Share)), false)
	}

	maxStreak, maxStart, maxEnd, latestStreak, latestStart, latestEnd := streakInfo(days)
	if maxStreak > 0 {
		add("Longest streak", fmt.Sprintf("%s days", comma(maxStreak)), fmt.Sprintf("%s – %s", maxStart.Format("Jan 2"), maxEnd.Format("Jan 2")), false)
	}
	if latestStreak > 0 && latestStreak != maxStreak {
		add("Latest streak", fmt.Sprintf("%s days", comma(latestStreak)), fmt.Sprintf("%s – %s", latestStart.Format("Jan 2"), latestEnd.Format("Jan 2")), false)
	}

	var longestGap time.Duration
	var gapFrom, gapTo time.Time
	for i := 1; i < len(plays); i++ {
		g := plays[i].Played.Sub(plays[i-1].Played)
		if g > longestGap {
			longestGap = g
			gapFrom = plays[i-1].Played
			gapTo = plays[i].Played
		}
	}
	if longestGap > 0 {
		add("Longest gap", fmtDuration(longestGap.Seconds()), fmt.Sprintf("%s → %s", formatShortTime(gapFrom, loc), formatShortTime(gapTo, loc)), false)
	}

	if len(plays) > 0 {
		start := plays[0].Played
		count := 1
		sessionTime := plays[0].Duration
		last := plays[0].Played
		bestStart, bestCount, bestTime := start, 1, sessionTime
		for i := 1; i < len(plays); i++ {
			if plays[i].Played.Sub(last) > sessionGap {
				start = plays[i].Played
				count = 0
				sessionTime = 0
			}
			count++
			sessionTime += plays[i].Duration
			last = plays[i].Played
			if count > bestCount || (count == bestCount && sessionTime > bestTime) {
				bestStart, bestCount, bestTime = start, count, sessionTime
			}
		}
		add("Longest session", fmt.Sprintf("%s plays", comma(bestCount)), fmt.Sprintf("%s · %s of music", bestStart.In(loc).Format("Mon, Jan 2"), fmtDuration(bestTime)), false)
	}

	var bestTrackDay trackDayAgg
	for _, td := range trackDays {
		if td.Plays > bestTrackDay.Plays {
			bestTrackDay = *td
		}
	}
	if bestTrackDay.Plays > 0 {
		add("Track of the day", bestTrackDay.Track, fmt.Sprintf("%s plays on %s · %s", comma(bestTrackDay.Plays), bestTrackDay.Date.Format("Mon, Jan 2"), bestTrackDay.Artist), false)
	}

	var bestArtistDay artistDayAgg
	for _, ad := range artistDays {
		if ad.Plays > bestArtistDay.Plays {
			bestArtistDay = *ad
		}
	}
	if bestArtistDay.Plays > 0 {
		add("Artist of the day", bestArtistDay.Artist, fmt.Sprintf("%s plays on %s", comma(bestArtistDay.Plays), bestArtistDay.Date.Format("Mon, Jan 2")), false)
	}

	if longestPlay.Duration > 0 {
		add("Longest track", fmtTrackDuration(longestPlay.Duration), fmt.Sprintf("%s · %s", longestPlay.Track, longestPlay.ArtistCredit), false)
	}
	if shortestPlay.Duration > 0 && shortestPlay.URI != longestPlay.URI {
		add("Shortest track", fmtTrackDuration(shortestPlay.Duration), fmt.Sprintf("%s · %s", shortestPlay.Track, shortestPlay.ArtistCredit), false)
	}
	return out
}

func indexOf(items []string, want string) int {
	for i, item := range items {
		if item == want {
			return i
		}
	}
	return -1
}

func streakInfo(days []DayStat) (maxStreak int, maxStart, maxEnd time.Time, latestStreak int, latestStart, latestEnd time.Time) {
	var active []DayStat
	for _, d := range days {
		if d.Plays > 0 {
			active = append(active, d)
		}
	}
	if len(active) == 0 {
		return
	}
	runStart := active[0].Date
	runLen := 1
	for i := 1; i < len(active); i++ {
		if active[i].Date.Equal(active[i-1].Date.AddDate(0, 0, 1)) {
			runLen++
			continue
		}
		if runLen > maxStreak {
			maxStreak, maxStart, maxEnd = runLen, runStart, active[i-1].Date
		}
		runStart = active[i].Date
		runLen = 1
	}
	if runLen > maxStreak {
		maxStreak, maxStart, maxEnd = runLen, runStart, active[len(active)-1].Date
	}
	latestStreak, latestStart, latestEnd = runLen, runStart, active[len(active)-1].Date
	return
}

func formatShortTime(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("Jan 2, 15:04")
}

func comma(n int) string {
	s := strconv.Itoa(n)
	if len(s) <= 3 {
		return s
	}
	sign := ""
	if strings.HasPrefix(s, "-") {
		sign = "-"
		s = s[1:]
	}
	var b strings.Builder
	first := len(s) % 3
	if first == 0 {
		first = 3
	}
	b.WriteString(s[:first])
	for i := first; i < len(s); i += 3 {
		b.WriteByte(',')
		b.WriteString(s[i : i+3])
	}
	return sign + b.String()
}

func fmtFloat(v float64, digits int) string {
	if math.IsNaN(v) || math.IsInf(v, 0) {
		return "0"
	}
	return strconv.FormatFloat(v, 'f', digits, 64)
}

func fmtPercent(v float64) string {
	return fmtFloat(v, 1) + "%"
}

func fmtDuration(seconds float64) string {
	if seconds <= 0 {
		return "0m"
	}
	total := int(math.Round(seconds))
	h := total / 3600
	m := (total % 3600) / 60
	s := total % 60
	if h > 0 {
		if m > 0 {
			return fmt.Sprintf("%dh %dm", h, m)
		}
		return fmt.Sprintf("%dh", h)
	}
	if m > 0 {
		if s > 0 && m < 10 {
			return fmt.Sprintf("%dm %ds", m, s)
		}
		return fmt.Sprintf("%dm", m)
	}
	return fmt.Sprintf("%ds", s)
}

func fmtTrackDuration(seconds float64) string {
	if seconds <= 0 {
		return "0:00"
	}
	total := int(math.Round(seconds))
	h := total / 3600
	m := (total % 3600) / 60
	s := total % 60
	if h > 0 {
		return fmt.Sprintf("%d:%02d:%02d", h, m, s)
	}
	return fmt.Sprintf("%d:%02d", m, s)
}

func writePage(path string, page PageData) error {
	funcs := template.FuncMap{
		"dur":       fmtDuration,
		"trackdur":  fmtTrackDuration,
		"pct":       fmtPercent,
		"num":       comma,
		"date":      func(t time.Time) string { return formatDate(t, page.Loc) },
		"day":       func(t time.Time) string { return formatDay(t, page.Loc) },
		"datetime":  func(t time.Time) string { return formatDateTime(t, page.Loc) },
		"month":     func(t time.Time) string { return formatMonth(t, page.Loc) },
		"timeofday": func(t time.Time) string { return formatTimeOfDay(t, page.Loc) },
		"w":         func(p float64) template.CSS { return template.CSS(fmt.Sprintf("width:%.3f%%", clamp(p, 0, 100))) },
		"h":         func(p float64) template.CSS { return template.CSS(fmt.Sprintf("height:%.3f%%", clamp(p, 0, 100))) },
		"add":       func(a, b int) int { return a + b },
		"eq":        func(a, b string) bool { return a == b },
		"lastfmArtist": func(name string) string {
			return page.LastFMLinks[lastfmArtistKey(name)]
		},
		"lastfmAlbum": func(artist, release string) string {
			return page.LastFMLinks[lastfmAlbumKey(artist, release)]
		},
		"lastfmTrack": func(artist, release, track string) string {
			return page.LastFMLinks[lastfmTrackKey(artist, release, track)]
		},
		"trackURL": func(source, sourceURL, artist, release, track string) string {
			if strings.EqualFold(source, "youtube") && strings.TrimSpace(sourceURL) != "" {
				return sourceURL
			}
			return page.LastFMLinks[lastfmTrackKey(artist, release, track)]
		},
	}
	tmpl, err := template.New("template.html").Funcs(funcs).ParseFS(templateFS, "template.html")
	if err != nil {
		return fmt.Errorf("parse template: %w", err)
	}
	var buf bytes.Buffer
	if err := tmpl.ExecuteTemplate(&buf, "template.html", page); err != nil {
		return fmt.Errorf("render template: %w", err)
	}
	dir := filepath.Dir(path)
	if dir != "." && dir != "" {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return fmt.Errorf("create output directory: %w", err)
		}
	}
	tmp, err := os.CreateTemp(dir, ".tealstats-*.html")
	if err != nil {
		return fmt.Errorf("create temporary output: %w", err)
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName)
	if _, err := tmp.Write(buf.Bytes()); err != nil {
		tmp.Close()
		return fmt.Errorf("write output: %w", err)
	}
	if err := tmp.Close(); err != nil {
		return fmt.Errorf("close output: %w", err)
	}
	if err := os.Chmod(tmpName, 0o644); err != nil {
		return fmt.Errorf("set output permissions: %w", err)
	}
	if err := os.Rename(tmpName, path); err != nil {
		return fmt.Errorf("rename output: %w", err)
	}
	return nil
}

func clamp(v, lo, hi float64) float64 {
	if v < lo {
		return lo
	}
	if v > hi {
		return hi
	}
	return v
}

func formatDate(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("Jan 2, 2006")
}

func formatDay(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("Mon, Jan 2")
}

func formatDateTime(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("Jan 2, 2006 · 15:04")
}

func formatMonth(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("Jan 2006")
}

func formatTimeOfDay(t time.Time, loc *time.Location) string {
	if t.IsZero() {
		return "—"
	}
	return t.In(loc).Format("15:04")
}

// -----------------------------------------------------------------------------
// Artwork providers, cache, and theme extraction
// -----------------------------------------------------------------------------

// Artwork is resolved once per album and cached next to the generated page.
// Re-running the generator only looks up covers that are not already on disk.
// Set Jellyfin credentials to prefer the local server; otherwise the public
// providers are tried in order: TheAudioDB, Discogs (token required), iTunes,
// and Deezer.

const artworkCacheVersion = 1

type artworkConfig struct {
	Dir          string
	Prefix       string
	JellyfinURL  string
	JellyfinKey  string
	AudioDBKey   string
	DiscogsToken string
	YouTube      map[string]ytMeta
	Refresh      bool
	OnlyMissing  bool
	Offline      bool
	RetryAfter   time.Duration
	Quiet        bool
}

type artworkEntry struct {
	File      string    `json:"file,omitempty"`
	Source    string    `json:"source,omitempty"`
	SourceURL string    `json:"source_url,omitempty"`
	Missing   bool      `json:"missing,omitempty"`
	CheckedAt time.Time `json:"checked_at"`
}

type artworkCache struct {
	Version int                      `json:"version"`
	Entries map[string]*artworkEntry `json:"entries"`
	path    string
}

type artworkRequest struct {
	Key       string
	Album     string
	Track     string
	Artist    string
	IsTrack   bool
	PlayCount int
}

type artworkHit struct {
	URL     string
	Headers map[string]string
}

type artworkProvider struct {
	Name   string
	Lookup func(context.Context, *httpClient, artworkConfig, artworkRequest) (artworkHit, error)
}

type artworkResult struct {
	Files      map[string]string
	LocalPaths map[string]string
	Entries    map[string]artworkEntry
	Total      int
	Fetched    int
	Cached     int
	Missing    int
	Sources    []string
	DirLabel   string
}

type jellyfinItemsResponse struct {
	Items []struct {
		ID                   string            `json:"Id"`
		Name                 string            `json:"Name"`
		Album                string            `json:"Album"`
		AlbumID              string            `json:"AlbumId"`
		AlbumArtist          string            `json:"AlbumArtist"`
		Artists              []string          `json:"Artists"`
		ImageTags            map[string]string `json:"ImageTags"`
		AlbumPrimaryImageTag string            `json:"AlbumPrimaryImageTag"`
		HasLyrics            bool              `json:"HasLyrics"`
	} `json:"Items"`
}

func resolveArtwork(ctx context.Context, hc *httpClient, cfg artworkConfig, plays []Play) (artworkResult, error) {
	result := artworkResult{
		Files:      map[string]string{},
		LocalPaths: map[string]string{},
		Entries:    map[string]artworkEntry{},
		DirLabel:   strings.Trim(strings.TrimSpace(cfg.Prefix), "/"),
	}
	if result.DirLabel == "" {
		result.DirLabel = filepath.ToSlash(cfg.Dir)
	}
	requests := buildArtworkRequests(plays)
	result.Total = len(requests)
	if len(requests) == 0 {
		return result, nil
	}
	if strings.TrimSpace(cfg.Dir) == "" {
		return result, fmt.Errorf("empty artwork directory")
	}
	if err := os.MkdirAll(cfg.Dir, 0o755); err != nil {
		return result, fmt.Errorf("create artwork directory: %w", err)
	}

	cache := loadArtworkCache(cfg.Dir)
	providers := artworkProviders(cfg)
	if len(providers) == 0 && !cfg.Offline {
		return result, fmt.Errorf("no artwork providers configured")
	}

	sourceHits := map[string]int{}
	changed := false
	for i, req := range requests {
		if err := ctx.Err(); err != nil {
			break
		}

		_, isYouTubeReq := cfg.YouTube[req.Key]
		entry := cache.Entries[req.Key]
		if cfg.OnlyMissing && entry != nil && entry.File != "" {
			if local := filepath.Join(cfg.Dir, entry.File); fileExists(local) {
				result.Files[req.Key] = artworkURL(cfg.Prefix, entry.File)
				result.LocalPaths[req.Key] = local
				result.Entries[req.Key] = *entry
				result.Cached++
				if entry.Source != "" {
					sourceHits[entry.Source]++
				}
				continue
			}
		}
		if entry != nil {
			// If a YouTube lookup exists for this track, ignore a cover fetched from
			// another provider so the YouTube thumbnail wins.
			if isYouTubeReq && entry.Source != "YouTube" {
				entry.File = ""
				entry.Source = ""
				entry.SourceURL = ""
				entry.Missing = false
				changed = true
			}
			if entry.File != "" {
				if local := filepath.Join(cfg.Dir, entry.File); fileExists(local) {
					result.Files[req.Key] = artworkURL(cfg.Prefix, entry.File)
					result.LocalPaths[req.Key] = local
					result.Entries[req.Key] = *entry
					result.Cached++
					if entry.Source != "" {
						sourceHits[entry.Source]++
					}
					continue
				}
				entry.File = ""
				changed = true
				if cfg.Offline {
					result.Missing++
					continue
				}
			}
			if entry.Missing && !cfg.Refresh && !isYouTubeReq && time.Since(entry.CheckedAt) < cfg.RetryAfter {
				result.Missing++
				continue
			}
		}

		if cfg.Offline {
			result.Missing++
			continue
		}

		stored, err := fetchArtwork(ctx, hc, cfg, providers, req, cache.Entries[req.Key])
		if err != nil {
			if !errors.Is(err, context.Canceled) && !cfg.Quiet {
				fmt.Fprintf(os.Stderr, "artwork: %s: %v\n", artDisplayName(req), err)
			}
		}
		if stored.Name == "" {
			cache.Entries[req.Key] = &artworkEntry{Missing: true, CheckedAt: time.Now()}
			changed = true
			result.Missing++
			continue
		}

		cache.Entries[req.Key] = &artworkEntry{
			File:      stored.Name,
			Source:    stored.Source,
			SourceURL: stored.URL,
			CheckedAt: time.Now(),
		}
		result.Files[req.Key] = artworkURL(cfg.Prefix, stored.Name)
		result.LocalPaths[req.Key] = filepath.Join(cfg.Dir, stored.Name)
		result.Entries[req.Key] = artworkEntry{
			File:      stored.Name,
			Source:    stored.Source,
			SourceURL: stored.URL,
			CheckedAt: time.Now(),
		}
		result.Fetched++
		sourceHits[stored.Source]++
		changed = true

		if !cfg.Quiet && (result.Fetched%5 == 0 || i == len(requests)-1) {
			fmt.Fprintf(os.Stderr, "artwork: %d/%d covers (%d new, %d cached, %d missing)\n",
				i+1, len(requests), result.Fetched, result.Cached, result.Missing)
		}
		if !cfg.Quiet {
			_ = sleepContext(ctx, 100*time.Millisecond)
		}
	}

	if changed && !cfg.Offline {
		if err := cache.save(); err != nil && !cfg.Quiet {
			fmt.Fprintf(os.Stderr, "artwork: save cache: %v\n", err)
		}
	}
	for source := range sourceHits {
		result.Sources = append(result.Sources, source)
	}
	sort.Strings(result.Sources)
	if !cfg.Quiet {
		fmt.Fprintf(os.Stderr, "artwork: %d covers available (%d cached, %d new, %d missing)\n",
			len(result.Files), result.Cached, result.Fetched, result.Missing)
	}
	return result, nil
}

func buildArtworkRequests(plays []Play) []artworkRequest {
	type requestAgg struct {
		req   artworkRequest
		count int
	}
	byKey := map[string]*requestAgg{}
	for _, p := range plays {
		agg := byKey[p.AlbumKey]
		if agg == nil {
			artist := ""
			if len(p.ArtistNames) > 0 {
				artist = p.ArtistNames[0]
			}
			req := artworkRequest{
				Key:    p.AlbumKey,
				Album:  p.Release,
				Track:  p.Track,
				Artist: artist,
			}
			if req.Album == "" {
				req.Album = p.Track
				req.IsTrack = true
			}
			agg = &requestAgg{req: req}
			byKey[p.AlbumKey] = agg
		}
		agg.count++
	}
	out := make([]artworkRequest, 0, len(byKey))
	for _, agg := range byKey {
		agg.req.PlayCount = agg.count
		out = append(out, agg.req)
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].PlayCount != out[j].PlayCount {
			return out[i].PlayCount > out[j].PlayCount
		}
		return out[i].Album < out[j].Album
	})
	return out
}

func artworkURL(prefix, file string) string {
	prefix = strings.Trim(prefix, "/")
	if prefix == "" {
		return file
	}
	return prefix + "/" + file
}

func artDisplayName(req artworkRequest) string {
	if req.IsTrack {
		return req.Track + " — " + req.Artist
	}
	return req.Album + " — " + req.Artist
}

func artworkPrefix(outputDir, artDir string) string {
	rel, err := filepath.Rel(outputDir, artDir)
	if err != nil {
		rel = artDir
	}
	return filepath.ToSlash(rel)
}

func artworkProviders(cfg artworkConfig) []artworkProvider {
	var providers []artworkProvider
	if len(cfg.YouTube) > 0 {
		providers = append(providers, artworkProvider{Name: "YouTube", Lookup: lookupYouTubeArtwork})
	}
	providers = append(providers, artworkProvider{Name: "TheAudioDB", Lookup: lookupAudioDB})
	if strings.TrimSpace(cfg.DiscogsToken) != "" {
		providers = append(providers, artworkProvider{Name: "Discogs", Lookup: lookupDiscogs})
	}
	providers = append(providers,
		artworkProvider{Name: "iTunes", Lookup: lookupITunes},
		artworkProvider{Name: "Deezer", Lookup: lookupDeezer},
	)
	// Jellyfin is a local library fallback: only use it after the online sources
	// have failed to provide a cover.
	if strings.TrimSpace(cfg.JellyfinURL) != "" && strings.TrimSpace(cfg.JellyfinKey) != "" {
		providers = append(providers, artworkProvider{Name: "Jellyfin", Lookup: lookupJellyfin})
	}
	return providers
}

type artworkStored struct {
	Name   string
	Source string
	URL    string
}

// fetchArtwork tries each provider in order and verifies the returned image by
// downloading it. A provider that returns a dead image URL falls through to the
// next provider instead of blocking the album.
func fetchArtwork(ctx context.Context, hc *httpClient, cfg artworkConfig, providers []artworkProvider, req artworkRequest, old *artworkEntry) (artworkStored, error) {
	var lastErr error
	for _, provider := range providers {
		hit, err := provider.Lookup(ctx, hc, cfg, req)
		if err != nil {
			lastErr = fmt.Errorf("%s: %w", provider.Name, err)
			if ctx.Err() != nil {
				return artworkStored{}, ctx.Err()
			}
			continue
		}
		if hit.URL == "" {
			continue
		}
		name, err := storeArtwork(ctx, hc, cfg, req.Key, hit, old)
		if err != nil {
			lastErr = fmt.Errorf("%s: %w", provider.Name, err)
			continue
		}
		return artworkStored{Name: name, Source: provider.Name, URL: hit.URL}, nil
	}
	return artworkStored{}, lastErr
}

func lookupYouTubeArtwork(ctx context.Context, hc *httpClient, cfg artworkConfig, req artworkRequest) (artworkHit, error) {
	if m, ok := cfg.YouTube[req.Key]; ok && strings.TrimSpace(m.Thumb) != "" {
		return artworkHit{URL: m.Thumb}, nil
	}
	return artworkHit{}, nil
}

func lookupJellyfin(ctx context.Context, hc *httpClient, cfg artworkConfig, req artworkRequest) (artworkHit, error) {
	base := strings.TrimRight(strings.TrimSpace(cfg.JellyfinURL), "/")
	if !strings.Contains(base, "://") {
		base = "https://" + base
	}
	if base == "" {
		return artworkHit{}, nil
	}
	headers := map[string]string{"X-Emby-Token": cfg.JellyfinKey}

	itemType := "MusicAlbum"
	name := req.Album
	artist := req.Artist
	if req.IsTrack {
		itemType = "Audio"
		name = req.Track
	}

	q := url.Values{}
	q.Set("searchTerm", strings.TrimSpace(artist+" "+name))
	q.Set("IncludeItemTypes", itemType)
	q.Set("Recursive", "true")
	q.Set("Limit", "12")
	q.Set("Fields", "AlbumPrimaryImageTag")

	var resp jellyfinItemsResponse
	if err := hc.getJSONHeaders(ctx, base+"/Items?"+q.Encode(), headers, &resp); err != nil {
		return artworkHit{}, err
	}

	best := -1.0
	var bestID string
	for _, item := range resp.Items {
		candidate := item.Name
		if itemType == "Audio" {
			candidate = item.Album
			if candidate == "" {
				candidate = item.Name
			}
		}
		score := 0.75*artNameScore(name, candidate) + 0.25*artNameScore(artist, jellyfinArtist(item.AlbumArtist, item.Artists))
		if score < 0.6 || score <= best {
			continue
		}
		id := item.ID
		if itemType == "Audio" {
			if item.AlbumID != "" {
				id = item.AlbumID
			}
			if item.AlbumPrimaryImageTag == "" && len(item.ImageTags) == 0 && item.AlbumID == "" {
				continue
			}
		} else if item.ImageTags["Primary"] == "" {
			continue
		}
		if id == "" {
			continue
		}
		best = score
		bestID = id
	}
	if bestID == "" {
		return artworkHit{}, nil
	}
	return artworkHit{
		URL:     base + "/Items/" + url.PathEscape(bestID) + "/Images/Primary?maxWidth=400&maxHeight=400&quality=90",
		Headers: headers,
	}, nil
}

func jellyfinArtist(albumArtist string, artists []string) string {
	if albumArtist != "" {
		return albumArtist
	}
	if len(artists) > 0 {
		return artists[0]
	}
	return ""
}

func lookupAudioDB(ctx context.Context, hc *httpClient, cfg artworkConfig, req artworkRequest) (artworkHit, error) {
	key := strings.TrimSpace(cfg.AudioDBKey)
	if key == "" {
		key = "123"
	}
	if req.IsTrack {
		q := url.Values{}
		q.Set("s", req.Artist)
		q.Set("t", req.Track)
		u := "https://www.theaudiodb.com/api/v1/json/" + url.PathEscape(key) + "/searchtrack.php?" + q.Encode()
		var resp struct {
			Track []struct {
				StrTrack      string `json:"strTrack"`
				StrArtist     string `json:"strArtist"`
				StrAlbum      string `json:"strAlbum"`
				StrTrackThumb string `json:"strTrackThumb"`
				StrAlbumThumb string `json:"strAlbumThumb"`
			} `json:"track"`
		}
		if err := hc.getJSON(ctx, u, &resp); err != nil {
			return artworkHit{}, err
		}
		best := 0.0
		var bestURL string
		for _, item := range resp.Track {
			score := 0.75*artNameScore(req.Track, item.StrTrack) + 0.25*artNameScore(req.Artist, item.StrArtist)
			if score < 0.6 || score <= best {
				continue
			}
			image := item.StrTrackThumb
			if image == "" {
				image = item.StrAlbumThumb
			}
			if image == "" {
				continue
			}
			best = score
			bestURL = image
		}
		return artworkHit{URL: bestURL}, nil
	}

	q := url.Values{}
	q.Set("a", req.Album)
	if req.Artist != "" {
		q.Set("s", req.Artist)
	}
	u := "https://www.theaudiodb.com/api/v1/json/" + url.PathEscape(key) + "/searchalbum.php?" + q.Encode()
	var resp struct {
		Album []struct {
			StrAlbum        string `json:"strAlbum"`
			StrArtist       string `json:"strArtist"`
			StrAlbumThumb   string `json:"strAlbumThumb"`
			StrAlbumThumbHQ string `json:"strAlbumThumbHQ"`
		} `json:"album"`
	}
	if err := hc.getJSON(ctx, u, &resp); err != nil {
		return artworkHit{}, err
	}
	best := 0.0
	var bestURL string
	for _, item := range resp.Album {
		score := 0.75*artNameScore(req.Album, item.StrAlbum) + 0.25*artNameScore(req.Artist, item.StrArtist)
		if score < 0.6 || score <= best {
			continue
		}
		image := item.StrAlbumThumbHQ
		if image == "" {
			image = item.StrAlbumThumb
		}
		if image == "" {
			continue
		}
		best = score
		bestURL = image
	}
	return artworkHit{URL: bestURL}, nil
}

func lookupDiscogs(ctx context.Context, hc *httpClient, cfg artworkConfig, req artworkRequest) (artworkHit, error) {
	token := strings.TrimSpace(cfg.DiscogsToken)
	if token == "" {
		return artworkHit{}, nil
	}
	q := url.Values{}
	q.Set("q", strings.TrimSpace(req.Artist+" "+req.Album))
	q.Set("type", "release")
	q.Set("per_page", "10")
	headers := map[string]string{"Authorization": "Discogs token=" + token}
	u := "https://api.discogs.com/database/search?" + q.Encode()

	var resp struct {
		Results []struct {
			Title      string `json:"title"`
			Thumb      string `json:"thumb"`
			CoverImage string `json:"cover_image"`
		} `json:"results"`
	}
	if err := hc.getJSONHeaders(ctx, u, headers, &resp); err != nil {
		return artworkHit{}, err
	}

	best := 0.0
	var bestURL string
	for _, item := range resp.Results {
		title := item.Title
		artist := ""
		if i := strings.Index(title, " - "); i >= 0 {
			artist = strings.TrimSpace(title[:i])
			title = strings.TrimSpace(title[i+3:])
		}
		score := 0.75*artNameScore(req.Album, title) + 0.25*artNameScore(req.Artist, artist)
		if score < 0.6 || score <= best {
			continue
		}
		image := item.CoverImage
		if image == "" {
			image = item.Thumb
		}
		if image == "" {
			continue
		}
		best = score
		bestURL = image
	}
	return artworkHit{URL: bestURL}, nil
}

func lookupITunes(ctx context.Context, hc *httpClient, cfg artworkConfig, req artworkRequest) (artworkHit, error) {
	entity := "album"
	if req.IsTrack {
		entity = "song"
	}
	q := url.Values{}
	q.Set("term", strings.TrimSpace(req.Artist+" "+req.Album))
	q.Set("entity", entity)
	q.Set("limit", "10")
	u := "https://itunes.apple.com/search?" + q.Encode()

	var resp struct {
		Results []struct {
			ArtistName     string `json:"artistName"`
			CollectionName string `json:"collectionName"`
			TrackName      string `json:"trackName"`
			ArtworkURL100  string `json:"artworkUrl100"`
		} `json:"results"`
	}
	if err := hc.getJSON(ctx, u, &resp); err != nil {
		return artworkHit{}, err
	}

	best := 0.0
	var bestURL string
	for _, item := range resp.Results {
		candidate := item.CollectionName
		if req.IsTrack {
			candidate = item.TrackName
			if candidate == "" {
				candidate = item.CollectionName
			}
		}
		score := 0.75*artNameScore(req.Album, candidate) + 0.25*artNameScore(req.Artist, item.ArtistName)
		if score < 0.6 || score <= best || item.ArtworkURL100 == "" {
			continue
		}
		best = score
		bestURL = strings.Replace(item.ArtworkURL100, "100x100bb", "400x400bb", 1)
	}
	return artworkHit{URL: bestURL}, nil
}

func lookupDeezer(ctx context.Context, hc *httpClient, cfg artworkConfig, req artworkRequest) (artworkHit, error) {
	kind := "album"
	if req.IsTrack {
		kind = "track"
	}
	q := url.Values{}
	q.Set("q", strings.TrimSpace(req.Artist+" "+req.Album))
	q.Set("limit", "10")
	u := "https://api.deezer.com/search/" + kind + "?" + q.Encode()

	type deezerItem struct {
		Title  string `json:"title"`
		Artist struct {
			Name string `json:"name"`
		} `json:"artist"`
		Album struct {
			Title       string `json:"title"`
			Cover       string `json:"cover"`
			CoverMedium string `json:"cover_medium"`
			CoverBig    string `json:"cover_big"`
		} `json:"album"`
		Cover       string `json:"cover"`
		CoverMedium string `json:"cover_medium"`
		CoverBig    string `json:"cover_big"`
	}
	var resp struct {
		Data []deezerItem `json:"data"`
	}
	if err := hc.getJSON(ctx, u, &resp); err != nil {
		return artworkHit{}, err
	}

	best := 0.0
	var bestURL string
	for _, item := range resp.Data {
		candidate := item.Title
		artist := item.Artist.Name
		image := item.CoverBig
		if image == "" {
			image = item.CoverMedium
		}
		if req.IsTrack {
			if item.Album.Title != "" {
				candidate = item.Album.Title
			}
			if item.Album.CoverBig != "" {
				image = item.Album.CoverBig
			} else if item.Album.CoverMedium != "" {
				image = item.Album.CoverMedium
			}
		}
		score := 0.75*artNameScore(req.Album, candidate) + 0.25*artNameScore(req.Artist, artist)
		if score < 0.6 || score <= best || image == "" {
			continue
		}
		best = score
		bestURL = image
	}
	return artworkHit{URL: bestURL}, nil
}

func storeArtwork(ctx context.Context, hc *httpClient, cfg artworkConfig, key string, hit artworkHit, old *artworkEntry) (string, error) {
	data, _, err := hc.getBytes(ctx, hit.URL, hit.Headers)
	if err != nil {
		return "", err
	}
	if len(data) < 512 {
		return "", fmt.Errorf("image response too small")
	}
	ext, ok := imageExtension(data)
	if !ok {
		return "", fmt.Errorf("response is not a supported image")
	}
	sum := sha256.Sum256([]byte(key))
	name := hex.EncodeToString(sum[:10]) + ext
	if err := writeFileAtomic(filepath.Join(cfg.Dir, name), data, 0o644); err != nil {
		return "", err
	}
	if old != nil && old.File != "" && old.File != name {
		_ = os.Remove(filepath.Join(cfg.Dir, old.File))
	}
	return name, nil
}

func imageExtension(data []byte) (string, bool) {
	switch {
	case len(data) >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF:
		return ".jpg", true
	case len(data) >= 8 && bytes.HasPrefix(data, []byte{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}):
		return ".png", true
	case len(data) >= 6 && (bytes.HasPrefix(data, []byte("GIF87a")) || bytes.HasPrefix(data, []byte("GIF89a"))):
		return ".gif", true
	case len(data) >= 12 && bytes.HasPrefix(data, []byte("RIFF")) && string(data[8:12]) == "WEBP":
		return ".webp", true
	default:
		return "", false
	}
}

func artNameScore(want, candidate string) float64 {
	a := normalizeArtName(want)
	b := normalizeArtName(candidate)
	if a == "" || b == "" {
		return 0
	}
	if a == b {
		return 1
	}
	if strings.Contains(b, a) || strings.Contains(a, b) {
		return 0.82
	}
	aw := strings.Fields(a)
	bw := strings.Fields(b)
	if len(aw) == 0 || len(bw) == 0 {
		return 0
	}
	set := make(map[string]struct{}, len(aw))
	for _, word := range aw {
		set[word] = struct{}{}
	}
	common := 0
	for _, word := range bw {
		if _, ok := set[word]; ok {
			common++
			delete(set, word)
		}
	}
	if common == 0 {
		return 0
	}
	return float64(common) / float64(len(aw)+len(bw)-common)
}

func normalizeArtName(s string) string {
	var b strings.Builder
	space := false
	for _, r := range strings.ToLower(s) {
		if unicode.IsLetter(r) || unicode.IsDigit(r) {
			b.WriteRune(r)
			space = false
			continue
		}
		if !space && b.Len() > 0 {
			b.WriteByte(' ')
			space = true
		}
	}
	return strings.TrimSpace(b.String())
}

func loadArtworkCache(dir string) *artworkCache {
	cache := &artworkCache{
		Version: artworkCacheVersion,
		Entries: map[string]*artworkEntry{},
		path:    filepath.Join(dir, ".cache.json"),
	}
	data, err := os.ReadFile(cache.path)
	if err != nil {
		return cache
	}
	var loaded artworkCache
	if err := json.Unmarshal(data, &loaded); err != nil || loaded.Version != artworkCacheVersion {
		return cache
	}
	if loaded.Entries != nil {
		cache.Entries = loaded.Entries
	}
	for key, entry := range cache.Entries {
		if entry == nil {
			delete(cache.Entries, key)
			continue
		}
		if entry.File != "" {
			if _, err := os.Stat(filepath.Join(dir, entry.File)); err != nil {
				entry.File = ""
			}
		}
	}
	return cache
}

func (c *artworkCache) save() error {
	if c.path == "" {
		return nil
	}
	data, err := json.MarshalIndent(c, "", "  ")
	if err != nil {
		return err
	}
	data = append(data, '\n')
	return writeFileAtomic(c.path, data, 0o644)
}

func writeFileAtomic(path string, data []byte, perm os.FileMode) error {
	dir := filepath.Dir(path)
	if dir != "." && dir != "" {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return err
		}
	}
	tmp, err := os.CreateTemp(dir, ".tealstats-*")
	if err != nil {
		return err
	}
	name := tmp.Name()
	defer os.Remove(name)
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Chmod(name, perm); err != nil {
		return err
	}
	return os.Rename(name, path)
}

// applyArtwork fills in every artwork URL on the page and reports how many
// entities ended up with a cover.
func applyArtwork(page *PageData, result artworkResult) {
	page.ArtworkEnabled = true
	page.ArtworkDirLabel = result.DirLabel
	page.ArtworkCount = len(result.Files)
	page.ArtworkCached = result.Cached
	page.ArtworkFetched = result.Fetched
	page.ArtworkMissing = result.Missing
	page.ArtworkSources = result.Sources
	if data, err := json.Marshal(result.Files); err == nil {
		page.LiveArtworkJSON = template.JS(data)
	}

	for i := range page.TopAlbums {
		page.TopAlbums[i].Artwork = result.Files[page.TopAlbums[i].Key]
	}
	for i := range page.AllAlbums {
		page.AllAlbums[i].Artwork = result.Files[page.AllAlbums[i].Key]
	}
	for i := range page.TopTracks {
		page.TopTracks[i].Artwork = trackArtwork(result.Files, page.TopTracks[i].Key, page.TopTracks[i].AlbumKey)
	}
	for i := range page.AllTracks {
		page.AllTracks[i].Artwork = trackArtwork(result.Files, page.AllTracks[i].Key, page.AllTracks[i].AlbumKey)
	}
	for i := range page.Repeats {
		page.Repeats[i].Artwork = trackArtwork(result.Files, page.Repeats[i].Key, page.Repeats[i].AlbumKey)
	}
	for i := range page.AllRepeats {
		page.AllRepeats[i].Artwork = trackArtwork(result.Files, page.AllRepeats[i].Key, page.AllRepeats[i].AlbumKey)
	}
	for i := range page.Recent {
		page.Recent[i].Artwork = trackArtwork(result.Files, page.Recent[i].TrackKey, page.Recent[i].AlbumKey)
	}
	for i := range page.FullLog {
		page.FullLog[i].Artwork = trackArtwork(result.Files, page.FullLog[i].TrackKey, page.FullLog[i].AlbumKey)
	}
}

func trackArtwork(files map[string]string, trackKey, albumKey string) string {
	if art := files[albumKey]; art != "" {
		return art
	}
	return files[trackKey]
}

// storeArtworkMetadata writes the resolved file name and provider onto each
// play so the JSON data cache carries the artwork reference itself.
func storeArtworkMetadata(plays []Play, entries map[string]artworkEntry) {
	for i := range plays {
		p := &plays[i]
		entry, ok := entries[p.AlbumKey]
		if !ok || entry.File == "" {
			continue
		}
		p.ArtworkFile = entry.File
		p.ArtworkSource = entry.Source
		p.ArtworkSourceURL = entry.SourceURL
	}
}

func fileExists(path string) bool {
	info, err := os.Stat(path)
	return err == nil && !info.IsDir()
}

// ---------------------------------------------------------------------------
// Dynamic theme

type artworkTheme struct {
	Hue  float64
	Sat  float64
	Hue2 float64
	Sat2 float64
}

func applyArtworkTheme(page *PageData, result artworkResult, plays []Play) {
	//topMonthPlays := topMonthPlays(plays, page.Loc, 12)
	topMonthPlays := page.TopTracks[:12]
	//fmt.Printf("topMonthPlays: %+v\n", topMonthPlays)
	for _, play := range topMonthPlays {
		path := play.Artwork
		fmt.Printf("play.Artwork = %s\n", path)
		//if path == "" {
		//path = result.LocalPaths[play.TrackKey]
		//}
		if path == "" {
			continue
		}
		theme, err := extractArtworkTheme(path)
		if err != nil {
			continue
		}
		page.ThemeCSS = template.CSS(artworkThemeCSS(theme))
		page.ThemeColorLight = hslHex(theme.Hue, 0.20, 0.973)
		page.ThemeColorDark = hslHex(theme.Hue, 0.22, 0.055)
		page.ThemeFrom = play.Name + " — " + play.ArtistName
		return
	}
}

// topMonthPlays ranks tracks by play count in the latest month of data.
func topMonthPlays(plays []Play, loc *time.Location, n int) []Play {
	if len(plays) == 0 {
		return nil
	}
	if loc == nil {
		loc = time.Local
	}
	lastPlayed := plays[0].Played
	for _, p := range plays[1:] {
		if p.Played.After(lastPlayed) {
			lastPlayed = p.Played
		}
	}
	lastLocal := lastPlayed.In(loc)
	start := time.Date(lastLocal.Year(), lastLocal.Month(), 1, 0, 0, 0, 0, loc)
	end := start.AddDate(0, 1, 0)
	type trackMonth struct {
		play  Play
		count int
		time  float64
		last  time.Time
	}
	byKey := map[string]*trackMonth{}
	for _, p := range plays {
		played := p.Played.In(loc)
		if played.Before(start) || !played.Before(end) {
			continue
		}
		agg := byKey[p.TrackKey]
		if agg == nil {
			agg = &trackMonth{play: p}
			byKey[p.TrackKey] = agg
		}
		agg.play = p
		agg.count++
		agg.time += p.Duration
		agg.last = p.Played
	}
	ranked := make([]*trackMonth, 0, len(byKey))
	for _, agg := range byKey {
		ranked = append(ranked, agg)
	}
	sort.SliceStable(ranked, func(i, j int) bool {
		if ranked[i].count != ranked[j].count {
			return ranked[i].count > ranked[j].count
		}
		if ranked[i].time != ranked[j].time {
			return ranked[i].time > ranked[j].time
		}
		if !ranked[i].last.Equal(ranked[j].last) {
			return ranked[i].last.After(ranked[j].last)
		}
		return ranked[i].play.Track < ranked[j].play.Track
	})
	if n > len(ranked) {
		n = len(ranked)
	}
	out := make([]Play, 0, n)
	for i := 0; i < n; i++ {
		out = append(out, ranked[i].play)
	}
	return out
}

func extractArtworkTheme(path string) (artworkTheme, error) {
	f, err := os.Open(path)
	if err != nil {
		return artworkTheme{}, err
	}
	defer f.Close()
	img, _, err := image.Decode(f)
	if err != nil {
		return artworkTheme{}, err
	}

	bounds := img.Bounds()
	width, height := bounds.Dx(), bounds.Dy()
	if width <= 0 || height <= 0 {
		return artworkTheme{}, fmt.Errorf("empty image")
	}
	step := 1
	if largest := max(width, height); largest > 96 {
		step = (largest + 95) / 96
	}

	type hueBucket struct {
		weight float64
		sat    float64
	}
	buckets := make([]hueBucket, 36)
	totalWeight := 0.0
	samples := 0
	for y := bounds.Min.Y; y < bounds.Max.Y; y += step {
		for x := bounds.Min.X; x < bounds.Max.X; x += step {
			r, g, b, _ := img.At(x, y).RGBA()
			rf := float64(r) / 65535
			gf := float64(g) / 65535
			bf := float64(b) / 65535
			hue, sat, light := rgbToHSL(rf, gf, bf)
			if sat < 0.20 || light < 0.10 || light > 0.90 {
				continue
			}
			weight := sat * (1 - 0.7*math.Abs(light-0.5))
			if weight < 0.03 {
				continue
			}
			idx := int(hue/10) % len(buckets)
			buckets[idx].weight += weight
			buckets[idx].sat += sat * weight
			totalWeight += weight
			samples++
		}
	}
	if samples < 20 || totalWeight <= 0 {
		return artworkTheme{}, fmt.Errorf("not enough colorful pixels")
	}

	primary := -1
	for i := range buckets {
		if primary < 0 || buckets[i].weight > buckets[primary].weight {
			primary = i
		}
	}
	if primary < 0 || buckets[primary].weight < totalWeight*0.04 {
		return artworkTheme{}, fmt.Errorf("no dominant color")
	}
	hue := (float64(primary) + 0.5) * 10
	sat := clamp(buckets[primary].sat/buckets[primary].weight, 0.45, 0.82)

	secondary := -1
	for i := range buckets {
		if i == primary || buckets[i].weight <= 0 {
			continue
		}
		candidateHue := (float64(i) + 0.5) * 10
		if hueDistance(candidateHue, hue) < 35 {
			continue
		}
		if secondary < 0 || buckets[i].weight > buckets[secondary].weight {
			secondary = i
		}
	}
	hue2 := math.Mod(hue+28, 360)
	sat2 := clamp(sat*0.9, 0.40, 0.80)
	if secondary >= 0 && buckets[secondary].weight >= totalWeight*0.03 {
		hue2 = (float64(secondary) + 0.5) * 10
		sat2 = clamp(buckets[secondary].sat/buckets[secondary].weight, 0.40, 0.80)
	}

	return artworkTheme{Hue: hue, Sat: sat, Hue2: hue2, Sat2: sat2}, nil
}

func artworkThemeCSS(t artworkTheme) string {
	lightAccent := hslCSS(t.Hue, t.Sat, 39)
	lightAccent2 := hslCSS(t.Hue2, t.Sat2, 44)
	darkAccent := hslCSS(t.Hue, clamp(t.Sat+0.04, 0.40, 0.90), 64)
	darkAccent2 := hslCSS(t.Hue2, clamp(t.Sat2+0.04, 0.40, 0.90), 68)

	light := fmt.Sprintf(":root{--accent:%s;--accent-2:%s;--accent-ink:%s;--bg:%s;--surface:%s;--surface-2:%s;--border:%s;--shadow:%s;--seg-0:%s;--seg-1:%s;}",
		lightAccent, lightAccent2, inkFor(t.Hue, t.Sat, 39),
		hslCSS(t.Hue, 0.20, 97.3), hslCSS(t.Hue, 0.18, 99.5), hslCSS(t.Hue, 0.18, 92.5),
		hslaCSS(t.Hue, 0.35, 15, 0.10), fmt.Sprintf("0 16px 40px %s", hslaCSS(t.Hue, 0.55, 8, 0.10)),
		lightAccent, lightAccent2)
	dark := fmt.Sprintf("@media (prefers-color-scheme: dark){:root{--accent:%s;--accent-2:%s;--accent-ink:%s;--bg:%s;--surface:%s;--surface-2:%s;--border:%s;--shadow:%s;--seg-0:%s;--seg-1:%s;}}",
		darkAccent, darkAccent2, inkFor(t.Hue, clamp(t.Sat+0.04, 0.40, 0.90), 64),
		hslCSS(t.Hue, 0.24, 5.5), hslCSS(t.Hue, 0.20, 9.0), hslCSS(t.Hue, 0.20, 14.0),
		hslaCSS(t.Hue, 0.60, 82, 0.16), "0 18px 50px rgba(0, 0, 0, 0.50)",
		darkAccent, darkAccent2)
	return light + "\n" + dark + "\n"
}

func hueDistance(a, b float64) float64 {
	d := math.Mod(math.Abs(a-b), 360)
	if d > 180 {
		d = 360 - d
	}
	return d
}

func hslCSS(h, s, l float64) string {
	return fmt.Sprintf("hsl(%.1f %.1f%% %.1f%%)", normalizeHue(h), clamp(s, 0, 1)*100, clamp(l, 0, 100))
}

func hslaCSS(h, s, l, a float64) string {
	return fmt.Sprintf("hsla(%.1f, %.1f%%, %.1f%%, %.2f)", normalizeHue(h), clamp(s, 0, 1)*100, clamp(l, 0, 100), clamp(a, 0, 1))
}

func hslHex(h, s, l float64) string {
	r, g, b := hslToRGB(h, s, l)
	return fmt.Sprintf("#%02x%02x%02x", int(math.Round(r*255)), int(math.Round(g*255)), int(math.Round(b*255)))
}

func inkFor(h, s, l float64) string {
	r, g, b := hslToRGB(h, s, l)
	lum := 0.2126*linearChannel(r) + 0.7152*linearChannel(g) + 0.0722*linearChannel(b)
	if lum > 0.25 {
		return "#04211e"
	}
	return "#ffffff"
}

func linearChannel(c float64) float64 {
	if c <= 0.03928 {
		return c / 12.92
	}
	return math.Pow((c+0.055)/1.055, 2.4)
}

func normalizeHue(h float64) float64 {
	h = math.Mod(h, 360)
	if h < 0 {
		h += 360
	}
	return h
}

func rgbToHSL(r, g, b float64) (h, s, l float64) {
	maxC := math.Max(r, math.Max(g, b))
	minC := math.Min(r, math.Min(g, b))
	l = (maxC + minC) / 2
	if maxC == minC {
		return 0, 0, l
	}
	d := maxC - minC
	if l > 0.5 {
		s = d / (2 - maxC - minC)
	} else {
		s = d / (maxC + minC)
	}
	switch maxC {
	case r:
		h = (g - b) / d
		if g < b {
			h += 6
		}
	case g:
		h = (b-r)/d + 2
	case b:
		h = (r-g)/d + 4
	}
	h *= 60
	if math.IsNaN(h) {
		h = 0
	}
	return h, s, l
}

func hslToRGB(h, s, l float64) (r, g, b float64) {
	h = normalizeHue(h) / 360
	if s == 0 {
		return l, l, l
	}
	var q float64
	if l < 0.5 {
		q = l * (1 + s)
	} else {
		q = l + s - l*s
	}
	p := 2*l - q
	return hueToRGB(p, q, h+1.0/3), hueToRGB(p, q, h), hueToRGB(p, q, h-1.0/3)
}

func hueToRGB(p, q, t float64) float64 {
	if t < 0 {
		t++
	}
	if t > 1 {
		t--
	}
	switch {
	case t < 1.0/6:
		return p + (q-p)*6*t
	case t < 1.0/2:
		return q
	case t < 2.0/3:
		return p + (q-p)*(2.0/3-t)*6
	default:
		return p
	}
}

// -----------------------------------------------------------------------------
// JSON data cache types, loading, and atomic saving
// -----------------------------------------------------------------------------

// The JSON data cache keeps everything that is needed to render the page
// without contacting the AT Protocol collection again. Plays only reference
// unique artist, album, and track records by stable ID; the names, Last.fm
// links, and artwork references live once on those records. Artwork bytes stay
// in their own cache next to the images.

const dataCacheVersion = 3

type cacheMeta struct {
	Handle               string    `json:"handle,omitempty"`
	DID                  string    `json:"did"`
	Collection           string    `json:"collection"`
	PDS                  string    `json:"pds,omitempty"`
	TZ                   string    `json:"tz,omitempty"`
	StatusCollection     string    `json:"status_collection,omitempty"`
	StatusRKey           string    `json:"status_rkey,omitempty"`
	RecordCount          int       `json:"record_count"`
	Skipped              int       `json:"skipped"`
	InvalidDurations     int       `json:"invalid_durations"`
	SyncedAt             time.Time `json:"synced_at"`
	ToolkitMode          string    `json:"toolkit_mode,omitempty"`
	ToolkitImported      int       `json:"toolkit_imported,omitempty"`
	RockskyScrobbleCount int       `json:"rocksky_scrobble_count,omitempty"`
}

// ArtistRecord is one unique artist name.
type ArtistRecord struct {
	ID      string `json:"id"`
	Name    string `json:"name"`
	LastFM  string `json:"lastFM,omitempty"`
	Checked bool   `json:"lastFMChecked,omitempty"`
}

// AlbumRecord is one unique album grouping (the same key used in Play).
type AlbumRecord struct {
	ID               string `json:"id"`
	Key              string `json:"key"`
	Name             string `json:"name"`
	ArtistCredit     string `json:"artistCredit"`
	ArtistName       string `json:"artistName"`
	Release          string `json:"release,omitempty"`
	LastFM           string `json:"lastFM,omitempty"`
	Checked          bool   `json:"lastFMChecked,omitempty"`
	ArtworkFile      string `json:"artworkFile,omitempty"`
	ArtworkSource    string `json:"artworkSource,omitempty"`
	ArtworkSourceURL string `json:"artworkSourceURL,omitempty"`
}

// TrackRecord is one unique track (the same key used in Play).
type TrackRecord struct {
	ID           string   `json:"id"`
	Key          string   `json:"key"`
	Name         string   `json:"name"`
	ArtistCredit string   `json:"artistCredit"`
	ArtistName   string   `json:"artistName"`
	Release      string   `json:"release,omitempty"`
	AlbumID      string   `json:"album"`
	ArtistIDs    []string `json:"artists,omitempty"`
	LastFM       string   `json:"lastFM,omitempty"`
	Checked      bool     `json:"lastFMChecked,omitempty"`
	Source       string   `json:"source,omitempty"`
	SourceURL    string   `json:"sourceURL,omitempty"`
}

// cachedPlay is the compact on-disk form of a play.
type cachedPlay struct {
	URI      string    `json:"uri"`
	TrackID  string    `json:"track"`
	AlbumID  string    `json:"album,omitempty"`
	Played   time.Time `json:"played"`
	Client   string    `json:"client,omitempty"`
	Duration float64   `json:"duration,omitempty"`
}

type cacheFile struct {
	Version int                      `json:"version"`
	Meta    cacheMeta                `json:"meta"`
	Artists map[string]*ArtistRecord `json:"artists"`
	Albums  map[string]*AlbumRecord  `json:"albums"`
	Tracks  map[string]*TrackRecord  `json:"tracks"`
	Plays   []cachedPlay             `json:"plays"`
	Lyrics  map[string]*LyricsRecord `json:"lyrics,omitempty"`
	YouTube map[string]ytMeta        `json:"youtube,omitempty"`
	Genres  *GenreCache              `json:"genres,omitempty"`
}

// dataCache is the in-memory view used by the rest of the program.
type dataCache struct {
	Version int
	Meta    cacheMeta
	Artists map[string]*ArtistRecord
	Albums  map[string]*AlbumRecord
	Tracks  map[string]*TrackRecord
	Plays   []Play
	Known   map[string]bool
	Lyrics  map[string]*LyricsRecord
	YouTube map[string]ytMeta
	Genres  *GenreCache
}

func emptyDataCache() dataCache {
	return dataCache{
		Version: dataCacheVersion,
		Artists: map[string]*ArtistRecord{},
		Albums:  map[string]*AlbumRecord{},
		Tracks:  map[string]*TrackRecord{},
		Known:   map[string]bool{},
		Lyrics:  map[string]*LyricsRecord{},
		YouTube: map[string]ytMeta{},
		Genres:  newGenreCache(),
	}
}

func loadDataCache(path string) (dataCache, error) {
	var raw struct {
		Version int                      `json:"version"`
		Meta    cacheMeta                `json:"meta"`
		Artists map[string]*ArtistRecord `json:"artists"`
		Albums  map[string]*AlbumRecord  `json:"albums"`
		Tracks  map[string]*TrackRecord  `json:"tracks"`
		Plays   []json.RawMessage        `json:"plays"`
		LastFM  map[string]bool          `json:"lastfm"`
		Lyrics  map[string]*LyricsRecord `json:"lyrics"`
		YouTube map[string]ytMeta        `json:"youtube"`
		Genres  *GenreCache              `json:"genres"`
	}
	data, err := os.ReadFile(path)
	if err != nil {
		return emptyDataCache(), err
	}
	if err := json.Unmarshal(data, &raw); err != nil {
		return emptyDataCache(), fmt.Errorf("decode JSON: %w", err)
	}

	if raw.Version >= dataCacheVersion {
		file := cacheFile{
			Version: raw.Version,
			Meta:    raw.Meta,
			Artists: raw.Artists,
			Albums:  raw.Albums,
			Tracks:  raw.Tracks,
			Lyrics:  raw.Lyrics,
			YouTube: raw.YouTube,
			Genres:  raw.Genres,
		}
		for _, rawPlay := range raw.Plays {
			var play cachedPlay
			if err := json.Unmarshal(rawPlay, &play); err != nil {
				return emptyDataCache(), fmt.Errorf("decode play: %w", err)
			}
			file.Plays = append(file.Plays, play)
		}
		return expandCache(file), nil
	}

	// Version 1 stored full play records plus an optional top-level lastfm
	// URL->exists map. Version 2 moved those fields onto each play. Read both
	// shapes, then normalize into unique records.
	var legacy []Play
	for _, rawPlay := range raw.Plays {
		var play legacyPlay
		if err := json.Unmarshal(rawPlay, &play); err != nil {
			return emptyDataCache(), fmt.Errorf("decode legacy play: %w", err)
		}
		play.normalize()
		legacy = append(legacy, play.Play)
	}
	if len(raw.LastFM) > 0 {
		migrateLegacyLastFM(legacy, raw.LastFM)
	}
	cache := buildCache(raw.Meta, legacy, nil, nil, nil, emptyDataCache())
	cache.Version = raw.Version
	return cache, nil
}

// legacyPlay accepts both the version 1 capitalized field names and the
// version 2 snake_case metadata keys.
type legacyPlay struct {
	Play
	Version2ArtistLastFM   string `json:"artist_lastfm"`
	Version2AlbumLastFM    string `json:"album_lastfm"`
	Version2TrackLastFM    string `json:"track_lastfm"`
	Version2ArtistChecked  bool   `json:"artist_lastfm_checked"`
	Version2AlbumChecked   bool   `json:"album_lastfm_checked"`
	Version2TrackChecked   bool   `json:"track_lastfm_checked"`
	Version2ArtworkFile    string `json:"artwork_file"`
	Version2ArtworkSource  string `json:"artwork_source"`
	Version2ArtworkSourceU string `json:"artwork_source_url"`
}

func (p *legacyPlay) normalize() {
	if p.ArtistLastFM == "" {
		p.ArtistLastFM = p.Version2ArtistLastFM
	}
	if p.AlbumLastFM == "" {
		p.AlbumLastFM = p.Version2AlbumLastFM
	}
	if p.TrackLastFM == "" {
		p.TrackLastFM = p.Version2TrackLastFM
	}
	p.ArtistLastFMChecked = p.ArtistLastFMChecked || p.Version2ArtistChecked
	p.AlbumLastFMChecked = p.AlbumLastFMChecked || p.Version2AlbumChecked
	p.TrackLastFMChecked = p.TrackLastFMChecked || p.Version2TrackChecked
	if p.ArtworkFile == "" {
		p.ArtworkFile = p.Version2ArtworkFile
	}
	if p.ArtworkSource == "" {
		p.ArtworkSource = p.Version2ArtworkSource
	}
	if p.ArtworkSourceURL == "" {
		p.ArtworkSourceURL = p.Version2ArtworkSourceU
	}
}

func saveDataCache(path string, cache dataCache) error {
	cache.Version = dataCacheVersion
	file := cacheFile{
		Version: cache.Version,
		Meta:    cache.Meta,
		Artists: cache.Artists,
		Albums:  cache.Albums,
		Tracks:  cache.Tracks,
		Lyrics:  cache.Lyrics,
		YouTube: cache.YouTube,
		Genres:  normalizeGenreCache(cache.Genres),
		Plays:   make([]cachedPlay, 0, len(cache.Plays)),
	}
	if file.Artists == nil {
		file.Artists = map[string]*ArtistRecord{}
	}
	if file.Albums == nil {
		file.Albums = map[string]*AlbumRecord{}
	}
	if file.Tracks == nil {
		file.Tracks = map[string]*TrackRecord{}
	}
	if file.Lyrics == nil {
		file.Lyrics = map[string]*LyricsRecord{}
	}
	for _, p := range cache.Plays {
		file.Plays = append(file.Plays, cachedPlay{
			URI:      p.URI,
			TrackID:  trackCacheID(p.TrackKey),
			AlbumID:  albumCacheID(p.AlbumKey),
			Played:   p.Played,
			Client:   p.Client,
			Duration: p.Duration,
		})
	}

	data, err := json.MarshalIndent(file, "", "  ")
	if err != nil {
		return err
	}
	data = append(data, '\n')

	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".tealstats-cache-*.json")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName)
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Chmod(0o644); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmpName, path)
}

func expandCache(file cacheFile) dataCache {
	cache := dataCache{
		Version: file.Version,
		Meta:    file.Meta,
		Artists: file.Artists,
		Albums:  file.Albums,
		Tracks:  file.Tracks,
		Lyrics:  file.Lyrics,
		YouTube: file.YouTube,
		Genres:  normalizeGenreCache(file.Genres),
	}
	if cache.YouTube == nil {
		cache.YouTube = map[string]ytMeta{}
	}
	if cache.Artists == nil {
		cache.Artists = map[string]*ArtistRecord{}
	}
	if cache.Albums == nil {
		cache.Albums = map[string]*AlbumRecord{}
	}
	if cache.Tracks == nil {
		cache.Tracks = map[string]*TrackRecord{}
	}
	if cache.Lyrics == nil {
		cache.Lyrics = map[string]*LyricsRecord{}
	}

	for _, cp := range file.Plays {
		track := cache.Tracks[cp.TrackID]
		if track == nil {
			continue
		}
		play := Play{
			URI:                cp.URI,
			Track:              track.Name,
			ArtistCredit:       track.ArtistCredit,
			Duration:           cp.Duration,
			Played:             cp.Played,
			Client:             cp.Client,
			TrackKey:           track.Key,
			Release:            track.Release,
			TrackLastFM:        track.LastFM,
			TrackLastFMChecked: track.Checked,
			Source:             track.Source,
			SourceURL:          track.SourceURL,
		}
		for _, artistID := range track.ArtistIDs {
			if artist := cache.Artists[artistID]; artist != nil {
				play.ArtistNames = append(play.ArtistNames, artist.Name)
			}
		}
		if len(play.ArtistNames) == 0 && track.ArtistName != "" {
			play.ArtistNames = []string{track.ArtistName}
		}
		if len(track.ArtistIDs) > 0 {
			if artist := cache.Artists[track.ArtistIDs[0]]; artist != nil {
				play.ArtistLastFM = artist.LastFM
				play.ArtistLastFMChecked = artist.Checked
			}
		}
		if album := cache.Albums[cp.AlbumID]; album != nil {
			play.Album = album.Name
			play.Release = album.Release
			play.AlbumKey = album.Key
			play.AlbumLastFM = album.LastFM
			play.AlbumLastFMChecked = album.Checked
			play.ArtworkFile = album.ArtworkFile
			play.ArtworkSource = album.ArtworkSource
			play.ArtworkSourceURL = album.ArtworkSourceURL
		} else if album := cache.Albums[track.AlbumID]; album != nil {
			play.Album = album.Name
			play.Release = album.Release
			play.AlbumKey = album.Key
			play.AlbumLastFM = album.LastFM
			play.AlbumLastFMChecked = album.Checked
			play.ArtworkFile = album.ArtworkFile
			play.ArtworkSource = album.ArtworkSource
			play.ArtworkSourceURL = album.ArtworkSourceURL
		} else {
			play.Album = track.Name
			play.AlbumKey = track.Key
		}
		cache.Plays = append(cache.Plays, play)
	}
	cache.Known = knownFromCache(cache)
	return cache
}

// buildCache normalizes plays into unique artist, album, and track records,
// copying metadata from the previous cache and from freshly resolved links.
func buildCache(meta cacheMeta, plays []Play, links map[string]string, known map[string]bool, artwork map[string]artworkEntry, old dataCache) dataCache {
	out := emptyDataCache()
	out.Meta = meta
	out.Plays = plays
	if old.YouTube != nil {
		out.YouTube = old.YouTube
	}
	out.Genres = cloneGenreCache(old.Genres)

	for _, p := range plays {
		firstArtist := p.ArtistCredit
		if len(p.ArtistNames) > 0 {
			firstArtist = p.ArtistNames[0]
		}

		artistIDs := make([]string, 0, len(p.ArtistNames))
		for i, name := range p.ArtistNames {
			id := artistCacheID(name)
			artistIDs = append(artistIDs, id)
			rec := out.Artists[id]
			if rec == nil {
				rec = &ArtistRecord{ID: id, Name: name}
				if previous := old.Artists[id]; previous != nil {
					rec.LastFM = previous.LastFM
					rec.Checked = previous.Checked
				} else if i == 0 {
					rec.LastFM = p.ArtistLastFM
					rec.Checked = p.ArtistLastFMChecked
				}
				out.Artists[id] = rec
			}
			applyArtistLink(rec, links, known)
		}

		albumID := albumCacheID(p.AlbumKey)
		album := out.Albums[albumID]
		if album == nil {
			album = &AlbumRecord{
				ID:           albumID,
				Key:          p.AlbumKey,
				Name:         p.Album,
				ArtistCredit: p.ArtistCredit,
				ArtistName:   firstArtist,
				Release:      p.Release,
			}
			if previous := old.Albums[albumID]; previous != nil {
				album.LastFM = previous.LastFM
				album.Checked = previous.Checked
				album.ArtworkFile = previous.ArtworkFile
				album.ArtworkSource = previous.ArtworkSource
				album.ArtworkSourceURL = previous.ArtworkSourceURL
			} else {
				album.LastFM = p.AlbumLastFM
				album.Checked = p.AlbumLastFMChecked
				album.ArtworkFile = p.ArtworkFile
				album.ArtworkSource = p.ArtworkSource
				album.ArtworkSourceURL = p.ArtworkSourceURL
			}
			out.Albums[albumID] = album
		}
		applyAlbumLink(album, links, known)
		applyAlbumArtwork(album, artwork, p)

		trackID := trackCacheID(p.TrackKey)
		track := out.Tracks[trackID]
		if track == nil {
			track = &TrackRecord{
				ID:           trackID,
				Key:          p.TrackKey,
				Name:         p.Track,
				ArtistCredit: p.ArtistCredit,
				ArtistName:   firstArtist,
				Release:      p.Release,
				AlbumID:      albumID,
				ArtistIDs:    artistIDs,
				Source:       p.Source,
				SourceURL:    p.SourceURL,
			}
			if previous := old.Tracks[trackID]; previous != nil {
				track.LastFM = previous.LastFM
				track.Checked = previous.Checked
				if track.Source == "" {
					track.Source = previous.Source
				}
				if track.SourceURL == "" {
					track.SourceURL = previous.SourceURL
				}
			} else {
				track.LastFM = p.TrackLastFM
				track.Checked = p.TrackLastFMChecked
			}
			out.Tracks[trackID] = track
		} else {
			if track.Source == "" && p.Source != "" {
				track.Source = p.Source
			}
			if track.SourceURL == "" && p.SourceURL != "" {
				track.SourceURL = p.SourceURL
			}
		}
		applyTrackLink(track, links, known)
	}

	out.Known = knownFromCache(out)
	return out
}

func knownFromCache(cache dataCache) map[string]bool {
	known := map[string]bool{}
	mark := func(u string, exists bool) {
		if u == "" {
			return
		}
		if current, ok := known[u]; ok && current {
			return
		}
		known[u] = exists
	}
	for _, artist := range cache.Artists {
		if artist.LastFM != "" {
			mark(artist.LastFM, true)
		} else if artist.Checked {
			mark(lastfmArtistURL(artist.Name), false)
		}
	}
	for _, album := range cache.Albums {
		if album.LastFM != "" {
			mark(album.LastFM, true)
		} else if album.Checked && album.Release != "" {
			mark(lastfmAlbumURL(album.ArtistName, album.Release), false)
		}
	}
	for _, track := range cache.Tracks {
		if track.LastFM != "" {
			mark(track.LastFM, true)
		} else if track.Checked {
			mark(lastfmTrackURL(track.ArtistName, track.Release, track.Name), false)
		}
	}
	return known
}

func applyArtistLink(rec *ArtistRecord, links map[string]string, known map[string]bool) {
	if links == nil && known == nil {
		return
	}
	if u := links[lastfmArtistKey(rec.Name)]; u != "" {
		rec.LastFM, rec.Checked = u, true
		return
	}
	if _, ok := known[lastfmArtistURL(rec.Name)]; ok {
		rec.LastFM, rec.Checked = "", true
	}
}

func applyAlbumLink(rec *AlbumRecord, links map[string]string, known map[string]bool) {
	if links == nil && known == nil {
		return
	}
	if u := links[lastfmAlbumKey(rec.ArtistCredit, rec.Release)]; u != "" {
		rec.LastFM, rec.Checked = u, true
		return
	}
	if rec.Release != "" {
		if _, ok := known[lastfmAlbumURL(rec.ArtistName, rec.Release)]; ok {
			rec.LastFM, rec.Checked = "", true
		}
	}
}

func applyTrackLink(rec *TrackRecord, links map[string]string, known map[string]bool) {
	if links == nil && known == nil {
		return
	}
	if u := links[lastfmTrackKey(rec.ArtistCredit, rec.Release, rec.Name)]; u != "" {
		rec.LastFM, rec.Checked = u, true
		return
	}
	if _, ok := known[lastfmTrackURL(rec.ArtistName, rec.Release, rec.Name)]; ok {
		rec.LastFM, rec.Checked = "", true
	}
}

func applyAlbumArtwork(rec *AlbumRecord, artwork map[string]artworkEntry, p Play) {
	if artwork != nil {
		if entry, ok := artwork[rec.Key]; ok && entry.File != "" {
			rec.ArtworkFile = entry.File
			rec.ArtworkSource = entry.Source
			rec.ArtworkSourceURL = entry.SourceURL
		} else {
			rec.ArtworkFile = ""
			rec.ArtworkSource = ""
			rec.ArtworkSourceURL = ""
		}
		return
	}
	if rec.ArtworkFile == "" && p.ArtworkFile != "" {
		rec.ArtworkFile = p.ArtworkFile
		rec.ArtworkSource = p.ArtworkSource
		rec.ArtworkSourceURL = p.ArtworkSourceURL
	}
}

func artistCacheID(name string) string {
	return cacheID("art", strings.ToLower(strings.TrimSpace(name)))
}

func albumCacheID(key string) string {
	return cacheID("alb", key)
}

func trackCacheID(key string) string {
	return cacheID("trk", key)
}

func cacheID(prefix, value string) string {
	sum := sha256.Sum256([]byte(value))
	return prefix + "-" + hex.EncodeToString(sum[:16])
}

// migrateLegacyLastFM copies positives from the old URL->exists map onto the
// matching play records.
func migrateLegacyLastFM(plays []Play, known map[string]bool) {
	for i := range plays {
		p := &plays[i]
		artistName := p.ArtistCredit
		if len(p.ArtistNames) > 0 {
			artistName = p.ArtistNames[0]
		}
		if artistURL := lastfmArtistURL(artistName); artistURL != "" && known[artistURL] {
			p.ArtistLastFM, p.ArtistLastFMChecked = artistURL, true
		}
		if p.Release != "" {
			if albumURL := lastfmAlbumURL(artistName, p.Release); albumURL != "" && known[albumURL] {
				p.AlbumLastFM, p.AlbumLastFMChecked = albumURL, true
			}
		}
		if trackURL := lastfmTrackURL(artistName, p.Release, p.Track); trackURL != "" && known[trackURL] {
			p.TrackLastFM, p.TrackLastFMChecked = trackURL, true
		}
	}
}

// mergeIncrementalPlays combines older cached plays with freshly fetched newer
// records. Fresh records win if a URI appears in both sets.
func mergeIncrementalPlays(cached, fresh []Play) []Play {
	freshByURI := make(map[string]Play, len(fresh))
	for _, p := range fresh {
		if p.URI != "" {
			freshByURI[p.URI] = p
		}
	}
	out := make([]Play, 0, len(cached)+len(fresh))
	for _, p := range cached {
		if _, ok := freshByURI[p.URI]; ok {
			continue
		}
		out = append(out, p)
	}
	out = append(out, fresh...)
	sort.SliceStable(out, func(i, j int) bool {
		return out[i].Played.Before(out[j].Played)
	})
	return out
}

// mergeCachedMetadata copies resolved Last.fm links and artwork references from
// the previous cache onto freshly fetched plays. Online runs therefore only
// need to resolve names that were never seen before.
func mergeCachedMetadata(plays, cached []Play) {
	if len(cached) == 0 {
		return
	}
	byArtist := map[string]Play{}
	byAlbum := map[string]Play{}
	byTrack := map[string]Play{}
	for _, p := range cached {
		if len(p.ArtistNames) > 0 {
			byArtist[strings.ToLower(p.ArtistNames[0])] = p
		}
		if p.AlbumKey != "" {
			byAlbum[p.AlbumKey] = p
		}
		if p.TrackKey != "" {
			byTrack[p.TrackKey] = p
		}
	}

	for i := range plays {
		p := &plays[i]
		if len(p.ArtistNames) > 0 {
			if old, ok := byArtist[strings.ToLower(p.ArtistNames[0])]; ok {
				if p.ArtistLastFM == "" && old.ArtistLastFM != "" {
					p.ArtistLastFM = old.ArtistLastFM
				}
				if !p.ArtistLastFMChecked {
					p.ArtistLastFMChecked = old.ArtistLastFMChecked
				}
			}
		}
		if old, ok := byAlbum[p.AlbumKey]; ok {
			if p.AlbumLastFM == "" && old.AlbumLastFM != "" {
				p.AlbumLastFM = old.AlbumLastFM
			}
			if !p.AlbumLastFMChecked {
				p.AlbumLastFMChecked = old.AlbumLastFMChecked
			}
			if p.ArtworkFile == "" {
				p.ArtworkFile = old.ArtworkFile
			}
			if p.ArtworkSource == "" {
				p.ArtworkSource = old.ArtworkSource
			}
			if p.ArtworkSourceURL == "" {
				p.ArtworkSourceURL = old.ArtworkSourceURL
			}
		}
		if old, ok := byTrack[p.TrackKey]; ok {
			if p.TrackLastFM == "" && old.TrackLastFM != "" {
				p.TrackLastFM = old.TrackLastFM
			}
			if !p.TrackLastFMChecked {
				p.TrackLastFMChecked = old.TrackLastFMChecked
			}
			if p.Source == "" && old.Source != "" {
				p.Source = old.Source
			}
			if p.SourceURL == "" && old.SourceURL != "" {
				p.SourceURL = old.SourceURL
			}
		}
	}
}

// -----------------------------------------------------------------------------
// Last.fm URL construction, lazy checks, and link maps
// -----------------------------------------------------------------------------

// Last.fm link resolution. Only names that are actually rendered are checked,
// one unique URL at a time. The answers are kept in the JSON data cache so
// later runs, including -offline runs, do not repeat the lookups.
//
// The official API is used when -lastfm-api-key / LASTFM_API_KEY is set. With
// no key, the public page is fetched and checked for a canonical music URL.
// Last.fm sometimes answers automated requests with a challenge or rate-limit
// page; those answers are treated as unknown and are not cached.

const lastfmBrowserUA = "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"

type lastfmConfig struct {
	APIKey      string
	Known       map[string]bool
	CachedLinks map[string]string
	Offline     bool
	Refresh     bool
	Quiet       bool
}

type lastfmCandidate struct {
	Kind  string // artist, album, or track
	URL   string
	Query url.Values
}

type lastfmResult struct {
	Links    map[string]string
	Verified int
	Cached   int
	Missing  int
	Unknown  int
}

type lastfmAPIResponse struct {
	Error   int             `json:"error"`
	Message string          `json:"message"`
	Artist  json.RawMessage `json:"artist"`
	Album   json.RawMessage `json:"album"`
	Track   json.RawMessage `json:"track"`
}

func resolveLastFM(ctx context.Context, hc *httpClient, cfg lastfmConfig, page *PageData) (lastfmResult, error) {
	result := lastfmResult{Links: map[string]string{}}
	if page.Empty {
		return result, nil
	}
	if cfg.Known == nil {
		cfg.Known = map[string]bool{}
	}

	candidates := buildLastFMCandidates(page)
	checked := map[string]bool{}
	for i, c := range candidates {
		if err := ctx.Err(); err != nil {
			break
		}
		if value, ok := cfg.Known[c.URL]; ok && !cfg.Refresh {
			result.Cached++
			if value {
				checked[c.URL] = true
			}
			continue
		}
		if cfg.Offline {
			continue
		}

		exists, known, err := checkLastFM(ctx, hc, cfg, c)
		if err != nil && !cfg.Quiet {
			fmt.Fprintf(os.Stderr, "lastfm: %s: %v\n", c.URL, err)
		}
		if !known {
			result.Unknown++
		} else {
			checked[c.URL] = exists
			cfg.Known[c.URL] = exists
			if exists {
				result.Verified++
			} else {
				result.Missing++
			}
		}

		if !cfg.Quiet && (i+1)%10 == 0 && i+1 < len(candidates) {
			fmt.Fprintf(os.Stderr, "lastfm: checked %d/%d links (%d verified, %d missing, %d unknown)\n",
				i+1, len(candidates), result.Verified, result.Missing, result.Unknown)
		}
		if !cfg.Quiet {
			_ = sleepContext(ctx, 500*time.Millisecond)
		}
	}

	result.Links = buildLastFMLinks(page, checked, cfg.CachedLinks)
	if !cfg.Quiet {
		fmt.Fprintf(os.Stderr, "lastfm: %d links (%d verified, %d cached, %d missing, %d unknown)\n",
			len(result.Links), result.Verified, result.Cached, result.Missing, result.Unknown)
	}
	return result, nil
}

func applyLastFM(page *PageData, result lastfmResult, cachePath string) {
	page.LastFMEnabled = true
	page.LastFMLinks = result.Links
	page.LastFMLinkCount = len(result.Links)
	page.LastFMVerified = result.Verified
	page.LastFMCached = result.Cached
	page.LastFMMissing = result.Missing
	page.LastFMUnknown = result.Unknown
	if cachePath != "" {
		page.LastFMCacheLabel = filepath.Base(cachePath)
	}
}

func buildLastFMCandidates(page *PageData) []lastfmCandidate {
	seen := map[string]struct{}{}
	var out []lastfmCandidate
	add := func(c lastfmCandidate) {
		key := c.Kind + "\x00" + c.URL
		if _, ok := seen[key]; ok {
			return
		}
		seen[key] = struct{}{}
		out = append(out, c)
	}

	for _, a := range page.AllArtists {
		add(lastfmArtistCandidate(a.Name))
	}
	for _, a := range page.AllAlbums {
		add(lastfmArtistCandidate(a.ArtistName))
		if strings.TrimSpace(a.Release) != "" {
			add(lastfmAlbumCandidate(a.ArtistName, a.Release))
		}
	}
	for _, t := range page.AllTracks {
		add(lastfmArtistCandidate(t.ArtistName))
		add(lastfmTrackCandidate(t.ArtistName, t.Release, t.Name))
		if strings.TrimSpace(t.Release) != "" {
			add(lastfmAlbumCandidate(t.ArtistName, t.Release))
		}
	}
	return out
}

func buildLastFMLinks(page *PageData, checked map[string]bool, cached map[string]string) map[string]string {
	links := map[string]string{}

	// Cached URLs are authoritative. They were verified earlier using the
	// exact names from the play records, which can differ in case or spelling
	// from the canonical artist name used by the aggregates.
	artist := func(name string) {
		name = cleanSpace(name)
		if name == "" {
			return
		}
		key := lastfmArtistKey(name)
		if u := cached[key]; u != "" {
			links[key] = u
			return
		}
		u := lastfmArtistURL(name)
		if checked[u] {
			links[key] = u
		}
	}
	artistAlias := func(credit, name string) {
		credit = cleanSpace(credit)
		name = cleanSpace(name)
		if credit == "" || name == "" {
			return
		}
		key := lastfmArtistKey(credit)
		if u := cached[key]; u != "" {
			links[key] = u
			return
		}
		u := lastfmArtistURL(name)
		if checked[u] {
			links[key] = u
		}
	}
	album := func(credit, name, release string) {
		credit = cleanSpace(credit)
		name = cleanSpace(name)
		release = cleanSpace(release)
		if credit == "" || name == "" || release == "" {
			return
		}
		key := lastfmAlbumKey(credit, release)
		if u := cached[key]; u != "" {
			links[key] = u
			return
		}
		u := lastfmAlbumURL(name, release)
		if checked[u] {
			links[key] = u
		}
	}
	track := func(credit, name, release, trackName string) {
		credit = cleanSpace(credit)
		name = cleanSpace(name)
		trackName = cleanSpace(trackName)
		if credit == "" || name == "" || trackName == "" {
			return
		}
		key := lastfmTrackKey(credit, release, trackName)
		if u := cached[key]; u != "" {
			links[key] = u
			return
		}
		u := lastfmTrackURL(name, release, trackName)
		if checked[u] {
			links[key] = u
		}
	}

	for _, a := range page.AllArtists {
		artist(a.Name)
	}
	for _, a := range page.AllAlbums {
		artistAlias(a.Artist, a.ArtistName)
		album(a.Artist, a.ArtistName, a.Release)
	}
	for _, t := range page.AllTracks {
		artistAlias(t.Artist, t.ArtistName)
		album(t.Artist, t.ArtistName, t.Release)
		track(t.Artist, t.ArtistName, t.Release, t.Name)
	}
	// Recent/full-log rows are normally covered by the aggregates above, but
	// include them explicitly so a change in aggregation never leaves rows
	// without their links.
	for _, row := range append(append([]PlayRow{}, page.Recent...), page.FullLog...) {
		artistAlias(row.Artist, row.ArtistName)
		album(row.Artist, row.ArtistName, row.Release)
		track(row.Artist, row.ArtistName, row.Release, row.Track)
	}
	return links
}

func lastfmArtistCandidate(name string) lastfmCandidate {
	u := lastfmArtistURL(name)
	q := url.Values{}
	q.Set("method", "artist.getInfo")
	q.Set("artist", cleanSpace(name))
	return lastfmCandidate{Kind: "artist", URL: u, Query: q}
}

func lastfmAlbumCandidate(artist, album string) lastfmCandidate {
	u := lastfmAlbumURL(artist, album)
	q := url.Values{}
	q.Set("method", "album.getInfo")
	q.Set("artist", cleanSpace(artist))
	q.Set("album", cleanSpace(album))
	return lastfmCandidate{Kind: "album", URL: u, Query: q}
}

func lastfmTrackCandidate(artist, album, track string) lastfmCandidate {
	u := lastfmTrackURL(artist, album, track)
	q := url.Values{}
	q.Set("method", "track.getInfo")
	q.Set("artist", cleanSpace(artist))
	q.Set("track", cleanSpace(track))
	if strings.TrimSpace(album) != "" {
		q.Set("album", cleanSpace(album))
	}
	return lastfmCandidate{Kind: "track", URL: u, Query: q}
}

func checkLastFM(ctx context.Context, hc *httpClient, cfg lastfmConfig, c lastfmCandidate) (exists, known bool, err error) {
	if strings.TrimSpace(cfg.APIKey) != "" {
		exists, known, err = checkLastFMAPI(ctx, hc, cfg.APIKey, c)
		if known {
			return exists, true, err
		}
	}
	return checkLastFMPage(ctx, hc, c)
}

func checkLastFMAPI(ctx context.Context, hc *httpClient, key string, c lastfmCandidate) (exists, known bool, err error) {
	q := url.Values{}
	for k, values := range c.Query {
		for _, value := range values {
			q.Set(k, value)
		}
	}
	q.Set("api_key", key)
	q.Set("format", "json")
	q.Set("autocorrect", "1")

	req, err := http.NewRequestWithContext(ctx, http.MethodGet, "https://ws.audioscrobbler.com/2.0/?"+q.Encode(), nil)
	if err != nil {
		return false, false, err
	}
	req.Header.Set("Accept", "application/json")
	req.Header.Set("User-Agent", appName+"/"+appVersion)

	resp, err := hc.client.Do(req)
	if err != nil {
		return false, false, err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxResponseBytes))
	if err != nil {
		return false, false, err
	}

	var payload lastfmAPIResponse
	if err := json.Unmarshal(body, &payload); err != nil {
		return false, false, fmt.Errorf("decode Last.fm API response: %w", err)
	}
	if payload.Error != 0 {
		switch payload.Error {
		case 6: // not found
			return false, true, nil
		case 10, 26, 33: // invalid key, suspended key, Pro required
			return false, false, fmt.Errorf("Last.fm API: %s (error %d)", payload.Message, payload.Error)
		default:
			return false, false, fmt.Errorf("Last.fm API: %s (error %d)", payload.Message, payload.Error)
		}
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return false, false, fmt.Errorf("Last.fm API: HTTP %d", resp.StatusCode)
	}

	var raw json.RawMessage
	switch c.Kind {
	case "artist":
		raw = payload.Artist
	case "album":
		raw = payload.Album
	case "track":
		raw = payload.Track
	}
	return len(raw) > 0 && string(raw) != "null" && string(raw) != "{}", true, nil
}

func checkLastFMPage(ctx context.Context, hc *httpClient, c lastfmCandidate) (exists, known bool, err error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, c.URL, nil)
	if err != nil {
		return false, false, err
	}
	req.Header.Set("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,*/*;q=0.8")
	req.Header.Set("Accept-Language", "en-US,en;q=0.9")
	req.Header.Set("Referer", "https://www.last.fm/")
	req.Header.Set("User-Agent", lastfmBrowserUA)

	resp, err := hc.client.Do(req)
	if err != nil {
		return false, false, err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxResponseBytes))
	if err != nil {
		return false, false, err
	}

	switch resp.StatusCode {
	case http.StatusNotFound:
		return false, true, nil
	case http.StatusForbidden, http.StatusNotAcceptable, http.StatusTooManyRequests:
		return false, false, nil
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return false, false, fmt.Errorf("Last.fm: HTTP %d", resp.StatusCode)
	}

	html := string(body)
	title := htmlTitle(html)
	switch {
	case strings.Contains(title, "Client Challenge"),
		strings.Contains(title, "Rate Limited"),
		strings.Contains(title, "Access Denied"):
		return false, false, nil
	case strings.Contains(title, "Page Not Found"),
		strings.Contains(title, "404 Not Found"):
		return false, true, nil
	case strings.Contains(html, `rel="canonical"`):
		return true, true, nil
	case strings.Contains(title, "Last.fm"):
		return true, true, nil
	default:
		return false, false, nil
	}
}

func htmlTitle(html string) string {
	lower := strings.ToLower(html)
	start := strings.Index(lower, "<title")
	if start < 0 {
		return ""
	}
	start = strings.Index(html[start:], ">")
	if start < 0 {
		return ""
	}
	start++
	end := strings.Index(lower[start:], "</title>")
	if end < 0 {
		return ""
	}
	return cleanSpace(html[start : start+end])
}

func lastfmArtistKey(name string) string {
	return "artist\x00" + strings.ToLower(cleanSpace(name))
}

func lastfmAlbumKey(credit, album string) string {
	return "album\x00" + strings.ToLower(cleanSpace(credit)) + "\x00" + strings.ToLower(cleanSpace(album))
}

func lastfmTrackKey(credit, album, track string) string {
	return "track\x00" + strings.ToLower(cleanSpace(credit)) + "\x00" + strings.ToLower(cleanSpace(album)) + "\x00" + strings.ToLower(cleanSpace(track))
}

// cachedLastFMLinkMap returns the concrete links stored on the cached plays,
// keyed exactly as the template lookup functions expect. This preserves the
// source artist name even when the aggregate display name has different case.
func cachedLastFMLinkMap(plays []Play) map[string]string {
	links := map[string]string{}
	for _, p := range plays {
		if p.ArtistLastFM != "" {
			links[lastfmArtistKey(p.ArtistCredit)] = p.ArtistLastFM
		}
		if p.AlbumLastFM != "" {
			links[lastfmAlbumKey(p.ArtistCredit, p.Release)] = p.AlbumLastFM
		}
		if p.TrackLastFM != "" {
			links[lastfmTrackKey(p.ArtistCredit, p.Release, p.Track)] = p.TrackLastFM
		}
	}
	return links
}

// cachedLastFMLinks rebuilds the URL->exists map from the links stored on the
// cached plays. Positives are used as-is; checked-but-missing entries are
// rebuilt from the same names the candidate builder uses.
func cachedLastFMLinks(plays []Play) map[string]bool {
	known := map[string]bool{}
	mark := func(u string, exists bool) {
		if u == "" {
			return
		}
		if current, ok := known[u]; ok && current {
			return
		}
		known[u] = exists
	}
	for _, p := range plays {
		artistName := p.ArtistCredit
		if len(p.ArtistNames) > 0 {
			artistName = p.ArtistNames[0]
		}
		if p.ArtistLastFM != "" {
			mark(p.ArtistLastFM, true)
		} else if p.ArtistLastFMChecked {
			mark(lastfmArtistURL(artistName), false)
		}
		if p.AlbumLastFM != "" {
			mark(p.AlbumLastFM, true)
		} else if p.AlbumLastFMChecked && p.Release != "" {
			mark(lastfmAlbumURL(artistName, p.Release), false)
		}
		if p.TrackLastFM != "" {
			mark(p.TrackLastFM, true)
		} else if p.TrackLastFMChecked {
			mark(lastfmTrackURL(artistName, p.Release, p.Track), false)
		}
	}
	return known
}

func lastfmArtistURL(name string) string {
	name = cleanSpace(name)
	if name == "" {
		return ""
	}
	return "https://www.last.fm/music/" + lastfmPathPart(name)
}

func lastfmAlbumURL(artist, album string) string {
	artist = cleanSpace(artist)
	album = cleanSpace(album)
	if artist == "" || album == "" {
		return ""
	}
	return "https://www.last.fm/music/" + lastfmPathPart(artist) + "/" + lastfmPathPart(album)
}

func lastfmTrackURL(artist, album, track string) string {
	artist = cleanSpace(artist)
	track = cleanSpace(track)
	if artist == "" || track == "" {
		return ""
	}
	albumPart := "_"
	if album = cleanSpace(album); album != "" {
		albumPart = lastfmPathPart(album)
	}
	return "https://www.last.fm/music/" + lastfmPathPart(artist) + "/" + albumPart + "/" + lastfmPathPart(track)
}

func lastfmPathPart(value string) string {
	// Last.fm uses + for spaces in music paths. QueryEscape gives us that and
	// still percent-encodes slashes, hashes, question marks, and unicode.
	return url.QueryEscape(cleanSpace(value))
}

// -----------------------------------------------------------------------------
// Lyric backdrop
//
// The backdrop is built from the lyrics of the most-played tracks. Jellyfin is
// the only lyrics source: the generator asks the local server for each top
// track, keeps each song whole, and turns it into one column of small
// horizontal lines. The raw lines are cached in the JSON data cache so later
// runs, including -offline, can rebuild the backdrop without contacting
// anything.
// -----------------------------------------------------------------------------

const (
	lyricsRetryAfter = 7 * 24 * time.Hour
	lyricsMaxSongs   = 6
)

// LyricsRecord is one cached set of lyrics for a unique track.
type LyricsRecord struct {
	TrackKey  string    `json:"trackKey,omitempty"`
	Track     string    `json:"track,omitempty"`
	Artist    string    `json:"artist,omitempty"`
	Album     string    `json:"album,omitempty"`
	Lines     []string  `json:"lines,omitempty"`
	Source    string    `json:"source,omitempty"`
	SourceID  string    `json:"sourceId,omitempty"`
	Missing   bool      `json:"missing,omitempty"`
	CheckedAt time.Time `json:"checkedAt,omitempty"`
}

// LyricLine is one lyric line handed to the backdrop. Inset and Scale give
// each line a little of the uneven rhythm of a handwritten journal page.
type LyricLine struct {
	Text  string
	Tone  string
	Inset float64
	Scale float64
}

// LyricSong keeps a song's lines together so the backdrop can give each
// song its own column.
type LyricSong struct {
	Track  string
	Artist string
	Lines  []LyricLine
}

type lyricsConfig struct {
	JellyfinURL string
	JellyfinKey string
	TopN        int
	Offline     bool
	Refresh     bool
	Quiet       bool
}

type lyricsResult struct {
	Entries  map[string]*LyricsRecord
	Songs    []LyricSong
	Distinct int
	Plays    int
	Tracks   int
	Sources  []string
}

type lyricTopTrack struct {
	Key    string
	Name   string
	Artist string
	Album  string
	Plays  int
}

type jellyfinLyricLine struct {
	Text string `json:"Text"`
}

type jellyfinLyricsResponse struct {
	Lyrics []jellyfinLyricLine `json:"Lyrics"`
}

func resolveLyrics(ctx context.Context, hc *httpClient, cfg lyricsConfig, plays []Play, cachedLyrics map[string]*LyricsRecord) (lyricsResult, error) {
	result := lyricsResult{
		Entries: cloneLyrics(cachedLyrics),
	}
	if cfg.TopN < 1 {
		cfg.TopN = 20
	}

	top := topTracksByPlays(plays)
	if len(top) == 0 {
		return result, nil
	}

	canFetch := !cfg.Offline &&
		strings.TrimSpace(cfg.JellyfinURL) != "" &&
		strings.TrimSpace(cfg.JellyfinKey) != ""

	attempts := 0
	found := 0
	maxAttempts := cfg.TopN * 3
	for _, track := range top {
		if found >= cfg.TopN || attempts >= maxAttempts {
			break
		}
		key := trackCacheID(track.Key)
		record := result.Entries[key]
		if record != nil && len(record.Lines) > 0 {
			found++
			attempts++
			continue
		}
		if record != nil && record.Missing && !cfg.Refresh && time.Since(record.CheckedAt) < lyricsRetryAfter {
			attempts++
			continue
		}
		attempts++

		if !canFetch {
			continue
		}

		fetched, err := fetchJellyfinLyrics(ctx, hc, cfg, track)
		if err != nil {
			if !cfg.Quiet {
				fmt.Fprintf(os.Stderr, "lyrics: %s — %s: %v\n", track.Name, track.Artist, err)
			}
			continue
		}
		if fetched == nil || len(fetched.Lines) == 0 {
			result.Entries[key] = &LyricsRecord{
				TrackKey:  track.Key,
				Track:     track.Name,
				Artist:    track.Artist,
				Album:     track.Album,
				Missing:   true,
				CheckedAt: time.Now(),
			}
			continue
		}
		result.Entries[key] = fetched
		found++
		if !cfg.Quiet {
			fmt.Fprintf(os.Stderr, "lyrics: %d/%d %s\n", found, cfg.TopN, track.Name)
		}
	}

	selected := make([]lyricTopTrack, 0, cfg.TopN)
	for _, track := range top {
		if len(selected) >= cfg.TopN {
			break
		}
		record := result.Entries[trackCacheID(track.Key)]
		if record == nil || len(record.Lines) == 0 {
			continue
		}
		selected = append(selected, track)
	}
	if len(selected) == 0 {
		return result, nil
	}

	songs, distinct, totalPlays, sources := buildLyricSongs(selected, result.Entries, lyricsMaxSongs)
	if len(songs) == 0 {
		return result, nil
	}

	result.Songs = songs
	result.Distinct = distinct
	result.Plays = totalPlays
	result.Tracks = len(songs)
	result.Sources = sources
	return result, nil
}

func applyLyrics(page *PageData, result lyricsResult) {
	if page == nil || len(result.Songs) == 0 {
		return
	}
	page.LyricSongs = result.Songs
	page.LyricDistinct = result.Distinct
	page.LyricPlays = result.Plays
	page.LyricTracks = result.Tracks
	page.LyricSources = result.Sources
	for _, song := range result.Songs {
		page.LyricLinesShown += len(song.Lines)
	}
}

func topTracksByPlays(plays []Play) []lyricTopTrack {
	byKey := map[string]*lyricTopTrack{}
	for _, p := range plays {
		track := byKey[p.TrackKey]
		if track == nil {
			track = &lyricTopTrack{
				Key:    p.TrackKey,
				Name:   p.Track,
				Artist: p.ArtistCredit,
				Album:  p.Release,
			}
			byKey[p.TrackKey] = track
		}
		track.Plays++
	}
	out := make([]lyricTopTrack, 0, len(byKey))
	for _, track := range byKey {
		out = append(out, *track)
	}
	sort.SliceStable(out, func(i, j int) bool {
		if out[i].Plays != out[j].Plays {
			return out[i].Plays > out[j].Plays
		}
		return strings.ToLower(out[i].Name) < strings.ToLower(out[j].Name)
	})
	return out
}

func fetchJellyfinLyrics(ctx context.Context, hc *httpClient, cfg lyricsConfig, track lyricTopTrack) (*LyricsRecord, error) {
	base := strings.TrimRight(strings.TrimSpace(cfg.JellyfinURL), "/")
	if base == "" {
		return nil, nil
	}
	if !strings.Contains(base, "://") {
		base = "https://" + base
	}
	headers := map[string]string{"X-Emby-Token": cfg.JellyfinKey}

	item, err := findJellyfinAudio(ctx, hc, base, headers, track)
	if err != nil {
		return nil, err
	}
	if item == nil {
		return nil, nil
	}

	var lyrics jellyfinLyricsResponse
	lyricsURL := base + "/Audio/" + url.PathEscape(item.ID) + "/Lyrics"
	if err := hc.getJSONHeaders(ctx, lyricsURL, headers, &lyrics); err != nil {
		// Older servers exposed the same resource below /Items. Try it once
		// before treating the track as lyric-less.
		var fallback jellyfinLyricsResponse
		if fallbackErr := hc.getJSONHeaders(ctx, base+"/Items/"+url.PathEscape(item.ID)+"/Lyrics", headers, &fallback); fallbackErr != nil {
			return nil, err
		}
		lyrics = fallback
	}

	lines := make([]string, 0, len(lyrics.Lyrics))
	for _, line := range lyrics.Lyrics {
		text := cleanSpace(line.Text)
		if text == "" {
			continue
		}
		lines = append(lines, text)
	}
	if len(lines) == 0 {
		return nil, nil
	}

	return &LyricsRecord{
		TrackKey:  track.Key,
		Track:     track.Name,
		Artist:    track.Artist,
		Album:     track.Album,
		Lines:     lines,
		Source:    "Jellyfin",
		SourceID:  item.ID,
		CheckedAt: time.Now(),
	}, nil
}

type jellyfinAudioItem struct {
	ID       string
	Name     string
	Album    string
	HasLyric bool
}

func findJellyfinAudio(ctx context.Context, hc *httpClient, base string, headers map[string]string, track lyricTopTrack) (*jellyfinAudioItem, error) {
	q := url.Values{}
	q.Set("searchTerm", strings.TrimSpace(track.Name))
	q.Set("IncludeItemTypes", "Audio")
	q.Set("Recursive", "true")
	q.Set("Limit", "25")
	q.Set("Fields", "Album,Artists,AlbumArtist,HasLyrics")

	var resp jellyfinItemsResponse
	if err := hc.getJSONHeaders(ctx, base+"/Items?"+q.Encode(), headers, &resp); err != nil {
		return nil, err
	}

	bestScore := 0.0
	var best *jellyfinAudioItem
	for _, item := range resp.Items {
		if item.ID == "" || item.Name == "" {
			continue
		}
		artist := jellyfinArtist(item.AlbumArtist, item.Artists)
		score := 0.72*artNameScore(track.Name, item.Name) +
			0.23*artNameScore(track.Artist, artist) +
			0.05*artNameScore(track.Album, item.Album)
		if item.HasLyrics {
			score += 0.03
		}
		if score < 0.62 || score <= bestScore {
			continue
		}
		bestScore = score
		best = &jellyfinAudioItem{
			ID:       item.ID,
			Name:     item.Name,
			Album:    item.Album,
			HasLyric: item.HasLyrics,
		}
	}
	return best, nil
}

// buildLyricSongs keeps every selected song intact and gives it its own
// column. The songs stay in play order; each column keeps its song's lines in
// order so the column still feels like a track, not a pile of hooks. Repeats
// are kept unless they run back to back, which gives choruses enough room to
// read as part of the song rather than a one-off quote.
func buildLyricSongs(tracks []lyricTopTrack, entries map[string]*LyricsRecord, maxSongs int) ([]LyricSong, int, int, []string) {
	songs := make([]LyricSong, 0, maxSongs)
	distinct := map[string]struct{}{}
	sourceSet := map[string]struct{}{}
	totalPlays := 0

	for _, track := range tracks {
		if len(songs) >= maxSongs {
			break
		}
		record := entries[trackCacheID(track.Key)]
		if record == nil || len(record.Lines) == 0 {
			continue
		}

		column := make([]string, 0, len(record.Lines))
		previous := ""
		for _, raw := range record.Lines {
			text := cleanSpace(raw)
			if !usableLyricLine(text) {
				continue
			}
			key := lineCacheKey(text)
			if key == previous {
				continue
			}
			previous = key
			column = append(column, text)
		}
		if len(column) == 0 {
			continue
		}

		lines := make([]LyricLine, 0, len(column))
		for index, text := range column {
			seed := fmt.Sprintf("%d\x00%s\x00%s", index, text, track.Key)
			inset := hash01(seed+"i") * 1.15
			if len([]rune(text)) > 52 {
				inset *= 0.35
			}
			lines = append(lines, LyricLine{
				Text:  text,
				Tone:  classifyLyricLine(text),
				Inset: math.Round(inset*100) / 100,
				Scale: math.Round((0.93+hash01(seed+"s")*0.14)*100) / 100,
			})
			distinct[lineCacheKey(text)] = struct{}{}
		}

		songs = append(songs, LyricSong{
			Track:  record.Track,
			Artist: record.Artist,
			Lines:  lines,
		})
		totalPlays += track.Plays
		if record.Source != "" {
			sourceSet[record.Source] = struct{}{}
		}
	}

	sources := make([]string, 0, len(sourceSet))
	for source := range sourceSet {
		sources = append(sources, source)
	}
	sort.Strings(sources)
	return songs, len(distinct), totalPlays, sources
}

// usableLyricLine keeps the backdrop to real lyric lines: short enough to sit
// in a column without becoming a paragraph, and carrying at least one letter
// or digit so instrumental markers such as "♪" do not take up a row.
func usableLyricLine(text string) bool {
	if len([]rune(text)) > 96 {
		return false
	}
	for _, r := range text {
		if unicode.IsLetter(r) || unicode.IsDigit(r) {
			return true
		}
	}
	return false
}

func lineCacheKey(text string) string {
	return strings.ToLower(cleanSpace(text))
}

// classifyLyricLine gives a line its colour: teal for a line carrying another
// script, white when it holds a word outside ordinary English, grey otherwise.
func classifyLyricLine(text string) string {
	hasForeign := false
	hasUncommon := false
	for _, token := range tokenizeLyricLine(text) {
		if token.Language != "en" {
			hasForeign = true
			break
		}
		if !isCommonEnglishWord(token.Word) {
			hasUncommon = true
		}
	}
	if hasForeign {
		return "foreign"
	}
	if hasUncommon {
		return "featured"
	}
	return "texture"
}

func isCommonEnglishWord(word string) bool {
	if _, ok := commonEnglishWords[word]; ok {
		return true
	}
	for _, suffix := range []string{"ing", "ed", "es", "s", "ly"} {
		if len(word)-len(suffix) < 2 || !strings.HasSuffix(word, suffix) {
			continue
		}
		stem := strings.TrimSuffix(word, suffix)
		if _, ok := commonEnglishWords[stem]; ok {
			return true
		}
		if suffix == "ing" || suffix == "ed" {
			if _, ok := commonEnglishWords[stem+"e"]; ok {
				return true
			}
			if len(stem) > 1 && stem[len(stem)-1] == stem[len(stem)-2] {
				if _, ok := commonEnglishWords[stem[:len(stem)-1]]; ok {
					return true
				}
			}
		}
		if suffix == "es" && strings.HasSuffix(stem, "i") {
			if _, ok := commonEnglishWords[stem[:len(stem)-1]+"y"]; ok {
				return true
			}
		}
	}
	return false
}

func hash01(s string) float64 {
	var h uint32 = 2166136261
	for i := 0; i < len(s); i++ {
		h ^= uint32(s[i])
		h *= 16777619
	}
	return float64(h%100000) / 100000
}

func cloneLyrics(in map[string]*LyricsRecord) map[string]*LyricsRecord {
	out := make(map[string]*LyricsRecord, len(in))
	for key, value := range in {
		if value == nil {
			continue
		}
		copy := *value
		copy.Lines = append([]string(nil), value.Lines...)
		out[key] = &copy
	}
	return out
}

// -----------------------------------------------------------------------------
// Tokenization, scripts, and colour classification
// -----------------------------------------------------------------------------

type lyricToken struct {
	Word     string
	Language string
}

func tokenizeLyricLine(line string) []lyricToken {
	raw := scanLyricWords(line)
	out := make([]lyricToken, 0, len(raw))
	for _, value := range raw {
		word, language, ok := normalizeLyricWord(value)
		if !ok {
			continue
		}
		out = append(out, lyricToken{Word: word, Language: language})
	}
	return out
}

func scanLyricWords(line string) []string {
	var out []string
	var b strings.Builder
	flush := func() {
		if b.Len() == 0 {
			return
		}
		out = append(out, b.String())
		b.Reset()
	}
	for _, r := range line {
		switch {
		case unicode.IsLetter(r), unicode.IsDigit(r), r == '\'', r == '’':
			b.WriteRune(r)
		case unicode.IsMark(r):
			b.WriteRune(r)
		default:
			flush()
		}
	}
	flush()
	return out
}

func normalizeLyricWord(raw string) (word, language string, ok bool) {
	value := strings.ToLower(strings.Trim(strings.ReplaceAll(raw, "’", "'"), "'’"))
	if value == "" {
		return "", "", false
	}

	lang := detectScript(value)
	if lang == "en" {
		value = normalizeLatinConfusables(value)
	}
	if lang == "ar" {
		value = normalizeArabic(value)
	}

	runeCount := 0
	hasLetter := false
	for _, r := range value {
		if unicode.IsLetter(r) {
			hasLetter = true
			runeCount++
		}
	}
	if !hasLetter {
		return "", "", false
	}
	if lang == "en" && runeCount < 2 {
		return "", "", false
	}
	return value, lang, true
}

func detectScript(value string) string {
	counts := map[string]int{}
	total := 0
	for _, r := range value {
		if !unicode.IsLetter(r) {
			continue
		}
		total++
		switch {
		case unicode.Is(unicode.Latin, r):
			counts["latin"]++
		case unicode.Is(unicode.Arabic, r):
			counts["arabic"]++
		case unicode.Is(unicode.Cyrillic, r):
			counts["cyrillic"]++
		case unicode.Is(unicode.Greek, r):
			counts["greek"]++
		case unicode.Is(unicode.Hebrew, r):
			counts["hebrew"]++
		case unicode.Is(unicode.Devanagari, r):
			counts["devanagari"]++
		case unicode.Is(unicode.Han, r):
			counts["han"]++
		case unicode.Is(unicode.Hiragana, r):
			counts["hiragana"]++
		case unicode.Is(unicode.Katakana, r):
			counts["katakana"]++
		case unicode.Is(unicode.Hangul, r):
			counts["hangul"]++
		case unicode.Is(unicode.Thai, r):
			counts["thai"]++
		default:
			counts["other"]++
		}
	}
	if total == 0 {
		return ""
	}
	if counts["latin"] >= total*3/5 {
		return "en"
	}
	if counts["han"] > 0 || counts["hiragana"] > 0 || counts["katakana"] > 0 {
		if counts["hiragana"] > 0 || counts["katakana"] > 0 {
			return "ja"
		}
		return "zh"
	}
	best, bestCount := "", 0
	for key, count := range counts {
		if count > bestCount {
			best, bestCount = key, count
		}
	}
	switch best {
	case "arabic":
		return "ar"
	case "cyrillic":
		return "ru"
	case "greek":
		return "el"
	case "hebrew":
		return "he"
	case "devanagari":
		return "hi"
	case "hangul":
		return "ko"
	case "thai":
		return "th"
	default:
		return "und"
	}
}

func normalizeLatinConfusables(value string) string {
	var b strings.Builder
	for _, r := range value {
		if mapped, ok := latinConfusables[r]; ok {
			b.WriteRune(mapped)
			continue
		}
		b.WriteRune(r)
	}
	return b.String()
}

var latinConfusables = map[rune]rune{
	'а': 'a', 'е': 'e', 'о': 'o', 'р': 'p', 'с': 'c', 'у': 'y', 'х': 'x',
	'і': 'i', 'ј': 'j', 'ѕ': 's', 'ԁ': 'd', 'һ': 'h', 'ӏ': 'l', 'ɡ': 'g',
	'α': 'a', 'ε': 'e', 'ι': 'i', 'κ': 'k', 'ο': 'o', 'ρ': 'p', 'τ': 't',
	'υ': 'u', 'χ': 'x', 'ν': 'v',
}

func normalizeArabic(value string) string {
	var b strings.Builder
	for _, r := range value {
		switch {
		case r == 0x0640:
			continue
		case r >= 0x0610 && r <= 0x061A,
			r >= 0x064B && r <= 0x065F,
			r == 0x0670,
			r >= 0x06D6 && r <= 0x06ED:
			continue
		}
		switch r {
		case 0x0622, 0x0623, 0x0625:
			r = 0x0627
		case 0x0649:
			r = 0x064A
		}
		b.WriteRune(r)
	}
	return b.String()
}

// -----------------------------------------------------------------------------
// fix-durations: repair Spotify-imported play durations from the export
// -----------------------------------------------------------------------------

type durationFix struct {
	URI       string
	RKey      string
	Value     map[string]any
	TrackName string
	TrackID   string
	Duration  int64
}

type durationFixStats struct {
	Files           int
	SpotifyEntries  int
	SpotifySkipped  int
	Tracks          int
	RecordsListed   int
	SpotifyOrigin   int
	AlreadyValid    int
	MissingDuration int
	Matched         int
	Unmatched       int
}

func runFixDurations() error {
	fs := flag.NewFlagSet("fix-durations", flag.ContinueOnError)
	fs.SetOutput(os.Stderr)
	var (
		spotifyDir  = fs.String("spotify-dir", envFirst("SPOTIFY_EXPORT_DIR", "SPOTIFY_DIR"), "directory containing Spotify Streaming_History_*.json files")
		handle      = fs.String("handle", envFirst("BSKY_HANDLE", "ATP_HANDLE"), "Bluesky handle (env: BSKY_HANDLE)")
		appPassword = fs.String("app-password", envFirst("BSKY_APP_PASSWORD", "ATP_APP_PASSWORD"), "Bluesky app password (env: BSKY_APP_PASSWORD)")
		repoFlag    = fs.String("repo", defaultRepo, "repo DID or handle (used for -dry-run when -handle is empty)")
		collFlag    = fs.String("collection", defaultCollection, "collection NSID")
		pdsFlag     = fs.String("pds", "", "PDS base URL (resolved from the DID document when empty)")
		cachePath   = fs.String("cache", "cache.json", "local JSON data cache to update after a repair")
		dryRun      = fs.Bool("dry-run", false, "show what would change without logging in or writing")
		batchSize   = fs.Int("batch-size", 200, "updates per applyWrites request (1-200)")
		workers     = fs.Int("workers", 8, "parallel workers for parsing, listing, and writing")
		timeoutFlag = fs.Duration("timeout", defaultHTTPTimeout, "per-request HTTP timeout")
		quietFlag   = fs.Bool("quiet", false, "suppress progress output")
	)
	args := os.Args[1:]
	if len(args) > 0 && args[0] == "--" {
		args = args[1:]
	}
	if err := fs.Parse(args); err != nil {
		return err
	}
	dir := strings.TrimSpace(*spotifyDir)
	if dir == "" {
		return fmt.Errorf("missing -spotify-dir (or SPOTIFY_EXPORT_DIR)")
	}
	if *timeoutFlag <= 0 {
		return fmt.Errorf("-timeout must be greater than zero")
	}
	if *batchSize < 1 || *batchSize > 200 {
		return fmt.Errorf("-batch-size must be between 1 and 200")
	}
	if *workers < 1 {
		return fmt.Errorf("-workers must be at least 1")
	}
	collection := strings.TrimSpace(*collFlag)
	if collection == "" {
		return fmt.Errorf("-collection must not be empty")
	}
	if !*dryRun {
		if strings.TrimSpace(*handle) == "" {
			return fmt.Errorf("missing -handle (or BSKY_HANDLE) for applying updates")
		}
		if strings.TrimSpace(*appPassword) == "" {
			return fmt.Errorf("missing -app-password (or BSKY_APP_PASSWORD) for applying updates")
		}
	}

	trackDurations, stats, err := loadSpotifyDurations(dir, *workers, *quietFlag)
	if err != nil {
		return err
	}

	ctx := context.Background()
	hc := newHTTPClient(*timeoutFlag)

	identifier := strings.TrimSpace(*handle)
	if identifier == "" {
		identifier = strings.TrimSpace(*repoFlag)
	}
	if identifier == "" {
		return fmt.Errorf("missing -handle or -repo")
	}
	did, resolvedHandle, pds, err := resolveIdentity(ctx, hc, identifier, *pdsFlag)
	if err != nil {
		return err
	}
	if !*quietFlag {
		if resolvedHandle != "" {
			fmt.Fprintf(os.Stderr, "using @%s (%s) on %s\n", resolvedHandle, did, pds)
		} else {
			fmt.Fprintf(os.Stderr, "using %s on %s\n", did, pds)
		}
	}

	var cachedRKeys []string
	if cached, err := loadDataCache(*cachePath); err == nil {
		for _, p := range cached.Plays {
			if rkey := rkeyFromATURI(p.URI); rkey != "" {
				cachedRKeys = append(cachedRKeys, rkey)
			}
		}
	}
	records, err := listRawRecords(ctx, hc, pds, did, collection, *workers, cachedRKeys, *quietFlag)
	if err != nil {
		return err
	}
	stats.RecordsListed = len(records)

	fixes := make([]durationFix, 0, stats.MissingDuration)
	for _, rec := range records {
		obj, err := decodeRecordObject(rec.Value)
		if err != nil {
			continue
		}
		origin, _ := obj["originUri"].(string)
		trackID := spotifyTrackIDFromURI(origin)
		if trackID == "" {
			continue
		}
		stats.SpotifyOrigin++
		if d, ok := recordDurationSeconds(obj); ok && d > 0 && d <= 86400 {
			stats.AlreadyValid++
			continue
		}
		stats.MissingDuration++
		seconds, ok := trackDurations[trackID]
		if !ok {
			stats.Unmatched++
			continue
		}
		rkey := rkeyFromATURI(rec.URI)
		if rkey == "" {
			stats.Unmatched++
			continue
		}
		obj["duration"] = seconds
		trackName, _ := obj["trackName"].(string)
		fixes = append(fixes, durationFix{
			URI:       rec.URI,
			RKey:      rkey,
			Value:     obj,
			TrackName: trackName,
			TrackID:   trackID,
			Duration:  seconds,
		})
		stats.Matched++
	}

	if !*quietFlag || *dryRun {
		fmt.Fprintf(os.Stderr, "spotify: %d entries from %d files, %d tracks (%d entries skipped)\n",
			stats.SpotifyEntries, stats.Files, stats.Tracks, stats.SpotifySkipped)
		fmt.Fprintf(os.Stderr, "records: %d listed, %d spotify-origin, %d already valid, %d missing/invalid, %d matched, %d unmatched\n",
			stats.RecordsListed, stats.SpotifyOrigin, stats.AlreadyValid, stats.MissingDuration, stats.Matched, stats.Unmatched)
		sample := len(fixes)
		if sample > 10 {
			sample = 10
		}
		for _, f := range fixes[:sample] {
			fmt.Fprintf(os.Stderr, "  %s — %s → %ds\n", f.TrackID, f.TrackName, f.Duration)
		}
	}
	if len(fixes) == 0 {
		if !*quietFlag || *dryRun {
			fmt.Fprintln(os.Stderr, "fix-durations: nothing to update")
		}
		return nil
	}
	if *dryRun {
		fmt.Fprintf(os.Stderr, "fix-durations: dry run, would update %d records\n", len(fixes))
		return nil
	}

	sess, err := createATSession(ctx, hc, pds, strings.TrimPrefix(strings.TrimSpace(*handle), "@"), strings.TrimSpace(*appPassword))
	if err != nil {
		return fmt.Errorf("login: %w", err)
	}
	if sess.DID != "" {
		did = sess.DID
	}
	if !*quietFlag {
		fmt.Fprintf(os.Stderr, "logged in as %s\n", firstNonEmpty(sess.Handle, resolvedHandle, did))
	}

	type writeJob struct {
		start, end int
		writes     []applyWritesUpdate
	}
	totalBatches := (len(fixes) + *batchSize - 1) / *batchSize
	workerCount := *workers
	if workerCount > totalBatches {
		workerCount = totalBatches
	}
	jobs := make(chan writeJob, totalBatches)
	for batch := 0; batch < totalBatches; batch++ {
		start := batch * *batchSize
		end := start + *batchSize
		if end > len(fixes) {
			end = len(fixes)
		}
		writes := make([]applyWritesUpdate, 0, end-start)
		for _, f := range fixes[start:end] {
			writes = append(writes, applyWritesUpdate{
				Type:       "com.atproto.repo.applyWrites#update",
				Collection: collection,
				RKey:       f.RKey,
				Value:      f.Value,
			})
		}
		jobs <- writeJob{start: start + 1, end: end, writes: writes}
	}
	close(jobs)

	auth := &sessionAuth{session: sess}
	writeCtx, cancel := context.WithCancel(ctx)
	defer cancel()
	var (
		wg        sync.WaitGroup
		errMu     sync.Mutex
		printMu   sync.Mutex
		firstErr  error
		completed atomic.Int64
	)
	for w := 0; w < workerCount; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for job := range jobs {
				if writeCtx.Err() != nil {
					return
				}
				if err := auth.applyWrites(writeCtx, hc, pds, did, job.writes); err != nil {
					errMu.Lock()
					if firstErr == nil {
						firstErr = fmt.Errorf("update records %d-%d: %w", job.start, job.end, err)
					}
					errMu.Unlock()
					cancel()
					return
				}
				done := completed.Add(int64(len(job.writes)))
				batchDone := int(done) / *batchSize
				if !*quietFlag && (batchDone%10 == 0 || done >= int64(len(fixes))) {
					printMu.Lock()
					fmt.Fprintf(os.Stderr, "fix-durations: updated %d/%d records\n", done, len(fixes))
					printMu.Unlock()
				}
			}
		}()
	}
	wg.Wait()
	errMu.Lock()
	updateErr := firstErr
	errMu.Unlock()
	if updateErr != nil {
		return updateErr
	}

	if err := updateCacheDurations(*cachePath, fixes); err != nil {
		if errors.Is(err, os.ErrNotExist) {
			if !*quietFlag {
				fmt.Fprintf(os.Stderr, "cache: %s not found, skipping local cache update\n", *cachePath)
			}
		} else if !*quietFlag {
			fmt.Fprintf(os.Stderr, "cache: update %s: %v\n", *cachePath, err)
		}
	} else if !*quietFlag {
		fmt.Fprintf(os.Stderr, "cache: updated durations in %s\n", *cachePath)
	}
	if !*quietFlag {
		fmt.Fprintf(os.Stderr, "fix-durations: updated %d records\n", len(fixes))
	}
	return nil
}

func firstNonEmpty(values ...string) string {
	for _, v := range values {
		if strings.TrimSpace(v) != "" {
			return v
		}
	}
	return ""
}

type spotifyFileResult struct {
	file    string
	entries int
	skipped int
	maxMs   map[string]float64
	err     error
}

func loadSpotifyDurations(dir string, workers int, quiet bool) (map[string]int64, durationFixStats, error) {
	var stats durationFixStats
	var files []string
	for _, pattern := range []string{"Streaming_History_Audio_*.json", "Streaming_History_Video_*.json"} {
		matches, err := filepath.Glob(filepath.Join(dir, pattern))
		if err != nil {
			return nil, stats, err
		}
		files = append(files, matches...)
	}
	sort.Strings(files)
	if len(files) == 0 {
		return nil, stats, fmt.Errorf("no Spotify Streaming_History_*.json files in %q", dir)
	}
	stats.Files = len(files)
	if workers > len(files) {
		workers = len(files)
	}
	if workers < 1 {
		workers = 1
	}

	results := make(chan spotifyFileResult, len(files))
	sem := make(chan struct{}, workers)
	var wg sync.WaitGroup
	for _, file := range files {
		wg.Add(1)
		go func(file string) {
			defer wg.Done()
			sem <- struct{}{}
			defer func() { <-sem }()
			results <- parseSpotifyFile(file)
		}(file)
	}
	go func() {
		wg.Wait()
		close(results)
	}()

	maxMs := map[string]float64{}
	var firstErr error
	for res := range results {
		if res.err != nil {
			if firstErr == nil {
				firstErr = res.err
			}
			continue
		}
		stats.SpotifyEntries += res.entries
		stats.SpotifySkipped += res.skipped
		for id, ms := range res.maxMs {
			if ms > maxMs[id] {
				maxMs[id] = ms
			}
		}
		if !quiet {
			fmt.Fprintf(os.Stderr, "spotify: read %s (%d entries)\n", filepath.Base(res.file), res.entries)
		}
	}
	if firstErr != nil {
		return nil, stats, firstErr
	}

	tracks := make(map[string]int64, len(maxMs))
	for id, ms := range maxMs {
		seconds := int64(math.Round(ms / 1000))
		if seconds > 0 && seconds <= 86400 {
			tracks[id] = seconds
		}
	}
	stats.Tracks = len(tracks)
	if !quiet {
		fmt.Fprintf(os.Stderr, "spotify: longest durations for %d tracks ready\n", len(tracks))
	}
	return tracks, stats, nil
}

func parseSpotifyFile(file string) spotifyFileResult {
	res := spotifyFileResult{file: file, maxMs: map[string]float64{}}
	data, err := os.ReadFile(file)
	if err != nil {
		res.err = err
		return res
	}
	var entries []struct {
		MsPlayed   float64 `json:"ms_played"`
		SpotifyURI string  `json:"spotify_track_uri"`
	}
	if err := json.Unmarshal(data, &entries); err != nil {
		res.err = fmt.Errorf("parse %s: %w", file, err)
		return res
	}
	for _, e := range entries {
		trackID := spotifyTrackIDFromURI(e.SpotifyURI)
		if trackID == "" || e.MsPlayed <= 0 || e.MsPlayed > 86400*1000 {
			res.skipped++
			continue
		}
		res.entries++
		if e.MsPlayed > res.maxMs[trackID] {
			res.maxMs[trackID] = e.MsPlayed
		}
	}
	return res
}

func spotifyTrackIDFromURI(raw string) string {
	raw = strings.TrimSpace(raw)
	if raw == "" {
		return ""
	}
	if strings.HasPrefix(raw, "spotify:track:") {
		id := strings.TrimSpace(strings.TrimPrefix(raw, "spotify:track:"))
		id = strings.Trim(id, "/?&")
		return id
	}
	u, err := url.Parse(raw)
	if err != nil || !strings.Contains(strings.ToLower(u.Host), "spotify.com") {
		return ""
	}
	parts := strings.Split(strings.Trim(u.Path, "/"), "/")
	for i, part := range parts {
		if part == "track" && i+1 < len(parts) {
			return strings.TrimSpace(parts[i+1])
		}
	}
	return ""
}

func decodeRecordObject(raw json.RawMessage) (map[string]any, error) {
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.UseNumber()
	var obj map[string]any
	if err := dec.Decode(&obj); err != nil {
		return nil, err
	}
	if obj == nil {
		return nil, fmt.Errorf("record value is not an object")
	}
	return obj, nil
}

func recordDurationSeconds(obj map[string]any) (float64, bool) {
	value, ok := obj["duration"]
	if !ok || value == nil {
		return 0, false
	}
	switch v := value.(type) {
	case json.Number:
		f, err := v.Float64()
		return f, err == nil
	case float64:
		return v, true
	case int:
		return float64(v), true
	case int64:
		return float64(v), true
	}
	return 0, false
}

func rkeyFromATURI(uri string) string {
	uri = strings.TrimSpace(uri)
	i := strings.LastIndex(uri, "/")
	if i < 0 || i+1 >= len(uri) {
		return ""
	}
	return uri[i+1:]
}

type rawListRecord struct {
	URI   string
	Value json.RawMessage
}

func chooseListingBoundaries(rkeys []string, workers int) []string {
	if workers <= 1 || len(rkeys) < workers*2 {
		return nil
	}
	unique := make([]string, 0, len(rkeys))
	seen := make(map[string]struct{}, len(rkeys))
	for _, rkey := range rkeys {
		if rkey == "" {
			continue
		}
		if _, ok := seen[rkey]; ok {
			continue
		}
		seen[rkey] = struct{}{}
		unique = append(unique, rkey)
	}
	if len(unique) < workers*2 {
		return nil
	}
	sort.Sort(sort.Reverse(sort.StringSlice(unique)))
	boundaries := make([]string, 0, workers-1)
	last := ""
	for i := 1; i < workers; i++ {
		idx := i * len(unique) / workers
		if idx >= len(unique) {
			break
		}
		if unique[idx] == last {
			continue
		}
		boundaries = append(boundaries, unique[idx])
		last = unique[idx]
	}
	return boundaries
}

func listRawRecords(ctx context.Context, hc *httpClient, pds, repo, collection string, workers int, cachedRKeys []string, quiet bool) ([]rawListRecord, error) {
	boundaries := chooseListingBoundaries(cachedRKeys, workers)
	if len(boundaries) == 0 || workers <= 1 {
		return listRawRecordsSequential(ctx, hc, pds, repo, collection, quiet)
	}
	type listJob struct {
		high, low string
	}
	segments := len(boundaries) + 1
	jobs := make(chan listJob, segments)
	for i := 0; i < segments; i++ {
		job := listJob{}
		if i > 0 {
			job.high = boundaries[i-1]
		}
		if i < len(boundaries) {
			job.low = boundaries[i]
		}
		jobs <- job
	}
	close(jobs)

	workerCount := workers
	if workerCount > segments {
		workerCount = segments
	}
	if !quiet {
		fmt.Fprintf(os.Stderr, "records: listing with %d parallel ranges (%d workers)\n", segments, workerCount)
	}
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	type listResult struct {
		recs []rawListRecord
		err  error
	}
	results := make(chan listResult, segments)
	var wg sync.WaitGroup
	for w := 0; w < workerCount; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for job := range jobs {
				if ctx.Err() != nil {
					return
				}
				recs, err := listRawRecordsRange(ctx, hc, pds, repo, collection, job.high, job.low)
				if err != nil {
					results <- listResult{err: err}
					cancel()
					return
				}
				results <- listResult{recs: recs}
			}
		}()
	}
	go func() {
		wg.Wait()
		close(results)
	}()

	var all []rawListRecord
	var firstErr error
	for res := range results {
		if res.err != nil {
			if firstErr == nil || (errors.Is(firstErr, context.Canceled) && !errors.Is(res.err, context.Canceled)) {
				firstErr = res.err
			}
			continue
		}
		all = append(all, res.recs...)
	}
	if firstErr != nil {
		return nil, firstErr
	}
	seen := make(map[string]struct{}, len(all))
	out := make([]rawListRecord, 0, len(all))
	for _, rec := range all {
		if rec.URI != "" {
			if _, ok := seen[rec.URI]; ok {
				continue
			}
			seen[rec.URI] = struct{}{}
		}
		out = append(out, rec)
	}
	if !quiet {
		fmt.Fprintf(os.Stderr, "records: listed %d\n", len(out))
	}
	return out, nil
}

func listRawRecordsRange(ctx context.Context, hc *httpClient, pds, repo, collection, high, low string) ([]rawListRecord, error) {
	base := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.repo.listRecords"
	var out []rawListRecord
	cursor := high
	for {
		q := url.Values{}
		q.Set("repo", repo)
		q.Set("collection", collection)
		q.Set("limit", strconv.Itoa(recordsPerPage))
		if cursor != "" {
			q.Set("cursor", cursor)
		}
		var resp listResponse
		if err := hc.getJSON(ctx, base+"?"+q.Encode(), &resp); err != nil {
			return nil, err
		}
		if len(resp.Records) == 0 {
			break
		}
		for _, rec := range resp.Records {
			out = append(out, rawListRecord{URI: rec.URI, Value: rec.Value})
			if low != "" {
				if rkey := rkeyFromATURI(rec.URI); rkey != "" && rkey <= low {
					return out, nil
				}
			}
		}
		if resp.Cursor == "" || resp.Cursor == cursor {
			break
		}
		cursor = resp.Cursor
	}
	return out, nil
}

func listRawRecordsSequential(ctx context.Context, hc *httpClient, pds, repo, collection string, quiet bool) ([]rawListRecord, error) {
	base := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.repo.listRecords"
	var out []rawListRecord
	seen := map[string]struct{}{}
	cursor := ""
	for page := 0; ; page++ {
		q := url.Values{}
		q.Set("repo", repo)
		q.Set("collection", collection)
		q.Set("limit", strconv.Itoa(recordsPerPage))
		if cursor != "" {
			q.Set("cursor", cursor)
		}
		var resp listResponse
		if err := hc.getJSON(ctx, base+"?"+q.Encode(), &resp); err != nil {
			return nil, err
		}
		for _, rec := range resp.Records {
			if rec.URI != "" {
				if _, ok := seen[rec.URI]; ok {
					continue
				}
				seen[rec.URI] = struct{}{}
			}
			out = append(out, rawListRecord{URI: rec.URI, Value: rec.Value})
		}
		if !quiet && (page%25 == 0 || len(resp.Records) < recordsPerPage) {
			fmt.Fprintf(os.Stderr, "records: listed %d...\n", len(out))
		}
		if resp.Cursor == "" || resp.Cursor == cursor || len(resp.Records) == 0 {
			break
		}
		cursor = resp.Cursor
	}
	return out, nil
}

type atSession struct {
	AccessJwt  string `json:"accessJwt"`
	RefreshJwt string `json:"refreshJwt"`
	Handle     string `json:"handle"`
	DID        string `json:"did"`
}

type applyWritesUpdate struct {
	Type       string         `json:"$type"`
	Collection string         `json:"collection"`
	RKey       string         `json:"rkey"`
	Value      map[string]any `json:"value"`
}

func createATSession(ctx context.Context, hc *httpClient, pds, handle, password string) (*atSession, error) {
	endpoint := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.server.createSession"
	var sess atSession
	err := hc.postJSON(ctx, endpoint, nil, map[string]string{
		"identifier": handle,
		"password":   password,
	}, &sess)
	if err != nil {
		return nil, err
	}
	if sess.AccessJwt == "" || sess.RefreshJwt == "" {
		return nil, fmt.Errorf("PDS returned no session tokens")
	}
	return &sess, nil
}

func refreshATSession(ctx context.Context, hc *httpClient, pds string, sess *atSession) error {
	endpoint := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.server.refreshSession"
	var refreshed atSession
	err := hc.postJSON(ctx, endpoint, map[string]string{
		"Authorization": "Bearer " + sess.RefreshJwt,
	}, nil, &refreshed)
	if err != nil {
		return err
	}
	if refreshed.AccessJwt == "" {
		return fmt.Errorf("PDS returned no access token while refreshing session")
	}
	sess.AccessJwt = refreshed.AccessJwt
	if refreshed.RefreshJwt != "" {
		sess.RefreshJwt = refreshed.RefreshJwt
	}
	if refreshed.Handle != "" {
		sess.Handle = refreshed.Handle
	}
	if refreshed.DID != "" {
		sess.DID = refreshed.DID
	}
	return nil
}

type sessionAuth struct {
	mu      sync.Mutex
	session *atSession
}

func (a *sessionAuth) applyWrites(ctx context.Context, hc *httpClient, pds, repo string, writes []applyWritesUpdate) error {
	endpoint := strings.TrimRight(pds, "/") + "/xrpc/com.atproto.repo.applyWrites"
	payload := map[string]any{
		"repo":     repo,
		"validate": true,
		"writes":   writes,
	}
	post := func(token string) error {
		return hc.postJSON(ctx, endpoint, map[string]string{
			"Authorization": "Bearer " + token,
		}, payload, nil)
	}

	a.mu.Lock()
	token := a.session.AccessJwt
	a.mu.Unlock()

	err := post(token)
	var ae *apiError
	if errors.As(err, &ae) && ae.Status == http.StatusUnauthorized {
		a.mu.Lock()
		if a.session.AccessJwt == token {
			if refreshErr := refreshATSession(ctx, hc, pds, a.session); refreshErr != nil {
				a.mu.Unlock()
				return fmt.Errorf("refresh session: %w", refreshErr)
			}
		}
		token = a.session.AccessJwt
		a.mu.Unlock()
		err = post(token)
	}
	return err
}

func updateCacheDurations(cachePath string, fixes []durationFix) error {
	data, err := loadDataCache(cachePath)
	if err != nil {
		return err
	}
	byURI := make(map[string]int64, len(fixes))
	for _, f := range fixes {
		byURI[f.URI] = f.Duration
	}
	updated := 0
	for i := range data.Plays {
		if seconds, ok := byURI[data.Plays[i].URI]; ok {
			data.Plays[i].Duration = float64(seconds)
			updated++
		}
	}
	if updated == 0 {
		return nil
	}
	data.Meta.InvalidDurations -= updated
	if data.Meta.InvalidDurations < 0 {
		data.Meta.InvalidDurations = 0
	}
	data.Meta.SyncedAt = time.Now()
	return saveDataCache(cachePath, data)
}

func (hc *httpClient) postJSON(ctx context.Context, rawURL string, headers map[string]string, body any, out any) error {
	var payload []byte
	if body != nil {
		var err error
		payload, err = json.Marshal(body)
		if err != nil {
			return err
		}
	}
	const attempts = 4
	var lastErr error
	var retryAfter time.Duration
	for attempt := 0; attempt < attempts; attempt++ {
		if attempt > 0 {
			delay := time.Duration(1<<uint(attempt-1)) * time.Second
			if retryAfter > 0 {
				delay = retryAfter
			}
			if delay > 15*time.Second {
				delay = 15 * time.Second
			}
			if err := sleepContext(ctx, delay); err != nil {
				return err
			}
		}
		retryAfter = 0

		var reader io.Reader
		if payload != nil {
			reader = bytes.NewReader(payload)
		}
		req, err := http.NewRequestWithContext(ctx, http.MethodPost, rawURL, reader)
		if err != nil {
			return err
		}
		req.Header.Set("Accept", "application/json")
		if payload != nil {
			req.Header.Set("Content-Type", "application/json")
		}
		req.Header.Set("User-Agent", appName+"/"+appVersion)
		for k, v := range headers {
			req.Header.Set(k, v)
		}
		resp, err := hc.client.Do(req)
		if err != nil {
			lastErr = err
			if ctx.Err() != nil {
				return ctx.Err()
			}
			continue
		}
		respBody, readErr := io.ReadAll(io.LimitReader(resp.Body, maxResponseBytes))
		resp.Body.Close()
		if readErr != nil {
			lastErr = readErr
			continue
		}
		if resp.StatusCode >= 200 && resp.StatusCode < 300 {
			if out != nil && len(respBody) > 0 {
				if err := json.Unmarshal(respBody, out); err != nil {
					return fmt.Errorf("decode %s response: %w", rawURL, err)
				}
			}
			return nil
		}
		apiErr := parseAPIError(resp.StatusCode, respBody)
		if !retryableStatus(resp.StatusCode) {
			return apiErr
		}
		lastErr = apiErr
		retryAfter = parseRetryAfter(resp.Header.Get("Retry-After"))
	}
	return fmt.Errorf("POST %s failed after %d attempts: %w", rawURL, attempts, lastErr)
}

var commonEnglishWords = func() map[string]struct{} {
	words := strings.Fields(commonWordList + " " + `
a able about above across act actually add after again against age ago ahead all almost alone along already also although always am among an and another any anyone anything anyway anywhere apart are area aren't around as ask at away baby back bad be beat beautiful because become been before begin behind being believe below best better between beyond big bit both bring brother but buy by call came can can't care carry cause change child children city close cold come comes coming could couldn't country course cry cut dance dark day days dead dear death deep did didn't die do does doesn't dog done don't door down dream drink drive drop each early earth easy eat end enough even ever every everybody everyone everything everywhere eye eyes face fall family far feel feet felt few fight find fine fire first five floor fly follow food for forget found four free friend friends from front full get gets getting girl give glad go god goes going gone good got gotta great green ground group grow guess had hadn't hand hands happen happy hard has hasn't hat have haven't he he'd he'll he's head hear heard heart heat heavy hell her here here's hers herself hey hi high him himself his hold home hope hot hour house how how's however huge human hundred hurt i i'd i'll i'm i've if in inside instead into is isn't it it'd it'll it's its itself job just keep kept kid kids kill kind knew know known lady land last late later laugh leave left less let let's lie life light like liked line little live lived living lonely long look looked looking lose lost lot love loved lovely low made make making man many maybe me mean means meet men might mind mine minute miss mom money month more morning most mother move much music must my myself name near need needed never new next night nights no nobody none nor not nothing now number of off offer often oh okay old on once one only open or other our ours ourselves out over own pain paper part party pass past pay people perhaps person pick place play played point power pretty probably problem put question quick quiet quite rain ran rather reach read ready real really reason red remember rest right road room run said same sat saw say says school second see seem seen self sell send sense set seven shall she she'd she'll she's should shoulder show side since sing sit six sleep slow small so some somebody someone something sometimes somewhere son song soon sorry soul sound speak spend stand star start stay step still stop story street strong such sun sure take taken talk tell ten than thank that that's the their theirs them themselves then there there's these they they'd they'll they're they've thing things think this those though thought three through throw time times tired to today together told tomorrow tonight too took top touch town try turn two under until up upon us use used very wait walk want wanted war warm was wasn't watch water way we we'd we'll we're we've wear week well went were weren't what what's when where where's which while white who who's whole whom why wide wife will win wind window wish with within without woman women won't word words work world would wouldn't wow yeah year years yes yesterday yet you you'd you'll you're you've young your yours yourself yourselves join forever cross shake direct
`)
	out := make(map[string]struct{}, len(words))
	for _, word := range words {
		out[word] = struct{}{}
	}
	return out
}()

// commonWordList is the first 7,000 entries of the google-10000-english
// frequency list (no swear words), used to tell ordinary lyric texture apart
// from words odd enough to be worth defining.
const commonWordList = `the of and to a in for is on that by this with i you it not or be are from at as your all have new more an was we will home can us about if page my has search free but our one other do no information time they site he up may what which their news out use any there see only so his when contact here business who web also now help get pm view online c e first am been would how were me s services some these click its like service x than find price date back top people had list name just over state year day into email two health n world re next used go b work last most products music buy data make them should product system post her city t add policy number such please available copyright support message after best software then jan good video well d where info rights public books high school through m each links she review years order very privacy book items company r read group need many user said de does set under general research university january mail full map reviews program life know games way days management p part could great united hotel real f item international center ebay must store travel comments made development report off member details line terms before hotels did send right type because local those using results office education national car design take posted internet address community within states area want phone dvd shipping reserved subject between forum family l long based w code show o even black check special prices website index being women much sign file link open today technology south case project same pages uk version section own found sports house related security both g county american photo game members power while care network down computer systems three total place end following download h him without per access think north resources current posts big media law control water history pictures size art personal since including guide shop directory board location change white text small rating rate government children during usa return students v shopping account times sites level digital profile previous form events love old john main call hours image department title description non k y insurance another why shall property class cd still money quality every listing content country private little visit save tools low reply customer december compare movies include college value article york man card jobs provide j food source author different press u learn sale around print course job canada process teen room stock training too credit point join science men categories advanced west sales look english left team estate box conditions select windows photos gay thread week category note live large gallery table register however june october november market library really action start series model features air industry plan human provided tv yes required second hot accessories cost movie forums march la september better say questions july yahoo going medical test friend come dec server pc study application cart staff articles san feedback again play looking issues april never users complete street topic comment financial things working against standard tax person below mobile less got blog party payment equipment login student let programs offers legal above recent park stores side act problem red give memory performance social q august quote language story sell options experience rates create key body young america important field few east paper single ii age activities club example girls additional password z latest something road gift question changes night ca hard texas oct pay four poker status browse issue range building seller court february always result audio light write war nov offer blue groups al easy given files event release analysis request fax china making picture needs possible might professional yet month major star areas future space committee hand sun cards problems london washington meeting rss become interest id child keep enter california share similar garden schools million added reference companies listed baby learning energy run delivery net popular term film stories put computers journal reports co try welcome central images president notice original head radio until cell color self council away includes track australia discussion archive once others entertainment agreement format least society months log safety friends sure faq trade edition cars messages marketing tell further updated association able having provides david fun already green studies close common drive specific several gold feb living sep collection called short arts lot ask display limited powered solutions means director daily beach past natural whether due et electronics five upon period planning database says official weather mar land average done technical window france pro region island record direct microsoft conference environment records st district calendar costs style url front statement update parts aug ever downloads early miles sound resource present applications either ago document word works material bill apr written talk federal hosting rules final adult tickets thing centre requirements via cheap kids finance true minutes else mark third rock gifts europe reading topics bad individual tips plus auto cover usually edit together videos percent fast function fact unit getting global tech meet far economic en player projects lyrics often subscribe submit germany amount watch included feel though bank risk thanks everything deals various words linux jul production commercial james weight town heart advertising received choose treatment newsletter archives points knowledge magazine error camera jun girl currently construction toys registered clear golf receive domain methods chapter makes protection policies loan wide beauty manager india position taken sort listings models michael known half cases step engineering florida simple quick none wireless license paul friday lake whole annual published later basic sony shows corporate google church method purchase customers active response practice hardware figure materials fire holiday chat enough designed along among death writing speed html countries loss face brand discount higher effects created remember standards oil bit yellow political increase advertise kingdom base near environmental thought stuff french storage oh japan doing loans shoes entry stay nature orders availability africa summary turn mean growth notes agency king monday european activity copy although drug pics western income force cash employment overall bay river commission ad package contents seen players engine port album regional stop supplies started administration bar institute views plans double dog build screen exchange types soon sponsored lines electronic continue across benefits needed season apply someone held ny anything printer condition effective believe organization effect asked eur mind sunday selection casino pdf lost tour menu volume cross anyone mortgage hope silver corporation wish inside solution mature role rather weeks addition came supply nothing certain usr executive running lower necessary union jewelry according dc clothing mon com particular fine names robert homepage hour gas skills six bush islands advice career military rental decision leave british teens pre huge sat woman facilities zip bid kind sellers middle move cable opportunities taking values division coming tuesday object lesbian appropriate machine logo length actually nice score statistics client ok returns capital follow sample investment sent shown saturday christmas england culture band flash ms lead george choice went starting registration fri thursday courses consumer hi airport foreign artist outside furniture levels channel letter mode phones ideas wednesday structure fund summer allow degree contract button releases wed homes super male matter custom virginia almost took located multiple asian distribution editor inn industrial cause potential song cnet ltd los hp focus late fall featured idea rooms female responsible inc communications win associated thomas primary cancer numbers reason tool browser spring foundation answer voice eg friendly schedule documents communication purpose feature bed comes police everyone independent ip approach cameras brown physical operating hill maps medicine deal hold ratings chicago forms glass happy tue smith wanted developed thank safe unique survey prior telephone sport ready feed animal sources mexico population pa regular secure navigation operations therefore simply evidence station christian round paypal favorite understand option master valley recently probably thu rentals sea built publications blood cut worldwide improve connection publisher hall larger anti networks earth parents nokia impact transfer introduction kitchen strong tel carolina wedding properties hospital ground overview ship accommodation owners disease tx excellent paid italy perfect hair opportunity kit classic basis command cities william express award distance tree peter assessment ensure thus wall ie involved el extra especially interface partners budget rated guides success maximum ma operation existing quite selected boy amazon patients restaurants beautiful warning wine locations horse vote forward flowers stars significant lists technologies owner retail animals useful directly manufacturer ways est son providing rule mac housing takes iii gmt bring catalog searches max trying mother authority considered told xml traffic programme joined input strategy feet agent valid bin modern senior ireland teaching door grand testing trial charge units instead canadian cool normal wrote enterprise ships entire educational md leading metal positive fl fitness chinese opinion mb asia football abstract uses output funds mr greater likely develop employees artists alternative processing responsibility resolution java guest seems publication pass relations trust van contains session multi photography republic fees components vacation century academic assistance completed skin graphics indian prev ads mary il expected ring grade dating pacific mountain organizations pop filter mailing vehicle longer consider int northern behind panel floor german buying match proposed default require iraq boys outdoor deep morning otherwise allows rest protein plant reported hit transportation mm pool mini politics partner disclaimer authors boards faculty parties fish membership mission eye string sense modified pack released stage internal goods recommended born unless richard detailed japanese race approved background target except character usb maintenance ability maybe functions ed moving brands places php pretty trademarks phentermine spain southern yourself etc winter battery youth pressure submitted boston debt keywords medium television interested core break purposes throughout sets dance wood msn itself defined papers playing awards fee studio reader virtual device established answers rent las remote dark programming external apple le regarding instructions min offered theory enjoy remove aid surface minimum visual host variety teachers isbn martin manual block subjects agents increased repair fair civil steel understanding songs fixed wrong beginning hands associates finally az updates desktop classes paris ohio gets sector capacity requires jersey un fat fully father electric saw instruments quotes officer driver businesses dead respect unknown specified restaurant mike trip pst worth mi procedures poor teacher eyes relationship workers farm georgia peace traditional campus tom showing creative coast benefit progress funding devices lord grant sub agree fiction hear sometimes watches careers beyond goes families led museum themselves fan transport interesting blogs wife evaluation accepted former implementation ten hits zone complex th cat galleries references die presented jack flat flow agencies literature respective parent spanish michigan columbia setting dr scale stand economy highest helpful monthly critical frame musical definition secretary angeles networking path australian employee chief gives kb bottom magazines packages detail francisco laws changed pet heard begin individuals colorado royal clean switch russian largest african guy titles relevant guidelines justice connect bible dev cup basket applied weekly vol installation described demand pp suite vegas na square chris attention advance skip diet army auction gear lee os difference allowed correct charles nation selling lots piece sheet firm seven older illinois regulations elements species jump cells module resort facility random pricing dvds certificate minister motion looks fashion directions visitors documentation monitor trading forest calls whose coverage couple giving chance vision ball ending clients actions listen discuss accept automotive naked goal successful sold wind communities clinical situation sciences markets lowest highly publishing appear emergency developing lives currency leather determine temperature palm announcements patient actual historical stone bob commerce ringtones perhaps persons difficult scientific satellite fit tests village accounts amateur ex met pain xbox particularly factors coffee www settings buyer cultural steve easily oral ford poster edge functional root au fi closed holidays ice pink zealand balance monitoring graduate replies shot nc architecture initial label thinking scott llc sec recommend canon league waste minute bus provider optional dictionary cold accounting manufacturing sections chair fishing effort phase fields bag fantasy po letters motor va professor context install shirt apparel generally continued foot mass crime count breast techniques ibm rd johnson sc quickly dollars websites religion claim driving permission surgery patch heat wild measures generation kansas miss chemical doctor task reduce brought himself nor component enable exercise bug santa mid guarantee leader diamond israel se processes soft servers alone meetings seconds jones arizona keyword interests flight congress fuel username walk produced italian paperback classifieds wait supported pocket saint rose freedom argument competition creating jim drugs joint premium providers fresh characters attorney upgrade di factor growing thousands km stream apartments pick hearing eastern auctions therapy entries dates generated signed upper administrative serious prime samsung limit began louis steps errors shops del efforts informed ga ac thoughts creek ft worked quantity urban practices sorted reporting essential myself tours platform load affiliate labor immediately admin nursing defense machines designated tags heavy covered recovery joe guys integrated configuration merchant comprehensive expert universal protect drop solid cds presentation languages became orange compliance vehicles prevent theme rich im campaign marine improvement vs guitar finding pennsylvania examples ipod saying spirit ar claims challenge motorola acceptance strategies mo seem affairs touch intended towards sa goals hire election suggest branch charges serve affiliates reasons magic mount smart talking gave ones latin multimedia xp avoid certified manage corner rank computing oregon element birth virus abuse interactive requests separate quarter procedure leadership tables define racing religious facts breakfast kong column plants faith chain developer identify avenue missing died approximately domestic sitemap recommendations moved houston reach comparison mental viewed moment extended sequence inch attack sorry centers opening damage lab reserve recipes cvs gamma plastic produce snow placed truth counter failure follows eu weekend dollar camp ontario automatically des minnesota films bridge native fill williams movement printing baseball owned approval draft chart played contacts cc jesus readers clubs lcd wa jackson equal adventure matching offering shirts profit leaders posters institutions assistant variable ave dj advertisement expect parking headlines yesterday compared determined wholesale workshop russia gone codes kinds extension seattle statements golden completely teams fort cm wi lighting senate forces funny brother gene turned portable tried electrical applicable disc returned pattern ct boat named theatre laser earlier manufacturers sponsor classical icon warranty dedicated indiana direction harry basketball objects ends delete evening assembly nuclear taxes mouse signal criminal issued brain sexual wisconsin powerful dream obtained false da cast flower felt personnel passed supplied identified falls pic soul aids opinions promote stated stats hawaii professionals appears carry flag decided nj covers hr em advantage hello designs maintain tourism priority newsletters adults clips savings iv graphic atom payments rw estimated binding brief ended winning eight anonymous iron straight script served wants miscellaneous prepared void dining alert integration atlanta dakota tag interview mix framework disk installed queen vhs credits clearly fix handle sweet desk criteria pubmed dave massachusetts diego hong vice associate ne truck behavior enlarge ray frequently revenue measure changing votes du duty looked discussions bear gain festival laboratory ocean flights experts signs lack depth iowa whatever logged laptop vintage train exactly dry explore maryland spa concept nearly eligible checkout reality forgot handling origin knew gaming feeds billion destination scotland faster intelligence dallas bought con ups nations route followed specifications broken tripadvisor frank alaska zoom blow battle residential anime speak decisions industries protocol query clip partnership editorial nt expression es equity provisions speech wire principles suggestions rural shared sounds replacement tape strategic judge spam economics acid bytes cent forced compatible fight apartment height null zero speaker filed gb netherlands obtain bc consulting recreation offices designer remain managed pr failed marriage roll korea banks fr participants secret bath aa kelly leads negative austin favorites toronto theater springs missouri andrew var perform healthy translation estimates font assets injury mt joseph ministry drivers lawyer figures married protected proposal sharing philadelphia portal waiting birthday beta fail gratis banking officials brian toward won slightly assist conduct contained lingerie legislation calling parameters jazz serving bags profiles miami comics matters houses doc postal relationships tennessee wear controls breaking combined ultimate wales representative frequency introduced minor finish departments residents noted displayed mom reduced physics rare spent performed extreme samples davis daniel bars reviewed row oz forecast removed helps singles administrator cycle amounts contain accuracy dual rise usd sleep mg bird pharmacy brazil creation static scene hunter addresses lady crystal famous writer chairman violence fans oklahoma speakers drink academy dynamic gender eat permanent agriculture dell cleaning constitutes portfolio practical delivered collectibles infrastructure exclusive seat concerns vendor originally intel utilities philosophy regulation officers reduction aim bids referred supports nutrition recording regions junior toll les cape ann rings meaning tip secondary wonderful mine ladies henry ticket announced guess agreed prevention whom ski soccer math import posting presence instant mentioned automatic healthcare viewing maintained ch increasing majority connected christ dan dogs sd directors aspects austria ahead moon participation scheme utility preview fly manner matrix containing combination devel amendment despite strength guaranteed turkey libraries proper distributed degrees singapore enterprises delta fear seeking inches phoenix rs convention shares principal daughter standing comfort colors wars cisco ordering kept alpha appeal cruise bonus certification previously hey bookmark buildings specials beat disney household batteries adobe smoking bbc becomes drives arms alabama tea improved trees avg achieve positions dress subscription dealer contemporary sky utah nearby rom carried happen exposure panasonic hide permalink signature gambling refer miller provision outdoors clothes caused luxury babes frames certainly indeed newspaper toy circuit layer printed slow removal easier src liability trademark hip printers faqs nine adding kentucky mostly eric spot taylor trackback prints spend factory interior revised grow americans optical promotion relative amazing clock dot hiv identity suites conversion feeling hidden reasonable victoria serial relief revision broadband influence ratio pda importance rain onto dsl planet webmaster copies recipe zum permit seeing proof dna diff tennis bass prescription bedroom empty instance hole pets ride licensed orlando specifically tim bureau maine sql represent conservation pair ideal specs recorded don pieces finished parks dinner lawyers sydney stress cream ss runs trends yeah discover ap patterns boxes louisiana hills javascript fourth nm advisor mn marketplace nd evil aware wilson shape evolution irish certificates objectives stations suggested gps op remains acc greatest firms concerned euro operator structures generic encyclopedia usage cap ink charts continuing mixed census interracial peak tn competitive exist wheel transit suppliers salt compact poetry lights tracking angel bell keeping preparation attempt receiving matches accordance width noise engines forget array discussed accurate stephen elizabeth climate reservations pin playstation alcohol greek instruction managing annotation sister raw differences walking explain smaller newest establish gnu happened expressed jeff extent sharp lesbians ben lane paragraph kill mathematics aol compensation ce export managers aircraft modules sweden conflict conducted versions employer occur percentage knows mississippi describe concern backup requested citizens connecticut heritage personals immediate holding trouble spread coach kevin agricultural expand supporting audience assigned jordan collections ages participate plug specialist cook affect virgin experienced investigation raised hat institution directed dealers searching sporting helping perl affected lib bike totally plate expenses indicate blonde ab proceedings transmission anderson utc characteristics der lose organic seek experiences albums cheats extremely verzeichnis contracts guests hosted diseases concerning developers equivalent chemistry tony neighborhood nevada kits thailand variables agenda anyway continues tracks advisory cam curriculum logic template prince circle soil grants anywhere psychology responses atlantic wet circumstances edward investor identification ram leaving wildlife appliances matt elementary cooking speaking sponsors fox unlimited respond sizes plain exit entered iran arm keys launch wave checking costa belgium printable holy acts guidance mesh trail enforcement symbol crafts highway buddy hardcover observed dean setup poll booking glossary fiscal celebrity styles denver unix filled bond channels ericsson appendix notify blues chocolate pub portion scope hampshire supplier cables cotton bluetooth controlled requirement authorities biology dental killed border ancient debate representatives starts pregnancy causes arkansas biography leisure attractions learned transactions notebook explorer historic attached opened tm husband disabled authorized crazy upcoming britain concert retirement scores financing efficiency sp comedy adopted efficient weblog linear commitment specialty bears jean hop carrier edited constant visa mouth jewish meter linked portland interviews concepts nh gun reflect pure deliver wonder lessons fruit begins qualified reform lens alerts treated discovery draw mysql classified relating assume confidence alliance fm confirm warm neither lewis howard offline leaves engineer lifestyle consistent replace clearance connections inventory converter organisation babe checks reached becoming safari objective indicated sugar crew legs sam stick securities allen pdt relation enabled genre slide montana volunteer tested rear democratic enhance switzerland exact bound parameter adapter processor node formal dimensions contribute lock hockey storm micro colleges laptops mile showed challenges editors mens threads bowl supreme brothers recognition presents ref tank submission dolls estimate encourage navy kid regulatory inspection consumers cancel limits territory transaction manchester weapons paint delay pilot outlet contributions continuous db czech resulting cambridge initiative novel pan execution disability increases ultra winner idaho contractor ph episode examination potter dish plays bulletin ia pt indicates modify oxford adam truly epinions painting committed extensive affordable universe candidate databases patent slot psp outstanding ha eating perspective planned watching lodge messenger mirror tournament consideration ds discounts sterling sessions kernel stocks buyers journals gray catalogue ea jennifer antonio charged broad taiwan und chosen demo greece lg swiss sarah clark hate terminal publishers nights behalf caribbean liquid rice nebraska loop salary reservation foods gourmet guard properly orleans saving nfl remaining empire resume twenty newly raise prepare avatar gary depending illegal expansion vary hundreds rome arab lincoln helped premier tomorrow purchased milk decide consent drama visiting performing downtown keyboard contest collected nw bands boot suitable ff absolutely millions lunch audit push chamber guinea findings muscle featuring iso implement clicking scheduled polls typical tower yours sum misc calculator significantly chicken temporary attend shower alan sending jason tonight dear sufficient holdem shell province catholic oak vat awareness vancouver governor beer seemed contribution measurement swimming spyware formula constitution packaging solar jose catch jane pakistan ps reliable consultation northwest sir doubt earn finder unable periods classroom tasks democracy attacks kim wallpaper merchandise const resistance doors symptoms resorts biggest memorial visitor twin forth insert baltimore gateway ky dont alumni drawing candidates charlotte ordered biological fighting transition happens preferences spy romance instrument bruce split themes powers heaven br bits pregnant twice classification focused egypt physician hollywood bargain wikipedia cellular norway vermont asking blocks normally lo spiritual hunting diabetes suit ml shift chip res sit bodies photographs cutting wow simon writers marks flexible loved mapping numerous relatively birds satisfaction represents char indexed pittsburgh superior preferred saved paying cartoon shots intellectual moore granted choices carbon spending comfortable magnetic interaction listening effectively registry crisis outlook massive denmark employed bright treat header cs poverty formed piano echo que grid sheets patrick experimental puerto revolution consolidation displays plasma allowing earnings voip mystery landscape dependent mechanical journey delaware bidding consultants risks banner applicant charter fig barbara cooperation counties acquisition ports implemented sf directories recognized dreams blogger notification kg licensing stands teach occurred textbooks rapid pull hairy diversity cleveland ut reverse deposit seminar investments latina nasa wheels specify accessibility dutch sensitive templates formats tab depends boots holds router concrete si editing poland folder womens css completion upload pulse universities technique contractors voting courts notices subscriptions calculate mc detroit alexander broadcast converted metro toshiba anniversary improvements strip specification pearl accident nick accessible accessory resident plot qty possibly airline typically representation regard pump exists arrangements smooth conferences uniprotkb strike consumption birmingham flashing lp narrow afternoon threat surveys sitting putting consultant controller ownership committees legislative researchers vietnam trailer anne castle gardens missed malaysia unsubscribe antique labels willing bio molecular acting heads stored exam logos residence attorneys antiques density hundred ryan operators strange sustainable philippines statistical beds mention innovation pcs employers grey parallel honda amended operate bills bold bathroom stable opera definitions von doctors lesson cinema asset ag scan elections drinking reaction blank enhanced entitled severe generate stainless newspapers hospitals vi deluxe humor aged monitors exception lived duration bulk successfully indonesia pursuant sci fabric edt visits primarily tight domains capabilities pmid contrast recommendation flying recruitment sin berlin cute organized ba para siemens adoption improving cr expensive meant capture pounds buffalo organisations plane pg explained seed programmes desire expertise mechanism camping ee jewellery meets welfare peer caught eventually marked driven measured medline bottle agreements considering innovative marshall massage rubber conclusion closing tampa thousand meat legend grace susan ing ks adams python monster alex bang villa bone columns disorders bugs collaboration hamilton detection ftp cookies inner formation tutorial med engineers entity cruises gate holder proposals moderator sw tutorials settlement portugal lawrence roman duties valuable tone collectables ethics forever dragon busy captain fantastic imagine brings heating leg neck hd wing governments purchasing scripts abc stereo appointed taste dealing commit tiny operational rail airlines liberal livecam jay trips gap sides tube turns corresponding descriptions cache belt jacket determination animation oracle er matthew lease productions aviation hobbies proud excess disaster console commands jr telecommunications instructor giant achieved injuries shipped seats approaches biz alarm voltage anthony nintendo usual loading stamps appeared franklin angle rob vinyl highlights mining designers melbourne ongoing worst imaging betting scientists liberty wyoming blackjack argentina era convert possibility analyst commissioner dangerous garage exciting reliability thongs gcc unfortunately respectively volunteers attachment ringtone finland morgan derived pleasure honor asp oriented eagle desktops pants columbus nurse prayer appointment workshops hurricane quiet luck postage producer represented mortgages dial responsibilities cheese comic carefully jet productivity investors crown par underground diagnosis maker crack principle picks vacations gang semester calculated fetish applies casinos appearance smoke apache filters incorporated nv craft cake notebooks apart fellow blind lounge mad algorithm semi coins andy gross strongly cafe valentine hilton ken proteins horror su exp familiar capable douglas debian till involving pen investing christopher admission epson shoe elected carrying victory sand madison terrorism joy editions cpu mainly ethnic ran parliament actor finds seal situations fifth allocated citizen vertical corrections structural municipal describes prize sr occurs jon absolute disabilities consists anytime substance prohibited addressed lies pipe soldiers nr guardian lecture simulation layout initiatives ill concentration classics lbs lay interpretation horses lol dirty deck wayne donate taught bankruptcy mp worker optimization alive temple substances prove discovered wings breaks genetic restrictions participating waters promise thin exhibition prefer ridge cabinet modem harris mph bringing sick dose evaluate tiffany tropical collect bet composition toyota streets nationwide vector definitely shaved turning buffer purple existence commentary larry limousines developments def immigration destinations lets mutual pipeline necessarily syntax li attribute prison skill chairs nl everyday apparently surrounding mountains moves popularity inquiry ethernet checked exhibit throw trend sierra visible cats desert postposted ya oldest rhode nba coordinator obviously mercury steven handbook greg navigate worse summit victims epa spaces fundamental burning escape coupons somewhat receiver substantial tr progressive cialis bb boats glance scottish championship arcade richmond sacramento impossible ron russell tells obvious fiber depression graph covering platinum judgment bedrooms talks filing foster modeling passing awarded testimonials trials tissue nz memorabilia clinton masters bonds cartridge alberta explanation folk org commons cincinnati subsection fraud electricity permitted spectrum arrival okay pottery emphasis roger aspect workplace awesome mexican confirmed counts priced wallpapers hist crash lift desired inter closer assumes heights shadow riding infection firefox lisa expense grove eligibility venture clinic korean healing princess mall entering packet spray studios involvement dad buttons placement observations vbulletin funded thompson winners extend roads subsequent pat dublin rolling fell motorcycle yard disclosure establishment memories nelson te arrived creates faces tourist av mayor murder sean adequate senator yield presentations grades cartoons pour digest reg lodging tion dust hence wiki entirely replaced radar rescue undergraduate losses combat reducing stopped occupation lakes donations associations citysearch closely radiation diary seriously kings shooting kent adds nsw ear flags pci baker launched elsewhere pollution conservative guestbook shock effectiveness walls abroad ebony tie ward drawn arthur ian visited roof walker demonstrate atmosphere suggests kiss beast ra operated experiment targets overseas purchases dodge counsel federation pizza invited yards assignment chemicals gordon mod farmers rc queries bmw rush ukraine absence nearest cluster vendors mpeg whereas yoga serves woods surprise lamp rico partial shoppers phil everybody couples nashville ranking jokes cst http ceo simpson twiki sublime counseling palace acceptable satisfied glad wins measurements verify globe trusted copper milwaukee rack medication warehouse shareware ec rep dicke kerry receipt supposed ordinary nobody ghost violation configure stability mit applying southwest boss pride institutional expectations independence knowing reporter metabolism keith champion cloudy linda ross personally chile anna plenty solo sentence throat ignore maria uniform excellence wealth tall rm somewhere vacuum dancing attributes recognize brass writes plaza pdas outcomes survival quest publish sri screening toe thumbnail trans jonathan whenever nova lifetime api pioneer booty forgotten acrobat plates acres venue athletic thermal essays vital telling fairly coastal config cf charity intelligent edinburgh vt excel modes obligation campbell wake stupid harbor hungary traveler urw segment realize regardless lan enemy puzzle rising aluminum wells wishlist opens insight sms restricted republican secrets lucky latter merchants thick trailers repeat syndrome philips attendance penalty drum glasses enables nec iraqi builder vista jessica chips terry flood foto ease arguments amsterdam arena adventures pupils stewart announcement tabs outcome appreciate expanded casual grown polish lovely extras gm centres jerry clause smile lands ri troops indoor bulgaria armed broker charger regularly believed pine cooling tend gulf rt rick trucks cp mechanisms divorce laura shopper tokyo partly nikon customize tradition candy pills tiger donald folks sensor exposed telecom hunt angels deputy indicators sealed thai emissions physicians loaded fred complaint scenes experiments afghanistan dd boost spanking scholarship governance mill founded supplements chronic icons moral den catering aud finger keeps pound locate camcorder pl trained burn implementing roses labs ourselves bread tobacco wooden motors tough roberts incident gonna dynamics lie crm rf conversation decrease chest pension billy revenues emerging worship capability ak fe craig herself producing churches precision damages reserves contributed solve shorts reproduction minority td diverse amp ingredients sb ah johnny sole franchise recorder complaints facing sm nancy promotions tones passion rehabilitation maintaining sight laid clay defence patches weak refund usc towns environments trembl divided blvd reception amd wise emails cyprus wv odds correctly insider seminars consequences makers hearts geography appearing integrity worry ns discrimination eve carter legacy marc pleased danger vitamin widely processed phrase genuine raising implications functionality paradise hybrid reads roles intermediate emotional sons leaf pad glory platforms ja bigger billing diesel versus combine overnight geographic exceed bs rod saudi fault cuba hrs preliminary districts introduce silk promotional kate chevrolet babies bi karen compiled romantic revealed specialists generator albert examine jimmy graham suspension bristol margaret compaq sad correction wolf slowly authentication communicate rugby supplement showtimes cal portions infant promoting sectors samuel fluid grounds fits kick regards meal ta hurt machinery bandwidth unlike equation baskets probability pot dimension wright img barry proven schedules admissions cached warren slip studied reviewer involves quarterly rpm profits devil grass comply marie florist illustrated cherry continental alternate deutsch achievement limitations kenya webcam cuts funeral nutten earrings enjoyed automated chapters pee charlie quebec passenger convenient dennis mars francis tvs sized manga noticed socket silent literary egg mhz signals caps orientation pill theft childhood swing symbols lat meta humans analog facial choosing talent dated flexibility seeker wisdom shoot boundary mint packard offset payday philip elite gi spin holders believes swedish poems deadline jurisdiction robot displaying witness collins equipped stages encouraged sur winds powder broadway acquired assess wash cartridges stones entrance gnome roots declaration losing attempts gadgets noble glasgow automation impacts rev gospel advantages shore loves induced ll knight preparing loose aims recipient linking extensions appeals cl earned illness islamic athletics southeast ieee ho alternatives pending parker determining lebanon corp personalized kennedy gt sh conditioning teenage soap ae triple cooper nyc vincent jam secured unusual answered partnerships destruction slots increasingly migration disorder routine toolbar basically rocks conventional titans applicants wearing axis sought genes mounted habitat firewall median guns scanner herein occupational animated judicial rio hs adjustment hero integer treatments bachelor attitude camcorders engaged falling basics montreal carpet rv struct lenses binary genetics attended difficulty punk collective coalition pi dropped enrollment duke walter ai pace besides wage producers ot collector arc hosts interfaces advertisers moments atlas strings dawn representing observation feels torture carl deleted coat mitchell mrs rica restoration convenience returning ralph opposition container yr defendant warner confirmation app embedded inkjet supervisor wizard corps actors liver peripherals liable brochure morris bestsellers petition eminem recall antenna picked assumed departure minneapolis belief killing bikini memphis shoulder decor lookup texts harvard brokers roy ion diameter ottawa doll ic podcast seasons peru interactions refine bidder singer evans herald literacy fails aging nike intervention fed plugin attraction diving invite modification alice latinas suppose customized reed involve moderate terror younger thirty mice opposite understood rapidly dealtime ban temp intro mercedes zus assurance clerk happening vast mills outline amendments tramadol holland receives jeans metropolitan compilation verification fonts ent odd wrap refers mood favor veterans quiz mx sigma gr attractive xhtml occasion recordings jefferson victim demands sleeping careful ext beam gardening obligations arrive orchestra sunset tracked moreover minimal polyphonic lottery tops framed aside outsourcing licence adjustable allocation michelle essay discipline amy ts demonstrated dialogue identifying alphabetical camps declared dispatched aaron handheld trace disposal shut florists packs ge installing switches romania voluntary ncaa thou consult phd greatly blogging mask cycling midnight ng commonly pe photographer inform turkish coal cry messaging pentium quantum murray intent tt zoo largely pleasant announce constructed additions requiring spoke aka arrow engagement sampling rough weird tee refinance lion inspired holes weddings blade suddenly oxygen cookie meals canyon goto meters merely calendars arrangement conclusions passes bibliography pointer compatibility stretch durham furthermore permits cooperative muslim xl neil sleeve netscape cleaner cricket beef feeding stroke township rankings measuring cad hats robin robinson jacksonville strap headquarters sharon crowd tcp transfers surf olympic transformation remained attachments dv dir entities customs administrators personality rainbow hook roulette decline gloves israeli medicare cord skiing cloud facilitate subscriber valve val hewlett explains proceed flickr feelings knife jamaica priorities shelf bookstore timing liked parenting adopt denied fotos incredible britney freeware donation outer crop deaths rivers commonwealth pharmaceutical manhattan tales katrina workforce islam nodes tu fy thumbs seeds cited lite ghz hub targeted organizational skype realized twelve founder decade gamecube rr dispute portuguese tired titten adverse everywhere excerpt eng steam discharge ef drinks ace voices acute halloween climbing stood sing tons perfume carol honest albany hazardous restore stack methodology somebody sue ep housewares reputation resistant democrats recycling hang gbp curve creator amber qualifications museums coding slideshow tracker variation passage transferred trunk hiking lb pierre jelsoft headset photograph oakland colombia waves camel distributor lamps underlying hood wrestling suicide archived photoshop jp chi bt arabia gathering projection juice chase mathematical logical sauce fame extract specialized diagnostic panama indianapolis af payable corporations courtesy criticism automobile confidential rfc statutory accommodations athens northeast downloaded judges sl seo retired isp remarks detected decades paintings walked arising nissan bracelet ins eggs juvenile injection yorkshire populations protective afraid acoustic railway cassette initially indicator pointed hb jpg causing mistake norton locked eliminate tc fusion mineral sunglasses ruby steering beads fortune preference canvas threshold parish claimed screens cemetery planner croatia flows stadium venezuela exploration mins fewer sequences coupon nurses ssl stem proxy astronomy lanka opt edwards drew contests flu translate announces mlb costume tagged berkeley voted killer bikes gates adjusted rap tune bishop pulled corn gp shaped compression seasonal establishing farmer counters puts constitutional grew perfectly tin slave instantly cultures norfolk coaching examined trek encoding litigation submissions oem heroes painted lycos ir zdnet broadcasting horizontal artwork cosmetic resulted portrait terrorist informational ethical carriers ecommerce mobility floral builders ties struggle schemes suffering neutral fisher rat spears prospective bedding ultimately joining heading equally artificial bearing spectacular coordination connector brad combo seniors worlds guilty affiliated activation naturally haven tablet jury dos tail subscribers charm lawn violent mitsubishi underwear basin soup potentially ranch constraints crossing inclusive dimensional cottage drunk considerable crimes resolved mozilla byte toner nose latex branches anymore oclc delhi holdings alien locator selecting processors pantyhose plc broke nepal zimbabwe difficulties juan complexity msg constantly browsing resolve barcelona presidential documentary cod territories melissa moscow thesis thru jews nylon palestinian discs rocky bargains frequent trim nigeria ceiling pixels ensuring hispanic cv cb legislature hospitality gen anybody procurement diamonds espn fleet untitled bunch totals marriott singing theoretical afford exercises starring referral nhl surveillance optimal quit distinct protocols lung highlight substitute inclusion hopefully brilliant turner sucking cents reuters ti fc gel todd spoken omega evaluated stayed civic assignments fw manuals doug sees termination watched saver thereof grill households gs redeem rogers grain aaa authentic regime wanna wishes bull montgomery architectural louisville depend differ macintosh movements ranging monica repairs breath amenities virtually cole mart candle hanging colored authorization tale verified lynn formerly projector bp situated comparative std seeks herbal loving strictly routing docs stanley psychological surprised retailer vitamins elegant gains renewal vid genealogy opposed deemed scoring expenditure brooklyn liverpool sisters critics connectivity spots oo algorithms hacker madrid similarly margin coin solely fake salon collaborative norman fda excluding turbo headed voters cure madonna commander arch ni murphy thinks thats suggestion hdtv soldier phillips asin aimed justin bomb harm interval mirrors spotlight tricks reset brush investigate thy expansys panels repeated assault connecting spare logistics deer kodak tongue bowling tri danish pal monkey proportion filename skirt florence invest honey um analyzes drawings significance scenario ye fs lovers atomic approx symposium arabic gauge essentials junction protecting nn faced mat rachel solving transmitted weekends screenshots produces oven ted intensive chains kingston sixth engage deviant noon switching quoted adapters correspondence farms imports supervision cheat bronze expenditures sandy separation testimony suspect celebrities macro sender mandatory boundaries crucial syndication gym celebration kde adjacent filtering tuition spouse exotic viewer signup threats luxembourg puzzles reaching vb damaged cams receptor laugh joel surgical destroy citation pitch autos yo premises perry proved offensive imperial dozen benjamin deployment teeth cloth studying colleagues stamp lotus salmon olympus separated proc cargo tan directive fx salem mate dl starter upgrades likes butter pepper weapon luggage burden chef tapes zones races isle stylish slim maple luke grocery offshore governing retailers depot kenneth comp alt pie blend harrison ls julie occasionally cbs attending emission pete spec finest realty janet bow penn recruiting apparent instructional phpbb autumn traveling probe midi permissions biotechnology toilet ranked jackets routes packed excited outreach helen mounting recover tied lopez balanced prescribed catherine timely talked debug delayed chuck reproduced hon dale explicit calculation villas ebook consolidated exclude peeing occasions brooks equations newton oils sept exceptional anxiety bingo whilst spatial respondents unto lt ceramic prompt precious minds annually considerations scanners atm xanax eq pays fingers sunny ebooks delivers je queensland necklace musicians leeds composite unavailable cedar arranged lang theaters advocacy raleigh stud fold essentially designing threaded uv qualify blair hopes assessments cms mason diagram burns pumps footwear sg vic beijing peoples victor mario pos attach licenses utils removing advised brunswick spider phys ranges pairs sensitivity trails preservation hudson isolated calgary interim assisted divine streaming approve chose compound intensity technological syndicate abortion dialog venues blast wellness calcium newport antivirus addressing pole discounted indians shield harvest membrane prague previews bangladesh constitute locally concluded pickup desperate mothers nascar iceland demonstration governmental manufactured candles graduation mega bend sailing variations moms sacred addiction morocco chrome tommy springfield refused brake exterior greeting ecology oliver congo glen botswana nav delays synthesis olive undefined unemployment cyber verizon scored enhancement newcastle clone velocity lambda relay composed tears performances oasis baseline cab angry fa societies silicon brazilian identical petroleum compete ist norwegian lover belong honolulu beatles lips retention exchanges pond rolls thomson barnes soundtrack wondering malta daddy lc ferry rabbit profession seating dam cnn separately physiology lil collecting das exports omaha tire participant scholarships recreational dominican chad electron loads friendship heather passport motel unions treasury warrant sys solaris frozen occupied josh royalty scales rally observer sunshine strain drag ceremony somehow arrested expanding provincial investigations icq ripe yamaha rely medications hebrew gained rochester dying laundry stuck solomon placing stops homework adjust assessed advertiser enabling encryption filling downloadable sophisticated imposed silence scsi focuses soviet possession cu laboratories treaty vocal trainer organ stronger volumes advances vegetables lemon toxic dns thumbnails darkness pty ws nuts nail bizrate vienna implied span stanford sox stockings joke respondent packing statute rejected satisfy destroyed shelter chapel gamespot manufacture layers wordpress guided vulnerability accountability celebrate accredited appliance compressed bahamas powell mixture bench univ tub rider scheduling radius perspectives mortality logging hampton christians borders therapeutic pads butts inns bobby impressive sheep accordingly architect railroad lectures challenging wines nursery harder cups ash microwave cheapest accidents travesti relocation stuart contributors salvador ali salad np monroe tender violations foam temperatures paste clouds competitions discretion tft tanzania preserve jvc poem unsigned staying cosmetics easter theories repository praise jeremy venice concentrations estonia christianity veteran streams landing signing executed katie negotiations realistic dt cgi showcase integral asks relax namibia generating christina congressional synopsis hardly prairie reunion composer bean sword absent photographic sells ecuador hoping accessed spirits modifications coral pixel float colin bias imported paths bubble por acquire contrary millennium tribune vessel acids focusing viruses cheaper admitted dairy admit mem fancy equality samoa gc achieving tap stickers fisheries exceptions reactions leasing lauren beliefs ci macromedia companion squad analyze ashley scroll relate divisions swim wages additionally suffer forests fellowship nano invalid concerts martial males victorian retain execute tunnel genres cambodia patents copyrights yn chaos lithuania mastercard wheat chronicles obtaining beaver updating distribute readings decorative kijiji confused compiler enlargement eagles bases vii accused bee campaigns unity loud conjunction bride rats defines airports instances indigenous begun cfr brunette packets anchor socks validation parade corruption stat trigger incentives cholesterol gathered essex slovenia notified differential beaches folders dramatic surfaces terrible routers cruz pendant dresses baptist scientist starsmerchant hiring clocks arthritis bios females wallace nevertheless reflects taxation fever pmc cuisine surely practitioners transcript myspace theorem inflation thee nb ruth pray stylus compounds pope drums contracting arnold structured reasonably jeep chicks bare hung cattle mba radical graduates rover recommends controlling treasure reload distributors flame levitra tanks assuming monetary elderly pit arlington mono particles floating extraordinary tile indicating bolivia spell hottest stevens coordinate kuwait exclusively emily alleged limitation widescreen compile webster struck rx illustration plymouth warnings construct apps inquiries bridal annex mag gsm inspiration tribal curious affecting freight rebate meetup eclipse sudan ddr downloading rec shuttle aggregate stunning cycles affects forecasts detect actively ciao ampland knee prep pb complicated chem fastest butler shopzilla injured decorating payroll cookbook expressions ton courier uploaded shakespeare hints collapse americas connectors unlikely oe gif pros conflicts techno beverage tribute wired elvis immune latvia travelers forestry barriers cant jd rarely gpl infected offerings martha genesis barrier argue incorrect trains metals bicycle furnishings letting`
